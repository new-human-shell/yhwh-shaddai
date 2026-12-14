#define _GNU_SOURCE
#define _XOPEN_SOURCE 700

#include "terminal.h"
#include "screen.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <paths.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <util.h>
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif

enum { DEFAULT_HISTORY_LINES = 1024, MAX_HISTORY_LINES = 100000, INPUT_LIMIT = 1024 * 1024, CSI_PARAMS = 32 };

typedef struct {
    int32_t fg, bg;
    uint8_t attrs;
} Style;

typedef struct {
    int row, col;
    Style style;
    bool wrap_pending;
} Cursor;

typedef struct {
    ShdiTerminalCell *cells;
    Cursor cursor, saved;
    int top, bottom;
    TerminalImage image;
} TerminalScreen;

typedef struct {
    ShdiTerminalCell *cells;
    int width;
} HistoryLine;

typedef enum { GROUND, ESCAPE, ESC_INTERMEDIATE, CSI, OSC, OSC_ESCAPE,
               STRING, STRING_ESCAPE, KITTY, KITTY_ESCAPE } ParseState;

struct ShdiTerminal {
    int fd, rows, cols;
    int cell_width, cell_height, status;
    pid_t child;
    TerminalScreen normal, alternate, *screen;
    bool cursor_visible, wrap, origin, insert, application_cursor, bracketed_paste;
    bool mouse_tracking;
    bool g0_graphics, g1_graphics, shifted;
    bool at_prompt, prompt_seen, command_sent, zsh_navigation, program;
    bool used_alternate_screen, exited_successfully;
    uint8_t intermediate;
    ParseState parse;
    unsigned codepoint, utf_minimum, utf_remaining;
    wchar_t last_printable;
    char sequence[PATH_MAX + 4352];
    size_t sequence_length;
    TerminalImage upload;
    size_t upload_used, upload_size;
    HistoryLine *history;
    int history_limit, history_next, history_count, scroll_offset;
    unsigned char *input;
    size_t input_offset, input_length, input_capacity;
    char cwd[PATH_MAX], pending_directory[PATH_MAX];
    char temporary[PATH_MAX], navigation[PATH_MAX], zshrc[PATH_MAX];
};

static const Style normal_style = { -1, -1, 0 };
static const ShdiTerminalCell empty_cell = { .chars = { L' ' }, .fg = -1, .bg = -1, .width = 1 };

static int clamp(int value, int low, int high)
{
    if (value < low) return low;
    return value > high ? high : value;
}

static bool valid_size(int rows, int cols)
{
    return rows > 0 && cols > 0 && rows <= USHRT_MAX && cols <= USHRT_MAX
        && (size_t)rows * (size_t)cols <= 1024 * 1024;
}

static bool path_join(char *out, size_t size, const char *base, const char *name)
{
    int printed = snprintf(out, size, "%s/%s", base, name);
    return printed >= 0 && (size_t)printed < size;
}

static ShdiTerminalCell blank(Style style)
{
    return (ShdiTerminalCell){ .chars = { L' ' }, .fg = style.fg, .bg = style.bg,
                               .attrs = style.attrs, .width = 1 };
}

static void fill(ShdiTerminalCell *cells, size_t count, ShdiTerminalCell value)
{
    for (size_t index = 0; index < count; ++index) cells[index] = value;
}

static void reset_screen(TerminalScreen *screen, int rows, int cols)
{
    free(screen->image.pixels);
    screen->image = (TerminalImage){0};
    screen->top = 0;
    screen->bottom = rows - 1;
    screen->cursor = (Cursor){ .style = normal_style };
    screen->saved = screen->cursor;
    fill(screen->cells, (size_t)rows * (size_t)cols, empty_cell);
}

static ShdiTerminalCell *line_at(const ShdiTerminal *terminal, const TerminalScreen *screen, int row)
{
    return screen->cells + (size_t)row * (size_t)terminal->cols;
}

static void history_clear(ShdiTerminal *terminal)
{
    for (int index = 0; index < terminal->history_count; ++index) {
        free(terminal->history[index].cells);
        terminal->history[index] = (HistoryLine){0};
    }
    terminal->history_next = terminal->history_count = terminal->scroll_offset = 0;
}

static void history_append(ShdiTerminal *terminal, const ShdiTerminalCell *line)
{
    if (!terminal->history_limit) return;
    HistoryLine *entry = &terminal->history[terminal->history_next];
    if (entry->width != terminal->cols) {
        ShdiTerminalCell *cells = realloc(entry->cells, (size_t)terminal->cols * sizeof(*cells));
        if (!cells) return;
        entry->cells = cells;
        entry->width = terminal->cols;
    }
    memcpy(entry->cells, line, (size_t)terminal->cols * sizeof(*line));
    terminal->history_next = (terminal->history_next + 1) % terminal->history_limit;
    if (terminal->history_count < terminal->history_limit) ++terminal->history_count;
    if (terminal->scroll_offset && terminal->scroll_offset < terminal->history_count)
        ++terminal->scroll_offset;
}

static void scroll_region(ShdiTerminal *terminal, int top, int bottom, int amount)
{
    TerminalScreen *screen = terminal->screen;
    int count = clamp(abs(amount), 0, bottom - top + 1);
    if (!count) return;
    int keep = bottom - top + 1 - count;
    size_t stride = (size_t)terminal->cols * sizeof(ShdiTerminalCell);
    if (amount > 0) {
        if (screen == &terminal->normal && top == 0 && bottom == terminal->rows - 1)
            for (int row = 0; row < count; ++row)
                history_append(terminal, line_at(terminal, screen, row));
        memmove(line_at(terminal, screen, top), line_at(terminal, screen, top + count),
                (size_t)keep * stride);
        fill(line_at(terminal, screen, bottom - count + 1),
             (size_t)count * (size_t)terminal->cols, blank(screen->cursor.style));
    } else {
        memmove(line_at(terminal, screen, top + count), line_at(terminal, screen, top),
                (size_t)keep * stride);
        fill(line_at(terminal, screen, top), (size_t)count * (size_t)terminal->cols,
             blank(screen->cursor.style));
    }
}

static void index_line(ShdiTerminal *terminal, bool reverse)
{
    TerminalScreen *screen = terminal->screen;
    Cursor *cursor = &screen->cursor;
    cursor->wrap_pending = false;
    if (reverse && cursor->row == screen->top) scroll_region(terminal, screen->top, screen->bottom, -1);
    else if (!reverse && cursor->row == screen->bottom) scroll_region(terminal, screen->top, screen->bottom, 1);
    else cursor->row = clamp(cursor->row + (reverse ? -1 : 1), 0, terminal->rows - 1);
}

static void move_cursor(ShdiTerminal *terminal, int row, int col)
{
    TerminalScreen *screen = terminal->screen;
    screen->cursor.row = clamp(row, terminal->origin ? screen->top : 0,
                              terminal->origin ? screen->bottom : terminal->rows - 1);
    screen->cursor.col = clamp(col, 0, terminal->cols - 1);
    screen->cursor.wrap_pending = false;
}

static void clear_segment(ShdiTerminal *terminal, int row, int start, int end)
{
    ShdiTerminalCell *line = line_at(terminal, terminal->screen, row);
    if (start > 0 && line[start].width == 0) --start;
    if (end + 1 < terminal->cols && line[end + 1].width == 0) ++end;
    fill(line + start, (size_t)(end - start + 1), blank(terminal->screen->cursor.style));
}

