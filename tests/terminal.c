#include "terminal.h"

#include <assert.h>
#include <locale.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void drain(ShdiTerminal *terminal)
{
    for (int attempt = 0; attempt < 50; ++attempt) {
        struct pollfd ready = { .fd = shdi_terminal_fd(terminal), .events = POLLIN | POLLHUP };
        if (ready.fd < 0 || poll(&ready, 1, 20) <= 0)
            return;
        shdi_terminal_read(terminal);
    }
}

static bool contains(ShdiTerminal *terminal, const wchar_t *text)
{
    size_t length = wcslen(text);
    for (int row = 0; row < shdi_terminal_rows(terminal); ++row) {
        for (int col = 0; col + (int)length <= shdi_terminal_cols(terminal); ++col) {
            size_t index = 0;
            while (index < length
                    && shdi_terminal_cell(terminal, row, col + (int)index)->chars[0] == text[index])
                ++index;
            if (index == length)
                return true;
        }
    }
    return false;
}

static void wait_for_text(ShdiTerminal *terminal, const wchar_t *text)
{
    const struct timespec delay = { .tv_nsec = 10000000 };
    for (int attempt = 0; attempt < 100; ++attempt) {
        drain(terminal);
        if (contains(terminal, text))
            return;
        nanosleep(&delay, NULL);
    }
    fprintf(stderr, "Couldn't find %ls\n", text);
    for (int row = 0; row < shdi_terminal_rows(terminal); ++row) {
        for (int col = 0; col < shdi_terminal_cols(terminal); ++col) {
            const ShdiTerminalCell *cell = shdi_terminal_cell(terminal, row, col);
            if (cell->width)
                fprintf(stderr, "%lc", cell->chars[0]);
        }
        fputc('\n', stderr);
    }
    abort();
}

static void terminal_screen(const char *directory)
{
    char *program[] = {"sh", "-c",
        "stty -echo; printf '\\033[38:2::64:128:191mX\\033[0m界á\\r\\nNORMAL'; "
        "read wait; printf '\\033[?1049h\\033[?25lALT'; "
        "read wait; printf '\\033[?1049l\\033[?25h\\r\\nONE\\r\\nTWO\\r\\nTHREE\\r\\nF\\033[3b'; "
        "read wait", NULL};

    ShdiTerminal *terminal = shdi_terminal_open_program(directory, program, (TerminalSize){.rows = 4, .cols = 30});
    assert(terminal);
    wait_for_text(terminal, L"NORMAL");
    assert(shdi_terminal_cell(terminal, 0, 0)->fg == 0x4080bf);
    assert(shdi_terminal_cell(terminal, 0, 1)->chars[0] == L'界');
    assert(shdi_terminal_cell(terminal, 0, 1)->width == 2);
    assert(shdi_terminal_cell(terminal, 0, 2)->width == 0);
    assert(shdi_terminal_cell(terminal, 0, 3)->chars[1] == L'́');

    assert(shdi_terminal_write(terminal, "\r", 1));
    wait_for_text(terminal, L"ALT");
    assert(!shdi_terminal_cursor(terminal, NULL, NULL));
    assert(shdi_terminal_write(terminal, "\r", 1));
    wait_for_text(terminal, L"FFFF");
    assert(shdi_terminal_cursor(terminal, NULL, NULL));
    shdi_terminal_scroll(terminal, 2);
    assert(contains(terminal, L"NORMAL"));
    assert(shdi_terminal_resize(terminal, (TerminalSize){.rows = 5, .cols = 31}));
    assert(shdi_terminal_rows(terminal) == 5 && shdi_terminal_cols(terminal) == 31);
    shdi_terminal_close(terminal);
}

static void terminal_shell(const char *directory)
{
    static const char input[] = "printf '@%s@\\n' \"$PWD\"\r";
    ShdiTerminal *terminal = shdi_terminal_open(directory, "bash", 10, 80);
    assert(terminal);
    wait_for_text(terminal, L"both-rc-files-profile-home-shared:shaddai:42");
    assert(shdi_terminal_chdir(terminal, "/"));
    for (int attempt = 0; attempt < 100 && strcmp(shdi_terminal_cwd(terminal), "/") != 0; ++attempt)
        drain(terminal);
    assert(strcmp(shdi_terminal_cwd(terminal), "/") == 0);
    assert(shdi_terminal_write(terminal, input, sizeof(input) - 1));
    wait_for_text(terminal, L"@/@");
    shdi_terminal_close(terminal);
}

