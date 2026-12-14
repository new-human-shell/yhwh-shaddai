#define _GNU_SOURCE
#define _XOPEN_SOURCE 700
#include "shdi.h"
#include "input.h"
#include "raster.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wordexp.h>

const char *const edition_ids[] = {"dawkins", "nietzsche", "genesis", "exodus", "yue"};
const char *const edition_names[] = {"Dawkins", "Nietzsche", "Genesis", "Exodus", "曰"};

const Action commands[] = {
    {"new-tab", "New tab"}, {"close-tab", "Close tab"}, {"reopen-tab", "Reopen closed tab"},
    {"next-tab", "Next tab"}, {"previous-tab", "Previous tab"},
    {"move-tab-left", "Move tab left"}, {"move-tab-right", "Move tab right"},
    {"open-file", "Open file"}, {"open-directory", "Open directory"},
    {"new-file", "New file"}, {"new-directory", "New directory"}, {"add-name", "Add name"},
    {"save", "Save file"}, {"save-as", "Save as…"}, {"reload-file", "Reload from disk"},
    {"toggle-files", "Toggle Files"}, {"cycle-files", "Cycle Files pane"},
    {"expand-files", "Expand or restore Files"},
    {"files-expand", "Show or maximize Files"}, {"files-collapse", "Restore or hide Files"},
    {"focus-files", "Focus Files"}, {"focus-editor", "Focus document"},
    {"focus-terminal", "Focus terminal"}, {"focus-next", "Focus next pane"},
    {"focus-previous", "Focus previous pane"}, {"maximize", "Maximize or restore the focused pane"},
    {"toggle-focus-area", "Toggle focus area"}, {"location", "Go to location"},
    {"filter", "Filter files"}, {"toggle-hidden", "Show or hide hidden files"},
    {"files-view-icons", "Files: icon view"}, {"files-view-list", "Files: list view"},
    {"home", "Go to home directory"}, {"previous-directory", "Back in Files"},
    {"next-directory", "Forward in Files"}, {"open-selected-directory", "Open selected directory"},
    {"anchor-directory", "Go to working bookmark"},
    {"undo-interface", "Undo workspace navigation"}, {"redo-interface", "Redo workspace navigation"},
    {"root-directory", "Go to root directory"}, {"anchor-set", "Set working bookmark"},
    {"root-set", "Set Files root"}, {"files-rename", "Rename selected file"},
    {"files-copy", "Copy selected files"}, {"files-cut", "Cut selected files"},
    {"files-paste", "Paste files"}, {"files-trash", "Move selected files to Trash"},
    {"cycle-terminal", "Cycle terminal"}, {"toggle-terminal", "Toggle terminal"},
    {"terminal-expand", "Show or maximize terminal"}, {"terminal-collapse", "Restore or hide terminal"},
    {"toggle-maximized-terminal", "Toggle maximized terminal"}, {"new-shell", "New shell"},
    {"workspace-shell", "sh · Workspace shell"}, {"terminal", "/dev/tty"},
    {"initial", "Initial"}, {"eternal", "/dev/llm"},
    {"files-shrink", "Move Files divider left"}, {"files-grow", "Move Files divider right"},
    {"terminal-shrink", "Move terminal divider down"}, {"terminal-grow", "Move terminal divider up"},
    {"view-mode", "Cycle document view"}, {"choose-view-mode", "Choose document view"},
    {"inbox", "Inbox"}, {"mail-catalog", "All emails"}, {"yhwh-songs", "YHWH songs"},
    {"play-mode-song", "Play or pause YHWH song"}, {"stop-yhwh-songs", "Stop YHWH songs"},
    {"modes", "YHWH-ness"}, {"settings", "Settings"}, {"hotkeys", "Hotkeys"},
    {"open-shared-rc", "Open ~/.rc"}, {"refresh", "Reload configuration and keys"},
    {"merch", "YHWH merch!"}, {"seed-funding", "Seed funding"},
    {"toggle-screen-recording", "Start or stop workspace recording"},
    {"places", "Places"}, {"logos", "logos"}, {"shortcut-guide", "Keyboard shortcuts"},
    {"help", "Help"}, {"llm-man", "Man /dev/llm"}, {"video-help", "Video guide"}, {"play-files", "Play media files"}, {"preview-media", "Preview selected media"},
    {"run-command", "Run a command in the focused pane"}, {"close-program", "Close the pane program"},
    {"about", "About YHWH"}, {"quit", "Quit"},
};
const size_t command_count = sizeof commands / sizeof commands[0];

static volatile sig_atomic_t exit_signal, resized;
static struct termios original;
static bool terminal_active, extended_input, xterm_input, ansi_mouse;

static void signal_event(int number)
{
    if (number == SIGWINCH) resized = 1;
    else exit_signal = number;
}

int64_t milliseconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void app_notice(App *app, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(app->notice, sizeof app->notice, format, args);
    va_end(args);
    app->notice_until = milliseconds() + 3800;
    app->dirty = true;
}

static bool equal(const char *left, const char *right)
{
    return left && right && !strcmp(left, right);
}

static int bounded(int value, int min, int max)
{
    return value < min ? min : value > max ? max : value;
}

static void terminal_restore(void)
{
    if (!terminal_active) return;
    if (extended_input) fputs("\033[<u", stdout);
    if (xterm_input) fputs("\033[>4;0m", stdout);
    if (ansi_mouse) fputs("\033[?1002l\033[?1006l", stdout);
    fputs("\033[0m\033[?7h\033[?25h\033[?2004l\033[?1049l", stdout);
    fflush(stdout);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
    terminal_active = false;
}

static bool terminal_enter(const char *name, bool console, bool mouse_enabled)
{
    if (tcgetattr(STDIN_FILENO, &original) < 0) return false;
    struct termios raw = original;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) < 0) return false;
    terminal_active = true;
    extended_input = xterm_input = false;
    ansi_mouse = !console && mouse_enabled;
    fputs("\033[?1049h\033[?25l\033[?7l\033[?2004h", stdout);
    if (!console) {
        if (ansi_mouse) fputs("\033[?1002h\033[?1006h", stdout);
        extended_input = name && (strstr(name, "kitty") || strstr(name, "ghostty") || strstr(name, "foot") || getenv("WEZTERM_PANE"));
        xterm_input = !extended_input && name && strstr(name, "xterm") != NULL;
        if (extended_input) fputs("\033[>1u", stdout);
        if (xterm_input) fputs("\033[>4;2m", stdout);
    }
    fflush(stdout);
    return true;
}

static EditorKeys editor_keys(const App *app, const struct ShdiConfig *config)
{
    const char *mode = shdi_config_value(config, "editor_mode");
    if (equal(mode, "auto")) {
        const char *editor = getenv("EDITOR");
        if (editor && (strstr(editor, "emacs") || strstr(editor, "nano"))) return EDIT_PLAIN;
        return EDIT_VIM;
    }
    if (equal(mode, "vim")) return EDIT_VIM;
    if (equal(mode, "plain") || equal(mode, "emacs") || equal(mode, "nano")) return EDIT_PLAIN;
    return app->shaddai ? EDIT_VIM : EDIT_PLAIN;
}

static bool config_refresh(App *app, Tab *tab)
{
    struct ShdiConfig next = {0};
    if (!shdi_config_load(&next, app->root, tab->browser.cwd)) return false;
    shdi_config_free(&tab->config);
    tab->config = next;
    EditorKeys keys = editor_keys(app, &tab->config);
    if (tab->editor_keys != keys) {
        tab->editor_keys = keys;
        tab->vim = VIM_NORMAL;
    }
    if (tab->content)
        shdi_content_background(tab->content, shdi_config_value(&tab->config, "genesis_background"));
    const char *resize_pixels = shdi_config_value(&tab->config, "panel_resize_pixels");
    int pixels = resize_pixels ? atoi(resize_pixels) : 24;
    if (pixels <= 0) pixels = 24;
    app->resize_cells_x = bounded((pixels + 5) / 10, 1, 50);
    app->resize_cells_y = bounded((pixels + 9) / 18, 1, 28);
    return true;
}

static void tab_close(Tab *tab)
{
    if (!tab) return;
    for (size_t i = 0; i < tab->shell_count; i++) shdi_terminal_close(tab->shells[i]);
    for (size_t i = 0; i < 3; i++) {
        shdi_terminal_close(tab->programs[i]);
        free(tab->program_names[i]);
    }
    if (tab->eternal) shdi_terminal_close(tab->eternal);
    shdi_content_free(tab->content);
    browser_close(&tab->browser);
    document_close(&tab->document);
    shdi_config_free(&tab->config);
    free(tab->shell_sync);
    free(tab->previous_directory);
    free(tab->search);
    free(tab->preview_path);
    free(tab->preview_text);
    free(tab->preview_image);
    strings_clear(&tab->playlist);
    free(tab);
}

static Tab *tab_new(App *app, const char *cwd)
{
    Tab *tab = calloc(1, sizeof *tab);
    if (!tab) return NULL;
    tab->navigation_id = ++app->next_tab_id;
    tab->focus = DOCUMENT;
    tab->recent[0] = DOCUMENT;
    tab->recent[1] = FILES;
    tab->recent[2] = TERMINAL;
    tab->expanded = NO_PANE;
    tab->last_click = -1;
    if (!browser_start(&tab->browser, cwd) || !config_refresh(app, tab) ||
        !(tab->content = shdi_content_new(app->root))) {
        tab_close(tab);
        return NULL;
    }
    tab->files = shdi_config_bool(&tab->config, "file_manager", true);
    tab->terminal = shdi_config_bool(&tab->config, "terminal", false);
    tab->browser.hidden = shdi_config_bool(&tab->config, "show_hidden", false);
    if (tab->browser.hidden) browser_read(&tab->browser);
    if (tab->terminal && shdi_config_bool(&tab->config, "shell_first", false)) {
        tab->focus = tab->recent[0] = TERMINAL;
        tab->recent[2] = DOCUMENT;
    } else if (app->shaddai && tab->files) {
        tab->focus = tab->recent[0] = FILES;
        tab->recent[1] = DOCUMENT;
    }
    const char *width = shdi_config_value(&tab->config, "sidebar_width");
    const char *height = shdi_config_value(&tab->config, "terminal_height");
    tab->files_width = width ? bounded(atoi(width) / 10, 18, 110) : app->shaddai ? 28 : app->view.raster ? 26 : 31;
    tab->terminal_height = height ? bounded(atoi(height) / 18, 5, 40) : app->shaddai ? 10 : 13;
    shdi_content_open(tab->content, app->shaddai ? SHDI_CONTENT_NONE : SHDI_CONTENT_WELCOME, NULL);
    shdi_content_mode(tab->content, edition_ids[app->edition], app->developer);
    shdi_content_background(tab->content, shdi_config_value(&tab->config, "genesis_background"));
    return tab;
}

static bool add_tab(App *app, const char *cwd)
{
    if (app->count == TAB_LIMIT) {
        app_notice(app, "Maximum of %d open tabs", TAB_LIMIT);
        return false;
    }
    Tab *tab = tab_new(app, cwd);
    if (!tab) {
        app_notice(app, "Could not open workspace: %s", cwd);
        return false;
    }
    app->tabs[app->count] = tab;
    app->current = app->count++;
    return true;
}

ShdiTerminal *tab_terminal(Tab *tab)
{
    if (tab->mode == ETERNAL_MODE) return tab->eternal;
    return tab->mode == SHELL_MODE && tab->shell_count ? tab->shells[tab->shell] : NULL;
}

static void shell_navigation(App *app, const Tab *tab)
{
    char id[32];
    snprintf(id, sizeof id, "%lu", tab->navigation_id);
    setenv("YHWH_TAB", id, 1);
    if (*app->navigation.address) setenv("YHWH_TTY_SOCKET", app->navigation.address, 1);
}

static bool open_shell(App *app, Tab *tab, char *const argv[])
{
    if (tab->shell_count == SHELL_LIMIT) {
        app_notice(app, "Maximum of %d shells in this tab", SHELL_LIMIT);
        return false;
    }
    int rows = app->shell_rows.h > 0 ? app->shell_rows.h : tab->terminal_height;
    int cols = app->shell_rows.w > 0 ? app->shell_rows.w : 80;
    const char *shell = shdi_config_value(&tab->config, "shell");
    shell_navigation(app, tab);
    int scrollback = shdi_config_integer(&tab->config, "terminal_scrollback", app->shaddai ? 5000 : 1024, 100, 100000);
    TerminalSize size = terminal_size(app, rows, cols);
    ShdiTerminal *terminal = argv ? shdi_terminal_open_program(tab->browser.cwd, argv, size) :
        shdi_terminal_open_with_history(tab->browser.cwd, shell, size, scrollback);
    if (!terminal) {
        app_notice(app, "Could not start shell: %s", strerror(errno));
        return false;
    }
    tab->shell = tab->shell_count;
    tab->shells[tab->shell_count++] = terminal;
    return true;
}

static bool visible(const Tab *tab, Pane pane)
{
    if (tab->expanded != NO_PANE)
        return tab->expanded == pane || (tab->expanded == TERMINAL && pane == FILES && tab->files);
    return pane == DOCUMENT || (pane == FILES && tab->files) || (pane == TERMINAL && tab->terminal);
}

static void focus(App *app, Pane pane)
{
    Tab *tab = active(app);
    if (tab->expanded != NO_PANE && tab->expanded != pane) tab->expanded = NO_PANE;
    if (pane == FILES) tab->files = true;
    if (pane == TERMINAL) {
        tab->terminal = true;
        if (tab->mode == SHELL_MODE && !tab->shell_count && !app->snapshot) open_shell(app, tab, NULL);
    }
    size_t i = 0;
    while (i < 2 && tab->recent[i] != pane) i++;
    for (; i; i--) tab->recent[i] = tab->recent[i - 1];
    tab->recent[0] = pane;
    tab->focus = pane;
}

static void restore_focus(App *app)
{
    Tab *tab = active(app);
    for (size_t i = 0; i < 3; i++) {
        if (visible(tab, tab->recent[i])) {
            focus(app, tab->recent[i]);
            return;
        }
    }
    focus(app, DOCUMENT);
}

static void cycle_focus(App *app, int direction)
{
    static const Pane order[] = {FILES, TERMINAL, DOCUMENT};
    size_t index = 0;
    while (index < 2 && order[index] != active(app)->focus) index++;
    focus(app, order[(index + (direction < 0 ? 2u : 1u)) % 3]);
}

static void focus_direction(App *app, const char *direction)
{
    Tab *tab = active(app);
    Pane pane = tab->focus;
    if (equal(direction, "left") && pane != FILES) focus(app, FILES);
    else if (equal(direction, "right") && pane == FILES) focus(app, DOCUMENT);
    else if (equal(direction, "down") && pane != TERMINAL) focus(app, TERMINAL);
    else if (equal(direction, "up") && pane == TERMINAL) {
        for (size_t i = 0; i < 3; i++) {
            if (tab->recent[i] == DOCUMENT || (tab->recent[i] == FILES && tab->files)) {
                focus(app, tab->recent[i]);
                break;
            }
        }
    }
}

static void switch_tab(App *app, size_t index)
{
    if (index < app->count) {
        Tab *before = active(app);
        if (before != app->tabs[index] && shdi_content_active_view(before->content) == SHDI_CONTENT_VIDEO &&
            shdi_content_playing(before->content) && !shdi_content_paused(before->content))
            shdi_content_action(before->content, "video-toggle-play");
        app->current = index;
        restore_focus(app);
    }
}

static void move_tab(App *app, size_t from, size_t to)
{
    if (from >= app->count || to >= app->count || from == to) return;
    Tab *selected = active(app), *tab = app->tabs[from];
    if (from < to)
        memmove(&app->tabs[from], &app->tabs[from + 1], (to - from) * sizeof tab);
    else
        memmove(&app->tabs[to + 1], &app->tabs[to], (from - to) * sizeof tab);
    app->tabs[to] = tab;
    for (size_t i = 0; i < app->count; i++) if (app->tabs[i] == selected) app->current = i;
}

static void reveal_terminal(App *app, TerminalMode mode)
{
    Tab *tab = active(app);
    tab->mode = mode;
    focus(app, TERMINAL);
    shdi_content_activity(tab->content, mode == INITIAL_MODE ? "initial" : "terminal");
}

static void hide_terminal(App *app)
{
    Tab *tab = active(app);
    tab->terminal = false;
    if (tab->expanded == TERMINAL) tab->expanded = NO_PANE;
    if (tab->focus == TERMINAL) restore_focus(app);
}

static bool pane_step(App *app, const char *action)
{
    static const struct {
        const char *action;
        Pane pane;
        int step;
        bool cycle;
    } steps[] = {
        {"cycle-files", FILES, 1, true}, {"cycle-terminal", TERMINAL, 1, true},
        {"files-expand", FILES, 1, false}, {"files-collapse", FILES, -1, false},
        {"terminal-expand", TERMINAL, 1, false}, {"terminal-collapse", TERMINAL, -1, false},
    };
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        if (!equal(action, steps[i].action)) continue;
        Tab *tab = active(app);
        Pane pane = steps[i].pane, expanded = tab->expanded;
        int current = !visible(tab, pane) ? 0 : expanded == pane ? 2 : 1;
        int next = steps[i].cycle ? (current + 1) % 3 : bounded(current + steps[i].step, 0, 2);
        if (next == current) return true;
        if (next == 2 || current == 0) {
            struct shdi_content *content = active_content(app);
            if (shdi_content_fullscreen(content)) shdi_content_action(content, "video-exit-fullscreen");
            focus(app, pane);
            if (next == 2) tab->expanded = pane;
            else if (pane == FILES && expanded == TERMINAL) tab->expanded = TERMINAL;
        } else {
            if (expanded == pane) tab->expanded = NO_PANE;
            if (next == 0) {
                if (pane == FILES) tab->files = false;
                else tab->terminal = false;
                if (tab->focus == pane) restore_focus(app);
            }
        }
        return true;
    }
    return false;
}

static void queue_cwd(Tab *tab)
{
    ShdiTerminal *shell = tab_terminal(tab);
    if (shell && tab->mode == SHELL_MODE && shdi_terminal_chdir(shell, tab->browser.cwd)) {
        free(tab->shell_sync);
        tab->shell_sync = strdup(tab->browser.cwd);
        tab->sync_until = milliseconds() + 1500;
    }
}

static void stop_file_preview(const App *app, Tab *tab)
{
    if (tab->workspace_preview && tab->preview_image) {
        free(tab->preview_image);
        tab->preview_image = NULL;
        shdi_content_open(tab->content, app->shaddai ? SHDI_CONTENT_NONE : SHDI_CONTENT_WELCOME, NULL);
    }
    tab->workspace_preview = false;
    tab->preview_scroll = 0;
}

static void directory_changed(App *app, Tab *tab, char *before, bool from_shell, bool record)
{
    if (before && !equal(before, tab->browser.cwd)) {
        stop_file_preview(app, tab);
        free(tab->previous_directory);
        tab->previous_directory = before;
        if (record)
            location_history_record(&app->locations, tab->navigation_id, strdup(before), tab->browser.cwd);
    } else free(before);
    tab->last_click = -1;
    config_refresh(app, tab);
    if (!from_shell) queue_cwd(tab);
    shdi_content_activity(tab->content, "navigate");
}

static bool go_tab(App *app, Tab *tab, const char *path, bool from_shell, bool record)
{
    char *before = strdup(tab->browser.cwd);
    if (!path || !browser_go(&tab->browser, path)) {
        free(before);
        app_notice(app, "Could not open directory: %s", path ? path : "");
        return false;
    }
    directory_changed(app, tab, before, from_shell, record);
    return true;
}

static void go(App *app, const char *path, bool from_shell)
{
    go_tab(app, active(app), path, from_shell, true);
}