static void repair_wide(ShdiTerminalCell *line, int width)
{
    for (int col = 0; col < width; ++col) {
        if (line[col].width == 2) {
            if (col + 1 < width && line[col + 1].width == 0) ++col;
            else line[col] = empty_cell;
        } else if (line[col].width == 0) {
            line[col] = empty_cell;
        }
    }
}

static void shift_characters(ShdiTerminal *terminal, int amount)
{
    Cursor *cursor = &terminal->screen->cursor;
    ShdiTerminalCell *line = line_at(terminal, terminal->screen, cursor->row) + cursor->col;
    int remaining = terminal->cols - cursor->col;
    int count = clamp(abs(amount), 1, remaining);
    size_t bytes = (size_t)(remaining - count) * sizeof(*line);
    if (amount > 0) {
        memmove(line + count, line, bytes);
        fill(line, (size_t)count, blank(cursor->style));
    } else {
        memmove(line, line + count, bytes);
        fill(line + remaining - count, (size_t)count, blank(cursor->style));
    }
    repair_wide(line - cursor->col, terminal->cols);
}

static void put_character(ShdiTerminal *terminal, wchar_t value)
{
    static const wchar_t special[] = L"◆▒␉␌␍␊°±␤␋┘┐┌└┼⎺⎻─⎼⎽├┤┴┬│≤≥π≠£·";
    TerminalScreen *screen = terminal->screen;
    Cursor *cursor = &screen->cursor;
    if ((terminal->shifted ? terminal->g1_graphics : terminal->g0_graphics)
            && value >= 0x60 && value <= 0x7e)
        value = special[value - 0x60];
    int width = wcwidth(value);
    if (width == 0) {
        int col = cursor->wrap_pending ? cursor->col : cursor->col - 1;
        if (col < 0) return;
        ShdiTerminalCell *line = line_at(terminal, screen, cursor->row);
        if (col > 0 && line[col].width == 0) --col;
        for (int index = 1; index < SHDI_TERMINAL_CELL_CHARS - 1; ++index) {
            if (!line[col].chars[index]) {
                line[col].chars[index] = value;
                break;
            }
        }
        return;
    }
    if (width < 0 || (width == 2 && terminal->cols == 1)) {
        value = L'�';
        width = 1;
    }
    terminal->last_printable = value;
    if (cursor->wrap_pending || (width == 2 && cursor->col == terminal->cols - 1)) {
        if (terminal->wrap) {
            index_line(terminal, false);
            cursor->col = 0;
        } else if (width == 2) {
            value = L'�';
            width = 1;
        }
    }
    if (terminal->insert) shift_characters(terminal, width);
    clear_segment(terminal, cursor->row, cursor->col, cursor->col + width - 1);
    ShdiTerminalCell *cell = line_at(terminal, screen, cursor->row) + cursor->col;
    *cell = blank(cursor->style);
    cell->chars[0] = value;
    cell->width = (uint8_t)width;
    if (width == 2) {
        cell[1] = blank(cursor->style);
        memset(cell[1].chars, 0, sizeof(cell[1].chars));
        cell[1].width = 0;
    }
    cursor->col += width;
    if (cursor->col == terminal->cols) {
        --cursor->col;
        cursor->wrap_pending = terminal->wrap;
    }
}

static int32_t indexed_color(int index)
{
    static const int32_t palette[] = {
        0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd, 0x00cdcd, 0xe5e5e5,
        0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00, 0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff,
    };
    static const int level[] = {0, 95, 135, 175, 215, 255};
    if (index < 0 || index > 255) return SHDI_TERMINAL_DEFAULT_COLOR;
    if (index < 16) return palette[index];
    if (index >= 232) return (8 + (index - 232) * 10) * 0x10101;
    index -= 16;
    return (level[index / 36] << 16) | (level[(index / 6) % 6] << 8) | level[index % 6];
}

static void set_graphics(Style *style, const int params[], const char separator[], int count)
{
    for (int index = 0; index < count; ++index) {
        int code = params[index] < 0 ? 0 : params[index];
        switch (code) {
        case 0: *style = normal_style; break;
        case 1: style->attrs |= SHDI_TERMINAL_BOLD; break;
        case 2: style->attrs |= SHDI_TERMINAL_DIM; break;
        case 3: style->attrs |= SHDI_TERMINAL_ITALIC; break;
        case 4: case 21:
            style->attrs |= SHDI_TERMINAL_UNDERLINE;
            while (index + 1 < count && separator[index + 1] == ':') ++index;
            break;
        case 5: case 6: style->attrs |= SHDI_TERMINAL_BLINK; break;
        case 7: style->attrs |= SHDI_TERMINAL_REVERSE; break;
        case 8: style->attrs |= SHDI_TERMINAL_HIDDEN; break;
        case 9: style->attrs |= SHDI_TERMINAL_STRIKE; break;
        case 22: style->attrs &= ~(SHDI_TERMINAL_BOLD | SHDI_TERMINAL_DIM); break;
        case 23: style->attrs &= ~SHDI_TERMINAL_ITALIC; break;
        case 24: style->attrs &= ~SHDI_TERMINAL_UNDERLINE; break;
        case 25: style->attrs &= ~SHDI_TERMINAL_BLINK; break;
        case 27: style->attrs &= ~SHDI_TERMINAL_REVERSE; break;
        case 28: style->attrs &= ~SHDI_TERMINAL_HIDDEN; break;
        case 29: style->attrs &= ~SHDI_TERMINAL_STRIKE; break;
        case 39: style->fg = -1; break;
        case 49: style->bg = -1; break;
        case 38: case 48: case 58: {
            if (index + 1 == count) break;
            int32_t color = -1;
            int mode = params[++index];
            if (mode == 5 && index + 1 < count) {
                color = indexed_color(params[++index]);
            } else if (mode == 2 && index + 3 < count) {
                int stop = index + 1;
                while (stop < count && separator[stop] == ':') ++stop;
                if (stop - index == 5) ++index; /* optional color-space parameter */
                if (params[index + 1] >= 0 && params[index + 2] >= 0 && params[index + 3] >= 0) {
                    color = (clamp(params[index + 1], 0, 255) << 16) |
                            (clamp(params[index + 2], 0, 255) << 8) |
                             clamp(params[index + 3], 0, 255);
                }
                index += 3;
            }
            if (code == 38) style->fg = color;
            if (code == 48) style->bg = color;
            break;
        }
        default:
            if (code >= 30 && code <= 37) style->fg = indexed_color(code - 30);
            if (code >= 40 && code <= 47) style->bg = indexed_color(code - 40);
            if (code >= 90 && code <= 97) style->fg = indexed_color(code - 82);
            if (code >= 100 && code <= 107) style->bg = indexed_color(code - 92);
            break;
        }
    }
}

