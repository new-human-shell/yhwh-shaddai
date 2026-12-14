#define _XOPEN_SOURCE 700
#include "screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/kd.h>
#include <linux/major.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

int shdi_console_number(int fd)
{
#ifdef __linux__
    struct stat device;
    int mode;
    if (fstat(fd, &device) == 0 && S_ISCHR(device.st_mode) && ioctl(fd, KDGETMODE, &mode) == 0) {
        dev_t number = device.st_rdev;
        unsigned primary;
        /* Resolve /dev/tty when a command reopens its controlling terminal. */
        if (ioctl(fd, TIOCGDEV, &primary) == 0)
            number = primary;
        if (major(number) == TTY_MAJOR && minor(number) > 0 && minor(number) < 64)
            return (int)minor(number);
    }
#else
    (void)fd;
#endif
    return 0;
}

static const uint32_t default_console_palette[16] = {
    0x000000, 0xaa0000, 0x00aa00, 0xaa5500, 0x0000aa, 0xaa00aa, 0x00aaaa, 0xaaaaaa,
    0x555555, 0xff5555, 0x55ff55, 0xffff55, 0x5555ff, 0xff55ff, 0x55ffff, 0xffffff,
};

void screen_console_palette(Screen *screen, int fd)
{
    memcpy(screen->console_palette, default_console_palette, sizeof screen->console_palette);
#ifdef __linux__
    unsigned char colors[16 * 3];
    if (ioctl(fd, GIO_CMAP, colors) == 0)
        for (unsigned i = 0; i < 16; i++)
            screen->console_palette[i] = (uint32_t)colors[3 * i] << 16 |
                (uint32_t)colors[3 * i + 1] << 8 | colors[3 * i + 2];
#else
    (void)fd;
#endif
}

bool inside(Rect area, int x, int y)
{
    return x >= area.x && x < area.x + area.w && y >= area.y && y < area.y + area.h;
}

bool screen_kitty_graphics(void)
{
    const char *term = getenv("TERM"), *program = getenv("TERM_PROGRAM");
    const char *tmux = getenv("TMUX"), *screen = getenv("STY"), *nested = getenv("YHWH_PTY_GRAPHICS");
    if ((tmux && *tmux) || (screen && *screen) ||
        (term && (!strncmp(term, "screen", 6) || !strncmp(term, "tmux", 4))))
        return false;
    return (term && (!strcmp(term, "xterm-kitty") || !strcmp(term, "xterm-ghostty"))) ||
        (program && (!strcmp(program, "ghostty") || !strcmp(program, "yhwh-kitty-graphics"))) ||
        (nested && !strcmp(nested, "rgb"));
}

uint64_t screen_bitmap_revision(void)
{
    static uint64_t revision;
    return ++revision;
}

Rect rect_intersection(Rect a, Rect b)
{
    int x = a.x > b.x ? a.x : b.x, y = a.y > b.y ? a.y : b.y;
    int right = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int bottom = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return (Rect){x, y, right > x ? right - x : 0, bottom > y ? bottom - y : 0};
}

Rect screen_pixel_rect(const Screen *screen, Rect cells)
{
    return (Rect){cells.x * screen->cell_width, cells.y * screen->cell_height,
                  cells.w * screen->cell_width, cells.h * screen->cell_height};
}

bool screen_add_bitmap(Screen *screen, Bitmap bitmap)
{
    if ((!screen->raster && !screen->kitty) || screen->bitmap_count == SCREEN_BITMAPS)
        return false;
    Rect bounds = screen_pixel_rect(screen, (Rect){0, 0, screen->cols, screen->rows});
    bitmap.clip = rect_intersection(rect_intersection(bitmap.clip, bitmap.destination), bounds);
    if (bitmap.clip.w && bitmap.clip.h)
        screen->bitmaps[screen->bitmap_count++] = bitmap;
    return true;
}