static bool replay_location(App *app, bool redo)
{
    LocationHistory *history = &app->locations;
    if (redo ? history->cursor == history->count : !history->cursor) return false;
    const LocationChange *entry = &history->entries[redo ? history->cursor : history->cursor - 1];
    for (size_t i = 0; i < app->count; ++i) {
        Tab *tab = app->tabs[i];
        if (tab->navigation_id != entry->tab) continue;
        if (!go_tab(app, tab, redo ? entry->after : entry->before, false, false)) return false;
        if (redo) ++history->cursor;
        else --history->cursor;
        switch_tab(app, i);
        return true;
    }
    return false;
}

static char *resolve_input(Tab *tab, const char *name)
{
    const char *home = getenv("HOME");
    if (home && name[0] == '~' && (!name[1] || name[1] == '/'))
        return path_join(home, name[1] ? name + 2 : "");
    if (name[0] == '@' && (!name[1] || name[1] == '/'))
        return path_join(tab->browser.anchor, name[1] ? name + 2 : "");
    if (!strcmp(name, "/")) return strdup(tab->browser.root);
    return path_join(tab->browser.cwd, name);
}

static enum shdi_content_view media_file(const char *path)
{
    static const char *const videos[] = {".mp4", ".mkv", ".webm", ".mov", ".avi", ".mp3", ".flac", ".ogg", ".wav"};
    static const char *const images[] = {".png", ".jpeg", ".jpg", ".webp", ".gif", ".bmp", ".tiff", ".tif", ".avif", ".svg"};
    const char *extension = strrchr(path_leaf(path), '.');
    if (extension) {
        if (!strcasecmp(extension, ".pdf")) return SHDI_CONTENT_PDF;
        for (size_t i = 0; i < sizeof images / sizeof images[0]; i++) if (!strcasecmp(extension, images[i])) return SHDI_CONTENT_IMAGE;
        for (size_t i = 0; i < sizeof videos / sizeof videos[0]; i++) if (!strcasecmp(extension, videos[i])) return SHDI_CONTENT_VIDEO;
    }
    return SHDI_CONTENT_NONE;
}

static void preview_file(App *app)
{
    Tab *tab = active(app);
    enum shdi_content_view view = shdi_content_active_view(tab->content);
    if (tab->document.text || tab->programs[DOCUMENT] || tab->songs ||
        !shdi_config_bool(&tab->config, "workspace_previews", true) ||
        (view != SHDI_CONTENT_NONE && view != SHDI_CONTENT_WELCOME && view != SHDI_CONTENT_IMAGE))
        return;
    Entry *entry = browser_entry(&tab->browser, tab->browser.selection);
    if (!entry || entry->directory || entry->selected) { stop_file_preview(app, tab); return; }
    enum shdi_content_view media = media_file(entry->path);
    if (media == SHDI_CONTENT_VIDEO || media == SHDI_CONTENT_PDF) { stop_file_preview(app, tab); return; }
    if (media == SHDI_CONTENT_IMAGE && !equal(entry->path, tab->preview_image)) {
        char *image = strdup(entry->path);
        if (!image) return;
        stop_file_preview(app, tab);
        if (!shdi_content_open(tab->content, SHDI_CONTENT_IMAGE, image)) { free(image); return; }
        tab->preview_image = image;
    } else if (media != SHDI_CONTENT_IMAGE) {
        if (!tab->workspace_preview && view == SHDI_CONTENT_IMAGE)
            shdi_content_open(tab->content, app->shaddai ? SHDI_CONTENT_NONE : SHDI_CONTENT_WELCOME, NULL);
        stop_file_preview(app, tab);
    }
    tab->workspace_preview = true;
}

static void begin_overlay(App *app, Overlay kind, const char *title)
{
    strings_clear(&app->completions);
    app->overlay = kind;
    app->dialog_title = title;
    app->dialog_action = NULL;
    app->entry[0] = app->payload[0] = '\0';
    app->entry_at = app->dialog_at = app->dialog_scroll = 0;
}

static void prompt(App *app, const char *title, const char *action, const char *initial)
{
    begin_overlay(app, PROMPT, title);
    app->dialog_action = action;
    if (initial) snprintf(app->entry, sizeof app->entry, "%s", initial);
    app->entry_at = strlen(app->entry);
}

static void confirm(App *app, const char *title, const char *action, const char *payload)
{
    begin_overlay(app, CONFIRM, title);
    app->dialog_action = action;
    if (payload) snprintf(app->payload, sizeof app->payload, "%s", payload);
}

static void choices(App *app, const char *title, const Action *rows, size_t count)
{
    begin_overlay(app, CHOICE, title);
    app->choices = rows;
    app->choice_count = count;
}

static void message(App *app, const char *title, const char *text)
{
    begin_overlay(app, MESSAGE, title);
    snprintf(app->payload, sizeof app->payload, "%.*s", (int)sizeof app->payload - 1, text);
}

static bool markdown(const char *path);

static void open_path(App *app, const char *path, bool create, bool force)
{
    Tab *tab = active(app);
    struct stat info;
    if (!stat(path, &info) && S_ISDIR(info.st_mode)) {
        go(app, path, false);
        focus(app, FILES);
        return;
    }
    if (equal(tab->document.path, path) && !force) {
        tab->songs = false;
        shdi_content_open(tab->content, SHDI_CONTENT_NONE, NULL);
        focus(app, DOCUMENT);
        return;
    }
    Document next = {0};
    if (!document_open(&next, path, create)) {
        if (!create && (errno == EILSEQ || errno == EFBIG)) {
            if (!app->snapshot && !shdi_content_open_external(path))
                app_notice(app, "Could not open %s in its associated app", path_leaf(path));
        } else app_notice(app, "%s: %s", path_leaf(path), strerror(errno));
        return;
    }
    if (tab->document.modified && !force) {
        document_close(&next);
        confirm(app, "Discard unsaved edits?", create ? "force-new" : "force-open", path);
        return;
    }
    if (!markdown(path)) next.view = SOURCE;
    document_close(&tab->document);
    tab->document = next;
    stop_file_preview(app, tab);
    tab->songs = false;
    tab->selection_active = false;
    tab->vim = VIM_NORMAL;
    tab->editable_view = tab->document.view;
    tab->autosave_at = 0;
    tab->autosave_conflict = false;
    shdi_content_open(tab->content, SHDI_CONTENT_NONE, NULL);
    shdi_content_activity(tab->content, "files");
    focus(app, DOCUMENT);
}

static bool open_playlist_item(App *app)
{
    Tab *tab = active(app);
    const char *path = tab->playlist.items[tab->playlist_at];
    enum shdi_content_view view = media_file(path);
    if (!shdi_content_open(tab->content, view, path)) {
        app_notice(app, "%s", shdi_content_status(tab->content));
        return false;
    }
    tab->workspace_preview = false;
    free(tab->preview_image);
    tab->preview_image = NULL;
    tab->songs = false;
    if (view == SHDI_CONTENT_VIDEO) {
        shdi_content_action(app->player, "pause-mode-song");
        hide_terminal(app);
    }
    focus(app, DOCUMENT);
    return true;
}

static bool open_playlist(App *app, const Strings *paths, bool append)
{
    Tab *tab = active(app);
    Strings next = {0};
    enum shdi_content_view view = shdi_content_active_view(tab->content);
    append = append && tab->playlist.count && (view == SHDI_CONTENT_VIDEO || view == SHDI_CONTENT_IMAGE);
    for (size_t i = 0; append && i < tab->playlist.count; ++i)
        if (!strings_add(&next, tab->playlist.items[i])) goto unavailable;
    for (size_t i = 0; i < paths->count; ++i) {
        const char *path = paths->items[i];
        struct stat info;
        enum shdi_content_view kind = media_file(path);
        if ((kind != SHDI_CONTENT_VIDEO && kind != SHDI_CONTENT_IMAGE) ||
            stat(path, &info) || !S_ISREG(info.st_mode) || !strings_add(&next, path))
            goto unavailable;
    }
    if (!next.count) goto unavailable;
    Strings previous = tab->playlist;
    size_t previous_at = tab->playlist_at;
    tab->playlist = next;
    if (!append) tab->playlist_at = 0;
    if (append || open_playlist_item(app)) {
        strings_clear(&previous);
        return true;
    }
    tab->playlist = previous;
    tab->playlist_at = previous_at;
    strings_clear(&next);
    return false;

unavailable:
    app_notice(app, "Expected one or more readable image or media files");
    strings_clear(&next);
    return false;
}

static void close_program(Tab *tab, Pane pane)
{
    if (pane == NO_PANE || !tab->programs[pane]) return;
    shdi_terminal_close(tab->programs[pane]);
    tab->programs[pane] = NULL;
    free(tab->program_names[pane]);
    tab->program_names[pane] = NULL;
}

static void open_program(App *app, Pane pane, const char *label, char *const argv[])
{
    Tab *tab = active(app);
    Rect area = app->program_rows[pane];
    if (!area.w || !area.h) area = pane == FILES ? app->file_rows :
        pane == TERMINAL ? app->shell_rows : app->editor_rows;
    shell_navigation(app, tab);
    ShdiTerminal *program = shdi_terminal_open_program(tab->browser.cwd, argv,
        terminal_size(app, area.h > 0 ? area.h : 24, area.w > 0 ? area.w : 80));
    if (!program) {
        app_notice(app, "Could not run %s: %s", label, strerror(errno));
        return;
    }
    close_program(tab, pane);
    tab->programs[pane] = program;
    tab->program_names[pane] = strdup(label);
    focus(app, pane);
}

static void new_nameless(App *app)
{
    Tab *tab = active(app);
    if (tab->document.modified && app->count == TAB_LIMIT) {
        app_notice(app, "Maximum of %d open tabs", TAB_LIMIT);
        return;
    }
    for (size_t suffix = 0; ; ++suffix) {
        char name[40] = "Nameless";
        if (suffix) snprintf(name, sizeof name, "Nameless %zu", suffix);
        char *path = path_join(tab->browser.cwd, name);
        if (!path) return;
        const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0) {
            const int error = errno;
            free(path);
            if (error == EEXIST) continue;
            app_notice(app, "Could not create %s: %s", name, strerror(error));
            return;
        }
        close(fd);
        browser_read(&tab->browser);
        if (!tab->document.modified || add_tab(app, tab->browser.cwd)) open_path(app, path, false, false);
        free(path);
        return;
    }
}

static void save_document(App *app, const char *new_path, bool force)
{
    Tab *tab = active(app);
    const char *path = new_path ? new_path : tab->document.path;
    if (!path) return;
    if (!document_save(&tab->document, path, force)) {
        if (errno == EEXIST && !force) confirm(app, "File changed on disk. Overwrite?", "force-save", path);
        else app_notice(app, "Could not save %s: %s", path_leaf(path), strerror(errno));
        return;
    }
    browser_read(&tab->browser);
    shdi_content_activity(tab->content, "save");
    tab->autosave_at = 0;
    tab->autosave_conflict = false;
    app_notice(app, "Saved %s", path_leaf(tab->document.path));
}

static void close_tab(App *app, size_t index, bool force)
{
    Tab *tab = app->tabs[index];
    if (tab->document.modified && !force) {
        char number[32];
        snprintf(number, sizeof number, "%zu", index);
        confirm(app, "Discard unsaved edits and close tab?", "force-close", number);
        return;
    }
    Tab *replacement = app->count == 1 ? tab_new(app, tab->browser.cwd) : NULL;
    if (app->count == 1 && !replacement) return;
    location_history_remove_tab(&app->locations, tab->navigation_id);
    tab_close(app->recently_closed);
    app->recently_closed = tab;
    if (app->initial_job == tab) app->initial_job = NULL;
    if (app->workspace_job == tab) {
        app->workspace_job = NULL;
        if (app->job > 0) kill(-app->job, SIGTERM);
    }
    for (size_t i = 0; i < tab->shell_count; i++) shdi_terminal_close(tab->shells[i]);
    tab->shell_count = tab->shell = 0;
    for (size_t i = 0; i < 3; ++i) close_program(tab, (Pane)i);
    if (tab->eternal) shdi_terminal_close(tab->eternal);
    tab->eternal = NULL;
    shdi_content_action(tab->content, "stop-yhwh-songs");
    if (replacement) app->tabs[0] = replacement;
    else {
        memmove(&app->tabs[index], &app->tabs[index + 1], (app->count - index - 1) * sizeof tab);
        app->count--;
        if (app->current > index || app->current >= app->count) app->current--;
    }
    restore_focus(app);
}

static void close_shell(App *app, size_t index)
{
    Tab *tab = active(app);
    if (index >= tab->shell_count) return;
    shdi_terminal_close(tab->shells[index]);
    memmove(&tab->shells[index], &tab->shells[index + 1], (tab->shell_count - index - 1) * sizeof tab->shells[0]);
    tab->shell_count--;
    if (tab->shell && (tab->shell > index || tab->shell == tab->shell_count)) tab->shell--;
    if (!tab->shell_count) hide_terminal(app);
}

static bool selected_files(const Browser *browser)
{
    for (size_t i = 0; i < browser->count; i++)
        if (browser->entries[i].selected && !equal(browser->entries[i].name, "..")) return true;
    return false;
}

static void open_selection(App *app)
{
    Tab *tab = active(app);
    Browser *browser = &tab->browser;
    if (!selected_files(browser)) {
        Entry *row = browser_entry(browser, browser->selection);
        if (row) {
            char *path = strdup(row->path);
            if (path) open_path(app, path, false, false);
            free(path);
        }
        return;
    }
    Strings selection = {0};
    for (size_t i = 0; i < browser->count; i++)
        if (browser->entries[i].selected && !equal(browser->entries[i].name, ".."))
            strings_add(&selection, browser->entries[i].path);
    if (selection.count == 1) open_path(app, selection.items[0], false, false);
    else for (size_t i = 0; i < selection.count; i++) {
        if (!add_tab(app, tab->browser.cwd)) break;
        open_path(app, selection.items[i], false, false);
    }
    strings_clear(&selection);
}

const Action *filtered_choice(const App *app, size_t index)
{
    const Action *items = app->overlay == PALETTE ? commands : app->choices;
    size_t count = app->overlay == PALETTE ? command_count : app->choice_count;
    for (size_t i = 0; i < count; i++) {
        if ((app->overlay != PALETTE || strcasestr(items[i].label, app->entry) || strcasestr(items[i].id, app->entry)) && !index--)
            return &items[i];
    }
    return NULL;
}

const struct ShdiBinding *filtered_binding(const App *app, size_t index)
{
    const struct ShdiConfig *config = &app->tabs[app->current]->config;
    for (size_t i = 0; i < config->binding_count; i++) {
        const struct ShdiBinding *binding = &config->bindings[i];
        if ((strcasestr(binding->combo, app->entry) || strcasestr(binding->action, app->entry)) && !index--)
            return binding;
    }
    return NULL;
}

static bool start_job(App *app, const char *title, char *const argv[], const char *input,
                      const struct ShdiBinding *binding, Tab *workspace)
{
    if (app->job > 0) {
        app_notice(app, "%s is still running", app->job_title);
        return false;
    }
    int output[2], directory[2] = {-1, -1};
    if (pipe2(output, O_CLOEXEC) < 0) return false;
    if (workspace && pipe2(directory, O_CLOEXEC) < 0) {
        close(output[0]);
        close(output[1]);
        return false;
    }
    FILE *context = input ? tmpfile() : NULL;
    if (input && (!context || fputs(input, context) == EOF || fflush(context) || fseek(context, 0, SEEK_SET))) {
        if (context) fclose(context);
        close(output[0]);
        close(output[1]);
        if (workspace) {
            close(directory[0]);
            close(directory[1]);
        }
        return false;
    }
    shell_navigation(app, active(app));
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        close(output[0]);
        if (workspace) close(directory[0]);
        int in = context ? fileno(context) : open("/dev/null", O_RDONLY);
        if (in < 0 || dup2(in, STDIN_FILENO) < 0 || dup2(output[1], STDOUT_FILENO) < 0 ||
            dup2(output[1], STDERR_FILENO) < 0 || chdir(active(app)->browser.cwd) < 0)
            _exit(125);
        close(output[1]);
        if (workspace && dup2(directory[1], 3) < 0) _exit(125);
        if (workspace && directory[1] != 3) close(directory[1]);
        if (workspace) {
            setenv("YHWH_RUNTIME_ROOT", app->root, 1);
            unsetenv("BASH_ENV");
        }
        if (binding) {
            setenv("YHWH_KEY", binding->combo, 1);
        }
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    if (context) fclose(context);
    close(output[1]);
    if (workspace) close(directory[1]);
    if (pid < 0) {
        close(output[0]);
        if (workspace) close(directory[0]);
        return false;
    }
    setpgid(pid, pid);
    fcntl(output[0], F_SETFL, O_NONBLOCK);
    app->job = pid;
    app->job_fd = output[0];
    app->job_length = 0;
    app->job_output[0] = '\0';
    app->job_reports_directory = workspace != NULL;
    if (workspace) {
        workspace->workspace_shell.output[0] = '\0';
        workspace->workspace_shell.scroll = 0;
        app->workspace_job = workspace;
        app->job_start_directory = strdup(workspace->browser.cwd);
        app->job_directory_fd = directory[0];
        app->job_directory_length = 0;
        app->job_directory[0] = '\0';
        fcntl(app->job_directory_fd, F_SETFL, O_NONBLOCK);
    }
    snprintf(app->job_title, sizeof app->job_title, "%s", title);
    return true;
}

static bool run_job(App *app, const char *title, char *const argv[], const char *input, const struct ShdiBinding *binding)
{
    return start_job(app, title, argv, input, binding, NULL);
}

static void read_job(App *app)
{
    char buffer[512];
    ssize_t n = -1;
    for (int chunk = 0; chunk < 128 && app->job_fd >= 0 &&
         (n = read(app->job_fd, buffer, sizeof buffer)) > 0; ++chunk) {
        size_t limit = sizeof app->job_output - 1;
        size_t keep = (size_t)n < limit - app->job_length ? (size_t)n : limit - app->job_length;
        if (app->workspace_job && keep) {
            char *output = app->workspace_job->workspace_shell.output;
            memcpy(output + app->job_length, buffer, keep);
            output[app->job_length + keep] = '\0';
            app->dirty = true;
        }
        memcpy(app->job_output + app->job_length, buffer, keep);
        app->job_length += keep;
        app->job_output[app->job_length] = '\0';
    }
    if (app->job_fd >= 0 && n == 0) {
        close(app->job_fd);
        app->job_fd = -1;
    }
    if (app->job_directory_fd >= 0) {
        size_t room = sizeof app->job_directory - app->job_directory_length - 1;
        ssize_t bytes = room ? read(app->job_directory_fd, app->job_directory + app->job_directory_length, room) : 0;
        if (bytes > 0) app->job_directory_length += (size_t)bytes;
        if (!bytes) {
            close(app->job_directory_fd);
            app->job_directory_fd = -1;
        }
    }
}