int32_t shdi_ls_color(const char *settings, const char *kind)
{
    if (!settings || !kind) return SHDI_TERMINAL_DEFAULT_COLOR;
    size_t length = strlen(kind);
    for (const char *item = settings; *item; ) {
        const char *end = item;
        while (*end && *end != ':') {
            if (*end == '\\' && end[1]) ++end;
            ++end;
        }
        if ((size_t)(end - item) > length && !strncmp(item, kind, length) && item[length] == '=') {
            int codes[32], count = 0;
            char separators[32] = {0};
            const char *entry = item + length + 1;
            while (entry < end && count < (int)(sizeof codes / sizeof *codes)) {
                if (*entry < '0' || *entry > '9') return SHDI_TERMINAL_DEFAULT_COLOR;
                int code = 0;
                const char *read = entry;
                while (read < end && *read >= '0' && *read <= '9' && read - entry < 3)
                    code = code * 10 + (*read++ - '0');
                if (read < end && *read != ';') return SHDI_TERMINAL_DEFAULT_COLOR;
                codes[count++] = code;
                entry = read < end ? read + 1 : read;
            }
            if (entry != end) return SHDI_TERMINAL_DEFAULT_COLOR;
            Style style = normal_style;
            set_graphics(&style, codes, separators, count);
            return style.fg;
        }
        item = end + (*end == ':');
    }
    return SHDI_TERMINAL_DEFAULT_COLOR;
}

static void erase_screen(ShdiTerminal *terminal, int type)
{
    TerminalScreen *screen = terminal->screen;
    Cursor *cursor = &screen->cursor;
    int row = cursor->row;
    switch (type) {
    case 0:
        clear_segment(terminal, row, cursor->col, terminal->cols - 1);
        for (int next = row + 1; next < terminal->rows; ++next)
            clear_segment(terminal, next, 0, terminal->cols - 1);
        break;
    case 1:
        for (int previous = 0; previous < row; ++previous)
            clear_segment(terminal, previous, 0, terminal->cols - 1);
        clear_segment(terminal, row, 0, cursor->col);
        break;
    case 2: fill(screen->cells, (size_t)terminal->rows * (size_t)terminal->cols,
                 blank(cursor->style)); break;
    case 3: history_clear(terminal); break;
    }
}

static void set_mode(ShdiTerminal *terminal, char prefix, int mode, bool enabled)
{
    if (!prefix && mode == 4) terminal->insert = enabled;
    if (prefix != '?') return;
    switch (mode) {
    case 1: terminal->application_cursor = enabled; break;
    case 6:
        terminal->origin = enabled;
        move_cursor(terminal, enabled ? terminal->screen->top : 0, 0);
        break;
    case 7: terminal->wrap = enabled; break;
    case 25: terminal->cursor_visible = enabled; break;
    case 1000: case 1002: case 1003: terminal->mouse_tracking = enabled; break;
    case 1048:
        if (enabled) terminal->screen->saved = terminal->screen->cursor;
        else terminal->screen->cursor = terminal->screen->saved;
        break;
    case 47: case 1047: case 1049:
        if (enabled && terminal->screen != &terminal->alternate) {
            terminal->used_alternate_screen = true;
            terminal->screen = &terminal->alternate;
            reset_screen(terminal->screen, terminal->rows, terminal->cols);
            terminal->scroll_offset = 0;
        } else if (!enabled) {
            terminal->screen = &terminal->normal;
        }
        break;
    case 2004: terminal->bracketed_paste = enabled; break;
    }
}

static bool queue_input(ShdiTerminal *terminal, const void *data, size_t length);

static void reply(ShdiTerminal *terminal, const char *message)
{
    queue_input(terminal, message, strlen(message));
}

static int positive(int parameter)
{
    return parameter > 0 ? parameter : 1;
}

static void csi_dispatch(ShdiTerminal *terminal, unsigned char final)
{
    int params[CSI_PARAMS] = {-1};
    char separator[CSI_PARAMS] = {0};
    int count = 1;
    char prefix = 0, intermediate = 0;
    for (size_t index = 0; index < terminal->sequence_length; ++index) {
        char byte = terminal->sequence[index];
        if (byte >= '0' && byte <= '9') {
            int *value = &params[count - 1];
            *value = (*value < 0 ? 0 : clamp(*value, 0, 10000)) * 10 + byte - '0';
        } else if (byte == ';' || byte == ':') {
            if (count == CSI_PARAMS) return;
            separator[count] = byte;
            params[count++] = -1;
        } else if (index == 0 && byte >= '<' && byte <= '?') prefix = byte;
        else if (byte >= ' ' && byte <= '/') intermediate = byte;
        else return;
    }

    TerminalScreen *screen = terminal->screen;
    Cursor *cursor = &screen->cursor;
    int row = cursor->row, col = cursor->col;
    int first = params[0] < 0 ? 0 : params[0], amount = positive(first);
    int origin = terminal->origin ? screen->top : 0;
    if (!prefix && !intermediate) {
        switch (final) {
        case 'A': move_cursor(terminal, row - amount, col); return;
        case 'B': case 'e': move_cursor(terminal, row + amount, col); return;
        case 'C': case 'a': move_cursor(terminal, row, col + amount); return;
        case 'D': move_cursor(terminal, row, col - amount); return;
        case 'E': move_cursor(terminal, row + amount, 0); return;
        case 'F': move_cursor(terminal, row - amount, 0); return;
        case 'G': case '`': move_cursor(terminal, row, amount - 1); return;
        case 'd': move_cursor(terminal, origin + amount - 1, col); return;
        case 'H': case 'f':
            move_cursor(terminal, origin + amount - 1, count == 1 ? 0 : positive(params[1]) - 1);
            return;
        case 'J': erase_screen(terminal, first); return;
        case 'K':
            if (first <= 2)
                clear_segment(terminal, row, first == 0 ? col : 0, first == 1 ? col : terminal->cols - 1);
            return;
        case 'X': clear_segment(terminal, row, col, clamp(col + amount - 1, col, terminal->cols - 1)); return;
        case '@': shift_characters(terminal, amount); return;
        case 'P': shift_characters(terminal, -amount); return;
        case 'b':
            if (terminal->last_printable)
                for (int repeat = 0; repeat < clamp(amount, 1, terminal->cols); ++repeat)
                    put_character(terminal, terminal->last_printable);
            return;
        case 'L': case 'M':
            if (row >= screen->top && row <= screen->bottom)
                scroll_region(terminal, row, screen->bottom, final == 'M' ? amount : -amount);
            return;
        case 'S': case 'T':
            scroll_region(terminal, screen->top, screen->bottom, final == 'S' ? amount : -amount);
            return;
        case 'm': set_graphics(&cursor->style, params, separator, count); return;
        case 'r': {
            int top = amount - 1, bottom = count > 1 && params[1] > 0 ? params[1] - 1 : terminal->rows - 1;
            if (top < bottom && bottom < terminal->rows) {
                screen->top = top;
                screen->bottom = bottom;
                move_cursor(terminal, terminal->origin ? top : 0, 0);
            }
            return;
        }
        case 's': screen->saved = *cursor; return;
        case 'u': *cursor = screen->saved; return;
        case 't':
            if (first == 18) {
                char size[40];
                snprintf(size, sizeof(size), "\033[8;%d;%dt", terminal->rows, terminal->cols);
                reply(terminal, size);
            }
            return;
        }
    }
    if ((final == 'h' || final == 'l') && !intermediate)
        for (int index = 0; index < count; ++index)
            set_mode(terminal, prefix, params[index], final == 'h');
    else if (final == 'n' && !intermediate && (!prefix || prefix == '?')) {
        if (!prefix && first == 5) reply(terminal, "\033[0n");
        if (first == 6) {
            char position[40];
            snprintf(position, sizeof(position), "\033[%s%d;%dR", prefix ? "?" : "",
                     row - origin + 1, col + 1);
            reply(terminal, position);
        }
    } else if (final == 'c' && !intermediate && first == 0) {
        if (!prefix) reply(terminal, "\033[?1;2c");
        else if (prefix == '>') reply(terminal, "\033[>0;1;0c");
    } else if (final == 'u' && prefix == '?' && !intermediate) {
        reply(terminal, "\033[?0u");
    }
}