static void terminal_program_exit(const char *directory)
{
    char *program[] = {"sh", "-c", "printf '\\033[?1049hFULLSCREEN\\033[?1049l'", NULL};
    ShdiTerminal *terminal = shdi_terminal_open_program(directory, program, (TerminalSize){.rows = 4, .cols = 30});
    assert(terminal);
    const struct timespec delay = { .tv_nsec = 10000000 };
    bool finished = false;
    for (int attempt = 0; attempt < 100 && !finished; ++attempt) {
        drain(terminal);
        finished = shdi_terminal_program_finished(terminal);
        if (!finished) nanosleep(&delay, NULL);
    }
    assert(finished);
    shdi_terminal_close(terminal);

    program[2] = "printf 'ordinary output'";
    terminal = shdi_terminal_open_program(directory, program, (TerminalSize){.rows = 4, .cols = 30});
    assert(terminal);
    wait_for_text(terminal, L"ordinary output");
    assert(!shdi_terminal_program_finished(terminal));
    shdi_terminal_close(terminal);
}

static void terminal_bitmap(const char *directory)
{
    char *program[] = {"sh", "-c",
        "stty -echo; printf '\\033[?1049h\\033[2;3H\\033_Ga=T,f=24,s=2,v=1,m=1;/wAA\\033\\\\PART'; "
        "read wait; printf '\\033_Gm=0;AP8A\\033\\\\DRAWN'; "
        "read wait; printf '\\033_Ga=d;\\033\\\\CLEARED'; read wait", NULL};
    TerminalSize size = {.rows = 4, .cols = 30, .cell_width = 8, .cell_height = 16};
    ShdiTerminal *terminal = shdi_terminal_open_program(directory, program, size);
    assert(terminal);
    wait_for_text(terminal, L"PART");
    assert(!shdi_terminal_image(terminal));
    assert(shdi_terminal_write(terminal, "\r", 1));
    wait_for_text(terminal, L"DRAWN");
    const TerminalImage *image = shdi_terminal_image(terminal);
    assert(image && image->width == 2 && image->height == 1 && image->channels == 3);
    assert(image->row == 1 && image->col == 2);
    assert(!memcmp(image->pixels, (unsigned char[]){255, 0, 0, 0, 255, 0}, 6));
    assert(shdi_terminal_write(terminal, "\r", 1));
    wait_for_text(terminal, L"CLEARED");
    assert(!shdi_terminal_image(terminal));
    shdi_terminal_close(terminal);
}

static void terminal_tasks(const char *directory)
{
    ShdiTerminal *terminal = shdi_terminal_open(directory, "/bin/sh", 10, 80);
    assert(terminal);
    wait_for_text(terminal, L"SHELL-STARTING");
    assert(!shdi_terminal_has_tasks(terminal));
    wait_for_text(terminal, L"$ ");
    assert(!shdi_terminal_has_tasks(terminal));

    const char background[] = "sleep 30 & printf 'background-%s\\n' ready\r";
    assert(shdi_terminal_write(terminal, background, sizeof(background) - 1));
    wait_for_text(terminal, L"background-ready");
    assert(shdi_terminal_has_tasks(terminal));

    const char foreground[] = "kill \"$!\"; wait \"$!\"; printf 'foreground-%s\\n' ready; sleep 30\r";
    assert(shdi_terminal_write(terminal, foreground, sizeof(foreground) - 1));
    wait_for_text(terminal, L"foreground-ready");
    assert(shdi_terminal_has_tasks(terminal));
    assert(shdi_terminal_write(terminal, "\003", 1));
    for (int attempt = 0; attempt < 100 && shdi_terminal_has_tasks(terminal); ++attempt)
        drain(terminal);
    assert(!shdi_terminal_has_tasks(terminal));
    shdi_terminal_close(terminal);
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    assert(setlocale(LC_ALL, "") || setlocale(LC_ALL, "en_US.UTF-8"));
    if (!strcmp(argv[1], "screen"))
        terminal_screen(argv[2]);
    else if (!strcmp(argv[1], "shell"))
        terminal_shell(argv[2]);
    else if (!strcmp(argv[1], "program-exit"))
        terminal_program_exit(argv[2]);
    else if (!strcmp(argv[1], "bitmap"))
        terminal_bitmap(argv[2]);
    else if (!strcmp(argv[1], "tasks"))
        terminal_tasks(argv[2]);
    else
        abort();
}