static void service_job(App *app)
{
    if (app->job <= 0) return;
    read_job(app);
    int status = 0;
    if (waitpid(app->job, &status, WNOHANG) <= 0) return;
    read_job(app);
    if (app->job_fd >= 0) close(app->job_fd);
    app->job_fd = -1;
    app->job = 0;
    browser_read(&active(app)->browser);
    if (app->job_reports_directory) {
        Tab *tab = app->workspace_job;
        if (app->job_directory_fd >= 0) close(app->job_directory_fd);
        app->job_directory_fd = -1;
        app->workspace_job = NULL;
        app->job_reports_directory = false;
        if (tab && app->job_start_directory && app->job_directory[0] == '/' &&
            memchr(app->job_directory, 0, app->job_directory_length) &&
            equal(tab->browser.cwd, app->job_start_directory) && !equal(tab->browser.cwd, app->job_directory))
            go_tab(app, tab, app->job_directory, false, true);
        free(app->job_start_directory);
        app->job_start_directory = NULL;
        if (tab && !tab->workspace_shell.output[0] && (!WIFEXITED(status) || WEXITSTATUS(status)))
            snprintf(tab->workspace_shell.output, sizeof tab->workspace_shell.output, "Exit %d",
                     WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
    } else if (app->initial_job) {
        Tab *tab = app->initial_job;
        app->initial_job = NULL;
        if (app->job_length)
            snprintf(tab->initial_output, sizeof tab->initial_output, "%.*s", (int)sizeof tab->initial_output - 1, app->job_output);
        else if (WIFEXITED(status))
            snprintf(tab->initial_output, sizeof tab->initial_output, "Exit %d", WEXITSTATUS(status));
        else
            snprintf(tab->initial_output, sizeof tab->initial_output, "Command stopped");
    } else if (app->job_length) message(app, app->job_title, app->job_output);
    else if (!WIFEXITED(status) || WEXITSTATUS(status)) app_notice(app, "%s failed", app->job_title);
    else app_notice(app, "%s complete", app->job_title);
    app->dirty = true;
}

static void copy_files(App *app, bool cut)
{
    Browser *browser = &active(app)->browser;
    strings_clear(&app->clipboard);
    bool all = selected_files(browser);
    for (size_t i = 0; i < browser->count; i++)
        if (!equal(browser->entries[i].name, "..") && (all ? browser->entries[i].selected : i == browser->selection))
            strings_add(&app->clipboard, browser->entries[i].path);
    app->cut = cut;
    if (app->clipboard.count)
        app_notice(app, "%zu %s to clipboard", app->clipboard.count, cut ? "cut" : "copied");
}

static void paste_files(App *app)
{
    size_t count = app->clipboard.count;
    if (!count) return;
    char **argv = calloc(count + 6, sizeof *argv);
    if (!argv) return;
    argv[0] = app->cut ? "mv" : "cp";
    argv[1] = app->cut ? "-n" : "-an";
    argv[2] = "--";
    for (size_t i = 0; i < count; i++) argv[3 + i] = app->clipboard.items[i];
    argv[3 + count] = active(app)->browser.cwd;
    if (run_job(app, app->cut ? "Move files" : "Copy files", argv, NULL, NULL) && app->cut)
        strings_clear(&app->clipboard);
    free(argv);
}

static void trash_files(App *app)
{
    Browser *browser = &active(app)->browser;
    char **argv = calloc(browser->count + 4, sizeof *argv);
    if (!argv) return;
    argv[0] = "gio";
    argv[1] = "trash";
    argv[2] = "--";
    size_t at = 3;
    bool all = selected_files(browser);
    for (size_t i = 0; i < browser->count; i++)
        if (!equal(browser->entries[i].name, "..") && (all ? browser->entries[i].selected : i == browser->selection))
            argv[at++] = browser->entries[i].path;
    if (at > 3) run_job(app, "Move to Trash", argv, NULL, NULL);
    free(argv);
}

static void edition_set(App *app, int edition)
{
    app->edition = bounded(edition, 0, 4);
    shdi_content_mode(app->player, edition_ids[app->edition], app->developer);
    for (size_t i = 0; i < app->count; i++)
        shdi_content_mode(app->tabs[i]->content, edition_ids[app->edition], app->developer);
}

static void adjust_split(App *app, bool files, int amount)
{
    Tab *tab = active(app);
    if (tab->expanded != NO_PANE || (files ? !tab->files : !tab->terminal)) return;
    if (files) tab->files_width = bounded(tab->files_width + amount, 18, app->view.cols > 48 ? app->view.cols - 30 : 18);
    else tab->terminal_height = bounded(tab->terminal_height + amount, 5, app->view.rows > 14 ? app->view.rows - 11 : 5);
}

static void set_mark(App *app, bool root, bool current)
{
    Browser *browser = &active(app)->browser;
    const Entry *entry = browser_entry(browser, browser->selection);
    const char *path = !current && entry && entry->directory ? entry->path : browser->cwd;
    char *copy = strdup(path);
    if (!copy) return;
    char **mark = root ? &browser->root : &browser->anchor;
    free(*mark);
    *mark = copy;
    app_notice(app, "%s set to %s", root ? "Root" : "Working bookmark", copy);
}

static void terminal_start_eternal(App *app)
{
    Tab *tab = active(app);
    if (tab->eternal && shdi_terminal_fd(tab->eternal) >= 0) return;
    if (tab->eternal) shdi_terminal_close(tab->eternal);
    const char *agent = shdi_config_value(&tab->config, "backend_agent");
    const char *command = equal(agent, "claude") ? getenv("YHWH_CLAUDE") : equal(agent, "codex") ? getenv("YHWH_CODEX") : agent;
    char *argv[] = {(char *)(command && *command ? command : equal(agent, "claude") ? "claude" : "codex"), NULL};
    shell_navigation(app, tab);
    tab->eternal = shdi_terminal_open_program(tab->browser.cwd, argv,
        terminal_size(app, app->shell_rows.h > 0 ? app->shell_rows.h : 12,
                      app->shell_rows.w > 0 ? app->shell_rows.w : 80));
    if (!tab->eternal) app_notice(app, "Could not open /dev/llm: %s", strerror(errno));
}

static bool open_https(App *app, const char *title, const char *url)
{
    if (!url || strncmp(url, "https://", 8) || !url[8] || strpbrk(url, " \r\n\t")) return false;
    char *argv[] = {"xdg-open", (char *)url, NULL};
    return run_job(app, title, argv, NULL, NULL);
}

static void show_word(App *app, const char *title, const char *key, const char *fallback)
{
    char *word = shdi_content_word(active(app)->content, key);
    message(app, title, word ? word : fallback);
    free(word);
}

static void stop_recording(App *app)
{
    if (!app->recorder) return;
    char path[4096];
    bool saved = shdi_record_stop(app->recorder, path, sizeof path);
    app->recorder = NULL;
    app->recording = false;
    if (saved) app_notice(app, "Recording saved to %s", path);
    else app_notice(app, "Recording could not be saved");
}

static void toggle_recording(App *app)
{
    if (app->recorder) {
        stop_recording(app);
        return;
    }
    const char *directory = shdi_config_value(&active(app)->config, "recordings_directory");
    app->recorder = shdi_record_start(app->view.cols, app->view.rows, app->font, directory);
    app->recording = app->recorder != NULL;
    if (app->recording) app_notice(app, "Recording terminal workspace");
    else app_notice(app, "Recording unavailable: %s", strerror(errno));
}

static void copy_editor(App *app)
{
    Tab *tab = active(app);
    Document *doc = &tab->document;
    if (!doc->text || !tab->selection_active) return;
    size_t start = tab->selection_start < doc->cursor ? tab->selection_start : doc->cursor;
    size_t end = tab->selection_start > doc->cursor ? tab->selection_start : doc->cursor;
    char *copy = strndup(doc->text + start, end - start);
    if (copy) {
        free(app->text_clipboard);
        app->text_clipboard = copy;
        app_notice(app, "Copied selection");
    }
}

static bool markdown(const char *path)
{
    const char *suffix = path ? strrchr(path_leaf(path), '.') : NULL;
    return suffix && (!strcasecmp(suffix, ".md") || !strcasecmp(suffix, ".markdown") || !strcasecmp(suffix, ".mdown"));
}

static void replace_selection(Tab *tab)
{
    Document *doc = &tab->document;
    if (!doc->text || !tab->selection_active) return;
    size_t start = tab->selection_start < doc->cursor ? tab->selection_start : doc->cursor;
    size_t end = tab->selection_start > doc->cursor ? tab->selection_start : doc->cursor;
    if (end > doc->length) end = doc->length;
    document_erase(doc, start, end);
    tab->selection_active = false;
}

static bool has_running_tasks(const App *app)
{
    if (app->job > 0 || app->recorder) return true;
    for (size_t i = 0; i < app->count; i++) {
        Tab *tab = app->tabs[i];
        if (shdi_terminal_has_tasks(tab->eternal)) return true;
        for (size_t j = 0; j < tab->shell_count; j++)
            if (shdi_terminal_has_tasks(tab->shells[j])) return true;
        for (size_t j = 0; j < sizeof tab->programs / sizeof tab->programs[0]; j++)
            if (shdi_terminal_has_tasks(tab->programs[j])) return true;
    }
    return false;
}

static void document_view(Tab *tab, DocumentView view)
{
    if (tab->document.view != READING) tab->editable_view = tab->document.view;
    tab->document.view = view;
}

static bool run_action(App *app, const char *id)
{
    Tab *tab = active(app);
    Browser *browser = &tab->browser;
    Entry *entry = browser_entry(browser, browser->selection);
    bool focus_was_visible = visible(tab, tab->focus);
    if (!id || equal(id, "off")) return false;
    if (pane_step(app, id)) return true;
    if (equal(id, "quit") || equal(id, "quit-workspace")) {
        bool unsaved = false;
        for (size_t i = 0; i < app->count; i++) unsaved |= app->tabs[i]->document.modified;
        if (has_running_tasks(app)) {
            confirm(app, "Stop running tasks and quit?", "force-quit-tasks", unsaved ?
                "Unsaved edits will also be discarded. Press Y to quit or Enter to cancel." :
                "Press Y to quit or Enter to cancel.");
        } else if (unsaved) confirm(app, "Discard unsaved edits and quit?", "force-quit", NULL);
        else app->running = false;
    } else if (equal(id, "new-tab")) add_tab(app, browser->cwd);
    else if (equal(id, "close-tab")) close_tab(app, app->current, false);
    else if (equal(id, "reopen-tab")) {
        if (app->recently_closed && app->count < TAB_LIMIT) {
            app->tabs[app->count] = app->recently_closed;
            app->recently_closed = NULL;
            app->current = app->count++;
            restore_focus(app);
        }
    } else if (equal(id, "next-tab")) switch_tab(app, (app->current + 1) % app->count);
    else if (equal(id, "previous-tab")) switch_tab(app, (app->current + app->count - 1) % app->count);
    else if (!strncmp(id, "tab-", 4) && id[4] >= '1' && id[4] <= '9' && !id[5]) switch_tab(app, (size_t)(id[4] - '1'));
    else if (equal(id, "move-tab-left") && app->current) move_tab(app, app->current, app->current - 1);
    else if (equal(id, "move-tab-right")) move_tab(app, app->current, app->current + 1);
    else if (equal(id, "focus-next")) cycle_focus(app, 1);
    else if (equal(id, "focus-previous")) cycle_focus(app, -1);
    else if (equal(id, "focus-files")) focus(app, FILES);
    else if (equal(id, "focus-editor") || equal(id, "focus-document")) {
        if (equal(id, "focus-document")) {
            tab->songs = false;
            stop_file_preview(app, tab);
            shdi_content_open(tab->content, tab->document.path || app->shaddai ? SHDI_CONTENT_NONE : SHDI_CONTENT_WELCOME, NULL);
        }
        focus(app, DOCUMENT);
    } else if (equal(id, "focus-terminal")) focus(app, TERMINAL);
    else if (equal(id, "focus-left") || equal(id, "focus-down") || equal(id, "focus-right") || equal(id, "focus-up"))
        focus_direction(app, id + 6);
    else if (equal(id, "toggle-files") || equal(id, "toggle-navigation")) {
        tab->files = !tab->files;
        if (tab->files) focus(app, FILES);
        else {
            if (tab->expanded == FILES) tab->expanded = NO_PANE;
            if (tab->focus == FILES) restore_focus(app);
        }
    } else if (equal(id, "expand-files")) {
        bool expanded = tab->expanded == FILES;
        focus(app, FILES);
        tab->expanded = expanded ? NO_PANE : FILES;
    } else if (equal(id, "expand-editor")) {
        bool expanded = tab->expanded == DOCUMENT;
        focus(app, DOCUMENT);
        tab->expanded = expanded ? NO_PANE : DOCUMENT;
    } else if (equal(id, "maximize")) {
        tab->expanded = tab->expanded == NO_PANE ? tab->focus : NO_PANE;
    } else if (equal(id, "toggle-focus-area")) {
        if (!tab->zoomed) {
            tab->restore_files = tab->files;
            tab->restore_terminal = tab->terminal;
            tab->files = tab->terminal = false;
            tab->expanded = NO_PANE;
            focus(app, DOCUMENT);
        } else {
            tab->files = tab->restore_files;
            tab->terminal = tab->restore_terminal;
        }
        tab->zoomed = !tab->zoomed;
    } else if (equal(id, "toggle-terminal")) {
        if (tab->terminal) hide_terminal(app); else focus(app, TERMINAL);
    } else if (equal(id, "toggle-maximized-terminal") || equal(id, "expand-terminal")) {
        if (tab->expanded == TERMINAL) {
            if (equal(id, "toggle-maximized-terminal")) hide_terminal(app); else tab->expanded = NO_PANE;
        } else {
            focus(app, TERMINAL);
            tab->expanded = TERMINAL;
        }
    } else if (equal(id, "terminal-bottom")) {
        if (tab->expanded == TERMINAL) tab->expanded = NO_PANE;
    } else if (equal(id, "files-grow")) adjust_split(app, true, app->resize_cells_x);
    else if (equal(id, "files-shrink")) adjust_split(app, true, -app->resize_cells_x);
    else if (equal(id, "terminal-grow")) adjust_split(app, false, app->resize_cells_y);
    else if (equal(id, "terminal-shrink")) adjust_split(app, false, -app->resize_cells_y);
    else if (equal(id, "toggle-screen-recording")) toggle_recording(app);
    else if (equal(id, "terminal")) reveal_terminal(app, SHELL_MODE);
    else if (equal(id, "initial")) reveal_terminal(app, INITIAL_MODE);
    else if (equal(id, "eternal") || equal(id, "talk-to-yhwh")) reveal_terminal(app, ETERNAL_MODE);
    else if (equal(id, "eternal-start")) terminal_start_eternal(app);
    else if (equal(id, "llm-man")) {
        message(app, "Man /dev/llm",
            "Scholars believe the name arose from a defective spelling of אל עלם.\n\n"
            "Open /dev/llm in the Terminal header or type :llm from Files. Start a session to launch the configured "
            "agent in the current directory. Set yhwh_backend_agent in ~/.rc to choose an agent.");
    }
    else if (equal(id, "shell-next") || equal(id, "shell-previous")) {
        if (tab->shell_count) {
            tab->mode = SHELL_MODE;
            size_t step = equal(id, "shell-next") ? 1 : tab->shell_count - 1;
            tab->shell = (tab->shell + step) % tab->shell_count;
            focus(app, TERMINAL);
        }
    }
    else if (equal(id, "close-program")) close_program(tab, tab->focus);
    else if (equal(id, "new-shell")) {
        tab->mode = SHELL_MODE;
        open_shell(app, tab, NULL);
        focus(app, TERMINAL);
    } else if (equal(id, "terminal-interface")) {
        static const Action items[] = {{"terminal", "Terminal"}, {"initial", "Initial"}, {"eternal", "/dev/llm"}};
        choices(app, "Terminal", items, 3);
    } else if (equal(id, "undo-interface") || equal(id, "redo-interface") ||
               equal(id, "history-back") || equal(id, "files-back") || equal(id, "back") || equal(id, "forward")) {
        if (equal(id, "back") && shdi_content_active_view(active_content(app)) != SHDI_CONTENT_NONE &&
            shdi_content_active_view(active_content(app)) != SHDI_CONTENT_WELCOME &&
            shdi_content_action(active_content(app), "escape")) return true;
        replay_location(app, equal(id, "redo-interface") || equal(id, "forward"));
    } else if (equal(id, "parent")) {
        char *path = path_parent(browser->cwd);
        if (path) go(app, path, false);
        free(path);
        focus(app, FILES);
    } else if (equal(id, "previous-directory") || equal(id, "next-directory")) {
        char *before = strdup(browser->cwd);
        if (browser_travel(browser, equal(id, "next-directory"))) {
            directory_changed(app, tab, before, false, true);
            focus(app, FILES);
        } else {
            if (errno) app_notice(app, "Could not open directory: %s", strerror(errno));
            free(before);
        }
    } else if (equal(id, "open-selected-directory")) {
        if (entry && entry->directory) go(app, entry->path, false);
    } else if (equal(id, "home") || equal(id, "anchor-directory") || equal(id, "root-directory")) {
        const char *path = equal(id, "home") ? getenv("HOME") : equal(id, "anchor-directory") ? browser->anchor
            : browser->root;
        go(app, path, false);
        focus(app, FILES);
    } else if (equal(id, "anchor-set") || equal(id, "root-set") || equal(id, "anchor-here"))
        set_mark(app, equal(id, "root-set"), equal(id, "anchor-here"));
    else if (equal(id, "open-file") || equal(id, "open-directory") || equal(id, "location"))
        prompt(app, equal(id, "open-file") ? "Open file" : "Open directory", id, equal(id, "location") ? browser->cwd : NULL);
    else if (equal(id, "new-file")) new_nameless(app);
    else if (equal(id, "add-name") || equal(id, "new-directory"))
        prompt(app, equal(id, "new-directory") ? "New directory" : "New file", equal(id, "add-name") ? "new-file" : id, NULL);
    else if (equal(id, "filter")) prompt(app, "Filter files…", "filter", browser->filter);
    else if (equal(id, "toggle-hidden")) { browser->hidden = !browser->hidden; browser_read(browser); }
    else if (equal(id, "files-view-list") || equal(id, "files-view-icons")) { browser->icons = equal(id, "files-view-icons"); focus(app, FILES); }
    else if (equal(id, "files-select-all")) {
        for (size_t i = 0; i < browser->count; i++) browser->entries[i].selected = !equal(browser->entries[i].name, "..");
    } else if (equal(id, "files-rename") && entry && !equal(entry->name, "..")) {
        if (strlen(entry->path) >= sizeof app->payload) {
            app_notice(app, "Path is too long to rename in Files");
            return true;
        }
        focus(app, FILES);
        begin_overlay(app, RENAME, "Rename");
        snprintf(app->payload, sizeof app->payload, "%s", entry->path);
        snprintf(app->entry, sizeof app->entry, "%s", entry->name);
        const char *suffix = entry->directory ? NULL : strrchr(app->entry, '.');
        app->entry_at = suffix && suffix > app->entry ? (size_t)(suffix - app->entry) : strlen(app->entry);
        app->rename_selected = true;
    }
    else if (equal(id, "files-copy") || equal(id, "files-cut")) copy_files(app, equal(id, "files-cut"));
    else if (equal(id, "files-paste")) paste_files(app);
    else if (equal(id, "files-trash") && entry && (!equal(entry->name, "..") || selected_files(browser)))
        confirm(app, "Move selected files to Trash?", "force-trash", NULL);
    else if (equal(id, "save")) save_document(app, NULL, false);
    else if (equal(id, "save-as") && tab->document.path) prompt(app, "Save as…", id, tab->document.path);
    else if (equal(id, "preview-media") && entry && !entry->directory) {
        enum shdi_content_view media = media_file(entry->path);
        if (media == SHDI_CONTENT_NONE) app_notice(app, "No media preview for %s", entry->name);
        else {
            stop_file_preview(app, tab);
            if (shdi_content_open(tab->content, media, entry->path)) {
                strings_clear(&tab->playlist);
                tab->songs = false;
                if (media == SHDI_CONTENT_VIDEO) {
                    shdi_content_action(app->player, "pause-mode-song");
                    hide_terminal(app);
                }
                focus(app, DOCUMENT);
            } else app_notice(app, "%s", shdi_content_status(tab->content));
        }
    }
    else if (equal(id, "reload-file") && tab->document.path) open_path(app, tab->document.path, false, !tab->document.modified);
    else if (equal(id, "markdown-source")) document_view(tab, tab->document.view == SOURCE ? LIVE_PREVIEW : SOURCE);
    else if (equal(id, "view-mode")) document_view(tab, (DocumentView)((tab->document.view + 1) % 3));
    else if (equal(id, "leave-reading")) document_view(tab, tab->editable_view);
    else if (equal(id, "follow-editor-link") || equal(id, "markdown-link")) {
        if (equal(id, "markdown-link") && tab->document.view != READING) {
            replace_selection(tab);
            document_insert(&tab->document, "[text](url)", 11);
        } else if (equal(id, "follow-editor-link")) prompt(app, "Open link or local file", "open-file", NULL);
    } else if (equal(id, "terminal-copy")) copy_editor(app);
    else if (equal(id, "terminal-paste")) {
        if (app->text_clipboard) {
            ShdiTerminal *terminal = tab_terminal(tab);
            if (tab->focus == TERMINAL && terminal) shdi_terminal_write(terminal, app->text_clipboard, strlen(app->text_clipboard));
            else if (tab->focus == DOCUMENT && tab->document.text && tab->document.view != READING) {
                replace_selection(tab);
                document_insert(&tab->document, app->text_clipboard, strlen(app->text_clipboard));
            }
        }
    } else if (equal(id, "refresh")) {
        browser_read(browser);
        if (config_refresh(app, tab)) {
            const char *theme = shdi_config_value(&tab->config, "theme");
            app->light = equal(theme, "light");
            for (int i = 0; i < 5; ++i) if (equal(theme, edition_ids[i])) edition_set(app, i);
            bool hidden = shdi_config_bool(&tab->config, "show_hidden", browser->hidden);
            if (hidden != browser->hidden) {
                browser->hidden = hidden;
                browser_read(browser);
            }
            app_notice(app, "Configuration and keys reloaded");
        } else app_notice(app, "Could not reload shell configuration");
    } else if (equal(id, "inbox") || equal(id, "mail-catalog") || equal(id, "mail-settings") || equal(id, "mail-back")) {
        tab->songs = false;
        shdi_content_action(tab->content, id);
        focus(app, DOCUMENT);
    } else if (equal(id, "yhwh-songs")) {
        shdi_content_action(app->player, id);
        tab->songs = shdi_content_active_view(app->player) == SHDI_CONTENT_SONGS;
        shdi_content_activity(tab->content, "songs");
        focus(app, DOCUMENT);
    } else if (equal(id, "play-mode-song") || equal(id, "repeat-mode-song") || equal(id, "open-song-video") || equal(id, "stop-yhwh-songs")) {
        shdi_content_action(app->player, id);
        if (equal(id, "open-song-video")) { tab->songs = true; focus(app, DOCUMENT); }
        if (*shdi_content_status(app->player)) app_notice(app, "%s", shdi_content_status(app->player));
    } else if (equal(id, "developer-mode")) { app->developer = !app->developer; edition_set(app, app->edition); }
    else if (equal(id, "modes") || equal(id, "upgrade")) {
        static const Action items[] = {{"edition-0", "Dawkins"}, {"edition-1", "Nietzsche"}, {"edition-2", "Genesis"},
            {"edition-3", "Exodus"}, {"edition-4", "曰"}};
        choices(app, "YHWH-ness", items, 5);
    } else if (!strncmp(id, "edition-", 8) && id[8] >= '0' && id[8] <= '4' && !id[9]) edition_set(app, id[8] - '0');
    else if (equal(id, "slash-commands") || equal(id, "workspace-shell")) {
        if (shdi_config_bool(&tab->config, "workspace_shell", true)) {
            enum shdi_content_view view = shdi_content_active_view(active_content(app));
            if (!tab->document.text && !tab->programs[DOCUMENT] && !tab->workspace_preview &&
                (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE)) focus(app, DOCUMENT);
            else begin_overlay(app, WORKSPACE_PROMPT, "sh · Workspace shell");
            tab->workspace_shell.open = true;
        } else if (equal(id, "slash-commands")) begin_overlay(app, PALETTE, "Commands");
    } else if (equal(id, "palette")) begin_overlay(app, PALETTE, "Commands");
    else if (equal(id, "hotkeys") || equal(id, "shortcut-guide")) begin_overlay(app, HOTKEYS, "Hotkeys");
    else if (equal(id, "settings") || equal(id, "profiles")) {
        static const Action items[] = {
            {"theme", "appearance"}, {"choose-view-mode", "files"},
            {"hotkeys", "alias"}, {"terminal-interface", "tty"},
            {"open-shared-rc", "rc"}, {"refresh", "reload"},
        };
        choices(app, "/etc", items, sizeof items / sizeof items[0]);
        app->overlay = SETTINGS;
    } else if (equal(id, "theme")) app->light = !app->light;
    else if (equal(id, "choose-view-mode")) {
        static const Action items[] = {{"view-source", "Source"}, {"view-live", "Live Preview"}, {"view-reading", "Reading"}};
        choices(app, "Document view", items, 3);
    } else if (equal(id, "view-source") || equal(id, "view-live") || equal(id, "view-reading")) {
        document_view(tab, equal(id, "view-source") ? SOURCE : equal(id, "view-live") ? LIVE_PREVIEW : READING);
    } else if (equal(id, "open-shared-rc")) {
        const char *shared = getenv("YHWH_RC");
        const char *home = getenv("HOME");
        char *path = shared && *shared ? resolve_input(tab, shared) : home ? path_join(home, ".rc") : NULL;
        if (path && !access(path, R_OK)) open_path(app, path, false, false);
        else if (path) app_notice(app, "Run yhwh rc --rc-only to set up ~/.rc");
        free(path);
    } else if (equal(id, "logos")) {
        static const Action items[] = {{"initial", "Initial"}, {"places", "Places"}, {"run-command", "Run a shell command"},
            {"open-shared-rc", "Edit the shell startup file"}};
        choices(app, "logos", items, 4);
    } else if (equal(id, "places") || equal(id, "directory-actions")) {
        static const Action items[] = {{"location", "Go to location"}, {"home", "~   Home"}, {"anchor-directory", "@   Working bookmark"},
            {"root-directory", "/   Root"}, {"anchor-set", "Set working bookmark"}, {"root-set", "Set root"}};
        choices(app, "Places", items, sizeof items / sizeof items[0]);
    } else if (equal(id, "file-menu") || equal(id, "file-row-menu")) {
        static const Action items[] = {{"files-rename", "Rename"}, {"files-copy", "Copy"}, {"files-cut", "Cut"},
            {"files-paste", "Paste"}, {"anchor-set", "Set @"}, {"files-trash", "Move to Trash"}};
        choices(app, "File actions", items, sizeof items / sizeof items[0]);
    } else if (equal(id, "run-command")) prompt(app, "Run a shell command", id, NULL);
    else if (equal(id, "play-files")) prompt(app, "Play media files", id, NULL);
    else if (equal(id, "video-help")) message(app, "Video",
        "Open a video or image with Enter in Files.\n"
        "Use :play FILE ... or yhwh shaddai play -- FILE ... for a playlist.\n\n"
        "Space        Pause or resume\n"
        "Left / Right Seek 10 seconds\n"
        "Shift arrows Seek 3 seconds\n"
        "Ctrl arrows  Seek 60 seconds\n"
        "Up / Down    Adjust volume\n"
        "n / p        Next or previous playlist item\n"
        "f            Toggle fullscreen\n"
        "q / Esc      Close the player");
    else if (equal(id, "help") || equal(id, "higher-help")) {
        if (app->shaddai && equal(id, "help")) {
            message(app, "Shaddai Help",
                "Files · Editor · Terminal\n"
                "F6 / Shift+F6   Move focus between panes\n"
                "Ctrl+F or Ctrl+Shift+E  Cycle Files sizing\n"
                "Ctrl+Shift or Alt+Shift with arrows steps pane sizes\n"
                "F3 / F4         Toggle Files or Terminal\n"
                "Alt+Enter       Expand or restore focused pane\n"
                "Alt+P           Commands\n"
                "Alt+X / Alt+W   Run or close a pane program\n"
                "F12             Search Hotkeys\n"
                "F5              Reload shell configuration\n\n"
                "Files           Enter opens, / filters, : opens commands\n"
                "Editor          i inserts, Esc returns to Vim Normal mode\n"
                "Terminal        Alt+[ and Alt+] switch shell tabs\n"
                "Ctrl+T / Ctrl+W Open or close workspace tabs\n\n"
                "F10 / Ctrl+Q    Quit Shaddai");
            return true;
        }
        static const Action items[] = {{"shortcut-guide", "Keyboard shortcuts"}, {"places", "Places"},
            {"palette", "Commands"}, {"about", "About YHWH"}};
        choices(app, "Help from a higher power", items, 4);
    } else if (equal(id, "about")) show_word(app, "About YHWH", "aboutBody", "YHWH · שדי");
    else if (equal(id, "edit-footer") || equal(id, "margins"))
        show_word(app, "In the margins", "footer", "God is a four letter word.");
    else if (equal(id, "merch")) {
        static const Action items[] = {{"merch-fourthwall", "YHWH · Fourthwall"}, {"merch-shopify", "merch · Printify + Shopify"}};
        choices(app, "YHWH merch!", items, 2);
    } else if (equal(id, "merch-fourthwall") || equal(id, "merch-shopify")) {
        bool fourthwall = equal(id, "merch-fourthwall");
        const char *key = fourthwall ? "merch_fourthwall_url" : "merch_shopify_url";
        if (!open_https(app, "Open store", shdi_config_value(&tab->config, key))) {
            char text[192];
            snprintf(text, sizeof text, "Set yhwh_%s to the public HTTPS storefront in ~/.bshrc.", key);
            message(app, fourthwall ? "Fourthwall" : "Printify + Shopify", text);
        }
    } else if (equal(id, "seed-funding")) {
        if (shdi_config_value(&tab->config, "stripe_payment_link")) {
            static const Action items[] = {{"seed-note", "Read YHWH's note"}, {"seed-payment", "Give YHWH money ↗"}};
            choices(app, "Seed funding", items, 2);
        } else show_word(app, "Seed funding", "seedBody", "Seed funding");
    } else if (equal(id, "seed-note")) show_word(app, "Seed funding", "seedBody", "Seed funding");
    else if (equal(id, "seed-payment")) {
        if (!open_https(app, "Open funding page", shdi_config_value(&tab->config, "stripe_payment_link")))
            app_notice(app, "Set a public HTTPS Stripe payment link in ~/.bshrc");
    }
    else if (!strncmp(id, "video-", 6)) return shdi_content_action(active_content(app), id);
    else return false;
    if (!focus_was_visible && app->count && !visible(active(app), active(app)->focus)) restore_focus(app);
    return true;
}

static const Action colon_commands[] = {
    {"help", "help"}, {"help", "keys"}, {"palette", "commands"}, {"settings", "settings"},
    {"quit", "quit"}, {"toggle-screen-recording", "record"}, {"initial", "initial"}, {"eternal", "llm"},
    {"llm-man", "man"},
    {"directory-actions", "--prefix"}, {"places", "places"}, {"video-help", "video"},
    {"run-command", "run"}, {"open-file", "open"}, {"open-file", "edit"}, {"open-file", "e"}, {"open-directory", "cd"},
    {"play-files", "play"}, {"save", "w"}, {"close-tab", "q"}, {"save-close", "wq"}, {"nsh", "nsh"},
};

static size_t next_byte(const char *, size_t, size_t);

static void search_document(App *app, bool reverse)
{
    Tab *tab = active(app);
    Document *doc = &tab->document;
    if (!doc->text || !tab->search || !*tab->search) return;
    const char *found = NULL;
    if (reverse) {
        const char *before = NULL, *last = NULL;
        for (const char *next = doc->text; (next = strstr(next, tab->search)); ++next) {
            last = next;
            if ((size_t)(next - doc->text) < doc->cursor) before = next;
        }
        found = before ? before : last;
    } else {
        found = strstr(doc->text + next_byte(doc->text, doc->cursor, doc->length), tab->search);
        if (!found) found = strstr(doc->text, tab->search);
    }
    if (found) doc->cursor = (size_t)(found - doc->text);
    else app_notice(app, "No match for %s", tab->search);
}

static void enter_program(App *app, const char *command)
{
    char *argv[] = {"bash", "-c",
        "if [[ -r $YHWH_RUNTIME_ROOT/etc/shell/workspace-rc ]]; then "
        "source \"$YHWH_RUNTIME_ROOT/etc/shell/workspace-rc\"; fi; "
        "shopt -s expand_aliases; eval \"$1\"",
        "yhwh", (char *)command, NULL};
    open_program(app, active(app)->focus, command, argv);
}

static void play_input(App *app, const char *input)
{
    wordexp_t words = {0};
    int result = wordexp(input, &words, WRDE_NOCMD | WRDE_UNDEF);
    if (result) {
        if (result == WRDE_NOSPACE) wordfree(&words);
        app_notice(app, "Enter image or media paths, quoting spaces");
        return;
    }
    Strings paths = {0};
    for (size_t i = 0; i < words.we_wordc; ++i) {
        char *path = resolve_input(active(app), words.we_wordv[i]);
        bool added = path && strings_add(&paths, path);
        free(path);
        if (!added) {
            strings_clear(&paths);
            break;
        }
    }
    open_playlist(app, &paths, false);
    strings_clear(&paths);
    wordfree(&words);
}

static void colon_command(App *app, char *input)
{
    Tab *tab = active(app);
    input += strspn(input, " \t");
    if (*input == '!') {
        enter_program(app, input + 1);
        return;
    }
    char *arg = input + strcspn(input, " \t");
    if (*arg) {
        *arg++ = 0;
        arg += strspn(arg, " \t");
    }
    if (!*input) return;
    if (equal(input, "eternal")) {
        run_action(app, "eternal");
        return;
    }
    for (size_t i = 0; i < sizeof colon_commands / sizeof colon_commands[0]; ++i) {
        if (!equal(input, colon_commands[i].label)) continue;
        const char *action = colon_commands[i].id;
        if (equal(action, "close-tab") && tab->focus == FILES) run_action(app, "quit");
        else if (equal(action, "save-close")) {
            save_document(app, NULL, false);
            if (app->overlay == CLOSED && !tab->document.modified) close_tab(app, app->current, false);
        } else if (equal(action, "nsh")) {
            char *argv[] = {"yhwh", "help", "nsh", *arg ? arg : NULL, NULL};
            open_program(app, tab->focus, "NSH guide", argv);
        } else if (equal(action, "llm-man")) {
            if (!*arg || equal(arg, "/dev/llm")) run_action(app, action);
            else app_notice(app, "Usage: :man /dev/llm");
        } else if (equal(action, "save") && *arg) {
            char *path = resolve_input(tab, arg);
            if (path) save_document(app, path, false);
            free(path);
        } else if (equal(action, "open-file") && *arg) {
            char *path = resolve_input(tab, arg);
            if (path) open_path(app, path, !equal(input, "open"), false);
            free(path);
        } else if (equal(action, "open-directory") && *arg) {
            char *path = resolve_input(tab, arg);
            if (path) go(app, path, false);
            free(path);
        } else if (equal(action, "run-command") && *arg) enter_program(app, arg);
        else if (equal(action, "play-files") && *arg) play_input(app, arg);
        else run_action(app, action);
        return;
    }
    app_notice(app, "Unknown command: %s", input);
}

static void workspace_clear_media(App *app, Tab *tab)
{
    tab->songs = false;
    stop_file_preview(app, tab);
    strings_clear(&tab->playlist);
    shdi_content_open(tab->content, tab->document.text || app->shaddai ? SHDI_CONTENT_NONE : SHDI_CONTENT_WELCOME, NULL);
    tab->workspace_shell.open = !tab->document.text;
    focus(app, DOCUMENT);
}

static void overlay_accept(App *app, size_t index)
{
    Tab *tab = active(app);
    Overlay overlay = app->overlay;
    const char *id = app->dialog_action;
    char input[sizeof app->entry], payload[sizeof app->payload];
    memcpy(input, app->entry, sizeof input);
    memcpy(payload, app->payload, sizeof payload);
    if (overlay == CHOICE || overlay == PALETTE || overlay == SETTINGS) {
        const Action *action = filtered_choice(app, index);
        if (!action) return;
        app->overlay = CLOSED;
        run_action(app, action->id);
        return;
    }
    if (overlay == HOTKEYS) {
        const struct ShdiBinding *binding = filtered_binding(app, index);
        if (!binding) return;
        char text[384];
        snprintf(text, sizeof text, "%s  →  %s\n\nUse the shared ~/.rc to rebind this chord.\nOpen it from Commands → Open ~/.rc, then use F5.",
                 binding->combo, binding->action);
        message(app, "Binding", text);
        return;
    }
    app->overlay = CLOSED;
    if (overlay == CONFIRM) {
        if (equal(id, "force-quit") || equal(id, "force-quit-tasks")) app->running = false;
        else if (equal(id, "force-close")) close_tab(app, (size_t)strtoul(payload, NULL, 10), true);
        else if (equal(id, "force-open") || equal(id, "force-new")) open_path(app, payload, equal(id, "force-new"), true);
        else if (equal(id, "force-save")) save_document(app, payload, true);
        else if (equal(id, "force-trash")) trash_files(app);
        else if (equal(id, "clear-media")) workspace_clear_media(app, tab);
        return;
    }
    if (overlay != PROMPT) return;
    if (equal(id, "colon")) {
        colon_command(app, input);
        return;
    }
    if (equal(id, "editor-search")) {
        if (*input) {
            char *query = strdup(input);
            if (query) {
                free(tab->search);
                tab->search = query;
            }
        }
        search_document(app, false);
        return;
    }
    if (equal(id, "pdf-find")) {
        shdi_content_pdf_find(active_content(app), input);
        return;
    }
    if (equal(id, "filter")) {
        snprintf(tab->browser.filter, sizeof tab->browser.filter, "%.*s", (int)sizeof tab->browser.filter - 1, input);
        tab->browser.scroll = tab->browser.selection = 0;
        browser_read(&tab->browser);
        focus(app, FILES);
        return;
    }
    if (!*input) return;
    if (equal(id, "run-command")) {
        enter_program(app, input);
        return;
    }
    if (equal(id, "play-files")) {
        play_input(app, input);
        return;
    }
    char *path = resolve_input(tab, input);
    if (!path) return;
    if (equal(id, "location") || equal(id, "open-directory")) {
        go(app, path, false);
        focus(app, FILES);
    } else if (equal(id, "new-directory")) {
        if (mkdir(path, 0777) == 0) browser_read(&tab->browser);
        else app_notice(app, "Could not create directory: %s", strerror(errno));
    } else if (equal(id, "save-as")) save_document(app, path, false);
    else open_path(app, path, equal(id, "new-file"), false);
    free(path);
}

static size_t next_byte(const char *text, size_t cursor, size_t length)
{
    if (cursor < length) do { cursor++; } while (cursor < length && ((unsigned char)text[cursor] & 0xc0) == 0x80);
    return cursor;
}

static size_t previous_byte(const char *text, size_t cursor)
{
    if (cursor) do { cursor--; } while (cursor && ((unsigned char)text[cursor] & 0xc0) == 0x80);
    return cursor;
}

static size_t input_text(const Input *input, char text[8])
{
    if (input->mouse || input->mods & (MOD_ALT | MOD_CTRL | MOD_META) || input->codepoint < 32 || input->codepoint == 127)
        return 0;
    if (input->encoded) {
        if (input->codepoint >= 57344 && input->codepoint <= 63743) return 0;
        wchar_t ch = (wchar_t)input->codepoint;
        if (ch >= L'a' && ch <= L'z' && input->mods & MOD_SHIFT) ch -= L'a' - L'A';
        mbstate_t state = {0};
        size_t size = wcrtomb(text, ch, &state);
        return size == (size_t)-1 || size > 8 ? 0 : size;
    }
    if (input->length > 8) return 0;
    memcpy(text, input->bytes, input->length);
    return input->length;
}

static bool edit_field(char *field, size_t capacity, size_t *cursor, const Input *input)
{
    size_t length = strlen(field);
    if (*cursor > length) *cursor = length;
    if (equal(input->name, "left")) *cursor = previous_byte(field, *cursor);
    else if (equal(input->name, "right")) *cursor = next_byte(field, *cursor, length);
    else if (equal(input->name, "home") || equal(input->combo, "ctrl/a")) *cursor = 0;
    else if (equal(input->name, "end") || equal(input->combo, "ctrl/e")) *cursor = length;
    else if (equal(input->combo, "ctrl/u")) {
        memmove(field, field + *cursor, length - *cursor + 1);
        *cursor = 0;
    } else if (equal(input->name, "backspace") || equal(input->name, "delete")) {
        bool backward = equal(input->name, "backspace");
        size_t start = backward ? previous_byte(field, *cursor) : *cursor;
        size_t end = backward ? *cursor : next_byte(field, *cursor, length);
        memmove(field + start, field + end, length - end + 1);
        *cursor = start;
    } else {
        char bytes[8];
        size_t n = input_text(input, bytes);
        if (!n || length + n >= capacity) return false;
        memmove(field + *cursor + n, field + *cursor, length - *cursor + 1);
        memcpy(field + *cursor, bytes, n);
        *cursor += n;
    }
    return true;
}

static void accept_file_rename(App *app)
{
    const char *name = app->entry, *path = app->payload;
    if (!*name || strchr(name, '/') || equal(name, ".") || equal(name, "..")) {
        app_notice(app, "Enter a filename without slashes");
        return;
    }
    if (equal(name, path_leaf(path))) { app->overlay = CLOSED; return; }
    char *directory = path_parent(path);
    char *target = directory ? path_join(directory, name) : NULL;
    free(directory);
    if (!target) return;
    if (!rename_without_replacing(path, target)) {
        app_notice(app, "Could not rename: %s", strerror(errno));
        free(target);
        return;
    }
    for (size_t i = 0; i < app->count; ++i) {
        browser_remap_history(&app->tabs[i]->browser, path, target);
        Document *document = &app->tabs[i]->document;
        if (!equal(document->path, path)) continue;
        char *replacement = strdup(target);
        if (replacement) {
            free(document->path);
            document->path = replacement;
        }
    }
    if (app->recently_closed) browser_remap_history(&app->recently_closed->browser, path, target);
    Browser *browser = &active(app)->browser;
    browser_read(browser);
    for (size_t i = 0; i < browser->count; ++i)
        if (equal(browser->entries[i].path, target)) { browser->selection = i; break; }
    free(target);
    app->overlay = CLOSED;
}

static void file_rename_input(App *app, const Input *input)
{
    if (equal(input->name, "escape")) app->overlay = CLOSED;
    else if (equal(input->name, "enter") && !app->pasting) accept_file_rename(app);
    else {
        char text[8];
        if (app->rename_selected && (input_text(input, text) ||
                equal(input->name, "backspace") || equal(input->name, "delete"))) {
            memmove(app->entry, app->entry + app->entry_at, strlen(app->entry + app->entry_at) + 1);
            app->entry_at = 0;
            app->rename_selected = false;
            if (equal(input->name, "backspace") || equal(input->name, "delete")) return;
        }
        if (edit_field(app->entry, sizeof app->entry, &app->entry_at, input)) app->rename_selected = false;
    }
}

static int compare_completion(const void *left, const void *right)
{
    return strcmp(*(char *const *)left, *(char *const *)right);
}

static bool workspace_directories(Strings *matches, const char *directory, const char *leaf)
{
    DIR *dir = directory ? opendir(directory) : NULL;
    if (!dir) return true;
    bool ok = true;
    size_t size = strlen(leaf);
    for (struct dirent *entry; ok && (entry = readdir(dir));) {
        if ((entry->d_name[0] == '.' && (*leaf != '.' || equal(entry->d_name, ".") || equal(entry->d_name, ".."))) ||
            strncmp(entry->d_name, leaf, size)) continue;
        char *path = path_join(directory, entry->d_name);
        struct stat info;
        if (path && !stat(path, &info) && S_ISDIR(info.st_mode)) {
            bool duplicate = false;
            for (size_t i = 0; i < matches->count && !duplicate; ++i)
                duplicate = equal(matches->items[i], entry->d_name);
            if (!duplicate) ok = strings_add(matches, entry->d_name);
        }
        free(path);
    }
    closedir(dir);
    return ok;
}

static void workspace_complete(Tab *tab)
{
    WorkspaceShell *shell = &tab->workspace_shell;
    const char *command = shell->input + strspn(shell->input, " \t");
    size_t command_length = strcspn(command, " \t");
    if (shell->cursor != strlen(shell->input) ||
        !((command_length == 2 && !strncmp(command, "cd", 2)) ||
          (command_length == 3 && !strncmp(command, "/cd", 3)))) return;
    const char *arg = command + command_length;
    arg += strspn(arg, " \t");
    const bool after_options = !strncmp(arg, "-- ", 3);
    if (after_options) arg += 3;
    wordexp_t words = {0};
    int parsed = *arg ? wordexp(arg, &words, WRDE_NOCMD | WRDE_UNDEF) : 0;
    if (parsed) {
        if (parsed == WRDE_NOSPACE) wordfree(&words);
        return;
    }
    if (words.we_wordc > 1) { wordfree(&words); return; }
    const char *typed = words.we_wordc ? words.we_wordv[0] : "";
    const char *slash = strrchr(typed, '/');
    const char *leaf = slash ? slash + 1 : typed;
    char *prefix = strndup(typed, (size_t)(leaf - typed));
    char *directory = prefix ? resolve_input(tab, prefix) : NULL;
    Strings matches = {0};
    bool ok = workspace_directories(&matches, directory, leaf);
    const char *cdpath = shdi_config_value(&tab->config, "workspace_cdpath");
    char *paths = !slash && cdpath ? strdup(cdpath) : NULL, *paths_at = paths;
    for (char *entry; ok && (entry = strsep(&paths_at, ":")); ) {
        char *directory = resolve_input(tab, *entry ? entry : ".");
        ok = workspace_directories(&matches, directory, leaf);
        free(directory);
    }
    free(paths);
    if (ok && matches.count) {
        qsort(matches.items, matches.count, sizeof *matches.items, compare_completion);
        const char *first = matches.items[0], *last = matches.items[matches.count - 1];
        size_t common = 0;
        while (first[common] && first[common] == last[common]) ++common;
        while (common && ((unsigned char)first[common] & 0xc0) == 0x80) --common;
        if (matches.count == 1 || common > strlen(leaf)) {
            const char *home = getenv("HOME");
            size_t home_size = home && arg[0] == '~' && arg[1] == '/' ? strlen(home) : 0;
            bool relative_to_home = home_size && prefix && !strncmp(prefix, home, home_size) && prefix[home_size] == '/';
            char completed[sizeof shell->input];
            int size = snprintf(completed, sizeof completed, "%s%s%.*s%s",
                relative_to_home ? "~" : "", prefix ? prefix + (relative_to_home ? home_size : 0) : "",
                (int)common, first, matches.count == 1 ? "/" : "");
            if (size > 0 && (size_t)size < sizeof completed) {
                size_t head = (size_t)(arg - shell->input);
                bool space = head == (size_t)(command - shell->input) + command_length;
                char escaped[sizeof shell->input];
                size_t used = 0, i = 0;
                for (; i < (size_t)size && used + 3 < sizeof escaped; ++i) {
                    unsigned char byte = (unsigned char)completed[i];
                    if (byte < 32 || byte == 127) { used = 0; break; }
                    if (byte < 128 && !isalnum(byte) && !strchr("_./-:", byte) && !(i == 0 && relative_to_home))
                        escaped[used++] = '\\';
                    escaped[used++] = (char)byte;
                }
                if (i == (size_t)size && used && head + used + space < sizeof shell->input) {
                    if (space) shell->input[head++] = ' ';
                    memcpy(shell->input + head, escaped, used);
                    shell->input[head + used] = '\0';
                    shell->cursor = head + used;
                }
            }
        }
        if (matches.count > 1) {
            size_t at = 0;
            shell->scroll = 0;
            for (size_t i = 0; i < matches.count; ++i) {
                int added = snprintf(shell->output + at, sizeof shell->output - at, "%s/\n", matches.items[i]);
                if (added < 0 || (size_t)added >= sizeof shell->output - at) break;
                at += (size_t)added;
            }
        }
    }
    strings_clear(&matches);
    free(directory);
    free(prefix);
    if (words.we_wordv) wordfree(&words);
}

static void workspace_clear_output(App *app, Tab *tab)
{
    WorkspaceShell *shell = &tab->workspace_shell;
    shell->output[0] = shell->input[0] = '\0';
    shell->scroll = shell->cursor = 0;
    if (app->workspace_job == tab) {
        app->job_length = 0;
        app->job_output[0] = '\0';
    }
}

static void workspace_submit(App *app, Tab *tab)
{
    WorkspaceShell *shell = &tab->workspace_shell;
    char *source = shell->input + strspn(shell->input, " \t");
    size_t limit = strlen(source);
    while (limit && isspace((unsigned char)source[limit - 1])) source[--limit] = '\0';
    if (!limit) { shell->cursor = 0; shell->input[0] = '\0'; return; }
    if (equal(source, "clear")) { workspace_clear_output(app, tab); return; }
    if (equal(source, "ls")) {
        shell->cursor = 0;
        shell->input[0] = '\0';
        shell->open = false;
        focus(app, FILES);
        return;
    }
    if (equal(source, "/rc")) {
        shell->cursor = 0;
        shell->input[0] = '\0';
        run_action(app, "open-shared-rc");
        return;
    }
    if (equal(source, "man /dev/llm")) {
        shell->cursor = 0;
        shell->input[0] = '\0';
        run_action(app, "llm-man");
        return;
    }
    if (equal(source, "@")) {
        shell->cursor = 0;
        shell->input[0] = '\0';
        go(app, tab->browser.anchor, false);
        return;
    }
    if (equal(source, "/stop")) {
        if (app->workspace_job == tab && app->job > 0) kill(-app->job, SIGTERM);
        shell->cursor = 0;
        shell->input[0] = '\0';
        return;
    }
    static const char script[] =
        "if [[ -r $YHWH_RUNTIME_ROOT/etc/shell/workspace-rc ]]; then "
        "source \"$YHWH_RUNTIME_ROOT/etc/shell/workspace-rc\" 3>&-; fi\n"
        "if [[ -n $2 ]]; then OLDPWD=$2; else unset OLDPWD; fi\n"
        "shopt -s expand_aliases\n"
        "yhwh_workspace_find() { if (( $# )); then command rg --files . | command rg -i -- \"$*\"; "
        "else command rg --files .; fi; }\n"
        "case $1 in\n"
        "  /find|'/find '*) builtin eval \"yhwh_workspace_find${1#/find}\" 3>&-;;\n"
        "  '/grep '*) builtin eval \"command rg --${1#/grep}\" 3>&-;;\n"
        "  /cd|'/cd '*) builtin eval \"${1#/}\" 3>&-;;\n"
        "  *) builtin eval \"$1\" 3>&-;;\n"
        "esac\n"
        "status=$?; builtin printf '%s\\0' \"$PWD\" >&3; exit \"$status\"";
    char *argv[] = {"bash", "--noprofile", "--norc", "-c", (char *)script, "yhwh-shell", source,
                    tab->previous_directory ? tab->previous_directory : "", NULL};
    if (start_job(app, "Workspace shell", argv, NULL, NULL, tab)) {
        shell->input[0] = '\0';
        shell->cursor = 0;
    } else shell->cursor = strlen(shell->input);
}

static bool workspace_input(App *app, Tab *tab, const Input *input)
{
    WorkspaceShell *shell = &tab->workspace_shell;
    if (shell->open && equal(input->combo, "escape")) {
        shell->open = false;
        return true;
    }
    if (shell->open && equal(input->combo, "enter")) {
        workspace_submit(app, tab);
        return true;
    }
    if (shell->open && equal(input->combo, "tab")) {
        workspace_complete(tab);
        return true;
    }
    int page = bounded(shell->page_rows, 1, 256);
    int lines = equal(input->combo, "pageup") ? -page : equal(input->combo, "pagedown") ? page :
                equal(input->combo, "up") ? -1 : equal(input->combo, "down") ? 1 : 0;
    if (shell->open && lines) {
        size_t count = 0;
        for (const char *p = shell->output; *p; ++p) count += *p == '\n';
        int maximum = count >= (size_t)page ? (int)(count - (size_t)page) + 1 : 0;
        shell->scroll = (size_t)bounded((int)shell->scroll + lines, 0, maximum);
        return true;
    }
    if (shell->open || input->codepoint >= 32) {
        if (edit_field(shell->input, sizeof shell->input, &shell->cursor, input)) {
            shell->open = true;
            return true;
        }
    }
    return false;
}

static void complete_prompt(App *app, bool reverse)
{
    Tab *tab = active(app);
    size_t length = strlen(app->entry);
    if (app->entry_at != length) return;
    if (!app->completions.count) {
        const char *word = app->entry;
        if (equal(app->dialog_action, "colon")) {
            const char *command = word + strspn(word, " \t");
            size_t size = strcspn(command, " \t");
            if (!command[size]) {
                app->completion_start = (size_t)(command - app->entry);
                for (size_t i = 0; i < sizeof colon_commands / sizeof colon_commands[0]; ++i)
                    if (!strncmp(command, colon_commands[i].label, size))
                        strings_add(&app->completions, colon_commands[i].label);
                goto choose;
            }
            word = command + size;
            if (!((size == 4 && !strncmp(command, "open", size)) ||
                  (size == 4 && !strncmp(command, "edit", size)) ||
                  (size == 2 && !strncmp(command, "cd", size)) ||
                  (size == 1 && (*command == 'e' || *command == 'w')))) return;
            word += strspn(word, " \t");
        }
        const char *leaf = strrchr(word, '/');
        leaf = leaf ? leaf + 1 : word;
        char *prefix = strndup(word, (size_t)(leaf - word));
        char *directory = !prefix ? NULL : *prefix == '/' ? strdup(prefix) : resolve_input(tab, prefix);
        DIR *dir = directory ? opendir(directory) : NULL;
        if (dir) {
            app->completion_start = (size_t)(leaf - app->entry);
            for (struct dirent *entry; (entry = readdir(dir));) {
                if (equal(entry->d_name, ".") || equal(entry->d_name, "..") ||
                    (*entry->d_name == '.' && *leaf != '.') ||
                    strncmp(entry->d_name, leaf, strlen(leaf))) continue;
                char *path = path_join(directory, entry->d_name);
                struct stat info;
                size_t count = strlen(entry->d_name);
                if (path && !stat(path, &info) && S_ISDIR(info.st_mode)) {
                    char name[count + 2];
                    snprintf(name, sizeof name, "%s/", entry->d_name);
                    strings_add(&app->completions, name);
                } else strings_add(&app->completions, entry->d_name);
                free(path);
            }
            closedir(dir);
        }
        free(directory);
        free(prefix);

choose:
        if (!app->completions.count) return;
        qsort(app->completions.items, app->completions.count, sizeof app->completions.items[0], compare_completion);
        app->completion_at = reverse ? app->completions.count - 1 : 0;
    } else {
        size_t count = app->completions.count;
        app->completion_at = (app->completion_at + (reverse ? count - 1 : 1)) % count;
    }
    size_t start = app->completion_start;
    const char *choice = app->completions.items[app->completion_at];
    if (strlen(choice) < sizeof app->entry - start) {
        strcpy(app->entry + start, choice);
        app->entry_at = strlen(app->entry);
    }
}

static void overlay_input(App *app, const Input *input)
{
    if (app->overlay == PROMPT && equal(input->name, "tab") &&
        (equal(app->dialog_action, "colon") || equal(app->dialog_action, "open-file") ||
         equal(app->dialog_action, "open-directory") || equal(app->dialog_action, "location") ||
         equal(app->dialog_action, "save-as"))) {
        complete_prompt(app, (input->mods & MOD_SHIFT) != 0);
        return;
    }
    strings_clear(&app->completions);
    if (equal(input->name, "escape") || equal(input->combo, "ctrl/g")) {
        app->overlay = CLOSED;
        return;
    }
    if (equal(input->name, "enter")) {
        if (app->overlay == CONFIRM && equal(app->dialog_action, "force-quit-tasks"))
            app->overlay = CLOSED;
        else overlay_accept(app, app->dialog_at);
        return;
    }
    if (app->overlay == CONFIRM) {
        if (equal(input->combo, "y")) overlay_accept(app, 0);
        else if (equal(input->combo, "n")) app->overlay = CLOSED;
        return;
    }
    if (app->overlay == MESSAGE) {
        if (equal(input->name, "up") && app->dialog_scroll) app->dialog_scroll--;
        else if (equal(input->name, "down")) app->dialog_scroll++;
        else if (equal(input->combo, "q")) app->overlay = CLOSED;
        return;
    }
    if (app->overlay != PROMPT) {
        bool list = app->overlay == CHOICE || app->overlay == SETTINGS;
        bool up = equal(input->name, "up") || (list && equal(input->combo, "k"));
        bool down = equal(input->name, "down") || (list && equal(input->combo, "j"));
        if (up && app->dialog_at) app->dialog_at--;
        if (down && (app->overlay == HOTKEYS ? filtered_binding(app, app->dialog_at + 1) != NULL :
            filtered_choice(app, app->dialog_at + 1) != NULL)) app->dialog_at++;
        if (up || down || list) return;
    }
    if (edit_field(app->entry, sizeof app->entry, &app->entry_at, input) && app->overlay != PROMPT)
        app->dialog_at = app->dialog_scroll = 0;
}

static bool vim_input(App *app, const Input *input)
{
    Tab *tab = active(app);
    Document *doc = &tab->document;
    const char *combo = input->combo;
    if (tab->editor_keys != EDIT_VIM || !doc->text || doc->view == READING) return false;
    if (equal(combo, "escape")) {
        if (tab->vim == VIM_INSERT) document_move(doc, "left", 1);
        tab->vim = VIM_NORMAL;
        tab->selection_active = false;
        return true;
    }
    if (tab->vim == VIM_INSERT) return false;
    const char *motion = equal(combo, "h") ? "left" : equal(combo, "j") ? "down" :
        equal(combo, "k") ? "up" : equal(combo, "l") ? "right" :
        equal(combo, "0") ? "home" : equal(combo, "shift/4") ? "end" : NULL;
    if (!motion && !input->mods) {
        const char *name = input->name;
        if (equal(name, "left") || equal(name, "right") || equal(name, "up") || equal(name, "down") ||
            equal(name, "home") || equal(name, "end")) motion = name;
    }
    if (motion) document_move(doc, motion, 1);
    else if (equal(combo, "ctrl/d")) document_move(doc, "down", bounded(app->editor_rows.h / 2, 1, 80));
    else if (equal(combo, "i") || equal(combo, "a") || equal(combo, "shift/i") || equal(combo, "shift/a")) {
        if (equal(combo, "a")) document_move(doc, "right", 1);
        else if (equal(combo, "shift/i")) document_move(doc, "home", 1);
        else if (equal(combo, "shift/a")) document_move(doc, "end", 1);
        tab->selection_active = false;
        tab->vim = VIM_INSERT;
    } else if (equal(combo, "v")) {
        tab->selection_active = tab->vim != VIM_VISUAL;
        tab->vim = tab->selection_active ? VIM_VISUAL : VIM_NORMAL;
        tab->selection_start = doc->cursor;
    } else if (equal(combo, "u") || equal(combo, "ctrl/r")) {
        if (equal(combo, "u")) document_undo(doc); else document_redo(doc);
        tab->selection_active = false;
        tab->vim = VIM_NORMAL;
    } else if (equal(combo, "x") || (tab->vim == VIM_VISUAL && (equal(combo, "d") || equal(combo, "y")))) {
        if (tab->vim == VIM_VISUAL) {
            copy_editor(app);
            if (!equal(combo, "y")) replace_selection(tab);
            tab->selection_active = false;
            tab->vim = VIM_NORMAL;
        } else document_delete(doc, false);
    } else if (equal(combo, "p") && app->text_clipboard) {
        document_move(doc, "right", 1);
        document_insert(doc, app->text_clipboard, strlen(app->text_clipboard));
    } else if (equal(combo, "slash")) prompt(app, "Find in document", "editor-search", tab->search);
    else if (equal(combo, "n") || equal(combo, "shift/n")) search_document(app, equal(combo, "shift/n"));
    else if (equal(combo, "shift/semicolon")) prompt(app, ":", "colon", NULL);
    else return false;
    return true;
}

static void editor_input(App *app, const Input *input)
{
    Tab *tab = active(app);
    Document *doc = &tab->document;
    if (!doc->text) return;
    if (tab->editor_keys == EDIT_VIM && tab->vim != VIM_INSERT) return;
    if (equal(input->combo, "ctrl/a")) { tab->selection_start = 0; tab->selection_active = true; doc->cursor = doc->length; return; }
    if (equal(input->combo, "ctrl/c")) { copy_editor(app); return; }
    const char *key = input->name;
    if (equal(key, "left") || equal(key, "right") || equal(key, "up") || equal(key, "down") ||
        equal(key, "home") || equal(key, "end") || equal(key, "pageup") || equal(key, "pagedown")) {
        if ((input->mods & MOD_SHIFT) && !tab->selection_active) {
            tab->selection_start = doc->cursor;
            tab->selection_active = true;
        } else if (!(input->mods & MOD_SHIFT)) tab->selection_active = false;
        document_move(doc, key, !strncmp(key, "page", 4) ? bounded(app->editor_rows.h - 2, 1, 80) : 1);
        return;
    }
    if (doc->view == READING) return;
    if (equal(input->combo, "ctrl/x")) { copy_editor(app); replace_selection(tab); return; }
    if (equal(input->combo, "ctrl/v")) { run_action(app, "terminal-paste"); return; }
    if (equal(input->combo, "ctrl/z")) { document_undo(doc); tab->selection_active = false; return; }
    if (equal(input->combo, "ctrl/y") || equal(input->combo, "ctrl/shift/z")) {
        document_redo(doc); tab->selection_active = false; return;
    }
    if (markdown(doc->path) && (equal(input->combo, "ctrl/b") || equal(input->combo, "ctrl/i"))) {
        bool bold = equal(input->combo, "ctrl/b");
        if (tab->selection_active) {
            size_t start = tab->selection_start < doc->cursor ? tab->selection_start : doc->cursor;
            size_t end = tab->selection_start > doc->cursor ? tab->selection_start : doc->cursor;
            doc->cursor = end;
            document_insert(doc, bold ? "**" : "*", bold ? 2 : 1);
            doc->cursor = start;
            document_insert(doc, bold ? "**" : "*", bold ? 2 : 1);
            tab->selection_active = false;
        } else if (document_insert(doc, bold ? "****" : "**", bold ? 4 : 2)) doc->cursor -= bold ? 2 : 1;
    } else if (equal(key, "backspace") || equal(key, "delete")) {
        if (tab->selection_active) replace_selection(tab); else document_delete(doc, equal(key, "backspace"));
    } else if (equal(key, "enter") || equal(key, "tab")) {
        replace_selection(tab);
        document_insert(doc, equal(key, "enter") ? "\n" : "\t", 1);
    } else {
        char text[8];
        size_t length = input_text(input, text);
        if (length) {
            replace_selection(tab);
            document_insert(doc, text, length);
        }
    }
}

static void move_file(App *app, int delta, bool select)
{
    Browser *browser = &active(app)->browser;
    if (browser->count) {
        if (select) browser->entries[browser->selection].selected = true;
        browser->selection = (size_t)bounded((int)browser->selection + delta, 0, (int)browser->count - 1);
        if (select) browser->entries[browser->selection].selected = true;
    }
    active(app)->last_click = -1;
    if (!select) preview_file(app);
}

static bool file_input(App *app, const Input *input, const char *action)
{
    Browser *browser = &active(app)->browser;
    Entry *entry = browser_entry(browser, browser->selection);
    const char *key = input->name;
    bool shift = input->mods & MOD_SHIFT;
    if (equal(key, "up") || equal(input->combo, "k") || equal(action, "move-up")) move_file(app, -file_columns(app), shift);
    else if (equal(key, "down") || equal(input->combo, "j") || equal(action, "move-down")) move_file(app, file_columns(app), shift);
    else if (equal(key, "home")) move_file(app, -(int)browser->selection, shift);
    else if (equal(key, "end")) move_file(app, (int)browser->count, shift);
    else if (equal(key, "pageup") || equal(key, "pagedown")) {
        int step = bounded(app->file_rows.h / file_row_height(app), 1, 256) * file_columns(app);
        move_file(app, equal(key, "pageup") ? -step : step, shift);
    }
    else if (equal(key, "left") || equal(input->combo, "h") || equal(action, "move-left")) {
        if (browser->icons) move_file(app, -1, shift);
        else if (entry && entry->expanded) browser_expand(browser, browser->selection, false);
        else if (entry && entry->depth) {
            unsigned depth = entry->depth;
            while (browser->selection && browser->entries[browser->selection].depth >= depth) browser->selection--;
        }
    } else if (equal(key, "right") || equal(input->combo, "l") || equal(action, "move-right")) {
        if (browser->icons) move_file(app, 1, shift);
        else if (entry && entry->directory) {
            if (!entry->expanded) browser_expand(browser, browser->selection, true);
            else if (browser->selection + 1 < browser->count && browser->entries[browser->selection + 1].depth > entry->depth)
                browser->selection++;
        }
    } else if (equal(key, "enter")) open_selection(app);
    else if (equal(input->combo, "space") && entry && !equal(entry->name, "..")) {
        if (app->shaddai && entry->directory) browser_expand(browser, browser->selection, !entry->expanded);
        else entry->selected = !entry->selected;
    }
    else if (equal(input->combo, "slash")) run_action(app, "filter");
    else if (equal(input->combo, "q")) run_action(app, "quit");
    else if (equal(input->combo, "shift/semicolon")) {
        if (app->shaddai) prompt(app, ":", "colon", NULL);
        else run_action(app, "palette");
    } else if (app->shaddai && equal(input->combo, "tab")) cycle_focus(app, 1);
    else if (app->shaddai && equal(input->combo, "e") && entry && !entry->directory) {
        char *argv[] = {"vim", "--", entry->path, NULL};
        open_program(app, FILES, "Vim", argv);
    }
    else return false;
    return true;
}

static void shell_input(ShdiTerminal *terminal, const Input *input)
{
    if (!terminal) return;
    if ((equal(input->name, "paste-start") || equal(input->name, "paste-end")) &&
        !shdi_terminal_bracketed_paste(terminal)) return;
    if (input->encoded) {
        const char *arrows = "ABCD";
        const char *const names[] = {"up", "down", "right", "left"};
        for (size_t i = 0; i < 4; i++) {
            if (equal(input->name, names[i])) {
                char sequence[24];
                int n = input->mods ? snprintf(sequence, sizeof sequence, "\033[1;%u%c", input->mods + 1, arrows[i]) :
                    snprintf(sequence, sizeof sequence, "\033%c%c", shdi_terminal_application_cursor(terminal) ? 'O' : '[', arrows[i]);
                shdi_terminal_write(terminal, sequence, (size_t)n);
                return;
            }
        }
        char bytes[16];
        size_t n = 0;
        unsigned value = input->codepoint;
        if (equal(input->name, "enter")) bytes[n++] = '\r';
        else if (equal(input->name, "tab")) bytes[n++] = '\t';
        else if (equal(input->name, "backspace")) bytes[n++] = 127;
        else if (equal(input->name, "escape")) bytes[n++] = 27;
        else if ((input->mods & MOD_CTRL) && value >= 'a' && value <= 'z') bytes[n++] = (char)(value - 'a' + 1);
        else if (input->mods & MOD_CTRL) {
            if (value == 32) bytes[n++] = 0;
            else if (value >= 64 && value <= 95) bytes[n++] = (char)(value & 31);
        }
        if (!n && value >= 32 && (value < 57344 || value > 63743)) {
            wchar_t ch = (wchar_t)value;
            if (ch >= L'a' && ch <= L'z' && input->mods & MOD_SHIFT) ch -= L'a' - L'A';
            mbstate_t state = {0};
            n = wcrtomb(bytes, ch, &state);
            if (n == (size_t)-1) n = 0;
        }
        if (n) {
            if (input->mods & MOD_ALT) shdi_terminal_write(terminal, "\033", 1);
            shdi_terminal_write(terminal, bytes, n);
        } else {
            const char *sequence = equal(input->name, "delete") ? "\033[3~" : equal(input->name, "insert") ? "\033[2~" :
                equal(input->name, "home") ? "\033[H" : equal(input->name, "end") ? "\033[F" :
                equal(input->name, "pageup") ? "\033[5~" : equal(input->name, "pagedown") ? "\033[6~" : NULL;
            if (sequence) shdi_terminal_write(terminal, sequence, strlen(sequence));
        }
        return;
    }
    if (!input->mods && shdi_terminal_application_cursor(terminal) && input->length == 3 && input->bytes[0] == 27 &&
        input->bytes[1] == '[' && strchr("ABCD", input->bytes[2])) {
        char sequence[] = {27, 'O', input->bytes[2]};
        shdi_terminal_write(terminal, sequence, sizeof sequence);
    } else shdi_terminal_write(terminal, input->bytes, input->length);
}

static bool binding_run(App *app, const struct ShdiBinding *binding, const Input *input)
{
    Tab *tab = active(app);
    const char *id = binding->action;
    if (binding->executable) {
        char context[8192];
        size_t used = (size_t)snprintf(context, sizeof context, "cwd\t%s\nfile\t%s\n", tab->browser.cwd,
                                   tab->document.path ? tab->document.path : "");
        bool selected = selected_files(&tab->browser);
        for (size_t i = 0; i < tab->browser.count && used < sizeof context; i++)
            if (!equal(tab->browser.entries[i].name, "..") && (selected ? tab->browser.entries[i].selected : i == tab->browser.selection))
                used += (size_t)snprintf(context + used, sizeof context - used, "selected\t%s\n", tab->browser.entries[i].path);
        char *argv[] = {binding->executable, NULL};
        run_job(app, binding->combo, argv, context, binding);
        return true;
    }
    if (equal(id, "pass") || equal(id, "off")) return false;
    bool editor = tab->focus == DOCUMENT && tab->document.text && !tab->songs &&
                  shdi_content_active_view(tab->content) == SHDI_CONTENT_NONE && tab->document.view != READING;
    if (!binding->from_home && (equal(id, "undo-interface") || equal(id, "redo-interface")) &&
        (editor || tab->focus == TERMINAL || tab->programs[tab->focus])) return false;
    if (editor && markdown(tab->document.path) && equal(id, "cycle-terminal") && equal(input->combo, "ctrl/b") && !binding->from_home)
        return false;
    if (editor && equal(id, "markdown-link") && !markdown(tab->document.path) && !binding->from_home) return false;
    if (equal(id, "move-left") || equal(id, "move-right") || equal(id, "move-up") || equal(id, "move-down")) {
        if (editor) { document_move(&tab->document, id + 5, 1); return true; }
        return tab->focus == FILES && file_input(app, input, id);
    }
    return run_action(app, id);
}

static void keyboard(App *app, const Input *input)
{
    Tab *tab = active(app);
    app->dirty = true;
    if (app->terminal_only) {
        shell_input(tab->programs[DOCUMENT], input);
        return;
    }
    if (equal(input->name, "paste-start") || equal(input->name, "paste-end")) {
        app->pasting = equal(input->name, "paste-start");
        if (app->overlay == CLOSED) {
            ShdiTerminal *program = tab->programs[tab->focus];
            if (program) shell_input(program, input);
            else if (tab->focus == TERMINAL && tab->mode != INITIAL_MODE) shell_input(tab_terminal(tab), input);
        }
        return;
    }
    if (app->pasting) {
        if (app->overlay == CLOSED && tab->programs[tab->focus])
            shell_input(tab->programs[tab->focus], input);
        else if (app->overlay == CLOSED && tab->focus == TERMINAL && tab->mode != INITIAL_MODE)
            shell_input(tab_terminal(tab), input);
        else if (app->overlay == CLOSED && tab->focus == DOCUMENT && tab->document.text && tab->document.view != READING) {
            if (equal(input->name, "enter")) document_insert(&tab->document, "\n", 1);
            else if (equal(input->name, "tab")) document_insert(&tab->document, "\t", 1);
            else { char text[8]; size_t n = input_text(input, text); if (n) document_insert(&tab->document, text, n); }
        } else if (app->overlay == WORKSPACE_PROMPT) {
            WorkspaceShell *shell = &tab->workspace_shell;
            edit_field(shell->input, sizeof shell->input, &shell->cursor, input);
        } else if (app->overlay == RENAME) file_rename_input(app, input);
        else if (app->overlay == PROMPT || app->overlay == PALETTE)
            edit_field(app->entry, sizeof app->entry, &app->entry_at, input);
        return;
    }
    if (app->overlay == WORKSPACE_PROMPT) {
        if (equal(input->combo, "ctrl/l")) workspace_clear_output(app, tab);
        else workspace_input(app, tab, input);
        if (app->overlay != WORKSPACE_PROMPT) tab->workspace_shell.open = false;
        else if (!tab->workspace_shell.open) app->overlay = CLOSED;
        return;
    }
    if (app->overlay == RENAME) { file_rename_input(app, input); return; }
    if (app->overlay != CLOSED) { overlay_input(app, input); return; }
    shdi_content_activity(tab->content, NULL);
    struct shdi_content *content = active_content(app);
    enum shdi_content_view view = shdi_content_active_view(content);
    ShdiTerminal *program = tab->programs[tab->focus];
    if (equal(input->combo, "ctrl/l") && (program || (tab->focus == TERMINAL && tab->mode != INITIAL_MODE))) {
        shell_input(program ? program : tab_terminal(tab), input);
        return;
    }
    if (tab->focus == DOCUMENT && view == SHDI_CONTENT_PDF &&
        (equal(input->combo, "n") || equal(input->combo, "shift/n")) &&
        shdi_content_action(content, input->mods & MOD_SHIFT ? "pdf-previous-match" : "pdf-next-match")) return;
    const char *scope = tab->focus == FILES ? "files" : tab->focus == TERMINAL ? "terminal" :
        view == SHDI_CONTENT_VIDEO ? "video" : "editor";
    const struct ShdiBinding *binding = *input->combo ? shdi_binding_entry(&tab->config, input->combo, scope) : NULL;
    bool overridden = binding && (binding->from_home || binding->executable);
    if (overridden && binding_run(app, binding, input)) return;
    if (!overridden && binding && !equal(binding->action, "cycle-terminal") && pane_step(app, binding->action)) return;
    if (tab->focus == DOCUMENT && view == SHDI_CONTENT_PDF && !binding && equal(input->combo, "slash")) {
        prompt(app, "Find in PDF", "pdf-find", NULL);
        return;
    }
    if (!tab->programs[DOCUMENT] && tab->focus == DOCUMENT && view == SHDI_CONTENT_NONE &&
        tab->document.text && tab->document.view == READING &&
        (equal(input->combo, "escape") || (app->shaddai && equal(input->combo, "q")))) {
        run_action(app, "leave-reading");
        return;
    }
    if (!binding || !equal(binding->action, "off")) {
        const char *legacy = NULL;
        if (app->shaddai) {
            if (equal(input->combo, "alt/x")) legacy = "run-command";
            else if (equal(input->combo, "alt/w")) legacy = "close-program";
            else if (equal(input->combo, "alt/shift/t")) legacy = "new-shell";
            else if (tab->focus == TERMINAL && equal(input->combo, "alt/bracketleft")) legacy = "shell-previous";
            else if (tab->focus == TERMINAL && equal(input->combo, "alt/bracketright")) legacy = "shell-next";
        }
        if (legacy && !overridden && run_action(app, legacy)) return;
    }
    if (program) {
        const char *action = binding && !overridden ? binding->action : NULL;
        if (action && (!strncmp(action, "focus-", 6) || !strncmp(action, "toggle-", 7) ||
                       equal(action, "maximize") || equal(action, "palette") || equal(action, "quit") ||
                       equal(action, "hotkeys") || equal(action, "slash-commands") || equal(action, "workspace-shell") ||
                       equal(action, "next-tab") || equal(action, "previous-tab") ||
                       !strncmp(action, "tab-", 4)) && binding_run(app, binding, input)) return;
        if (shdi_terminal_fd(program) < 0 && (equal(input->name, "enter") || equal(input->combo, "q")))
            close_program(tab, tab->focus);
        else shell_input(program, input);
        return;
    }
    bool empty_document = !tab->document.text && (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE);
    bool workspace_enabled = shdi_config_bool(&tab->config, "workspace_shell", true);
    if (workspace_enabled && !overridden && tab->focus != FILES && equal(input->combo, "ctrl/l")) {
        if (view == SHDI_CONTENT_IMAGE || tab->workspace_preview) {
            workspace_clear_output(app, tab);
            workspace_clear_media(app, tab);
            return;
        }
        if (view == SHDI_CONTENT_VIDEO && tab->focus == DOCUMENT) {
            confirm(app, "Clear video playback and return to the workspace?", "clear-media", NULL);
            return;
        }
        if (empty_document && (tab->workspace_shell.output[0] || tab->workspace_shell.input[0])) {
            workspace_clear_output(app, tab);
            tab->workspace_shell.open = true;
            focus(app, DOCUMENT);
            return;
        }
        if (empty_document && tab->files) {
            run_action(app, "toggle-files");
            return;
        }
    }
    if (empty_document && !tab->workspace_preview && tab->focus == DOCUMENT && workspace_enabled &&
        (!binding || (tab->workspace_shell.open && equal(input->combo, "tab"))) && workspace_input(app, tab, input))
        return;
    if (tab->focus == DOCUMENT && tab->workspace_preview && !tab->preview_image && tab->preview_text &&
        !input->mods && !binding) {
        int page = bounded(app->main.h, 1, 256);
        int lines = equal(input->combo, "pageup") ? -page : equal(input->combo, "pagedown") ? page
                  : equal(input->combo, "up") ? -1 : equal(input->combo, "down") ? 1 : 0;
        if (lines) {
            int count = 1;
            for (const char *p = tab->preview_text; *p; ++p) count += *p == '\n';
            tab->preview_scroll = (size_t)bounded((int)tab->preview_scroll + lines, 0, count > page ? count - page : 0);
            return;
        }
    }
    if (tab->focus == DOCUMENT && tab->files && tab->expanded == NO_PANE && !tab->document.text &&
        (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE) && !binding &&
        (equal(input->combo, "down") || equal(input->combo, "up") ||
         equal(input->combo, "pageup") || equal(input->combo, "pagedown"))) {
        focus(app, FILES);
        file_input(app, input, NULL);
        return;
    }
    if (tab->focus == DOCUMENT && !overridden && view == SHDI_CONTENT_NONE &&
        tab->document.text && vim_input(app, input)) return;
    if (tab->focus == DOCUMENT && !tab->songs && tab->playlist.count &&
        (view == SHDI_CONTENT_IMAGE || view == SHDI_CONTENT_VIDEO) &&
        (equal(input->combo, "n") || equal(input->combo, "p"))) {
        size_t previous = tab->playlist_at;
        size_t step = equal(input->combo, "n") ? 1 : tab->playlist.count - 1;
        tab->playlist_at = (previous + step) % tab->playlist.count;
        if (!open_playlist_item(app)) tab->playlist_at = previous;
        return;
    }
    if (tab->focus == DOCUMENT && view != SHDI_CONTENT_NONE) {
        if (view == SHDI_CONTENT_VIDEO && !equal(binding ? binding->action : NULL, "off")) {
            if (equal(input->name, "left") || equal(input->name, "right")) {
                unsigned modifiers = input->mods;
                int step = modifiers & MOD_CTRL ? (modifiers & MOD_ALT ? 300 : 60) : modifiers & MOD_SHIFT ? 3 : 10;
                char action[64];
                snprintf(action, sizeof action, "video-seek-%s-%d", equal(input->name, "left") ? "backward" : "forward", step);
                if (shdi_content_action(content, action)) return;
            }
            if (!input->mods && shdi_content_action(content, input->name)) return;
        }
        if (!input->mods && shdi_content_action(content, input->name)) {
            if (tab->songs && shdi_content_active_view(content) != SHDI_CONTENT_SONGS &&
                shdi_content_active_view(content) != SHDI_CONTENT_VIDEO) tab->songs = false;
            return;
        }
    }
    if (!overridden && binding && shdi_binding(&tab->config, input->combo, scope) && binding_run(app, binding, input)) return;
    if (equal(input->combo, "escape") && tab->expanded != NO_PANE) { tab->expanded = NO_PANE; return; }
    if (tab->focus == FILES) {
        file_input(app, input, NULL);
    } else if (tab->focus == TERMINAL) {
        if (tab->mode == INITIAL_MODE) {
            if (equal(input->name, "enter") && tab->initial[0]) {
                if (!strncmp(tab->initial, "cd ", 3)) {
                    char *dir = resolve_input(tab, tab->initial + 3);
                    if (dir) go(app, dir, false);
                    free(dir);
                } else {
                    char *argv[] = {"sh", "-c", tab->initial, NULL};
                    if (run_job(app, "Initial", argv, NULL, NULL)) {
                        app->initial_job = tab;
                        snprintf(tab->initial_output, sizeof tab->initial_output, "Running %s", tab->initial);
                    }
                }
                tab->initial[0] = '\0';
                tab->initial_end = 0;
            } else edit_field(tab->initial, sizeof tab->initial, &tab->initial_end, input);
        } else if (tab->mode == ETERNAL_MODE && !tab->eternal && equal(input->name, "enter")) terminal_start_eternal(app);
        else if (equal(input->combo, "shift/pageup") || equal(input->combo, "shift/pagedown")) {
            ShdiTerminal *terminal = tab_terminal(tab);
            if (terminal) shdi_terminal_scroll(terminal, equal(input->name, "pageup") ? app->shell_rows.h : -app->shell_rows.h);
        } else shell_input(tab_terminal(tab), input);
    } else if (view == SHDI_CONTENT_NONE) editor_input(app, input);
}

static void place_cursor(App *app, int x, int y, bool select)
{
    Tab *tab = active(app);
    Document *document = &tab->document;
    Rect area = app->editor_rows;
    if (!document->text || area.h <= 0) return;
    int column = bounded(x - area.x, 0, area.w);
    size_t line = document->top + (size_t)bounded(y - area.y, 0, area.h - 1);
    size_t start = document_line(document, line);
    size_t length = document_line_length(document, start);
    if (select && !tab->selection_active) tab->selection_start = document->cursor;
    tab->selection_active = select;
    document->cursor = start + document_offset(document->text + start, length, document->left + (size_t)column);
}

static const Hit *hit_at(const App *app, int x, int y)
{
    for (size_t i = app->hit_count; i > 0; i--)
        if (inside(app->hits[i - 1].area, x, y)) return &app->hits[i - 1];
    return NULL;
}

static void seek_at(App *app, int x)
{
    if (app->song_seek.w > 1) {
        int offset = bounded(x - app->song_seek.x, 0, app->song_seek.w - 1);
        shdi_content_seek(app->player, (double)offset / (app->song_seek.w - 1));
    }
}

static bool terminal_mouse_input(App *app, const Input *input, Pane pane, Rect area, ShdiTerminal *terminal)
{
    Tab *tab = active(app);
    if (!terminal || !inside(area, input->x, input->y)) return false;
    if (shdi_terminal_mouse(terminal)) {
        int button = input->button < 4 ? input->button : 64 + input->button - 4;
        if (input->motion) button |= 32;
        if (input->mods & MOD_SHIFT) button |= 4;
        if (input->mods & MOD_ALT) button |= 8;
        if (input->mods & MOD_CTRL) button |= 16;
        char sequence[64];
        int n = snprintf(sequence, sizeof sequence, "\033[<%d;%d;%d%c", button, input->x - area.x + 1,
                         input->y - area.y + 1, input->press ? 'M' : 'm');
        shdi_terminal_write(terminal, sequence, (size_t)n);
    } else if (input->button == 4 || input->button == 5)
        shdi_terminal_scroll(terminal, input->button == 4 ? 3 : -3);
    else if (!input->press) return false;
    if (input->press && tab->focus != pane) focus(app, pane);
    return true;
}

static bool shell_mouse(App *app, const Input *input)
{
    Tab *tab = active(app);
    for (size_t i = 0; i < 3; ++i)
        if (terminal_mouse_input(app, input, (Pane)i, app->program_rows[i], tab->programs[i])) return true;
    if (tab->programs[TERMINAL]) return false;
    return terminal_mouse_input(app, input, TERMINAL, app->shell_rows, tab_terminal(tab));
}

static void file_click(App *app, size_t index, const Input *input)
{
    Tab *tab = active(app);
    Browser *browser = &tab->browser;
    Entry *entry = browser_entry(browser, index);
    if (!entry) return;
    focus(app, FILES);
    if (input->button == 2) {
        browser->selection = index;
        run_action(app, "file-row-menu");
        return;
    }
    if (input->mods & MOD_CTRL) entry->selected = !equal(entry->name, "..") && !entry->selected;
    else if (input->mods & MOD_SHIFT) {
        size_t from = browser->selection < index ? browser->selection : index;
        size_t to = browser->selection > index ? browser->selection : index;
        for (size_t i = from; i <= to; i++) browser->entries[i].selected = !equal(browser->entries[i].name, "..");
    } else {
        for (size_t i = 0; i < browser->count; i++) browser->entries[i].selected = false;
        if (input->button == 1) {
            char *path = strdup(entry->path);
            if (path && add_tab(app, browser->cwd)) open_path(app, path, false, false);
            free(path);
        } else if (tab->last_click == (int)index && milliseconds() - tab->last_click_at <= 450) {
            char *path = strdup(entry->path);
            if (path) open_path(app, path, false, false);
            free(path);
            return;
        } else if (entry->directory && !entry->expanded) browser_expand(browser, index, true);
    }
    browser->selection = index;
    tab->last_click = (int)index;
    tab->last_click_at = milliseconds();
    if (!input->mods && input->button == 0) preview_file(app);
}

static void mouse(App *app, const Input *input)
{
    if (app->terminal_only) {
        shell_mouse(app, input);
        app->dirty = true;
        return;
    }
    Tab *tab = active(app);
    int x = input->x, y = input->y;
    const Hit *hit = hit_at(app, x, y);
    app->dirty = true;
    if (app->drag && (input->motion || !input->press)) {
        if (app->drag == 1) tab->files_width = bounded(x - app->files.x + 1, 18, app->view.cols - 28);
        else if (app->drag == 2) tab->terminal_height = bounded(app->view.rows - 1 - y, 5, app->view.rows - 10);
        else if (app->drag == 3) {
            if (hit && (equal(hit->action, "@tab") || equal(hit->action, "@close-tab"))) app->drag_target = hit->value;
            if (!input->press && hit && app->drag_target >= 0 && app->drag_tab >= 0)
                move_tab(app, (size_t)app->drag_tab, (size_t)app->drag_target);
        } else if (app->drag == 4) seek_at(app, x);
        else if (app->drag == 5 && input->motion) place_cursor(app, x, y, true);
        if (!input->press) {
            app->drag = 0;
            app->drag_tab = app->drag_target = -1;
        }
        return;
    }
    if (app->overlay == RENAME) {
        if (input->press && !input->motion && (!hit || !equal(hit->action, "@rename-field")))
            app->overlay = CLOSED;
        return;
    }
    if (app->overlay != CLOSED) {
        if (input->press && !input->motion && hit) {
            if (equal(hit->action, "@dismiss")) {
                if (app->overlay == WORKSPACE_PROMPT) tab->workspace_shell.open = false;
                app->overlay = CLOSED;
            }
            else if (equal(hit->action, "@submit")) overlay_accept(app, app->dialog_at);
            else if (equal(hit->action, "@choice")) overlay_accept(app, (size_t)hit->value);
        }
        return;
    }
    if (input->press && !input->motion) shdi_content_activity(tab->content, NULL);
    if (shell_mouse(app, input)) return;
    if ((input->button == 4 || input->button == 5) && input->press) {
        bool up = input->button == 4;
        if (inside(app->files, x, y)) move_file(app, up ? -3 : 3, false);
        else if (inside(app->media_rows, x, y) && shdi_content_active_view(active_content(app)) != SHDI_CONTENT_NONE)
            shdi_content_action(active_content(app), up ? "wheel-up" : "wheel-down");
        else if (inside(app->editor_rows, x, y)) {
            focus(app, DOCUMENT);
            document_move(&tab->document, up ? "pageup" : "pagedown", 3);
        }
        return;
    }
    if (!input->press || input->motion) return;
    if (!hit) {
        if (inside(app->main, x, y)) focus(app, DOCUMENT);
        else if (inside(app->files, x, y)) focus(app, FILES);
        else if (inside(app->term, x, y)) focus(app, TERMINAL);
        return;
    }
    const char *action = hit->action;
    if (equal(action, "@tab")) {
        if (input->button == 1) close_tab(app, (size_t)hit->value, false);
        else {
            switch_tab(app, (size_t)hit->value);
            app->drag = 3;
            app->drag_tab = app->drag_target = hit->value;
        }
    } else if (equal(action, "@close-tab")) close_tab(app, (size_t)hit->value, false);
    else if (equal(action, "@left-divider")) app->drag = 1;
    else if (equal(action, "@term-divider")) app->drag = 2;
    else if (equal(action, "@seek")) { app->drag = 4; seek_at(app, x); }
    else if (equal(action, "@file")) file_click(app, (size_t)hit->value, input);
    else if (equal(action, "@expand-file")) {
        Entry *entry = browser_entry(&tab->browser, (size_t)hit->value);
        if (entry) {
            tab->browser.selection = (size_t)hit->value;
            browser_expand(&tab->browser, (size_t)hit->value, !entry->expanded);
            focus(app, FILES);
        }
    } else if (equal(action, "@shell")) {
        if ((size_t)hit->value < tab->shell_count) {
            tab->shell = (size_t)hit->value;
            tab->mode = SHELL_MODE;
            focus(app, TERMINAL);
        }
    } else if (equal(action, "@close-shell")) close_shell(app, (size_t)hit->value);
    else if (equal(action, "@close-program") && hit->value >= FILES && hit->value < NO_PANE)
        close_program(tab, (Pane)hit->value);
    else if (equal(action, "@energy")) edition_set(app, hit->value);
    else if (equal(action, "@document")) {
        focus(app, DOCUMENT);
        place_cursor(app, x, y, input->mods & MOD_SHIFT);
        app->drag = 5;
    } else if (equal(action, "@media")) {
        focus(app, DOCUMENT);
        struct shdi_content *content = active_content(app);
        int row = y - app->media_rows.y, col = x - app->media_rows.x;
        const char *command = shdi_content_command_at(content, row, col);
        if (command) run_action(app, command);
        else shdi_content_click(content, row, col);
    } else if (action[0] != '@') run_action(app, action);
}

typedef struct {
    uint8_t buttons, mods;
    uint16_t vt;
    int16_t dx, dy, x, y;
    int32_t kind, clicks, margin;
    int16_t horizontal, wheel;
} GpmEvent;

static int console_mouse(int vt)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX, .sun_path = "/dev/gpmctl" };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct { uint16_t events, defaults, minimum, maximum; int32_t pid, vt; } request = {15, 0, 0, 65535, getpid(), vt};
    if (connect(fd, (struct sockaddr *)&address, sizeof address) == 0 &&
        send(fd, &request, sizeof request, MSG_NOSIGNAL) == sizeof request) return fd;
    close(fd);
    return -1;
}