static int hex_digit(unsigned char value)
{
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

static bool process_directory(const ShdiTerminal *terminal, char *out, size_t size)
{
#ifdef __linux__
    if (terminal->child <= 0) return false;
    char name[48];
    snprintf(name, sizeof(name), "/proc/%ld/cwd", (long)terminal->child);
    ssize_t length = readlink(name, out, size);
    if (length < 1 || (size_t)length >= size) return false;
    out[length] = 0;
    return out[0] == '/';
#else
    (void)terminal; (void)out; (void)size;
    return false;
#endif
}

static bool same_directory(const char *file, const char *other)
{
    struct stat left, right;
    return strcmp(file, other) == 0 || (stat(file, &left) == 0 && stat(other, &right) == 0
        && left.st_dev == right.st_dev && left.st_ino == right.st_ino);
}

static void shell_cwd(ShdiTerminal *terminal, const char *uri)
{
    const char *path = strchr(uri, '/');
    if (!path) return;
    size_t host_length = (size_t)(path - uri);
    char hostname[256] = {0};
    gethostname(hostname, sizeof(hostname) - 1);
    if (host_length && !(host_length == 9 && strncasecmp(uri, "localhost", 9) == 0)
            && (strlen(hostname) != host_length || strncasecmp(uri, hostname, host_length) != 0))
        return;

    char decoded[PATH_MAX];
    size_t length = 0;
    for (; *path && length < sizeof(decoded) - 1; ++path) {
        unsigned char value = (unsigned char)*path;
        if (value == '%' && path[1] && path[2]) {
            int high = hex_digit((unsigned char)path[1]), low = hex_digit((unsigned char)path[2]);
            if (high >= 0 && low >= 0) {
                value = (unsigned char)(high * 16 + low);
                path += 2;
            }
        }
        if (!value) return;
        decoded[length++] = (char)value;
    }
    if (*path) return;
    decoded[length] = 0;
#ifdef __linux__
    char physical[PATH_MAX];
    if (process_directory(terminal, physical, sizeof(physical)) && same_directory(decoded, physical))
#endif
        memcpy(terminal->cwd, decoded, length + 1);
}

static bool send_navigation(ShdiTerminal *terminal)
{
    if (!terminal->at_prompt || !terminal->pending_directory[0]) return true;
    const char *directory = terminal->pending_directory;
    if (strcmp(directory, terminal->cwd) == 0) {
        terminal->pending_directory[0] = 0;
        return true;
    }
    int fd = open(terminal->navigation, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    size_t length = strlen(directory) + 1;
    size_t written = 0;
    do {
        ssize_t count = write(fd, directory + written, length - written);
        if (count > 0) written += (size_t)count;
        else if (count < 0 && errno == EINTR) continue;
        else break;
    } while (written < length);
    int closed = close(fd);
    if (written != length || closed < 0) {
        unlink(terminal->navigation);
        return false;
    }
    const char *wake = terminal->zsh_navigation ? "\033[278~" : "\033[278~\033[279~";
    if (!queue_input(terminal, wake, strlen(wake))) {
        unlink(terminal->navigation);
        return false;
    }
    terminal->pending_directory[0] = 0;
    terminal->at_prompt = false;
    return true;
}

static void osc_dispatch(ShdiTerminal *terminal)
{
    terminal->sequence[terminal->sequence_length] = 0;
    if (strncmp(terminal->sequence, "7;file://", 9) == 0)
        shell_cwd(terminal, terminal->sequence + 9);
    else if (strcmp(terminal->sequence, "133;A") == 0) {
        terminal->at_prompt = terminal->prompt_seen = true;
        if (terminal->navigation[0]) send_navigation(terminal);
    }
}

static void clear_upload(ShdiTerminal *terminal)
{
    free(terminal->upload.pixels);
    terminal->upload = (TerminalImage){0};
    terminal->upload_used = terminal->upload_size = 0;
}

static int base64_value(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '=') return 0;
    return -1;
}

static bool upload_pixels(ShdiTerminal *terminal, const char *data)
{
    size_t length = strlen(data);
    if (!terminal->upload.pixels || length % 4 || length > 4096)
        return false;
    unsigned char *pixels = terminal->upload.pixels;
    for (size_t i = 0; i < length; i += 4) {
        int a = base64_value(data[i]), b = base64_value(data[i + 1]);
        int c = base64_value(data[i + 2]), d = base64_value(data[i + 3]);
        unsigned bytes = 3 - (data[i + 3] == '=') - (data[i + 2] == '=');
        if ((a | b | c | d) < 0 || terminal->upload_size - terminal->upload_used < bytes ||
            data[i] == '=' || data[i + 1] == '=' ||
            (bytes < 3 && i + 4 != length) || (data[i + 2] == '=' && data[i + 3] != '='))
            return false;
        pixels[terminal->upload_used++] = (unsigned char)(a << 2 | b >> 4);
        if (bytes > 1) pixels[terminal->upload_used++] = (unsigned char)(b << 4 | c >> 2);
        if (bytes > 2) pixels[terminal->upload_used++] = (unsigned char)(c << 6 | d);
    }
    return true;
}

/* Direct RGB/RGBA transfer and placement at the cursor, as used by mpv and Danger. */
static void kitty_dispatch(ShdiTerminal *terminal)
{
    char *sequence = terminal->sequence;
    sequence[terminal->sequence_length] = 0;
    if (!terminal->cell_width || sequence[0] != 'G')
        return;
    char *data = strchr(sequence, ';');
    if (!data)
        return;
    *data++ = 0;
    char action = 0, transport = 'd';
    int format = 32, width = 0, height = 0, x = 0, y = 0;
    bool more = false, compressed = false;
    char *state;
    for (const char *key = strtok_r(sequence + 1, ",", &state); key;
         key = strtok_r(NULL, ",", &state)) {
        if (!key[0] || key[1] != '=' || !key[2])
            continue;
        long number = strtol(key + 2, NULL, 10);
        int value = number >= 0 && number <= 4096 ? (int)number : 0;
        switch (key[0]) {
        case 'a': action = key[2]; break;
        case 't': transport = key[2]; break;
        case 'f': format = value; break;
        case 's': width = value; break;
        case 'v': height = value; break;
        case 'm': more = value == 1; break;
        case 'X': x = value; break;
        case 'Y': y = value; break;
        case 'o': compressed = true; break;
        }
    }
    TerminalScreen *screen = terminal->screen;
    if (action == 'd') {
        clear_upload(terminal);
        free(screen->image.pixels);
        screen->image = (TerminalImage){0};
        return;
    }
    if (action == 'T') {
        clear_upload(terminal);
        int channels = format / 8;
        size_t size = (size_t)width * height * channels;
        if ((format != 24 && format != 32) || !size || size > 32u * 1024 * 1024 ||
            transport != 'd' || compressed || x >= terminal->cell_width || y >= terminal->cell_height)
            return;
        unsigned char *pixels = malloc(size);
        if (!pixels)
            return;
        terminal->upload = (TerminalImage){.pixels = pixels, .width = width, .height = height,
            .channels = channels, .row = screen->cursor.row, .col = screen->cursor.col, .x = x, .y = y};
        terminal->upload_size = size;
    } else if (action) {
        return;
    }
    if (!upload_pixels(terminal, data)) {
        clear_upload(terminal);
    } else if (!more) {
        if (terminal->upload_used == terminal->upload_size) {
            free(screen->image.pixels);
            screen->image = terminal->upload;
            screen->image.revision = screen_bitmap_revision();
            terminal->upload.pixels = NULL;
        }
        clear_upload(terminal);
    }
}

static void reset_terminal(ShdiTerminal *terminal)
{
    terminal->screen = &terminal->normal;
    terminal->wrap = terminal->cursor_visible = true;
    terminal->origin = terminal->insert = terminal->application_cursor = terminal->bracketed_paste = false;
    terminal->mouse_tracking = terminal->shifted = terminal->g0_graphics = terminal->g1_graphics = false;
    terminal->last_printable = 0;
    reset_screen(&terminal->normal, terminal->rows, terminal->cols);
    reset_screen(&terminal->alternate, terminal->rows, terminal->cols);
    terminal->scroll_offset = 0;
}

static void control(ShdiTerminal *terminal, unsigned char byte)
{
    Cursor *cursor = &terminal->screen->cursor;
    switch (byte) {
    case '\b': move_cursor(terminal, cursor->row, cursor->col - 1); break;
    case '\t': move_cursor(terminal, cursor->row, (cursor->col / 8 + 1) * 8); break;
    case '\r': cursor->col = 0; cursor->wrap_pending = false; break;
    case '\n': case '\v': case '\f': index_line(terminal, false); break;
    case 14: terminal->shifted = true; break;
    case 15: terminal->shifted = false; break;
    }
}

static void escape_command(ShdiTerminal *terminal, unsigned char byte)
{
    TerminalScreen *screen = terminal->screen;
    terminal->parse = GROUND;
    terminal->sequence_length = 0;
    switch (byte) {
    case '[': terminal->parse = CSI; break;
    case ']': terminal->parse = OSC; break;
    case 'P': case 'X': case '^': terminal->parse = STRING; break;
    case '_': terminal->parse = terminal->cell_width ? KITTY : STRING; break;
    case '(': case ')': case '*': case '+': case '%': case '#':
        terminal->intermediate = byte;
        terminal->parse = ESC_INTERMEDIATE;
        break;
    case '7': screen->saved = screen->cursor; break;
    case '8': screen->cursor = screen->saved; break;
    case 'D': index_line(terminal, false); break;
    case 'E': screen->cursor.col = 0; index_line(terminal, false); break;
    case 'M': index_line(terminal, true); break;
    case 'c': reset_terminal(terminal); break;
    }
}

static void append_sequence(ShdiTerminal *terminal, unsigned char byte)
{
    if (terminal->sequence_length < sizeof(terminal->sequence) - 1)
        terminal->sequence[terminal->sequence_length++] = (char)byte;
}

static void byte_input(ShdiTerminal *terminal, unsigned char byte)
{
    if (terminal->parse == GROUND && terminal->utf_remaining) {
        if ((byte & 0xc0) == 0x80) {
            terminal->codepoint = (terminal->codepoint << 6) | (byte & 0x3f);
            if (!--terminal->utf_remaining) {
                unsigned point = terminal->codepoint;
                bool valid = point >= terminal->utf_minimum && point <= 0x10ffff
                          && !(point >= 0xd800 && point <= 0xdfff);
                put_character(terminal, valid ? (wchar_t)point : L'�');
            }
            return;
        }
        terminal->utf_remaining = 0;
        put_character(terminal, L'�');
    }

    if (byte == 0x18 || byte == 0x1a) {
        terminal->parse = GROUND;
        return;
    }
    switch (terminal->parse) {
    case GROUND:
        if (byte == 0x1b) terminal->parse = ESCAPE;
        else if (byte < 0x20) control(terminal, byte);
        else if (byte < 0x7f) put_character(terminal, (wchar_t)byte);
        else if (byte >= 0xc2 && byte <= 0xf4) {
            if (byte < 0xe0) {
                terminal->utf_remaining = 1;
                terminal->utf_minimum = 0x80;
                terminal->codepoint = byte & 0x1f;
            } else if (byte < 0xf0) {
                terminal->utf_remaining = 2;
                terminal->utf_minimum = 0x800;
                terminal->codepoint = byte & 0x0f;
            } else {
                terminal->utf_remaining = 3;
                terminal->utf_minimum = 0x10000;
                terminal->codepoint = byte & 0x07;
            }
        } else if (byte != 0x7f) put_character(terminal, L'�');
        break;
    case ESCAPE:
        if (byte < 0x20 && byte != 0x1b) control(terminal, byte);
        else if (byte != 0x1b) escape_command(terminal, byte);
        break;
    case ESC_INTERMEDIATE:
        if (terminal->intermediate == '(') terminal->g0_graphics = byte == '0';
        if (terminal->intermediate == ')') terminal->g1_graphics = byte == '0';
        if (terminal->intermediate == '#' && byte == '8') {
            ShdiTerminalCell cell = empty_cell;
            cell.chars[0] = L'E';
            fill(terminal->screen->cells, (size_t)terminal->rows * (size_t)terminal->cols, cell);
        }
        terminal->parse = byte == 0x1b ? ESCAPE : GROUND;
        break;
    case CSI:
        if (byte == 0x1b) terminal->parse = ESCAPE;
        else if (byte < 0x20) control(terminal, byte);
        else if (byte >= 0x40 && byte <= 0x7e) {
            csi_dispatch(terminal, byte);
            terminal->parse = GROUND;
        } else if (byte != 0x7f) append_sequence(terminal, byte);
        break;
    case OSC:
        if (byte == 7) { osc_dispatch(terminal); terminal->parse = GROUND; }
        else if (byte == 0x1b) terminal->parse = OSC_ESCAPE;
        else if (byte >= 0x20) append_sequence(terminal, byte);
        break;
    case OSC_ESCAPE:
        if (byte == '\\') { osc_dispatch(terminal); terminal->parse = GROUND; }
        else escape_command(terminal, byte);
        break;
    case STRING:
        if (byte == 0x1b) terminal->parse = STRING_ESCAPE;
        break;
    case STRING_ESCAPE:
        terminal->parse = byte == '\\' ? GROUND : STRING;
        break;
    case KITTY:
        if (byte == 0x1b) terminal->parse = KITTY_ESCAPE;
        else append_sequence(terminal, byte);
        break;
    case KITTY_ESCAPE:
        if (byte == '\\') kitty_dispatch(terminal);
        terminal->parse = GROUND;
        break;
    }
}

static const char *shell_name(const char *shell)
{
    const char *slash = strrchr(shell, '/');
    return slash ? slash + 1 : shell;
}

static bool copy_startup(const char *source, const char *target)
{
    FILE *input = fopen(source, "rb");
    if (!input) return false;
    FILE *output = fopen(target, "wb");
    if (!output) {
        fclose(input);
        return false;
    }
    unsigned char buffer[4096];
    size_t size;
    bool success = true;
    while ((size = fread(buffer, 1, sizeof(buffer), input))) {
        if (fwrite(buffer, 1, size, output) != size) {
            success = false;
            break;
        }
    }
    if (ferror(input)) success = false;
    fclose(input);
    if (fclose(output) != 0) success = false;
    if (!success) unlink(target);
    return success;
}

static const char *configured_shell(void)
{
    const char *shell = getenv("YHWH_SHELL");
    if (shell && *shell) return shell;
    shell = getenv("YHWH_BASH");
    if (shell && *shell) return shell;
    struct passwd *user = getpwuid(getuid());
    if (user && user->pw_shell && *user->pw_shell) return user->pw_shell;
    shell = getenv("SHELL");
    return shell && *shell ? shell : "bash";
}

static void child_shell(const ShdiTerminal *terminal, const char *shell, const char *runtime,
                        const char *startup)
{
    const char *name = shell_name(shell);
    char path[PATH_MAX];
    if (*startup && path_join(path, sizeof(path), runtime, "lib/yhwh/session")) {
        setenv("YHWH_SHELL_LIB", path, 1);
        if (path_join(path, sizeof(path), runtime, "etc/shell/home-rc"))
            setenv("YHWH_HOME_RC", path, 1);
        if (terminal->navigation[0]) setenv("YHWH_NAVIGATION_FILE", terminal->navigation, 1);
        if (!strcmp(name, "bash")) {
            if (path_join(path, sizeof(path), runtime, "lib/bash/completions/yhwh.bash"))
                setenv("YHWH_BUNDLED_COMPLETION", path, 1);
            if (path_join(path, sizeof(path), runtime, "etc/shell/workspace-rc"))
                setenv("YHWH_NATIVE_WORKSPACE_RC", path, 1);
            execlp(shell, shell, "--rcfile", startup, "-i", (char *)NULL);
        } else if (!strcmp(name, "zsh") && terminal->temporary[0] && terminal->zshrc[0]) {
            const char *zdotdir = getenv("ZDOTDIR");
            if (!zdotdir || !*zdotdir) zdotdir = getenv("HOME");
            if (zdotdir) setenv("YHWH_ZDOTDIR", zdotdir, 1);
            setenv("ZDOTDIR", terminal->temporary, 1);
            if (path_join(path, sizeof(path), runtime, "lib/zsh/completions/yhwh.zsh"))
                setenv("YHWH_BUNDLED_COMPLETION", path, 1);
            execlp(shell, shell, "-i", (char *)NULL);
        } else if (!strcmp(name, "fish")) {
            /* Pass the path as an argument to avoid interpolating it into shell source. */
            setenv("SHDI_FISH_STARTUP", startup, 1);
            execlp(shell, shell, "-i", "--init-command", "source $SHDI_FISH_STARTUP", (char *)NULL);
        } else {
            const char *user_env = getenv("ENV");
            if (user_env) setenv("YHWH_HOST_ENV", user_env, 1);
            setenv("ENV", startup, 1);
            execlp(shell, shell, "-i", (char *)NULL);
        }
    } else {
        execlp(shell, shell, "-i", (char *)NULL);
    }
}

static ShdiTerminal *open_terminal(const char *directory, const char *shell, char *const argv[],
                                 TerminalSize geometry, int scrollback)
{
    int rows = geometry.rows, cols = geometry.cols;
    if (!valid_size(rows, cols) || (argv && !argv[0])) {
        errno = EINVAL;
        return NULL;
    }
    ShdiTerminal *terminal = calloc(1, sizeof(*terminal));
    if (!terminal) return NULL;
    terminal->fd = -1;
    terminal->child = -1;
    terminal->program = argv != NULL;
    terminal->rows = rows;
    terminal->cols = cols;
    terminal->cell_width = geometry.cell_width;
    terminal->cell_height = geometry.cell_height;
    terminal->history_limit = clamp(scrollback, 0, MAX_HISTORY_LINES);
    if (terminal->history_limit) {
        terminal->history = calloc((size_t)terminal->history_limit, sizeof(*terminal->history));
        if (!terminal->history) goto fail;
    }
    terminal->normal.cells = malloc((size_t)rows * (size_t)cols * sizeof(ShdiTerminalCell));
    terminal->alternate.cells = malloc((size_t)rows * (size_t)cols * sizeof(ShdiTerminalCell));
    if (!terminal->normal.cells || !terminal->alternate.cells) goto fail;
    reset_terminal(terminal);
    if (directory && directory[0] == '/' && strlen(directory) < sizeof(terminal->cwd))
        strcpy(terminal->cwd, directory);

    char startup[PATH_MAX] = {0};
    const char *runtime = getenv("YHWH_RUNTIME_ROOT");
    if (!argv) {
        if (!shell || !*shell) shell = configured_shell();
        const char *name = shell_name(shell);
        bool bash = strcmp(name, "bash") == 0;
        bool zsh = strcmp(name, "zsh") == 0;
        const char *startup_file = bash ? "etc/shell/bashrc" : zsh ? "etc/shell/zshrc"
            : !strcmp(name, "fish") ? "etc/shell/fishrc"
            : (!strcmp(name, "sh") || !strcmp(name, "dash") || !strcmp(name, "ash") || !strcmp(name, "ksh"))
                ? "etc/shell/shrc" : NULL;
        if (!runtime || !startup_file || !path_join(startup, sizeof(startup), runtime, startup_file)
                || access(startup, R_OK) < 0)
            startup[0] = 0;
        if (startup[0] && (bash || zsh)) {
            const char *tmp = getenv("TMPDIR");
            if (!tmp || !*tmp) tmp = _PATH_TMP;
            if (path_join(terminal->temporary, sizeof(terminal->temporary), tmp, "shdi-shell.XXXXXX")
                    && mkdtemp(terminal->temporary)) {
                if (!path_join(terminal->navigation, sizeof(terminal->navigation), terminal->temporary, "cd"))
                    terminal->navigation[0] = 0;
                if (zsh && path_join(terminal->zshrc, sizeof(terminal->zshrc), terminal->temporary, ".zshrc")
                        && copy_startup(startup, terminal->zshrc))
                    terminal->zsh_navigation = true;
            } else {
                terminal->temporary[0] = 0;
            }
            if (zsh && !terminal->zsh_navigation) {
                startup[0] = 0;
                terminal->navigation[0] = 0;
            }
        }
    }

    struct winsize size = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols,
        .ws_xpixel = (unsigned short)(cols * geometry.cell_width),
        .ws_ypixel = (unsigned short)(rows * geometry.cell_height) };
    int master;
    pid_t child = forkpty(&master, NULL, NULL, &size);
    if (child < 0) goto fail;
    if (child == 0) {
        sigset_t signals;
        sigemptyset(&signals);
        sigprocmask(SIG_SETMASK, &signals, NULL);
        signal(SIGINT, SIG_DFL);
        signal(SIGQUIT, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGTSTP, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);

        if (directory && chdir(directory) < 0) {
            dprintf(STDERR_FILENO, "shdi: %s: %s\n", directory, strerror(errno));
            _exit(126);
        }
        if (terminal->cwd[0]) setenv("PWD", terminal->cwd, 1);
        setenv("TERM", "xterm-256color", 1);
        setenv("COLORTERM", "truecolor", 1);
        const char *interface = getenv("YHWH_INTERFACE");
        const char *program = getenv("YHWH_TERM_PROGRAM");
        if (!interface || !*interface) setenv("YHWH_INTERFACE", "shdi", 1);
        setenv("TERM_PROGRAM", program && *program ? program : "shdi", 1);
        const char *detached[] = {
            "TERM_PROGRAM_VERSION", "KITTY_WINDOW_ID", "WEZTERM_EXECUTABLE", "WEZTERM_VERSION",
            "VTE_VERSION", "TMUX", "TMUX_PANE", "STY", "ZELLIJ", "ZELLIJ_SESSION_NAME",
            "YHWH_NAVIGATION_FILE", "YHWH_CONFIG_ONLY",
        };
        for (size_t index = 0; index < sizeof(detached) / sizeof(*detached); ++index)
            unsetenv(detached[index]);
        if (geometry.cell_width)
            setenv("YHWH_PTY_GRAPHICS", "rgb", 1);
        else
            unsetenv("YHWH_PTY_GRAPHICS");
        if (argv) execvp(argv[0], argv);
        else child_shell(terminal, shell, runtime, startup);
        const char *command = argv ? argv[0] : shell;
        dprintf(STDERR_FILENO, "shdi: %s: %s\n", command, strerror(errno));
        _exit(127);
    }
    terminal->child = child;
    terminal->fd = master;
    int flags = fcntl(master, F_GETFL);
    if (flags < 0 || fcntl(master, F_SETFL, flags | O_NONBLOCK) < 0 || fcntl(master, F_SETFD, FD_CLOEXEC) < 0)
        goto fail;
    return terminal;

fail: {
        int failure = errno;
        shdi_terminal_close(terminal);
        errno = failure;
        return NULL;
    }
}

