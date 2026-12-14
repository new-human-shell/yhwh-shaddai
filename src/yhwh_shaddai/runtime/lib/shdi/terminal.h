#ifndef SHDI_TERMINAL_H
#define SHDI_TERMINAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define SHDI_TERMINAL_DEFAULT_COLOR (-1)
#define SHDI_TERMINAL_CELL_CHARS 5

typedef enum {
    SHDI_TERMINAL_BOLD = 1 << 0,
    SHDI_TERMINAL_DIM = 1 << 1,
    SHDI_TERMINAL_ITALIC = 1 << 2,
    SHDI_TERMINAL_UNDERLINE = 1 << 3,
    SHDI_TERMINAL_BLINK = 1 << 4,
    SHDI_TERMINAL_REVERSE = 1 << 5,
    SHDI_TERMINAL_HIDDEN = 1 << 6,
    SHDI_TERMINAL_STRIKE = 1 << 7,
} ShdiTerminalAttribute;

typedef struct {
    wchar_t chars[SHDI_TERMINAL_CELL_CHARS];
    int32_t fg, bg;
    uint8_t attrs;
    uint8_t width; /* 0 for the continuation of a wide character */
} ShdiTerminalCell;

typedef struct ShdiTerminal ShdiTerminal;

typedef struct { int rows, cols, cell_width, cell_height; } TerminalSize;
typedef struct {
    unsigned char *pixels;
    int width, height, channels, row, col, x, y;
    uint64_t revision;
} TerminalImage;

/* All coordinates are zero-based. Colors are 0xRRGGBB or -1 for the theme. */
ShdiTerminal *shdi_terminal_open(const char *directory, const char *shell, int rows, int cols);
ShdiTerminal *shdi_terminal_open_with_history(const char *directory, const char *shell,
                                             TerminalSize size, int scrollback);
ShdiTerminal *shdi_terminal_open_program(const char *directory, char *const argv[], TerminalSize size);
void shdi_terminal_close(ShdiTerminal *terminal);
bool shdi_terminal_has_tasks(ShdiTerminal *terminal);
int shdi_terminal_fd(const ShdiTerminal *terminal);
int shdi_terminal_rows(const ShdiTerminal *terminal);
int shdi_terminal_cols(const ShdiTerminal *terminal);
bool shdi_terminal_resize(ShdiTerminal *terminal, TerminalSize size);
const TerminalImage *shdi_terminal_image(const ShdiTerminal *terminal);
int shdi_terminal_status(ShdiTerminal *terminal);

/* Read returns 1 after consuming output, 0 when idle, and -1 when the PTY closes. */
int shdi_terminal_read(ShdiTerminal *terminal);
/* A cleanly exited pane program that entered the alternate screen. */
bool shdi_terminal_program_finished(ShdiTerminal *terminal);
bool shdi_terminal_write(ShdiTerminal *terminal, const void *data, size_t length);
bool shdi_terminal_wants_write(const ShdiTerminal *terminal);
bool shdi_terminal_flush(ShdiTerminal *terminal);

/* Borrowed cells are valid until the next read, scroll, resize, or close. */
const ShdiTerminalCell *shdi_terminal_cell(const ShdiTerminal *terminal, int row, int col);
bool shdi_terminal_cursor(const ShdiTerminal *terminal, int *row, int *col);
void shdi_terminal_scroll(ShdiTerminal *terminal, int lines);
bool shdi_terminal_application_cursor(const ShdiTerminal *terminal);
bool shdi_terminal_bracketed_paste(const ShdiTerminal *terminal);
bool shdi_terminal_mouse(const ShdiTerminal *terminal);

const char *shdi_terminal_cwd(const ShdiTerminal *terminal);
bool shdi_terminal_chdir(ShdiTerminal *terminal, const char *directory);
int32_t shdi_ls_color(const char *settings, const char *kind);

#endif