static void console_event(App *app, ShdiRaster *raster, const GpmEvent *event, int vt)
{
    if (event->vt != vt) return;
    struct winsize size = {0};
    ioctl(STDIN_FILENO, TIOCGWINSZ, &size);
    Input input = { .mouse = true, .x = event->x - 1, .y = event->y - 1,
        .press = !(event->kind & 8), .motion = !event->wheel && !(event->kind & (4 | 8)),
        .mods = (event->mods & 1 ? MOD_SHIFT : 0) | (event->mods & 4 ? MOD_CTRL : 0) | (event->mods & 8 ? MOD_ALT : 0),
        .button = event->wheel ? (event->wheel > 0 ? 4 : 5) : event->buttons & 4 ? 0 : event->buttons & 2 ? 1 : 2 };
    if (raster) {
        int sensitivity = shdi_config_integer(&active(app)->config, "mouse_sensitivity", 200, 50, 400);
        shdi_raster_pointer(raster, size.ws_col, size.ws_row, event->x, event->y,
            event->dx, event->dy, sensitivity, &input.x, &input.y);
    }
    if (app->drag || !input.motion) mouse(app, &input);
}

static bool set_screen_size(App *app, ShdiRaster *raster)
{
    struct winsize size = {0};
    int cols = 100, rows = 30;
    if (raster) {
        shdi_raster_size(raster, &cols, &rows);
        shdi_raster_cell_size(raster, &app->view.cell_width, &app->view.cell_height);
    }
    else if (!ioctl(STDIN_FILENO, TIOCGWINSZ, &size) && size.ws_col && size.ws_row) {
        cols = size.ws_col;
        rows = size.ws_row;
    }
    if (!raster) {
        app->view.cell_width = size.ws_xpixel >= cols ? size.ws_xpixel / cols : 9;
        app->view.cell_height = size.ws_ypixel >= rows ? size.ws_ypixel / rows : 18;
    }
    return screen_size(&app->view, bounded(cols, 1, 512), bounded(rows, 1, 256));
}