ShdiTerminal *shdi_terminal_open(const char *directory, const char *shell, int rows, int cols)
{
    return shdi_terminal_open_with_history(directory, shell, (TerminalSize){.rows = rows, .cols = cols},
                                           DEFAULT_HISTORY_LINES);
}

ShdiTerminal *shdi_terminal_open_with_history(const char *directory, const char *shell,
                                             TerminalSize size, int scrollback)
{
    return open_terminal(directory, shell, NULL, size, scrollback);
}

ShdiTerminal *shdi_terminal_open_program(const char *directory, char *const argv[], TerminalSize size)
{
    if (!argv) {
        errno = EINVAL;
        return NULL;
    }
    return open_terminal(directory, NULL, argv, size, DEFAULT_HISTORY_LINES);
}

static void close_master(ShdiTerminal *terminal)
{
    if (terminal->fd >= 0) {
        close(terminal->fd);
        terminal->fd = -1;
    }
}

static bool reap_child(ShdiTerminal *terminal, int flags)
{
    if (terminal->child <= 0) return true;
    pid_t result;
    int status;
    do { result = waitpid(terminal->child, &status, flags); } while (result < 0 && errno == EINTR);
    if (result == terminal->child || (result < 0 && errno == ECHILD)) {
        terminal->exited_successfully = result == terminal->child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        terminal->status = result != terminal->child ? 1 :
            WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        terminal->child = -1;
        return true;
    }
    return false;
}