bool screen_fit_bitmap(Screen *screen, Rect area, Bitmap bitmap, int zoom, int *pan_x, int *pan_y)
{
    if (!screen || (!screen->raster && !screen->kitty) ||
        area.w <= 0 || area.h <= 0 || !screen->cell_width || !screen->cell_height)
        return false;
    Rect clip = screen_pixel_rect(screen, area);
    int sw = bitmap.rotation % 2 ? bitmap.height : bitmap.width;
    int sh = bitmap.rotation % 2 ? bitmap.width : bitmap.height;
    double scale = (double)clip.w / sw, vertical = (double)clip.h / sh;
    if (vertical < scale) scale = vertical;
    int width = (int)(sw * scale * zoom / 100 + .5);
    int height = (int)(sh * scale * zoom / 100 + .5);
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    int dx = 0, dy = 0;
    if (pan_x && pan_y) {
        int limit_x = width > clip.w ? (width - clip.w) / (2 * screen->cell_width) : 0;
        int limit_y = height > clip.h ? (height - clip.h) / (2 * screen->cell_height) : 0;
        if (*pan_x < -limit_x) *pan_x = -limit_x;
        if (*pan_x > limit_x) *pan_x = limit_x;
        if (*pan_y < -limit_y) *pan_y = -limit_y;
        if (*pan_y > limit_y) *pan_y = limit_y;
        dx = *pan_x * screen->cell_width;
        dy = *pan_y * screen->cell_height;
    }
    bitmap.clip = clip;
    bitmap.destination = (Rect){clip.x + (clip.w - width) / 2 - dx,
                                clip.y + (clip.h - height) / 2 - dy, width, height};
    return screen_add_bitmap(screen, bitmap);
}

uint32_t bitmap_pixel(const Bitmap *bitmap, int x, int y, uint32_t background)
{
    int sw = bitmap->rotation % 2 ? bitmap->height : bitmap->width;
    int sh = bitmap->rotation % 2 ? bitmap->width : bitmap->height;
    int u = (x - bitmap->destination.x) * sw / bitmap->destination.w;
    int v = (y - bitmap->destination.y) * sh / bitmap->destination.h;
    int sx = u, sy = v;
    switch (bitmap->rotation) {
    case 1: sx = v; sy = bitmap->height - 1 - u; break;
    case 2: sx = bitmap->width - 1 - u; sy = bitmap->height - 1 - v; break;
    case 3: sx = bitmap->width - 1 - v; sy = u; break;
    }
    const unsigned char *p = bitmap->pixels + ((size_t)sy * bitmap->width + sx) * bitmap->channels;
    if (bitmap->channels == 3 || p[3] == 255)
        return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
    uint32_t color = 0;
    for (int channel = 0; channel < 3; ++channel) {
        unsigned underneath = background >> (16 - channel * 8) & 255;
        color = color << 8 | (p[channel] * p[3] + underneath * (255 - p[3]) + 127) / 255;
    }
    return color;
}

static unsigned bitmap_id(unsigned index)
{
    return (unsigned)getpid() * SCREEN_BITMAPS + index + 1;
}

static void delete_bitmap(unsigned index)
{
    printf("\033_Ga=d,d=I,i=%u,q=2;\033\\", bitmap_id(index));
}

void screen_clear_bitmaps(Screen *screen)
{
    while (screen->shown_bitmaps)
        delete_bitmap(--screen->shown_bitmaps);
}