static void text_fallback(App *app, ShdiRaster **raster)
{
    shdi_raster_close(*raster);
    *raster = NULL;
    app->view.raster = false;
    set_screen_size(app, NULL);
    app->dirty = app->view.redraw = true;
}

static size_t navigation_tab(const App *app, unsigned long id)
{
    size_t tab = 0;
    while (tab < app->count && app->tabs[tab]->navigation_id != id) ++tab;
    return tab;
}

static bool navigate_workspace(App *app, const NavigationRequest *request)
{
    size_t tab = navigation_tab(app, request->tab);
    if (tab == app->count) return false;
    size_t previous = app->current;
    app->current = tab;
    bool okay = false;
    if (request->action == 'p') okay = open_playlist(app, &request->paths, true);
    else {
        const char *path = request->paths.items[0];
        struct stat info;
        if (!stat(path, &info) && (S_ISDIR(info.st_mode) || S_ISREG(info.st_mode))) {
            open_path(app, path, false, false);
            okay = true;
        }
    }
    if (!okay) app->current = previous;
    app->dirty = true;
    return okay;
}

static void autosave_document(App *app, Tab *tab, int64_t now)
{
    Document *doc = &tab->document;
    if (!doc->modified || !doc->path || tab->autosave_conflict ||
        !shdi_config_bool(&tab->config, "autosave", false)) return;
    if (tab->autosave_revision != doc->revision || !tab->autosave_at) {
        tab->autosave_revision = doc->revision;
        tab->autosave_at = now + 750;
        return;
    }
    if (now < tab->autosave_at) return;
    tab->autosave_at = 0;
    if (!document_save(doc, doc->path, false)) {
        tab->autosave_conflict = true;
        app_notice(app, "Autosave paused for %s: %s", path_leaf(doc->path), strerror(errno));
    } else app->dirty = true;
}