int shdi_terminal_status(ShdiTerminal *terminal)
{
    return reap_child(terminal, WNOHANG) ? terminal->status : -1;
}

bool shdi_terminal_program_finished(ShdiTerminal *terminal)
{
    return terminal->fd < 0 && terminal->used_alternate_screen
        && reap_child(terminal, WNOHANG) && terminal->exited_successfully;
}

bool shdi_terminal_has_tasks(ShdiTerminal *terminal)
{
    if (!terminal || reap_child(terminal, WNOHANG)) return false;
    if (terminal->program || (terminal->prompt_seen && !terminal->at_prompt)) return true;
    // Initial shell and prompt setup can briefly create helper processes.
    if (!terminal->prompt_seen && !terminal->command_sent) return false;
    const pid_t foreground = tcgetpgrp(terminal->fd);
    if (foreground > 0 && foreground != terminal->child) return true;

#ifdef __linux__
    // A foreground shell can still own jobs running in the background.
    char path[80];
    const long pid = terminal->child;
    snprintf(path, sizeof path, "/proc/%ld/task/%ld/children", pid, pid);
    FILE *children = fopen(path, "r");
    if (!children) return true;
    long child;
    const bool active = fscanf(children, "%ld", &child) != EOF || ferror(children);
    fclose(children);
    return active;
#else
    return false;
#endif
}