static bool same_rect(Rect a, Rect b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static bool same_bitmap(const Bitmap *a, const Bitmap *b)
{
    return a->revision == b->revision && a->rotation == b->rotation &&
        same_rect(a->destination, b->destination) && same_rect(a->clip, b->clip);
}

static void send_bitmap(const Screen *screen, const Bitmap *bitmap, unsigned index)
{
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char chunk[4096];
    size_t used = 0;
    Rect clip = bitmap->clip;
    size_t remaining = (size_t)clip.w * clip.h * 4;
    printf("\033[%d;%dH\033_Ga=T,f=24,i=%u,p=1,C=1,q=2,s=%d,v=%d,X=%d,Y=%d,m=%d;",
           clip.y / screen->cell_height + 1, clip.x / screen->cell_width + 1, bitmap_id(index),
           clip.w, clip.h, clip.x % screen->cell_width, clip.y % screen->cell_height,
           remaining > sizeof chunk);
    for (int y = clip.y; y < clip.y + clip.h; ++y) {
        for (int x = clip.x; x < clip.x + clip.w; ++x) {
            uint32_t color = bitmap_pixel(bitmap, x, y, screen->cells[0].ink.bg);
            chunk[used++] = digits[color >> 18];
            chunk[used++] = digits[color >> 12 & 63];
            chunk[used++] = digits[color >> 6 & 63];
            chunk[used++] = digits[color & 63];
            if (used == sizeof chunk) {
                fwrite(chunk, 1, used, stdout);
                remaining -= used;
                if (remaining)
                    printf("\033\\\033_Gm=%d;", remaining > sizeof chunk);
                used = 0;
            }
        }
    }
    fwrite(chunk, 1, used, stdout);
    fputs("\033\\", stdout);
}

bool screen_size(Screen *screen, int cols, int rows)
{
    if (cols < 1 || rows < 1 || cols > 512 || rows > 256)
        return false;
    if (cols == screen->cols && rows == screen->rows)
        return true;
    Cell *cells = calloc((size_t)cols * rows, sizeof *cells);
    Cell *last = calloc((size_t)cols * rows, sizeof *last);
    if (!cells || !last) {
        free(cells);
        free(last);
        return false;
    }
    free(screen->cells);
    free(screen->last);
    screen->cells = cells;
    screen->last = last;
    screen->cols = cols;
    screen->rows = rows;
    screen->redraw = true;
    return true;
}

void screen_free(Screen *screen)
{
    free(screen->cells);
    free(screen->last);
}

void screen_fill(Screen *screen, Rect rect, Ink ink)
{
    int right = rect.x + rect.w < screen->cols ? rect.x + rect.w : screen->cols;
    int bottom = rect.y + rect.h < screen->rows ? rect.y + rect.h : screen->rows;
    Cell blank = { .ink = ink, .text = {L' '}, .width = 1 };
    for (int y = rect.y < 0 ? 0 : rect.y; y < bottom; y++)
        for (int x = rect.x < 0 ? 0 : rect.x; x < right; x++)
            screen->cells[y * screen->cols + x] = blank;
}

void screen_cell(Screen *screen, int x, int y, const wchar_t *text, unsigned width, Ink ink)
{
    if (!inside((Rect){ 0, 0, screen->cols, screen->rows }, x, y) || !width ||
        width > (unsigned)(screen->cols - x))
        return;
    Cell *cell = screen->cells + y * screen->cols + x;
    *cell = (Cell){ .ink = ink, .width = width };
    for (unsigned i = 0; i < 4 && text[i]; i++)
        cell->text[i] = text[i];
    if (width == 2)
        cell[1] = (Cell){ .ink = ink };
}

static wchar_t read_char(const char **input, mbstate_t *state)
{
    wchar_t value;
    size_t n = mbrtowc(&value, *input, MB_CUR_MAX, state);
    if (n == (size_t)-1 || n == (size_t)-2) {
        memset(state, 0, sizeof *state);
        (*input)++;
        return L'�';
    }
    if (n)
        *input += n;
    return value;
}

int screen_text(Screen *screen, int x, int y, int width, const char *text, Ink ink)
{
    int start = x;
    mbstate_t state = {0};
    Cell *previous = NULL;
    while (*text && x - start < width) {
        wchar_t value = read_char(&text, &state);
        int columns = wcwidth(value);
        if (columns < 0) {
            value = L'�';
            columns = 1;
        }
        if (columns == 0) {
            if (previous) {
                size_t n = wcslen(previous->text);
                if (n < 4)
                    previous->text[n] = value;
            }
            continue;
        }
        if (x - start + columns > width)
            break;
        if (inside((Rect){ 0, 0, screen->cols, screen->rows }, x, y) && x + columns <= screen->cols) {
            screen_cell(screen, x, y, (wchar_t[]){value, 0}, (unsigned)columns, ink);
            previous = &screen->cells[y * screen->cols + x];
        }
        x += columns;
    }
    return x - start;
}

int screen_width(const char *text)
{
    int width = 0;
    mbstate_t state = {0};
    while (*text) {
        int columns = wcwidth(read_char(&text, &state));
        width += columns < 0 ? 1 : columns;
    }
    return width;
}

static unsigned basic_color(const uint32_t *palette, uint32_t rgb, unsigned start, unsigned count, int skip)
{
    int best = 3 * 255 * 255 + 1;
    unsigned nearest = start;
    for (unsigned i = start; i < count; i++) {
        if ((int)i == skip) continue;
        int red = (int)(rgb >> 16 & 255) - (int)(palette[i] >> 16 & 255);
        int green = (int)(rgb >> 8 & 255) - (int)(palette[i] >> 8 & 255);
        int blue = (int)(rgb & 255) - (int)(palette[i] & 255);
        int distance = red * red + green * green + blue * blue;
        if (distance < best) {
            best = distance;
            nearest = i;
        }
    }
    return nearest;
}

static bool same_ink(Ink a, Ink b)
{
    return a.fg == b.fg && a.bg == b.bg && a.attrs == b.attrs;
}

static void emit_ink(const Screen *screen, Ink ink)
{
    printf("\033[0%s%s%s%s%s", ink.attrs & INK_BOLD ? ";1" : "", ink.attrs & INK_DIM ? ";2" : "",
           ink.attrs & INK_ITALIC ? ";3" : "", ink.attrs & INK_UNDERLINE ? ";4" : "",
           ink.attrs & INK_STRIKE ? ";9" : "");
    if (screen->linux_colors) {
        unsigned bg = basic_color(screen->console_palette, ink.bg, 0, 8, -1);
        unsigned start = ink.attrs & INK_BOLD ? 8 : 0;
        unsigned fg = basic_color(screen->console_palette, ink.fg, start, 16,
                                  ink.fg == ink.bg ? -1 : (int)bg);
        printf(";%u;%um", fg < 8 ? 30 + fg : 90 + fg - 8, 40 + bg);
    } else {
        printf(";38;2;%u;%u;%u;48;2;%u;%u;%um", ink.fg >> 16 & 255, ink.fg >> 8 & 255, ink.fg & 255,
               ink.bg >> 16 & 255, ink.bg >> 8 & 255, ink.bg & 255);
    }
}

static void emit_cell(const Cell *cell)
{
    if (!cell->text[0]) {
        putchar(' ');
        return;
    }
    mbstate_t state = {0};
    for (unsigned i = 0; i < 4 && cell->text[i]; i++) {
        char bytes[MB_CUR_MAX];
        size_t n = wcrtomb(bytes, cell->text[i], &state);
        if (n == (size_t)-1) {
            putchar('?');
            break;
        }
        fwrite(bytes, 1, n, stdout);
    }
}

void screen_present(Screen *screen)
{
    Ink active = {0};
    bool style_set = false, position_set = false;
    int next_x = 0, next_y = 0;
    bool graphics = screen->kitty && (screen->bitmap_count || screen->shown_bitmaps);
    if (graphics) fputs("\033[?2026h", stdout);
    fputs("\033[?25l", stdout);
    for (int y = 0; y < screen->rows; y++) {
        for (int x = 0; x < screen->cols; x++) {
            const Cell *cell = &screen->cells[y * screen->cols + x];
            const Cell *last = &screen->last[y * screen->cols + x];
            if (!cell->width || (!screen->redraw && cell->width == last->width &&
                same_ink(cell->ink, last->ink) && wcscmp(cell->text, last->text) == 0))
                continue;
            if (!position_set || x != next_x || y != next_y) {
                printf("\033[%d;%dH", y + 1, x + 1);
                position_set = true;
            }
            if (!style_set || !same_ink(active, cell->ink)) {
                emit_ink(screen, cell->ink);
                active = cell->ink;
                style_set = true;
            }
            emit_cell(cell);
            next_x = x + (int)cell->width;
            next_y = y;
        }
    }
    if (screen->kitty) {
        while (screen->shown_bitmaps > screen->bitmap_count)
            delete_bitmap(--screen->shown_bitmaps);
        for (unsigned i = 0; i < screen->bitmap_count; ++i) {
            const Bitmap *bitmap = &screen->bitmaps[i];
            if (i < screen->shown_bitmaps) {
                if (!screen->redraw && same_bitmap(bitmap, &screen->shown[i]))
                    continue;
                delete_bitmap(i);
            }
            send_bitmap(screen, bitmap, i);
            screen->shown[i] = *bitmap;
        }
        screen->shown_bitmaps = screen->bitmap_count;
    }
    if (screen->cursor)
        printf("\033[%d;%dH\033[?25h", screen->cursor_y + 1, screen->cursor_x + 1);
    if (graphics) fputs("\033[?2026l", stdout);
    fflush(stdout);
    memcpy(screen->last, screen->cells, (size_t)screen->rows * screen->cols * sizeof *screen->cells);
    screen->redraw = false;
}

void screen_dump(const Screen *screen)
{
    for (int y = 0; y < screen->rows; y++) {
        for (int x = 0; x < screen->cols; x++) {
            const Cell *cell = &screen->cells[y * screen->cols + x];
            if (cell->width)
                emit_cell(cell);
        }
        putchar('\n');
    }
}