static void realtime(App *app, ShdiRaster **display, int vt, const char *term)
{
    enum { HOST, RASTER, JOB, GPM, RECORD, LISTEN, PEER, MEDIA, TERMINALS };
    ShdiRaster *raster = *display;
    char pending[16384];
    size_t count = 0;
    int gpm = -1;
    int64_t retry_gpm = 0, last_cwd = 0, input_deadline = 0;
    unsigned char events[sizeof(GpmEvent) * 32];
    size_t event_bytes = 0;
    while (app->running && !exit_signal) {
        int64_t now = milliseconds();
        bool leased = app->navigation.leased;
        bool mouse_enabled = shdi_config_bool(&active(app)->config, "mouse", true);
        if (!vt && !leased && ansi_mouse != mouse_enabled) {
            ansi_mouse = mouse_enabled;
            fputs(mouse_enabled ? "\033[?1002h\033[?1006h" : "\033[?1002l\033[?1006l", stdout);
            fflush(stdout);
        }
        if (resized) {
            resized = 0;
            if (set_screen_size(app, raster)) app->view.redraw = app->dirty = true;
        }
        if (app->notice_until && now >= app->notice_until) {
            app->notice[0] = '\0';
            app->notice_until = 0;
            app->dirty = true;
        }
        if (gpm >= 0 && !mouse_enabled) {
            close(gpm);
            gpm = -1;
            if (raster && !shdi_raster_pointer_clear(raster)) text_fallback(app, &raster);
        }
        if (vt && mouse_enabled && !leased && gpm < 0 && now >= retry_gpm) {
            gpm = console_mouse(vt);
            retry_gpm = now + 1000;
            event_bytes = 0;
        }
        if (app->dirty && !leased) {
            app_draw(app);
            app->dirty = false;
            if (!raster) screen_present(&app->view);
            else if (!shdi_raster_present(raster, &app->view)) text_fallback(app, &raster);
        }
        if (app->recorder && !shdi_record_frame(app->recorder, &app->view)) stop_recording(app);
        struct pollfd fds[TERMINALS + TAB_LIMIT * (SHELL_LIMIT + 4)] = {
            [HOST] = { .fd = leased ? -1 : STDIN_FILENO, .events = POLLIN },
            [RASTER] = { .fd = raster && !leased ? shdi_raster_event_fd(raster) : -1, .events = POLLIN },
            [JOB] = { .fd = app->job_fd, .events = POLLIN },
            [GPM] = { .fd = leased ? -1 : gpm, .events = POLLIN },
            [RECORD] = { .fd = app->recorder ? shdi_record_fd(app->recorder) : -1, .events = POLLOUT },
            [LISTEN] = { .fd = app->navigation.peer < 0 ? app->navigation.server : -1, .events = POLLIN },
            [PEER] = { .fd = app->navigation.peer, .events = POLLIN },
            [MEDIA] = { .fd = shdi_content_frame_fd(active_content(app)), .events = POLLIN },
        };
        ShdiTerminal *terminals[TAB_LIMIT * (SHELL_LIMIT + 4)];
        size_t total = TERMINALS;
        for (size_t i = 0; i < app->count; i++) {
            Tab *tab = app->tabs[i];
            for (size_t j = 0; j < tab->shell_count + 4; j++) {
                ShdiTerminal *child = j < tab->shell_count ? tab->shells[j] :
                    j == tab->shell_count ? tab->eternal : tab->programs[j - tab->shell_count - 1];
                if (!child || shdi_terminal_fd(child) < 0) continue;
                terminals[total - TERMINALS] = child;
                fds[total++] = (struct pollfd){ .fd = shdi_terminal_fd(child),
                    .events = POLLIN | (shdi_terminal_wants_write(child) ? POLLOUT : 0) };
            }
        }
        int timeout = count ? bounded((int)(input_deadline - now), 0, 30) : 66;
        int ready = poll(fds, (nfds_t)total, timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (fds[RASTER].revents && raster) {
            if (shdi_raster_service(raster)) {
                set_screen_size(app, raster);
                app->dirty = true;
            } else text_fallback(app, &raster);
        }
        if (fds[HOST].revents & (POLLHUP | POLLERR)) break;
        for (size_t i = TERMINALS; i < total; i++) {
            ShdiTerminal *child = terminals[i - TERMINALS];
            if (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (shdi_terminal_read(child)) {
                    Tab *tab = active(app);
                    if (child == tab_terminal(tab) || child == tab->programs[0] ||
                        child == tab->programs[1] || child == tab->programs[2]) app->dirty = true;
                }
            }
            if (fds[i].revents & POLLOUT) shdi_terminal_flush(child);
        }
        if (fds[HOST].revents & POLLIN && count < sizeof pending) {
            ssize_t n = read(STDIN_FILENO, pending + count, sizeof pending - count);
            if (n > 0) {
                count += (size_t)n;
                input_deadline = milliseconds() + 30;
            }
        }
        size_t position = 0;
        while (position < count && app->running) {
            Input input;
            bool expired = milliseconds() >= input_deadline || count == sizeof pending;
            size_t length = input_decode(pending + position, count - position, expired, &input);
            if (!length) break;
            position += length;
            if (!input.mouse) keyboard(app, &input);
            else if (mouse_enabled) mouse(app, &input);
        }
        memmove(pending, pending + position, count - position);
        count -= position;
        if (fds[GPM].revents && gpm >= 0) {
            ssize_t n = recv(gpm, events + event_bytes, sizeof events - event_bytes, 0);
            if (n > 0) {
                event_bytes += (size_t)n;
                size_t at = 0;
                while (at + sizeof(GpmEvent) <= event_bytes) {
                    GpmEvent event;
                    memcpy(&event, events + at, sizeof event);
                    console_event(app, raster, &event, vt);
                    at += sizeof event;
                }
                memmove(events, events + at, event_bytes - at);
                event_bytes -= at;
                if (raster && !shdi_raster_pointer_present(raster)) text_fallback(app, &raster);
            } else if (!n || errno != EAGAIN) {
                close(gpm);
                gpm = -1;
                if (raster && !shdi_raster_pointer_clear(raster)) text_fallback(app, &raster);
            }
        }
        now = milliseconds();
        if (fds[LISTEN].revents & POLLIN) navigation_accept(&app->navigation, now);
        NavigationRequest request = {0};
        if (navigation_read(&app->navigation, &request, now)) {
            if (request.action == 'c') {
                if (vt && navigation_tab(app, request.tab) < app->count && (!raster || shdi_raster_suspend(raster))) {
                    stop_recording(app);
                    terminal_restore();
                    navigation_reply(&app->navigation, true, true);
                    leased = true;
                } else navigation_reply(&app->navigation, false, false);
            } else navigation_reply(&app->navigation, navigate_workspace(app, &request), false);
            strings_clear(&request.paths);
        }
        if (leased && !app->navigation.leased) {
            if (!terminal_enter(term, vt != 0, mouse_enabled)) break;
            if (raster && !shdi_raster_resume(raster)) text_fallback(app, &raster);
            else set_screen_size(app, raster);
            app->dirty = app->view.redraw = true;
        }
        service_job(app);
        if (shdi_content_tick(app->player)) app->dirty = true;
        Tab *tab = active(app);
        if (app->terminal_only) {
            int status = shdi_terminal_status(tab->programs[DOCUMENT]);
            if (status >= 0) {
                app->program_status = status;
                break;
            }
            continue;
        }
        bool playing = shdi_content_playing(tab->content);
        if (shdi_content_tick(tab->content)) {
            app->dirty = true;
            if (playing && !tab->songs && shdi_content_active_view(tab->content) == SHDI_CONTENT_VIDEO &&
                shdi_content_video_finished(tab->content) && tab->playlist_at + 1 < tab->playlist.count) {
                ++tab->playlist_at;
                if (!open_playlist_item(app)) --tab->playlist_at;
            }
        }
        for (size_t j = 0; j < app->count; ++j) {
            Tab *other = app->tabs[j];
            autosave_document(app, other, now);
            for (size_t k = 0; k < 3; ++k) {
                if (other->programs[k] && shdi_terminal_program_finished(other->programs[k])) {
                    close_program(other, (Pane)k);
                    if (other == tab) app->dirty = true;
                }
            }
        }
        if (now - last_cwd > 300) {
            last_cwd = now;
            const char *cwd = tab->mode == SHELL_MODE && tab_terminal(tab) ? shdi_terminal_cwd(tab_terminal(tab)) : NULL;
            if (cwd && tab->shell_sync && equal(cwd, tab->shell_sync)) {
                free(tab->shell_sync);
                tab->shell_sync = NULL;
            }
            if (cwd && !equal(cwd, tab->browser.cwd) && (!tab->shell_sync || now > tab->sync_until)) {
                free(tab->shell_sync);
                tab->shell_sync = NULL;
                go(app, cwd, true);
                app->dirty = true;
            }
        }
    }
    if (gpm >= 0) close(gpm);
    *display = raster;
}

static void app_close(App *app)
{
    if (app->recorder) stop_recording(app);
    for (size_t i = 0; i < app->count; i++) tab_close(app->tabs[i]);
    tab_close(app->recently_closed);
    shdi_content_free(app->player);
    if (app->job > 0) kill(-app->job, SIGTERM);
    if (app->job_fd >= 0) close(app->job_fd);
    if (app->job_directory_fd >= 0) close(app->job_directory_fd);
    free(app->job_start_directory);
    free(app->text_clipboard);
    strings_clear(&app->clipboard);
    strings_clear(&app->completions);
    location_history_clear(&app->locations);
    navigation_close(&app->navigation);
    screen_free(&app->view);
    free(app->font);
    free(app->root);
}

static void usage(FILE *file, const char *name)
{
    fprintf(file, "Usage: %s [--text | --drm] [PATH]\n"
          "       %s --snapshot WIDTHxHEIGHT [--ppm FILE] [PATH]\n"
          "       %s play -- FILE ...\n"
          "       %s terminal -- COMMAND ...\n"
          "       %s console -- COMMAND ...\n\n"
          "F1 opens Help. F10 quits.\n"
          "--rc FILE selects a shared Bash startup file.\n"
          "--prefix DIR selects the user prefix. --launcher opens the configured default directory.\n"
          "--font FILE and --font-size PIXELS select the pixel renderer font.\n"
          "--doctor checks workspace startup without opening a terminal.\n", name, name, name, name, name);
}

static char *launch_path(const char *name)
{
    const char *home = getenv("HOME");
    if (home && name[0] == '~' && (!name[1] || name[1] == '/'))
        return path_join(home, name[1] ? name + 2 : "");
    char *cwd = getcwd(NULL, 0);
    char *path = cwd ? path_join(cwd, name) : NULL;
    free(cwd);
    return path;
}

static bool launch_console(const char *name, char *const argv[])
{
    if (navigation_address()) {
        int display[2];
        int lease = navigation_send('c', NULL, display);
        if (lease < 0) {
            fprintf(stderr, "%s: the workspace could not lend the console: %s\n", name, strerror(errno));
            return false;
        }
        bool attached = dup2(display[0], STDIN_FILENO) >= 0 && dup2(display[1], STDOUT_FILENO) >= 0 &&
            dup2(display[1], STDERR_FILENO) >= 0 && fcntl(lease, F_SETFD, 0) == 0;
        close(display[0]);
        close(display[1]);
        if (!attached) { close(lease); return false; }
        unsetenv("YHWH_TTY_SOCKET");
        if (shdi_console_number(STDIN_FILENO)) setenv("TERM", "linux", 1);
    }
    execvp(argv[0], argv);
    fprintf(stderr, "%s: %s: %s\n", name, argv[0], strerror(errno));
    return false;
}

static int start_fbterm(App *app, int pixels, const char *path)
{
    char size[32];
    snprintf(size, sizeof size, "--font-size=%d", pixels ? pixels : 16);
    const char *launcher = getenv("YHWH_TERMINAL_LAUNCHER");
    if (!launcher || !*launcher) launcher = app->shaddai ? "yhwh-shaddai" : "yhwh-shdi";
    char *argv[] = {"fbterm", "--font-names=monospace", size, "--", (char *)launcher, "--text", "--", (char *)path, NULL};
    execvp(argv[0], argv);
    fprintf(stderr, "fbterm: %s\n", strerror(errno));
    return 1;
}

int main(int argc, char **argv)
{
    if (!setlocale(LC_CTYPE, "") || MB_CUR_MAX < 2) setlocale(LC_CTYPE, "C.UTF-8");
    bool shaddai = argc > 1 && (equal(argv[1], "--client=shaddai") || equal(argv[1], "--client=baal"));
    const char *name = shaddai ? "yhwh-shaddai" : "yhwh-shdi";
    int first = argc > 1 && !strncmp(argv[1], "--client=", 9) ? 2 : 1;
    if (first + 2 < argc && equal(argv[first], "console") && equal(argv[first + 1], "--"))
        return launch_console(name, argv + first + 2) ? 0 : 1;
    char **command = NULL;
    if (first + 2 < argc && equal(argv[first], "terminal") && equal(argv[first + 1], "--")) {
        command = argv + first + 2;
        first = argc;
    }
    const char *font = NULL, *ppm = NULL;
    bool drm = false, text = false, smooth = false, launcher = false, doctor = false, literal = false, custom = false;
    bool play = first < argc && equal(argv[first], "play");
    if (play) ++first;
    int cols = 0, rows = 0, pixels = 0;
    Strings paths = {0};
    App app = { .edition = 2, .running = true, .dirty = true, .drag_tab = -1, .drag_target = -1,
                .shaddai = shaddai, .job_fd = -1, .job_directory_fd = -1,
                .terminal_only = command != NULL, .program_status = 1,
                .navigation = {.server = -1, .peer = -1} };
    int status = 1;
    ShdiRaster *raster = NULL;
    char *default_path = NULL;
    for (int i = first; i < argc; i++) {
        if (!literal && equal(argv[i], "--")) { literal = true; continue; }
        if (literal || argv[i][0] != '-') {
            char *absolute = launch_path(argv[i]);
            bool added = absolute && strings_add(&paths, absolute);
            free(absolute);
            if (!added) goto done;
            continue;
        }
        if (equal(argv[i], "--help") || equal(argv[i], "-h")) {
            usage(stdout, name);
            status = 0;
            goto done;
        }
        if (equal(argv[i], "--version")) {
            printf("%s 0.2.0\n", name);
            status = 0;
            goto done;
        }
        if (equal(argv[i], "--text")) text = true;
        else if (equal(argv[i], "--drm")) drm = true;
        else if (equal(argv[i], "--smooth")) smooth = true;
        else if (equal(argv[i], "--launcher")) launcher = true;
        else if (equal(argv[i], "--doctor")) doctor = true;
        else if (equal(argv[i], "--play")) play = true;
        else if (equal(argv[i], "--snapshot") && i + 1 < argc) {
            char extra;
            if (sscanf(argv[++i], "%dx%d%c", &cols, &rows, &extra) != 2 || cols < 20 || rows < 10 || cols > 512 || rows > 256) {
                fprintf(stderr, "%s: expected a snapshot size between 20x10 and 512x256\n", name);
                goto invalid;
            }
        } else if (equal(argv[i], "--font") && i + 1 < argc) font = argv[++i];
        else if (equal(argv[i], "--font-size") && i + 1 < argc) {
            char extra;
            if (sscanf(argv[++i], "%d%c", &pixels, &extra) != 1 || pixels < 6 || pixels > 96) goto invalid;
        } else if (equal(argv[i], "--ppm") && i + 1 < argc) ppm = argv[++i];
        else if ((equal(argv[i], "--prefix") || equal(argv[i], "--rc")) && i + 1 < argc) {
            custom = true;
            const char *setting = equal(argv[i], "--prefix") ? "YHWH_USER_PREFIX" : "YHWH_RC";
            char *absolute = launch_path(argv[++i]);
            bool set = absolute && !setenv(setting, absolute, 1);
            free(absolute);
            if (!set) goto done;
        } else goto invalid;
    }
    if ((drm && (text || smooth || cols)) || (ppm && !cols) || (smooth && cols) ||
        (play ? !paths.count : paths.count > 1)) goto invalid;

    if (paths.count && navigation_address() && !doctor && !cols && !drm && !smooth && !text && !custom) {
        int request = navigation_send(play ? 'p' : 'o', &paths, NULL);
        if (request >= 0) { close(request); status = 0; }
        else fprintf(stderr, "%s: could not send path to the workspace: %s\n", name, strerror(errno));
        goto done;
    }
    app.snapshot = cols != 0 || doctor;
    if (play && !app.snapshot && !isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) {
        int tty = open("/dev/tty", O_RDONLY);
        if (tty >= 0) {
            if (tty != STDIN_FILENO) { dup2(tty, STDIN_FILENO); close(tty); }
        }
    }
    if (!app.snapshot && (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))) {
        fprintf(stderr, "%s: an interactive terminal is required. Use --snapshot for a preview.\n", name);
        goto done;
    }
    const char *root = getenv("YHWH_RUNTIME_ROOT");
    if (!root) root = getenv("YHWH_HOME");
    app.root = root ? realpath(root, NULL) : getcwd(NULL, 0);
    const char *absolute = paths.count ? paths.items[0] : NULL;
    if (!absolute) {
        if (launcher && app.root) {
            struct ShdiConfig config = {0};
            const char *home = getenv("HOME");
            if (shdi_config_load(&config, app.root, home && *home ? home : "/")) {
                const char *setting = shdi_config_value(&config, "default_directory");
                if (setting && *setting)
                    default_path = setting[0] == '~' ? launch_path(setting) : path_join(home ? home : "/", setting);
                shdi_config_free(&config);
            }
            if (!default_path && home) default_path = strdup(home);
        }
        if (!default_path) default_path = getcwd(NULL, 0);
        absolute = default_path;
    }
    struct stat info;
    if (!absolute || stat(absolute, &info) || (!S_ISDIR(info.st_mode) && !S_ISREG(info.st_mode))) {
        fprintf(stderr, "%s: cannot open %s\n", name, absolute ? absolute : "the workspace directory");
        goto done;
    }
    bool directory = S_ISDIR(info.st_mode);
    char *cwd = directory ? strdup(absolute) : path_parent(absolute);
    if (!app.root || !cwd || !(app.player = shdi_content_new(app.root)) || !add_tab(&app, cwd)) {
        fprintf(stderr, "%s: workspace initialization failed\n", name);
        free(cwd);
        goto done;
    }
    free(cwd);
    struct ShdiConfig *config = &active(&app)->config;
    shdi_content_music_only(app.player);
    const char *theme = shdi_config_value(config, "theme");
    app.light = equal(theme, "light");
    for (int i = 0; i < 5; i++) if (equal(theme, edition_ids[i])) edition_set(&app, i);
    if (doctor) {
        printf("%s: workspace ready (%s)\n", name, absolute);
        status = 0;
        goto done;
    }
    if (!font) font = shdi_config_value(config, "terminal_font");
    if (!pixels) pixels = shdi_config_integer(config, "terminal_font_size", 0, 6, 96);
    app.font = font ? strdup(font) : NULL;
    if (font && !app.font) goto done;

    const char *term = getenv("TERM");
    int vt = app.snapshot ? 0 : shdi_console_number(STDIN_FILENO);
    if (smooth) {
        if (!vt) {
            fprintf(stderr, "%s: --smooth requires a numbered Linux console\n", name);
            goto done;
        }
        status = start_fbterm(&app, pixels, absolute);
        goto done;
    }
    app.view.linux_colors = vt || equal(term, "linux");
    if (app.view.linux_colors) screen_console_palette(&app.view, STDOUT_FILENO);
    shdi_raster_set_shaddai(shaddai);
    const char *card = shdi_config_value(config, "drm_card");
    if (ppm) raster = shdi_raster_snapshot(font, pixels, cols, rows);
    else if (drm || (vt && !text)) raster = shdi_raster_drm(card, font, pixels);
    app.view.raster = raster != NULL;
    app.view.kitty = !raster && !app.snapshot && !vt && !text && screen_kitty_graphics();
    if (command && !app.view.raster && !app.view.kitty) {
        status = 125;
        goto done;
    }
    if (raster && !shaddai && !shdi_config_value(config, "sidebar_width")) active(&app)->files_width = 26;
    if ((ppm || drm) && !raster) {
        fprintf(stderr, "%s: pixel display unavailable: %s\n", name, strerror(errno));
        goto done;
    }
    if (app.snapshot && raster)
        shdi_raster_cell_size(raster, &app.view.cell_width, &app.view.cell_height);
    if (app.snapshot ? !screen_size(&app.view, cols, rows) : !set_screen_size(&app, raster)) goto done;
    if (play && !open_playlist(&app, &paths, false)) {
        fprintf(stderr, "%s: %s\n", name, app.notice);
        goto done;
    }
    if (!play && !directory) open_path(&app, absolute, false, false);
    if (app.snapshot) {
        app_draw(&app);
        if (ppm) {
            FILE *file = fopen(ppm, "wb");
            if (file) {
                status = !shdi_raster_present(raster, &app.view) || !shdi_raster_write_ppm(raster, file);
                if (fclose(file)) status = 1;
            }
        } else { screen_dump(&app.view); status = 0; }
        goto done;
    }

    if (!navigation_start(&app.navigation)) app_notice(&app, "Workspace shell navigation is unavailable");
    unsetenv("YHWH_TTY_SOCKET");
    unsetenv("YHWH_TAB");
    atexit(terminal_restore);
    struct sigaction signals = { .sa_handler = signal_event };
    sigemptyset(&signals.sa_mask);
    sigaction(SIGWINCH, &signals, NULL);
    sigaction(SIGINT, &signals, NULL);
    sigaction(SIGTERM, &signals, NULL);
    sigaction(SIGHUP, &signals, NULL);
    if (!terminal_enter(term, vt != 0, shdi_config_bool(config, "mouse", true))) {
        perror(name);
        goto done;
    }
    if (command) {
        active(&app)->focus = DOCUMENT;
        shell_navigation(&app, active(&app));
        active(&app)->programs[DOCUMENT] = shdi_terminal_open_program(active(&app)->browser.cwd,
            command, terminal_size(&app, app.view.rows, app.view.cols));
        if (!active(&app)->programs[DOCUMENT]) {
            perror(name);
            goto done;
        }
    } else if (active(&app)->terminal) open_shell(&app, active(&app), NULL);
    realtime(&app, &raster, vt, term);
    status = exit_signal ? 128 + exit_signal : command ? app.program_status : 0;
    goto done;

invalid:
    usage(stderr, name);
    status = 2;
done:
    screen_clear_bitmaps(&app.view);
    shdi_raster_close(raster);
    terminal_restore();
    app_close(&app);
    free(default_path);
    strings_clear(&paths);
    return status;
}