void shdi_terminal_close(ShdiTerminal *terminal)
{
    if (!terminal) return;
    close_master(terminal);
    if (!reap_child(terminal, WNOHANG)) {
        kill(terminal->child, SIGHUP);
        const struct timespec delay = { .tv_nsec = 5000000 };
        for (int attempt = 0; attempt < 10 && !reap_child(terminal, WNOHANG); ++attempt)
            nanosleep(&delay, NULL);
        if (!reap_child(terminal, WNOHANG)) {
            kill(terminal->child, SIGKILL);
            reap_child(terminal, 0);
        }
    }
    if (terminal->navigation[0]) unlink(terminal->navigation);
    if (terminal->zshrc[0]) unlink(terminal->zshrc);
    if (terminal->temporary[0]) rmdir(terminal->temporary);
    history_clear(terminal);
    free(terminal->history);
    free(terminal->normal.cells);
    free(terminal->alternate.cells);
    free(terminal->normal.image.pixels);
    free(terminal->alternate.image.pixels);
    clear_upload(terminal);
    free(terminal->input);
    free(terminal);
}

int shdi_terminal_fd(const ShdiTerminal *terminal) { return terminal->fd; }
int shdi_terminal_rows(const ShdiTerminal *terminal) { return terminal->rows; }
int shdi_terminal_cols(const ShdiTerminal *terminal) { return terminal->cols; }

static void resize_screen(ShdiTerminal *terminal, TerminalScreen *screen, ShdiTerminalCell *target,
                          int rows, int cols)
{
    int skip = screen->cursor.row >= rows ? screen->cursor.row - rows + 1 : 0;
    int keep_rows = clamp(terminal->rows - skip, 0, rows);
    int keep_cols = clamp(terminal->cols, 0, cols);
    if (screen == &terminal->normal)
        for (int row = 0; row < skip; ++row) history_append(terminal, line_at(terminal, screen, row));
    fill(target, (size_t)rows * (size_t)cols, empty_cell);
    for (int row = 0; row < keep_rows; ++row) {
        ShdiTerminalCell *line = target + (size_t)row * (size_t)cols;
        memcpy(line, line_at(terminal, screen, row + skip), (size_t)keep_cols * sizeof(*line));
        repair_wide(line, cols);
    }
    free(screen->cells);
    screen->cells = target;
    screen->top = 0;
    screen->bottom = rows - 1;
    screen->cursor.row = clamp(screen->cursor.row - skip, 0, rows - 1);
    screen->cursor.col = clamp(screen->cursor.col, 0, cols - 1);
    screen->cursor.wrap_pending = false;
    screen->saved.row = clamp(screen->saved.row - skip, 0, rows - 1);
    screen->saved.col = clamp(screen->saved.col, 0, cols - 1);
    screen->saved.wrap_pending = false;
}

bool shdi_terminal_resize(ShdiTerminal *terminal, TerminalSize geometry)
{
    int rows = geometry.rows, cols = geometry.cols;
    if (rows == terminal->rows && cols == terminal->cols &&
        geometry.cell_width == terminal->cell_width && geometry.cell_height == terminal->cell_height)
        return true;
    if (!valid_size(rows, cols)) return false;
    size_t bytes = (size_t)rows * (size_t)cols * sizeof(ShdiTerminalCell);
    ShdiTerminalCell *normal = malloc(bytes), *alternate = malloc(bytes);
    if (!normal || !alternate) {
        free(normal);
        free(alternate);
        return false;
    }
    resize_screen(terminal, &terminal->normal, normal, rows, cols);
    resize_screen(terminal, &terminal->alternate, alternate, rows, cols);
    terminal->rows = rows;
    terminal->cols = cols;
    terminal->cell_width = geometry.cell_width;
    terminal->cell_height = geometry.cell_height;
    if (terminal->fd >= 0) {
        struct winsize size = { .ws_row = (unsigned short)rows, .ws_col = (unsigned short)cols,
            .ws_xpixel = (unsigned short)(cols * geometry.cell_width),
            .ws_ypixel = (unsigned short)(rows * geometry.cell_height) };
        ioctl(terminal->fd, TIOCSWINSZ, &size);
    }
    return true;
}

const TerminalImage *shdi_terminal_image(const ShdiTerminal *terminal)
{
    return terminal->scroll_offset || !terminal->screen->image.pixels ? NULL : &terminal->screen->image;
}

bool shdi_terminal_wants_write(const ShdiTerminal *terminal)
{
    return terminal->fd >= 0 && terminal->input_offset < terminal->input_length;
}

bool shdi_terminal_flush(ShdiTerminal *terminal)
{
    if (terminal->fd < 0) return false;
    while (shdi_terminal_wants_write(terminal)) {
        ssize_t written = write(terminal->fd, terminal->input + terminal->input_offset,
                                terminal->input_length - terminal->input_offset);
        if (written > 0) terminal->input_offset += (size_t)written;
        else if (written < 0 && errno == EINTR) continue;
        else if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
        else return false;
    }
    terminal->input_offset = terminal->input_length = 0;
    return true;
}

static bool queue_input(ShdiTerminal *terminal, const void *data, size_t length)
{
    if (terminal->fd < 0 || length > INPUT_LIMIT) return false;
    if (!length) return true;
    size_t pending = terminal->input_length - terminal->input_offset;
    if (pending + length > INPUT_LIMIT) return false;
    if (terminal->input_length + length > terminal->input_capacity) {
        if (terminal->input_offset) {
            memmove(terminal->input, terminal->input + terminal->input_offset, pending);
            terminal->input_offset = 0;
            terminal->input_length = pending;
        }
        if (pending + length > terminal->input_capacity) {
            size_t capacity = terminal->input_capacity ? terminal->input_capacity : 256;
            while (capacity < pending + length) capacity *= 2;
            unsigned char *input = realloc(terminal->input, capacity);
            if (!input) return false;
            terminal->input = input;
            terminal->input_capacity = capacity;
        }
    }
    memcpy(terminal->input + terminal->input_length, data, length);
    terminal->input_length += length;
    return shdi_terminal_flush(terminal);
}

bool shdi_terminal_write(ShdiTerminal *terminal, const void *data, size_t length)
{
    if (!queue_input(terminal, data, length)) return false;
    if (!length) return true;
    terminal->scroll_offset = 0;
    const bool submitted = memchr(data, '\r', length) || memchr(data, '\n', length);
    if (submitted) terminal->command_sent = true;
    if (submitted || memchr(data, 3, length))
        terminal->at_prompt = false;
    return true;
}

int shdi_terminal_read(ShdiTerminal *terminal)
{
    if (terminal->fd < 0) return -1;
    unsigned char buffer[8192];
    bool changed = false;
    for (int iteration = 0; iteration < 16; ++iteration) {
        ssize_t bytes = read(terminal->fd, buffer, sizeof(buffer));
        if (bytes > 0) {
            changed = true;
            for (ssize_t index = 0; index < bytes; ++index) byte_input(terminal, buffer[index]);
        } else if (bytes < 0 && errno == EINTR) {
            continue;
        } else if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            close_master(terminal);
            reap_child(terminal, WNOHANG);
            return changed ? 1 : -1;
        }
    }
    if (changed) {
        char physical[PATH_MAX];
        if (process_directory(terminal, physical, sizeof(physical))
                && !same_directory(terminal->cwd, physical))
            strcpy(terminal->cwd, physical);
    }
    if (shdi_terminal_wants_write(terminal)) shdi_terminal_flush(terminal);
    return changed ? 1 : 0;
}

const ShdiTerminalCell *shdi_terminal_cell(const ShdiTerminal *terminal, int row, int col)
{
    if (row < 0 || row >= terminal->rows || col < 0 || col >= terminal->cols) return &empty_cell;
    if (terminal->screen == &terminal->normal && terminal->scroll_offset) {
        int history_row = terminal->history_count + row - terminal->scroll_offset;
        if (history_row < terminal->history_count) {
            int index = (terminal->history_next + terminal->history_limit - terminal->history_count + history_row)
                % terminal->history_limit;
            const HistoryLine *line = &terminal->history[index];
            return col < line->width ? line->cells + col : &empty_cell;
        }
        row -= terminal->scroll_offset;
    }
    return line_at(terminal, terminal->screen, row) + col;
}

bool shdi_terminal_cursor(const ShdiTerminal *terminal, int *row, int *col)
{
    const Cursor *cursor = &terminal->screen->cursor;
    if (row) *row = cursor->row;
    if (col) *col = cursor->col;
    return terminal->cursor_visible && terminal->scroll_offset == 0;
}

void shdi_terminal_scroll(ShdiTerminal *terminal, int lines)
{
    if (terminal->screen != &terminal->normal) return;
    terminal->scroll_offset = clamp(terminal->scroll_offset + clamp(lines, -terminal->history_limit, terminal->history_limit),
                                    0, terminal->history_count);
}

bool shdi_terminal_application_cursor(const ShdiTerminal *terminal) { return terminal->application_cursor; }
bool shdi_terminal_bracketed_paste(const ShdiTerminal *terminal) { return terminal->bracketed_paste; }
bool shdi_terminal_mouse(const ShdiTerminal *terminal) { return terminal->mouse_tracking; }

const char *shdi_terminal_cwd(const ShdiTerminal *terminal)
{
    return terminal->cwd;
}

bool shdi_terminal_chdir(ShdiTerminal *terminal, const char *directory)
{
    if (terminal->fd < 0 || !terminal->navigation[0] || !directory || *directory != '/'
            || strlen(directory) >= sizeof(terminal->pending_directory))
        return false;
    strcpy(terminal->pending_directory, directory);
    return send_navigation(terminal);
}
