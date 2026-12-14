#define _XOPEN_SOURCE 700
#include "shdi.h"
#include "backdrop.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static int bound(int value, int lower, int upper) { return min(max(value, lower), upper); }
static int right(Rect rect) { return rect.x + rect.w; }
static int bottom(Rect rect) { return rect.y + rect.h; }

static Palette theme_palette(const App *app)
{
    /* Workspace chrome from etc/default/style.css and the Files Everforest surface. */
    static const Palette dark = {
        .bg = 0x1b1b20, .panel = 0x202026, .rail = 0x131317, .line = 0x303037,
        .text = 0xe2e1e8, .muted = 0x93919f, .faint = 0x64626e,
        .accent = 0xb7a1ef, .selected = 0x332b45, .gold = 0xd1b884,
        .file_bg = 0x272f34, .file_text = 0xd3c6aa, .file_muted = 0x9aa79d,
        .file_accent = 0x79b78e, .file_selected = 0x404d44, .file_line = 0x4a555b,
    };
    static const Palette day = {
        .bg = 0xf6f3f8, .panel = 0xf0ecf2, .rail = 0xeae5ee, .line = 0xd8d1dc,
        .text = 0x302b38, .muted = 0x625b6c, .faint = 0x726b7d,
        .accent = 0x634b9b, .selected = 0xe5dbee, .gold = 0x785720,
        .file_bg = 0xf6f1dd, .file_text = 0x4c5a62, .file_muted = 0x616d62,
        .file_accent = 0x356653, .file_selected = 0xece8bc, .file_line = 0xd7d4c0,
    };
    static const Palette console = {
        .bg = 0x0b1726, .panel = 0x142d3d, .rail = 0x081320, .line = 0x315061,
        .text = 0xd8e8f2, .muted = 0x9bb6c9, .faint = 0x84a3b9,
        .accent = 0x7ce8e0, .selected = 0x205a65, .gold = 0xffb49a,
        .file_bg = 0x102432, .file_text = 0xd8e8f2, .file_muted = 0x9bb6c9,
        .file_accent = 0x9ad9ed, .file_selected = 0x613b48, .file_line = 0x315061,
    };
    static const Palette console_light = {
        .bg = 0xfcf9ff, .panel = 0xe6def0, .rail = 0xf6f2fa, .line = 0xa398b0,
        .text = 0x262133, .muted = 0x675b74, .faint = 0x796d86,
        .accent = 0x5b3882, .selected = 0xdaceed, .gold = 0x663624,
        .file_bg = 0xf0ebf7, .file_text = 0x262133, .file_muted = 0x675b74,
        .file_accent = 0x23548a, .file_selected = 0xd1bde9, .file_line = 0xa398b0,
    };
    if (app->shaddai) return app->light ? console_light : console;
    return app->light ? day : dark;
}

static uint32_t sidebar(const App *app)
{
    return app->shaddai ? app->colors.file_bg : app->light ? 0xedebf0 : 0x17171c;
}

static uint32_t paper(const App *app)
{
    return app->shaddai ? app->colors.bg : app->light ? 0xfdf6e3 : 0x2f383e;
}

static Ink ink(uint32_t fg, uint32_t bg, unsigned attributes)
{
    return (Ink){ .fg = fg, .bg = bg, .attrs = attributes };
}

static void hit(App *app, Rect area, const char *action, int value)
{
    if (action && area.w > 0 && area.h > 0 && app->hit_count < HIT_LIMIT)
        app->hits[app->hit_count++] = (Hit){area, action, value};
}

static int draw(App *app, int x, int y, int width, const char *label, Ink style)
{
    return width > 0 ? screen_text(&app->view, x, y, width, label, style) : 0;
}

static int ellipsis(App *app, int x, int y, int width, const char *label, Ink style)
{
    if (width <= 0) return 0;
    if (screen_width(label) <= width) return draw(app, x, y, width, label, style);
    if (width == 1) return draw(app, x, y, 1, "…", style);

    char text[PATH_MAX];
    size_t span = document_offset(label, strlen(label), (size_t)width - 1);
    if (span >= sizeof(text)) {
        span = sizeof(text) - 1;
        while (span && ((unsigned char)label[span] & 0xc0) == 0x80) --span;
    }
    memcpy(text, label, span);
    text[span] = 0;
    int painted = draw(app, x, y, width - 1, text, style);
    return painted + draw(app, x + painted, y, 1, "…", style);
}

static void centered(App *app, Rect area, const char *label, Ink style)
{
    int size = min(area.w, screen_width(label));
    draw(app, area.x + (area.w - size) / 2, area.y + (area.h - 1) / 2, size, label, style);
}

static int button(App *app, int x, int y, int width, const char *label, Ink style,
                  const char *action, int value)
{
    if (width <= 0) return 0;
    Rect area = {x, y, width, 1};
    screen_fill(&app->view, area, style);
    centered(app, area, label, style);
    hit(app, area, action, value);
    return width;
}

static int from_right(App *app, int right_edge, int left_edge, int y, const char *label,
                      Ink style, const char *action)
{
    int width = screen_width(label) + 2;
    if (right_edge - width < left_edge) return right_edge;
    button(app, right_edge - width, y, width, label, style, action, 0);
    return right_edge - width;
}

static int from_left(App *app, int left_edge, int right_edge, int y, const char *label,
                     Ink style, const char *action)
{
    int width = screen_width(label) + 2;
    if (left_edge + width > right_edge) return left_edge;
    return left_edge + button(app, left_edge, y, width, label, style, action, 0);
}

static void rule(App *app, Rect rect, wchar_t glyph, Ink style)
{
    wchar_t text[] = {glyph, 0};
    for (int y = rect.y; y < bottom(rect); ++y)
        for (int x = rect.x; x < right(rect); ++x)
            screen_cell(&app->view, x, y, text, 1, style);
}

static const char *display_path(const char *path, char buffer[PATH_MAX])
{
    if (!path) return "";
    return path_label(path, buffer, PATH_MAX);
}

static const char *compact_path(const char *path, int width, char buffer[PATH_MAX])
{
    const char *label = display_path(path, buffer);
    width = min(30, width);
    if (width > 1 && screen_width(label) > width) {
        const char *leaf = path_leaf(path);
        if (*leaf) {
            const char *home = strncmp(label, "~/", 2) == 0 ? "~/" : "";
            snprintf(buffer, PATH_MAX, "%s…/%s", home, leaf);
            label = buffer;
        }
    }
    return label;
}

static int file_toolbar_height(const App *app)
{
    Rect files = app->files;
    return min(app->shaddai ? 2 : 3, files.h);
}

static int title_height(const App *app)
{
    if (app->shaddai || app->view.rows <= 12) return 1;
    return app->view.raster ? 2 : 3;
}
static int tabs_height(const App *app) { return !app->shaddai && app->view.rows > 12 ? 2 : 1; }
static int footer_height(const App *app) { return !app->shaddai && app->view.raster && app->view.rows > 12 ? 2 : 1; }

static Rect program_area(Rect pane, int header)
{
    return (Rect){pane.x + 1, pane.y + header, max(0, pane.w - 2), max(0, pane.h - header)};
}

static Pane upper_pane(const Tab *tab)
{
    for (size_t i = 0; i < sizeof tab->recent / sizeof *tab->recent; ++i)
        if (tab->recent[i] == FILES || tab->recent[i] == DOCUMENT) return tab->recent[i];
    return DOCUMENT;
}

void app_layout(App *app)
{
    Tab *tab = active(app);
    int cols = app->view.cols, rows = app->view.rows;
    memset(app->program_rows, 0, sizeof app->program_rows);
    app->file_places = app->file_preview = (Rect){0};
    if (shdi_content_fullscreen(active_content(app))) {
        app->main = app->media_rows = (Rect){0, 0, cols, rows};
        app->rail = app->files = app->term = app->file_rows = app->editor_rows = app->shell_rows = (Rect){0};
        app->song_seek = (Rect){0};
        return;
    }
    const int top = title_height(app) + tabs_height(app);
    const int height = max(0, rows - top - footer_height(app));
    const int rail = app->shaddai ? 0 : min(app->view.raster ? 4 : 5, max(0, cols / 4));
    app->rail = (Rect){0, top, rail, height};
    int left = rail, width = cols - rail;

    bool files_full = tab->expanded == FILES;
    bool terminal_full = tab->expanded == TERMINAL;
    bool show_files = (tab->files || files_full) && tab->expanded != DOCUMENT;
    bool show_terminal = (tab->terminal || terminal_full) && tab->expanded != DOCUMENT && !files_full;
    if (app->shaddai) {
        if (tab->expanded == NO_PANE) {
            if (rows < 15 && show_terminal) {
                show_terminal = tab->focus == TERMINAL;
                terminal_full = show_terminal;
                if (terminal_full) show_files = false;
            }
            if (cols < 56 && show_files) {
                Pane upper = tab->focus == TERMINAL ? upper_pane(tab) : tab->focus;
                files_full = upper == FILES && tab->focus != TERMINAL;
                terminal_full = upper == FILES && show_terminal && tab->focus == TERMINAL;
                show_files = files_full;
                if (files_full) show_terminal = false;
            }
        }
        if (cols < 56 && terminal_full) show_files = false;
    }

    app->files = (Rect){0};
    if (show_files && width > 0) {
        int preferred = tab->files_width > 0 ? tab->files_width : 30;
        int minimum = min(width, min(20, max(6, width / 3)));
        int room_for_main = app->shaddai ? 30 : 14;
        int left_width = files_full ? width : bound(preferred, minimum, max(minimum, width - room_for_main));
        app->files = (Rect){left, top, left_width, height};
        left += left_width;
        width -= left_width;
    }

    int terminal_height = 0;
    if (show_terminal && width > 0 && (height >= 3 || (app->shaddai && terminal_full))) {
        int preferred = tab->terminal_height > 0 ? tab->terminal_height : 13;
        terminal_height = terminal_full ? height : bound(preferred, 3, max(3, height - 3));
    }
    app->term = (Rect){left, top + height - terminal_height, width, terminal_height};
    app->main = (Rect){left, top, width, height - terminal_height};
    const int file_header = file_toolbar_height(app);
    const int file_footer = 1;
    app->file_rows = (Rect){
        app->files.x + 1, app->files.y + file_header, max(0, app->files.w - 2),
        max(0, app->files.h - file_header - file_footer),
    };
    if (app->shaddai && files_full && app->file_rows.w >= 64) {
        Rect *list = &app->file_rows;
        if (app->file_rows.w >= 94) {
            app->file_places = (Rect){list->x, list->y, 18, list->h};
            list->x += app->file_places.w + 1;
            list->w -= app->file_places.w + 1;
        }
        int list_width = min(list->w - 24, max(28, cols * 2 / 5));
        app->file_preview = (Rect){list->x + list_width + 1, list->y, list->w - list_width - 1, list->h};
        list->w = list_width;
    }

    const int document_pad = app->shaddai ? 1 : max(1, (app->main.w - 88) / 2);
    const int document_header = app->shaddai || app->main.h < 6 ? 1 : 3;
    const int number_width = tab->document.view == READING ? 0 : min(app->shaddai ? 4 : 6, app->main.w / 4);
    app->editor_rows = (Rect){
        app->main.x + document_pad + number_width, app->main.y + document_header,
        max(0, app->main.w - document_pad * 2 - number_width), max(0, app->main.h - document_header),
    };

    app->media_rows = app->main;
    enum shdi_content_view view = shdi_content_active_view(active_content(app));
    if (!app->shaddai && !tab->document.path && (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE)
            && app->media_rows.h >= 5) {
        int toolbar = app->view.raster ? 2 : 1;
        app->media_rows.y += toolbar;
        app->media_rows.h -= toolbar;
    }

    const int shell_header = app->shaddai ? (tab->mode == SHELL_MODE && app->term.h >= 3 ? 2 : 1)
        : app->term.h < 5 ? 2 : tab->mode == SHELL_MODE ? 3 : 2;
    const int shell_footer = tab->mode == ETERNAL_MODE && app->term.h > 4;
    app->shell_rows = (Rect){
        app->term.x + 1, app->term.y + shell_header, max(0, app->term.w - 2),
        max(0, app->term.h - shell_header - shell_footer),
    };
    if (tab->programs[FILES]) app->program_rows[FILES] = program_area(app->files, 1);
    if (tab->programs[DOCUMENT]) app->program_rows[DOCUMENT] = program_area(app->main, 2);
    if (tab->programs[TERMINAL]) app->program_rows[TERMINAL] = program_area(app->term, app->shaddai ? 2 : 3);
}

static void title(App *app)
{
    Palette *p = &app->colors;
    int columns = app->view.cols, height = title_height(app), y = (height - 1) / 2;
    Ink base = ink(p->muted, p->rail, 0), emphasis = ink(p->accent, p->rail, INK_BOLD);
    screen_fill(&app->view, (Rect){0, 0, columns, height}, base);
    if (height > 1)
        rule(app, (Rect){0, height - 1, columns, 1}, L'─', ink(p->line, p->rail, 0));

    const char *brand = app->view.raster && columns >= 65 ? "⟦ 山三 YHWH" : "▰ YHWH";
    int left = 1 + button(app, 1, y, min(14, columns / 3), brand, ink(p->text, p->rail, INK_BOLD),
                          "about", 0);
    const char *developer = app->developer ? "☑ ιχ" : "☐ χρ";
    int end = columns - 1;
    end = from_right(app, end, left, y, developer, app->developer ? emphasis : base, "developer-mode");
    end = from_right(app, end, left, y, "◉", base, "profiles");
    end = from_right(app, end, left, y, "⌨", base, "help");
    unsigned unread = shdi_content_unread(active(app)->content);
    char inbox[32];
    if (unread) snprintf(inbox, sizeof(inbox), "Inbox %u", unread);
    else strcpy(inbox, "Inbox");
    end = from_right(app, end, left, y, inbox, base, "inbox");
    end = from_right(app, end, left, y, "曰", emphasis, "upgrade");
    end = from_right(app, end, left, y, edition_names[app->edition], emphasis, "modes");

    bool singing = shdi_content_playing(app->player);
    int meter = min(25, max(5, columns / 7));
    if (end - left >= meter + 14) {
        end -= meter + 1;
        int steps = 4;
        int marker = bound(app->edition, 0, steps - 1) * (meter - 1) / (steps - 1);
        for (int offset = 0; offset < meter; ++offset) {
            wchar_t symbol[] = { offset == marker ? L'●' : L'━', 0 };
            Ink color = offset <= marker ? emphasis : ink(p->line, p->rail, 0);
            screen_cell(&app->view, end + offset, y, symbol, 1, color);
            hit(app, (Rect){end + offset, y, 1, 1}, "@energy",
                (offset * (steps - 1) + (meter - 1) / 2) / (meter - 1));
        }
        end = from_right(app, end, left, y, "YHWH-ness", base, "modes");
    }
    end = from_right(app, end, left, y, "♫", base, "yhwh-songs");
    end = from_right(app, end, left, y, singing && !shdi_content_paused(app->player) ? "Ⅱ" : "▶",
                     emphasis, "play-mode-song");
    app->song_seek = (Rect){0};
    if (singing && end - left >= 16) {
        end = from_right(app, end, left + 13, y, "▸", base, "open-song-video");
        int span = min(18, end - left - 8);
        end -= span;
        app->song_seek = (Rect){end, y, span, 1};
        int position = bound((int)(shdi_content_progress(app->player) * (span - 1) + 0.5), 0, span - 1);
        for (int offset = 0; offset < span; ++offset) {
            wchar_t symbol[] = {offset == position ? L'●' : L'─', 0};
            screen_cell(&app->view, end + offset, y, symbol, 1, offset <= position ? emphasis : base);
        }
        hit(app, app->song_seek, "@seek", 0);
        end = from_right(app, end, left, y, "⟳", base, "repeat-mode-song");
    }
    if (app->edition != 0)
        ellipsis(app, left + 1, y, end - left - 2, "Toward a pro-human AI apocalypse.", ink(p->faint, p->rail, 0));
}

static void shaddai_title(App *app)
{
    static const struct {
        const char *name, *short_name, *action;
        Pane pane;
    } panes[] = {
        {"Files", "1", "focus-files", FILES}, {"Terminal", "2", "focus-terminal", TERMINAL},
        {"Main", "3", "focus-editor", DOCUMENT},
    };
    const Tab *tab = active(app);
    const Palette *p = &app->colors;
    const int cols = app->view.cols;
    Ink plain = ink(p->muted, p->panel, 0), dim = ink(p->faint, p->panel, 0);
    Ink heading = ink(p->accent, p->panel, INK_BOLD), selected = ink(p->text, p->selected, INK_BOLD);
    screen_fill(&app->view, (Rect){0, 0, cols, 1}, plain);
    int x = from_left(app, 0, cols, 0, "Shaddai", heading, "about");
    int edge = cols;
    if (cols >= 56)
        edge = from_right(app, cols, 40, 0, app->developer ? "[x] ιχ" : "[ ] χρ", plain, "developer-mode");
    x = from_left(app, x, edge, 0, cols >= 56 ? "F1 Help" : "Help", plain, "help");
    x = from_left(app, x, edge, 0, cols >= 70 ? "Alt+P Commands" : cols >= 56 ? "Commands" : "Cmd",
                  plain, "palette");
    const size_t focused = tab->focus == FILES ? 0 : tab->focus == TERMINAL ? 1 : 2;
    const char *compact_focus = focused == 1 && cols < 44 ? "Term" : panes[focused].name;
    /* Keep Quit and all three pane controls in the compact header before adding Video. */
    const int video_space = cols >= 56 ? 13 : 21 + screen_width(compact_focus);
    if (edge - x >= video_space) x = from_left(app, x, edge, 0, "Video", plain, "video-help");
    x = from_left(app, x, edge, 0, "Quit", plain, "quit");
    for (size_t i = 0; i < sizeof panes / sizeof *panes; ++i) {
        const size_t index = cols >= 56 ? i : i == 0 ? focused : i <= focused ? i - 1 : i;
        bool active_pane = index == focused;
        bool visible_pane = panes[index].pane == FILES ? app->files.w > 0 :
            panes[index].pane == TERMINAL ? app->term.h > 0 : app->main.h > 0;
        const char *label = cols >= 56 ? panes[index].name : active_pane ? compact_focus : panes[index].short_name;
        x = from_left(app, x, edge, 0, label, active_pane ? selected : visible_pane ? plain : dim, panes[index].action);
    }
    bool playing = shdi_content_playing(app->player) && !shdi_content_paused(app->player);
    x = from_left(app, x, edge, 0, playing ? "Ⅱ" : "▶", heading, "play-mode-song");
    x = from_left(app, x, edge, 0, "▾", dim, "yhwh-songs");
    app->song_seek = (Rect){0};
    x = from_left(app, x, edge, 0, "Run", plain, "run-command");
    x = from_left(app, x, edge, 0, "sh", plain, "workspace-shell");
    x = from_left(app, x, edge, 0, "Settings", plain, "settings");
    unsigned unread = shdi_content_unread(active(app)->content);
    char inbox[32] = "Inbox";
    if (unread) snprintf(inbox, sizeof inbox, "Inbox %u", unread);
    x = from_left(app, x, edge, 0, inbox, plain, "inbox");
    from_left(app, x, edge, 0, "Need Some Help?", dim, "higher-help");
}

static const char *tab_caption(const App *app, const Tab *tab)
{
    if (tab->songs) return "YHWH songs";
    if (shdi_content_active_view(tab->content) == SHDI_CONTENT_INBOX) return "Inbox";
    if (tab->document.path) return path_leaf(tab->document.path);
    if (app->shaddai) return "Untitled";
    if (tab->browser.cwd && strcmp(tab->browser.cwd, "/") == 0) return "/";
    return tab->browser.cwd ? path_leaf(tab->browser.cwd) : "Welcome";
}

static void tabs(App *app)
{
    Palette *p = &app->colors;
    int y = title_height(app), height = tabs_height(app), columns = app->view.cols;
    int left = !app->shaddai && app->view.raster ? max(5, app->rail.w) : app->rail.w;
    uint32_t surface = sidebar(app);
    Ink shell = ink(p->muted, surface, 0);
    screen_fill(&app->view, (Rect){0, y, columns, height}, shell);
    if (height > 1)
        rule(app, (Rect){0, y + 1, columns, 1}, L'─', ink(p->line, surface, 0));
    int edge = columns;
    if (columns - left >= 28) {
        Ink inactive = ink(p->faint, surface, 0);
        edge = from_right(app, edge, left + 13, y, "/lib", shell, "palette");
        bool redo = app->locations.cursor < app->locations.count;
        bool undo = app->locations.cursor > 0;
        edge = from_right(app, edge, left + 13, y, "↷", redo ? shell : inactive, redo ? "redo-interface" : NULL);
        edge = from_right(app, edge, left + 13, y, "↶", undo ? shell : inactive, undo ? "undo-interface" : NULL);
    }
    int remaining = edge - left;
    if (remaining < 7) return;
    const int width = bound((remaining - 8) / (int)max(1, (int)app->count), 13, app->shaddai ? 32 : 24);
    const size_t displayed = (size_t)max(1, (remaining - 8) / width);
    size_t first = app->current < displayed ? 0 : app->current + 1 - displayed;
    for (size_t index = first; index < app->count && index - first < displayed; ++index) {
        const char *caption = tab_caption(app, app->tabs[index]);
        int span = min(width - 1, edge - left - 4);
        if (app->shaddai) span = min(span, screen_width(caption) + (app->tabs[index]->document.modified ? 6 : 4));
        if (span < 4) break;
        bool selected = app->current == index;
        Ink tab_style = selected ? ink(p->text, app->shaddai ? p->selected : p->bg, INK_BOLD) : shell;
        Rect tab = {left, y, span, height};
        screen_fill(&app->view, tab, tab_style);
        hit(app, tab, "@tab", (int)index);
        int prefix = 1;
        if (app->tabs[index]->document.modified)
            prefix += draw(app, left + prefix, y, span - prefix - 3, "• ", ink(p->gold, tab_style.bg, 0));
        ellipsis(app, left + prefix, y, span - prefix - 3, caption, tab_style);
        button(app, left + span - 3, y, 3, "×", ink(selected && app->shaddai ? p->accent : p->faint,
                                                  tab_style.bg, 0), "@close-tab", (int)index);
        if (app->drag_tab >= 0 && app->drag_target == (int)index)
            rule(app, (Rect){left, y, 1, height}, L'▏', ink(p->accent, surface, 0));
        left += app->shaddai ? span : width;
    }
    if (app->drag_tab >= 0 && app->drag_target == (int)app->count)
        rule(app, (Rect){left - 1, y, 1, height}, L'▏', ink(p->accent, surface, 0));
    button(app, left, y, min(4, edge - left), app->shaddai ? "+" : "＋",
           app->shaddai ? ink(p->accent, surface, INK_BOLD) : shell, "new-tab", 0);
}

static void ribbon(App *app)
{
    static const Action items[] = {
        {"toggle-files", "ls"}, {"open-directory", "cd"}, {"workspace-shell", "sh"}, {"toggle-terminal", "tty"},
    };
    Rect rail = app->rail;
    Tab *tab = active(app);
    Palette *p = &app->colors;
    Ink muted = ink(p->muted, p->rail, 0);
    screen_fill(&app->view, rail, muted);
    if (rail.w == 0 || rail.h == 0) return;
    rule(app, (Rect){right(rail) - 1, rail.y, 1, rail.h}, L'│', ink(p->line, p->rail, 0));
    int gap = rail.h >= 20 ? 2 : 1;
    int y = rail.y + (gap == 2 ? 1 : 0);
    for (size_t index = 0; index < sizeof(items) / sizeof(*items) && y < bottom(rail) - 1; ++index, y += gap) {
        const bool selected = (index == 0 && tab->files) || (index == 2 && tab->workspace_shell.open) ||
            (index == 3 && tab->terminal);
        Ink style = selected ? ink(p->accent, p->selected, INK_BOLD) : muted;
        button(app, rail.x, y, rail.w - 1, items[index].label, style, items[index].id, 0);
    }
    button(app, rail.x, bottom(rail) - 1, rail.w - 1, "etc", muted, "settings", 0);
}

static void file_directory_buttons(App *app, int start, int end, int row, Ink style)
{
    static const Action buttons[] = {
        {"previous-directory", "一"}, {"next-directory", "十"}, {"parent", ".."},
        {"home", "～"}, {"anchor-directory", "＠"}, {"root-directory", "/"},
    };
    const Browser *browser = &active(app)->browser;
    const Ink unavailable = ink(app->colors.faint, style.bg, INK_DIM);
    const size_t count = sizeof buttons / sizeof *buttons;
    const bool compact = end - start < 23;
    for (size_t i = 0; i < count; ++i) {
        bool enabled = i == 0 ? browser->back.count != 0 : i == 1 ? browser->forward.count != 0 : true;
        int width = screen_width(buttons[i].label) + (compact ? (i + 1 < count) : 2);
        if (start + width > end) break;
        start += button(app, start, row, width, buttons[i].label, enabled ? style : unavailable,
                        enabled ? buttons[i].id : NULL, 0);
    }
    from_left(app, start, end, row, "cd", style, "location");
}

static void files_view_toolbar(App *app)
{
    Tab *tab = active(app);
    Browser *browser = &tab->browser;
    Palette *p = &app->colors;
    Rect area = app->files;
    int start = area.x + 1, end = right(area) - 1, y = area.y;
    Ink text = ink(p->file_text, p->file_bg, INK_BOLD);
    Ink dim = ink(p->file_muted, p->file_bg, 0);
    Ink action = ink(p->file_accent, p->file_bg, 0);
    Ink pressed = ink(p->file_accent, p->file_selected, 0);
    draw(app, start, y, end - start, "Files", text);
    int header_right = from_right(app, end, start + 5, y, "-l", dim, "expand-files");
    from_right(app, header_right, start + 5, y, "-a", browser->hidden ? pressed : dim, "toggle-hidden");
    if (area.h > 1) file_directory_buttons(app, start, end, ++y, action);
    if (area.h < 3) return;

    ++y;
    int filter_right = end - 6;
    Ink filter = ink(browser->filter[0] ? p->file_text : p->file_muted, paper(app), 0);
    if (filter_right > start) {
        screen_fill(&app->view, (Rect){start, y, filter_right - start, 1}, filter);
        draw(app, start + 1, y, filter_right - start - 1,
             browser->filter[0] ? browser->filter : "find | grep", filter);
        hit(app, (Rect){start, y, filter_right - start, 1}, "filter", 0);
    }
    button(app, filter_right, y, 6, browser->icons ? "| icon" : "| list", dim,
           browser->icons ? "files-view-list" : "files-view-icons", 0);
}

static void shaddai_file_toolbar(App *app)
{
    Tab *tab = active(app);
    const Palette *p = &app->colors;
    Rect area = app->files;
    int y = area.y, edge = right(area) - 1;
    Ink plain = ink(p->muted, p->panel, 0), accent = ink(p->accent, p->panel, INK_BOLD);
    Ink current = tab->focus == FILES ? ink(p->text, p->selected, INK_BOLD) : plain;
    screen_fill(&app->view, (Rect){area.x, y, area.w, 1}, plain);
    int x = from_left(app, area.x, edge, y, "Files", current, "focus-files");
    x = from_left(app, x, edge, y, "-a", tab->browser.hidden ? accent : plain, "toggle-hidden");
    from_left(app, x, edge, y, "-l", accent, "expand-files");
    if (area.h > 1) file_directory_buttons(app, area.x + 1, edge, y + 1, plain);
}

static void shaddai_file_footer(App *app)
{
    const Palette *p = &app->colors;
    Rect area = app->files;
    int y = bottom(area) - 1;
    if (area.h < 4 || area.w < 8) return;
    Ink base = ink(p->muted, p->panel, 0), heading = ink(p->accent, p->panel, INK_BOLD);
    screen_fill(&app->view, (Rect){area.x, y, area.w, 1}, base);
    from_right(app, right(area) - 1, area.x, y, "Set @", heading, "anchor-here");
}

static void cache_file_preview(Tab *tab, const Entry *entry)
{
    if (!entry || (tab->preview_path && strcmp(tab->preview_path, entry->path) == 0)) return;
    free(tab->preview_path);
    free(tab->preview_text);
    tab->preview_path = strdup(entry->path);
    char preview[8193] = "";
    size_t used = 0;
    if (entry->directory) {
        DIR *directory = opendir(entry->path);
        if (directory) {
            for (struct dirent *item = readdir(directory); item; item = readdir(directory)) {
                const char *name = item->d_name;
                if (name[0] == '.' && (!tab->browser.hidden || !strcmp(name, ".") || !strcmp(name, ".."))) continue;
                size_t length = strlen(name);
                if (length + 1 >= sizeof preview - used) break;
                memcpy(preview + used, name, length);
                used += length;
                preview[used++] = '\n';
            }
            closedir(directory);
            if (used) preview[used] = '\0';
            else strcpy(preview, "Empty folder");
        } else strcpy(preview, "Could not read folder");
    } else {
        int fd = open(entry->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        struct stat status;
        ssize_t length = fd >= 0 && fstat(fd, &status) == 0 && S_ISREG(status.st_mode) ?
            read(fd, preview, sizeof preview - 1) : -1;
        if (fd >= 0) close(fd);
        if (length < 0) strcpy(preview, "Preview unavailable");
        else if (memchr(preview, '\0', (size_t)length))
            snprintf(preview, sizeof preview, "%jd bytes   Enter to open", (intmax_t)status.st_size);
        else preview[length] = '\0';
    }
    tab->preview_text = strdup(preview);
}

static void shaddai_file_panels(App *app)
{
    Tab *tab = active(app);
    const Palette *p = &app->colors;
    Rect places = app->file_places, preview = app->file_preview;
    Ink heading = ink(p->accent, p->file_bg, INK_BOLD), plain = ink(p->file_text, p->file_bg, 0);
    if (places.w > 0 && places.h > 2) {
        button(app, places.x, places.y, places.w, "Places", heading, "places", 0);
        draw(app, places.x + 1, places.y + 2, places.w - 1, "Workspace", plain);
        hit(app, (Rect){places.x, places.y + 2, places.w, 1}, "root-directory", 0);
        if (places.h > 3) {
            draw(app, places.x + 1, places.y + 3, places.w - 1, "Home", plain);
            hit(app, (Rect){places.x, places.y + 3, places.w, 1}, "home", 0);
        }
        rule(app, (Rect){right(places), places.y, 1, places.h}, L'│', ink(p->line, p->file_bg, 0));
    }
    if (preview.w < 4 || preview.h < 1) return;
    screen_fill(&app->view, preview, ink(p->text, p->bg, 0));
    rule(app, (Rect){preview.x - 1, preview.y, 1, preview.h}, L'│', ink(p->line, p->file_bg, 0));
    const Entry *entry = browser_entry(&tab->browser, tab->browser.selection);
    if (!entry) return;
    ellipsis(app, preview.x + 1, preview.y, preview.w - 2, entry->name, ink(p->accent, p->bg, INK_BOLD));
    cache_file_preview(tab, entry);
    if (!tab->preview_text) return;
    const char *line = tab->preview_text;
    for (int row = preview.y + 2; row < bottom(preview) && *line; ++row) {
        const char *next = strchr(line, '\n');
        char text[1024];
        size_t bytes = next ? (size_t)(next - line) : strlen(line);
        if (bytes >= sizeof text) bytes = sizeof text - 1;
        memcpy(text, line, bytes);
        text[bytes] = '\0';
        ellipsis(app, preview.x + 1, row, preview.w - 2, text, ink(p->text, p->bg, 0));
        if (!next) break;
        line = next + 1;
    }
}

static void program_view(App *, Pane);

static bool parent_entry(const Entry *entry) { return strcmp(entry->name, "..") == 0; }

int file_columns(const App *app)
{
    return app->tabs[app->current]->browser.icons ? max(1, app->file_rows.w / 15) : 1;
}

int file_row_height(const App *app)
{
    return app->tabs[app->current]->browser.icons ? bound(app->file_rows.h, 1, 3) : 1;
}

static void file_rename_field(App *app, Rect area)
{
    if (area.w < 2) return;
    Palette *p = &app->colors;
    Ink edit = ink(p->text, p->bg, 0);
    screen_fill(&app->view, area, edit);
    size_t col = document_width(app->entry, app->entry_at);
    size_t visible = (size_t)max(1, area.w - 1);
    size_t skip = col > visible ? document_offset(app->entry, app->entry_at, col - visible) : 0;
    const char *name = app->entry + skip;
    draw(app, area.x, area.y, area.w, name, edit);
    if (app->rename_selected) {
        char selected[sizeof app->entry];
        size_t bytes = app->entry_at - skip;
        memcpy(selected, name, bytes);
        selected[bytes] = '\0';
        draw(app, area.x, area.y, area.w, selected, ink(p->bg, p->accent, 0));
    }
    app->view.cursor = true;
    app->view.cursor_x = min(right(area) - 1, area.x + (int)document_width(name, app->entry_at - skip));
    app->view.cursor_y = area.y;
    hit(app, area, "@rename-field", 0);
}

static void file_entry(App *app, Rect area, const Entry *entry, size_t index)
{
    Tab *tab = active(app);
    Palette *p = &app->colors;
    Browser *browser = &tab->browser;
    bool current = browser->selection == index, parent = parent_entry(entry);
    bool selected = current || entry->selected;
    uint32_t fill_color = selected ? p->file_selected : p->file_bg;
    Ink label = ink(parent ? p->file_muted : p->file_text, fill_color, entry->directory && !parent ? INK_BOLD : 0);
    Ink symbol = ink(entry->directory && !parent ? p->file_accent : p->file_muted, fill_color, 0);
    screen_fill(&app->view, area, label);
    hit(app, area, "@file", (int)index);
    bool rename = app->overlay == RENAME && !strcmp(app->payload, entry->path);
    if (browser->icons) {
        if (area.h > 1) {
            Rect icon = {area.x, area.y + area.h - 2, area.w, 1};
            centered(app, icon, parent ? "↑" : entry->directory ? "▣" : "▫", symbol);
        }
        Rect name = {area.x, bottom(area) - 1, area.w, 1};
        if (rename) file_rename_field(app, name);
        else centered(app, name, entry->name, label);
    } else {
        int offset = min(area.w / 2, (int)entry->depth * 2);
        for (int index = 1; index < offset; index += 2)
            draw(app, area.x + index, area.y, 1, "│", ink(p->file_line, fill_color, 0));
        if (tab->focus == FILES && current)
            draw(app, area.x, area.y, 1, "▏", ink(p->file_accent, fill_color, 0));
        if (entry->directory && !parent) {
            button(app, area.x + offset + 1, area.y, 2, entry->expanded ? "⌄" : "›",
                   symbol, "@expand-file", (int)index);
        } else {
            draw(app, area.x + offset + 1, area.y, 2, parent ? "↑" : "▫", symbol);
        }
        Rect name = {area.x + offset + 4, area.y, area.w - offset - 4, 1};
        if (rename) file_rename_field(app, name);
        else ellipsis(app, name.x, name.y, name.w, entry->name, label);
    }
}

static void files_view(App *app)
{
    Rect area = app->files, rows = app->file_rows;
    Palette *p = &app->colors;
    Tab *tab = active(app);
    Browser *browser = &tab->browser;
    if (area.w < 1 || area.h < 1) return;
    if (tab->programs[FILES]) {
        program_view(app, FILES);
        if (right(area) < app->view.cols) {
            Rect divider = {right(area) - 1, area.y, 1, area.h};
            rule(app, divider, L'│', ink(p->file_line, p->file_bg, 0));
            hit(app, divider, "@left-divider", 0);
        }
        return;
    }
    screen_fill(&app->view, area, ink(p->file_text, p->file_bg, 0));
    if (app->shaddai) shaddai_file_toolbar(app);
    else files_view_toolbar(app);
    if (rows.w > 0 && rows.h > 0) {
        int per_row = file_columns(app);
        int row_height = file_row_height(app);
        int item_width = rows.w / per_row;
        size_t capacity = (size_t)(rows.h / row_height) * (size_t)per_row;
        if (browser->selection < browser->scroll)
            browser->scroll = browser->selection - browser->selection % (size_t)per_row;
        else if (browser->selection >= browser->scroll + capacity)
            browser->scroll = browser->selection - browser->selection % (size_t)per_row
                            + (size_t)per_row - capacity;
        if (!browser->count)
            draw(app, rows.x + 2, rows.y, rows.w - 2, "No matching files", ink(p->file_muted, p->file_bg, 0));
        for (size_t index = browser->scroll; index - browser->scroll < capacity && index < browser->count; ++index) {
            int relative = (int)(index - browser->scroll);
            Rect item = { rows.x + relative % per_row * item_width,
                          rows.y + relative / per_row * row_height, item_width, row_height };
            file_entry(app, item, &browser->entries[index], index);
        }
    }
    if (app->shaddai) {
        shaddai_file_panels(app);
        shaddai_file_footer(app);
    }
    else if (area.h > 2) {
        char count[40];
        size_t items = browser->count && parent_entry(&browser->entries[0]) ? browser->count - 1 : browser->count;
        snprintf(count, sizeof(count), "%zu %s", items, items == 1 ? "item" : "items");
        Ink footer = ink(p->file_muted, p->file_bg, 0);
        draw(app, area.x + 2, bottom(area) - 1, area.w - 5, count, footer);
        from_right(app, right(area) - 1, area.x + 3, bottom(area) - 1, "Set @", footer, "anchor-here");
    }
    if (right(area) < app->view.cols) {
        const uint32_t color = app->drag == 1 ? p->file_accent : p->file_line;
        Rect divider = {right(area) - 1, area.y, 1, area.h};
        rule(app, divider, L'│', ink(color, p->file_bg, 0));
        hit(app, divider, "@left-divider", 0);
    }
}

static const char *document_mode(const Document *document)
{
    switch (document->view) {
    case SOURCE: return "Source";
    case READING: return "Reading";
    case LIVE_PREVIEW: return "Live Preview";
    }
    return "Live Preview";
}

static size_t next_line(const Document *document, size_t offset)
{
    size_t length = document_line_length(document, offset);
    return offset + length + (offset + length < document->length);
}

static Ink document_glyph(const Tab *tab, Ink style, uint32_t selected, size_t index, bool heading, bool quote)
{
    size_t start = tab->selection_start, end = tab->document.cursor;
    if (start > end) {
        start = end;
        end = tab->selection_start;
    }
    if (tab->selection_active && index >= start && index < end) style.bg = selected;
    if (heading) style.attrs |= INK_BOLD;
    if (quote) style.attrs |= INK_ITALIC;
    return style;
}

static void document_line_draw(App *app, Rect area, int row, size_t start, size_t length,
                               bool cursor_line)
{
    const Tab *tab = active(app);
    const Document *document = &tab->document;
    Palette *p = &app->colors;
    const char *line = document->text + start;
    const char *end = line + length;
    bool markdown = document->view != SOURCE;
    size_t hashes = 0;
    while (hashes < length && hashes < 6 && line[hashes] == '#') ++hashes;
    bool heading = markdown && hashes && hashes < length && line[hashes] == ' ';
    bool quote = markdown && length >= 2 && line[0] == '>' && line[1] == ' ';
    int col = 0;
    static const uint32_t dark_headers[] = {0xe06666, 0x6d9eeb, 0xffe599, 0x93c47d, 0xeeeeee, 0xadadad};
    static const uint32_t light_headers[] = {0xa6313c, 0x305f9d, 0x785518, 0x4b682d, 0x414d55, 0x606b69};
    static const uint32_t console_headers[] = {0xffb49a, 0xa5daff, 0xe7cb9b, 0xa8ddb0, 0xd3cae9, 0xa7bbcf};
    const uint32_t *headers = app->light ? light_headers : app->shaddai ? console_headers : dark_headers;
    uint32_t background = !app->shaddai && cursor_line && tab->focus == DOCUMENT && document->view != READING
        ? (app->light ? 0xf0efe0 : 0x354247) : paper(app);
    uint32_t foreground = heading ? headers[hashes - 1]
        : quote ? p->file_muted : p->file_text;
    uint32_t selection = app->shaddai ? p->file_selected : app->light ? 0xdcdcb8 : 0x4c3e48;
    Ink style = ink(foreground, background, 0);
    screen_fill(&app->view, (Rect){area.x, row, area.w, 1}, style);
    if (!cursor_line && (heading || quote)) line += heading ? hashes + 1 : 2;
    for (; line < end && col < (int)document->left + area.w;) {
        mbstate_t state = {0};
        wchar_t character;
        size_t bytes = mbrtowc(&character, line, (size_t)(end - line), &state);
        if (bytes == (size_t)-1 || bytes == (size_t)-2 || !bytes) {
            bytes = 1;
            character = L'�';
        }
        int columns = character == L'\t' ? 4 - col % 4 : wcwidth(character);
        if (columns < 0) {
            character = L'�';
            columns = 1;
        }
        int visible = col - (int)document->left;
        if (visible >= 0 && visible + columns <= area.w) {
            Ink format = document_glyph(tab, style, selection, (size_t)(line - document->text), heading, quote);
            if (character == L'\t') {
                screen_fill(&app->view, (Rect){area.x + visible, row, columns, 1}, format);
            } else if (columns) {
                wchar_t cell[] = {character, 0};
                screen_cell(&app->view, area.x + visible, row, cell, (unsigned)columns, format);
            } else if (visible > 0) {
                Cell *cell = &app->view.cells[row * app->view.cols + area.x + visible - 1];
                if (cell->width == 0 && visible > 1) --cell;
                size_t index = wcslen(cell->text);
                if (index < sizeof(cell->text) / sizeof(cell->text[0]) - 1) cell->text[index] = character;
            }
        }
        col += columns;
        line += bytes;
    }
}

static void shaddai_editor_toolbar(App *app)
{
    const Tab *tab = active(app);
    const Palette *p = &app->colors;
    Rect area = app->main;
    Ink body = ink(p->muted, p->panel, 0), accent = ink(p->accent, p->panel, INK_BOLD);
    screen_fill(&app->view, (Rect){area.x, area.y, area.w, 1}, body);
    int x = from_left(app, area.x, right(area), area.y, tab->expanded == DOCUMENT ? "↙" : "↗",
                      accent, "expand-editor");
    if (!tab->document.path) return;
    int edge = from_right(app, right(area), x + 3, area.y, "…", body, "file-menu");
    if (tab->document.view == READING)
        edge = from_right(app, edge, x + 3, area.y, "Back", body, "leave-reading");
    char label[PATH_MAX];
    ellipsis(app, x + 1, area.y, edge - x - 2,
             compact_path(tab->document.path, edge - x - 2, label), body);
}

static void document_view(App *app)
{
    Tab *tab = active(app);
    Document *document = &tab->document;
    Palette *p = &app->colors;
    Rect area = app->main, editor = app->editor_rows;
    if (area.w < 1 || area.h < 1) return;
    uint32_t surface = paper(app);
    screen_fill(&app->view, area, ink(p->file_text, surface, 0));
    if (app->shaddai) shaddai_editor_toolbar(app);
    else if (document->text) {
        Ink base = ink(p->file_muted, p->file_bg, 0);
        screen_fill(&app->view, (Rect){area.x, area.y, area.w, 1}, base);
        int end = from_right(app, right(area) - 1, area.x + 2, area.y, "…", base, "file-menu");
        end = from_right(app, end, area.x + 2, area.y, document_mode(document), base, "choose-view-mode");
        end = from_right(app, end, area.x + 2, area.y, "↻", base, "reload-file");
        char label[PATH_MAX];
        ellipsis(app, area.x + 2, area.y, end - area.x - 3,
                 compact_path(document->path, end - area.x - 3, label), base);
        if (area.h >= 6) {
            const char *name = path_leaf(document->path);
            int left = editor.x;
            int right_edge = right(editor);
            if (document->modified)
                right_edge = from_right(app, right_edge, left + 6, area.y + 2, "Save",
                                        ink(p->gold, surface, 0), "save");
            ellipsis(app, left, area.y + 2, right_edge - left - 1, name, ink(p->file_text, surface, INK_BOLD));
        }
    }
    if (editor.w < 1 || editor.h < 1) return;
    hit(app, editor, "@document", 0);
    if (!document->text) return;
    size_t current_line, current_col;
    document_position(document, &current_line, &current_col);
    if (tab->focus == DOCUMENT) {
        if (current_line < document->top) document->top = current_line;
        if (current_line >= document->top + (size_t)editor.h) document->top = current_line - (size_t)editor.h + 1;
        if (current_col < document->left) document->left = current_col;
        if (current_col >= document->left + (size_t)editor.w) document->left = current_col - (size_t)editor.w + 1;
    }
    size_t line = document_line(document, document->top);
    for (int offset = 0; offset < editor.h; ++offset) {
        size_t logical = document->top + (size_t)offset;
        int row = editor.y + offset;
        bool cursor_line = current_line == logical;
        if (document->view != READING) {
            char number[32];
            int width = min(app->shaddai ? 4 : 6, area.w / 4);
            snprintf(number, sizeof(number), "%*zu ", app->shaddai ? max(0, width - 1) : 5, logical + 1);
            draw(app, editor.x - width, row, width, number,
                 ink(cursor_line ? p->file_text : p->file_muted, app->shaddai ? p->bg : p->file_bg, 0));
        }
        document_line_draw(app, editor, row, line, document_line_length(document, line), cursor_line);
        if (line == document->length) break;
        size_t next = next_line(document, line);
        if (next == document->length && document->length && document->text[next - 1] != '\n') break;
        line = next;
    }
    if (tab->focus == DOCUMENT && app->overlay == CLOSED && document->view != READING
            && current_line >= document->top && current_line - document->top < (size_t)editor.h
            && current_col >= document->left && current_col - document->left < (size_t)editor.w) {
        app->view.cursor = true;
        app->view.cursor_x = editor.x + (int)(current_col - document->left);
        app->view.cursor_y = editor.y + (int)(current_line - document->top);
    }
}

typedef struct { App *app; Rect area; } ContentDraw;

static void content_line(void *context, int row, int col, const char *text,
                         enum shdi_content_style style)
{
    ContentDraw *paint = context;
    App *app = paint->app;
    Palette *p = &app->colors;
    Rect area = paint->area;
    if (row < 0 || row >= area.h || col < 0 || col >= area.w) return;
    if (((unsigned)style & SHDI_CONTENT_PIXEL) != 0) {
        uint32_t background = (uint32_t)style & UINT32_C(0xffffff);
        screen_cell(&app->view, area.x + col, area.y + row, (wchar_t[]){L' ', 0}, 1,
                    ink(background, background, 0));
        return;
    }
    Ink color = ink(p->text, p->bg, 0);
    switch (style) {
    case SHDI_CONTENT_DIM: color.fg = p->muted; break;
    case SHDI_CONTENT_ACCENT: color.fg = p->accent; break;
    case SHDI_CONTENT_SELECTED: color = ink(p->accent, p->selected, INK_BOLD); break;
    case SHDI_CONTENT_TITLE: color.attrs = INK_BOLD; break;
    case SHDI_CONTENT_ART:
        color = ink(app->view.raster ? (app->light ? 0x8b7656 : 0x786746) : p->gold, p->bg, 0);
        break;
    default: break;
    }
    draw(app, area.x + col, area.y + row, area.w - col, text, color);
}

static void workspace_art(void *context, int row, int col, const char *text,
                          enum shdi_content_style style)
{
    if (style == SHDI_CONTENT_ART || ((unsigned)style & SHDI_CONTENT_PIXEL))
        content_line(context, row, col, text, style);
}

static void workspace_shell(App *app, Rect body, struct shdi_content *content)
{
    Tab *tab = active(app);
    WorkspaceShell *shell = &tab->workspace_shell;
    Palette *p = &app->colors;
    if (content) {
        ContentDraw data = {app, body};
        shdi_content_render(content, NULL, body, &data, workspace_art);
    }
    shell->page_rows = body.h - 2;
    int x = body.x + 1, width = max(0, body.w - 2);
    int prompt_row = bottom(body) - 1;
    const char *output = shell->output;
    for (size_t i = 0; i < shell->scroll && output; ++i) {
        output = strchr(output, '\n');
        if (output) ++output;
    }
    for (int row = body.y + 1; output && *output && row < prompt_row; ++row) {
        size_t length = strcspn(output, "\n");
        char line[2048];
        size_t used = length < sizeof line - 1 ? length : sizeof line - 1;
        memcpy(line, output, used);
        line[used] = '\0';
        draw(app, x, row, width, line, ink(p->text, p->bg, 0));
        output += length + (output[length] == '\n');
    }
    draw(app, x, prompt_row, width, "$ ", ink(p->accent, p->bg, INK_BOLD));
    size_t start = 0;
    size_t cursor = shell->cursor < strlen(shell->input) ? shell->cursor : strlen(shell->input);
    while (start < cursor && document_width(shell->input + start, cursor - start) >= (size_t)max(1, width - 2)) {
        do { ++start; } while (start < cursor && ((unsigned char)shell->input[start] & 0xc0) == 0x80);
    }
    draw(app, x + 2, prompt_row, max(0, width - 2), shell->input + start, ink(p->text, p->bg, 0));
    if (app->workspace_job == tab && width > 25 && screen_width(shell->input + start) < width - 20)
        draw(app, right(body) - 17, prompt_row, 16, "Running · /stop", ink(p->muted, p->bg, 0));
    if (app->overlay == WORKSPACE_PROMPT || (tab->focus == DOCUMENT && app->overlay == CLOSED)) {
        app->view.cursor = true;
        app->view.cursor_x = min(right(body) - 1, x + 2 + (int)document_width(shell->input + start, cursor - start));
        app->view.cursor_y = prompt_row;
    }
    if (content) hit(app, body, "workspace-shell", 0);
}

static void main_view(App *app)
{
    Rect body = app->main;
    Tab *tab = active(app);
    struct shdi_content *content = active_content(app);
    enum shdi_content_view view = shdi_content_active_view(content);
    if (body.w <= 0 || body.h <= 0) return;
    if (tab->programs[DOCUMENT] && !shdi_content_fullscreen(content)) {
        if (app->shaddai) shaddai_editor_toolbar(app);
        program_view(app, DOCUMENT);
        return;
    }
    if (tab->workspace_preview && !tab->preview_image && !tab->document.text &&
        (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE)) {
        const Entry *entry = browser_entry(&tab->browser, tab->browser.selection);
        cache_file_preview(tab, entry);
        const char *line = entry && tab->preview_text ? tab->preview_text : "";
        for (size_t i = 0; i < tab->preview_scroll && *line; ++i) {
            size_t span = strcspn(line, "\n");
            line += span + (line[span] == '\n');
        }
        Ink text = ink(app->colors.text, app->colors.bg, 0);
        for (int row = body.y; row < bottom(body) && *line; ++row) {
            size_t span = strcspn(line, "\n");
            char buffer[8193];
            size_t size = span < sizeof buffer - 1 ? span : sizeof buffer - 1;
            memcpy(buffer, line, size);
            buffer[size] = '\0';
            draw(app, body.x + 1, row, body.w - 2, buffer, text);
            line += span + (line[span] == '\n');
        }
        return;
    }
    if (app->overlay != WORKSPACE_PROMPT && tab->workspace_shell.open && !tab->document.text &&
        (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE) &&
        shdi_config_bool(&tab->config, "workspace_shell", true)) {
        workspace_shell(app, body, content);
        return;
    }
    if ((app->shaddai || tab->document.path) && (view == SHDI_CONTENT_WELCOME || view == SHDI_CONTENT_NONE)) {
        document_view(app);
        return;
    }

    Rect area = app->media_rows;
    if (area.y > body.y) {
        Palette *p = &app->colors;
        Ink toolbar = ink(p->faint, p->bg, 0);
        int left = body.x + 2;
        int end = from_right(app, right(body) - 1, left + 6, body.y, "…", toolbar, NULL);
        end = from_right(app, end, left + 6, body.y, "Source", toolbar, NULL);
        end = from_right(app, end, left + 6, body.y, "↻", toolbar, NULL);
        char directory[PATH_MAX];
        ellipsis(app, left, body.y, end - left - 1,
                 compact_path(tab->browser.cwd, end - left - 1, directory), toolbar);
        if (area.y - body.y > 1)
            rule(app, (Rect){body.x, area.y - 1, body.w, 1}, L'─', ink(p->line, p->bg, 0));
    }
    if (area.w < 1 || area.h < 1) return;
    ContentDraw data = {app, area};
    shdi_content_render(content, &app->view, area, &data, content_line);
    hit(app, area, "@media", 0);
}

static const char *terminal_mode_title(TerminalMode mode)
{
    switch (mode) {
    case SHELL_MODE: return "Terminal";
    case INITIAL_MODE: return "Initial";
    case ETERNAL_MODE: return "/dev/llm";
    }
    return "Terminal";
}

static void shell_tabs(App *app, Rect area)
{
    Palette *p = &app->colors;
    Tab *tab = active(app);
    Ink plain = ink(p->muted, app->shaddai ? p->file_bg : p->rail, 0);
    if (app->shaddai) screen_fill(&app->view, area, plain);
    int x = area.x + 1;
    int end = right(area) - 2;
    int width = bound((end - x - 4) / max(1, (int)tab->shell_count), 9, 16);
    size_t visible = (size_t)max(1, (end - x - 4) / width);
    size_t first = tab->shell < visible ? 0 : tab->shell + 1 - visible;
    for (size_t index = first; index < tab->shell_count && index - first < visible; ++index) {
        int span = min(width, end - x - 3);
        if (span < 4) break;
        char name[32];
        snprintf(name, sizeof(name), app->shaddai ? "Shell %zu" : "Terminal %zu", index + 1);
        Ink style = tab->shell == index ? ink(p->accent, p->selected, 0) : plain;
        button(app, x, area.y, span, name, style, "@shell", (int)index);
        button(app, x + span - 1, area.y, 1, "×", style, "@close-shell", (int)index);
        x += span + 1;
    }
    button(app, x, area.y, min(4, end - x), app->shaddai ? "+" : "＋", plain, "new-shell", 0);
}

static void terminal_grid(App *app, ShdiTerminal *shell, Rect rect, bool focused)
{
    Palette *p = &app->colors;
    if (rect.w <= 0 || rect.h <= 0) return;
    shdi_terminal_resize(shell, terminal_size(app, rect.h, rect.w));
    for (int row = 0; row < rect.h; ++row) {
        for (int column = 0; column < rect.w; ++column) {
            const ShdiTerminalCell *item = shdi_terminal_cell(shell, row, column);
            if (!item->width || (int)item->width > rect.w - column) continue;
            Ink format = ink(item->fg >= 0 ? (uint32_t)item->fg : p->text,
                             item->bg >= 0 ? (uint32_t)item->bg : p->rail,
                             item->attrs & (INK_BOLD | INK_DIM | INK_ITALIC | INK_UNDERLINE | INK_STRIKE));
            if (item->attrs & SHDI_TERMINAL_REVERSE) {
                uint32_t color = format.fg;
                format.fg = format.bg;
                format.bg = color;
            }
            if (item->attrs & SHDI_TERMINAL_HIDDEN) format.fg = format.bg;
            screen_cell(&app->view, rect.x + column, rect.y + row, item->chars, item->width, format);
        }
    }
    const TerminalImage *image = shdi_terminal_image(shell);
    if (image && (app->view.raster || app->view.kitty)) {
        Rect clip = screen_pixel_rect(&app->view, rect);
        Rect origin = screen_pixel_rect(&app->view, (Rect){rect.x + image->col, rect.y + image->row, 0, 0});
        screen_add_bitmap(&app->view, (Bitmap){.pixels = image->pixels, .channels = image->channels,
            .width = image->width, .height = image->height, .clip = clip, .revision = image->revision,
            .destination = {origin.x + image->x, origin.y + image->y, image->width, image->height}});
    }
    int row, col;
    if (focused && app->overlay == CLOSED && shdi_terminal_cursor(shell, &row, &col)
            && row >= 0 && row < rect.h && col >= 0 && col < rect.w) {
        app->view.cursor = true;
        app->view.cursor_x = rect.x + col;
        app->view.cursor_y = rect.y + row;
    }
}

static void program_view(App *app, Pane pane)
{
    Tab *tab = active(app);
    Palette *p = &app->colors;
    Rect area = app->program_rows[pane];
    if (area.w <= 0 || area.h <= 0) return;
    Ink text = ink(p->text, p->rail, 0), bar = ink(p->muted, p->panel, 0);
    const int y = area.y - 1;
    screen_fill(&app->view, (Rect){area.x - 1, area.y, area.w + 2, area.h}, text);
    screen_fill(&app->view, (Rect){area.x - 1, y, area.w + 2, 1}, bar);
    int x = area.x - 1 + button(app, area.x - 1, y, min(3, area.w), "×", ink(p->accent, p->panel, 0),
                                "@close-program", pane);
    const char *name = tab->program_names[pane] ? tab->program_names[pane] : "Program";
    ellipsis(app, x, y, right(area) - x, name, tab->focus == pane ? ink(p->text, p->selected, INK_BOLD) : bar);
    terminal_grid(app, tab->programs[pane], area, tab->focus == pane);
}

static void shell_body(App *app, ShdiTerminal *shell)
{
    Tab *tab = active(app);
    Palette *p = &app->colors;
    Rect rect = app->shell_rows;
    if (rect.w <= 0 || rect.h <= 0) return;
    if (shell) {
        terminal_grid(app, shell, rect, tab->focus == TERMINAL);
    } else {
        const char *text = tab->mode == ETERNAL_MODE ? "Start a new session" : "Open a terminal";
        button(app, rect.x, rect.y, min(rect.w, screen_width(text) + 2), text,
               ink(p->accent, p->selected, 0), tab->mode == ETERNAL_MODE ? "eternal-start" : "new-shell", 0);
    }
}

static void initial_body(App *app)
{
    Rect area = app->shell_rows;
    Palette *p = &app->colors;
    Tab *tab = active(app);
    if (area.h < 1 || area.w < 2) return;
    int y = area.y;
    int width = area.w;
    draw(app, area.x, y, width, "Initial", ink(p->accent, p->rail, INK_BOLD));
    int right_edge = from_right(app, right(area), area.x + 9, y, "Places", ink(p->muted, p->rail, 0), "places");
    from_right(app, right_edge, area.x + 9, y, "Add name", ink(p->muted, p->rail, 0), "add-name");
    const char *output = tab->initial_output;
    for (int row = y + 1; row < bottom(area) - 1 && *output; ++row) {
        const char *next = strchr(output, '\n');
        char line[1024];
        size_t bytes = next ? (size_t)(next - output) : strlen(output);
        size_t length = bytes < sizeof(line) - 1 ? bytes : sizeof(line) - 1;
        memcpy(line, output, length);
        line[length] = 0;
        draw(app, area.x, row, width, line, ink(p->text, p->rail, 0));
        output = next ? next + 1 : output + bytes;
    }

    y = bottom(area) - 1;
    draw(app, area.x, y, min(width, 2), "> ", ink(p->accent, p->rail, INK_BOLD));
    draw(app, area.x + 2, y, width - 2, tab->initial, ink(p->text, p->rail, 0));
    if (tab->focus == TERMINAL && app->overlay == CLOSED) {
        app->view.cursor = true;
        app->view.cursor_x = min(right(area) - 1, area.x + 2 + screen_width(tab->initial));
        app->view.cursor_y = y;
    }
}

static void terminal_view(App *app)
{
    Rect area = app->term;
    if (area.w < 1 || area.h < 1) return;
    Tab *tab = active(app);
    Palette *p = &app->colors;
    Ink plain = ink(p->muted, p->rail, 0);
    screen_fill(&app->view, area, plain);
    if (app->shaddai) {
        Ink heading = ink(p->accent, p->panel, INK_BOLD), bar = ink(p->muted, p->panel, 0);
        int y = area.y;
        Rect handle = {area.x, y, area.w, 1};
        screen_fill(&app->view, handle, bar);
        int end = from_right(app, right(area), area.x + 4, y, "×", bar, "toggle-terminal");
        end = from_right(app, end, area.x + 4, y, tab->expanded == TERMINAL ? "↙" : "↗", bar, "expand-terminal");
        int x = area.x;
        if (end - area.x >= 28) {
            x = from_left(app, x, end, y, "Terminal", tab->mode == SHELL_MODE ? heading : bar, "terminal");
            x = from_left(app, x, end, y, "Initial", tab->mode == INITIAL_MODE ? heading : bar, "initial");
            x = from_left(app, x, end, y, "/dev/llm", tab->mode == ETERNAL_MODE ? heading : bar, "eternal");
        } else {
            char label[32];
            snprintf(label, sizeof label, "%s ▾", terminal_mode_title(tab->mode));
            x += button(app, x, y, min(end - x, screen_width(label) + 2), label, heading, "terminal-interface", 0);
        }
        if (app->main.h > 0) hit(app, (Rect){x, y, end - x, 1}, "@term-divider", 0);
        if (tab->programs[TERMINAL]) program_view(app, TERMINAL);
        else if (tab->mode == INITIAL_MODE) initial_body(app);
        else {
            if (tab->mode == SHELL_MODE && area.h >= 3)
                shell_tabs(app, (Rect){area.x, y + 1, area.w, 1});
            shell_body(app, tab_terminal(tab));
        }
        return;
    }
    if (app->main.h > 0) {
        Rect divider = {area.x, area.y, area.w, 1};
        rule(app, divider, L'─', ink(app->drag == 2 ? p->accent : p->line, p->rail, 0));
        hit(app, divider, "@term-divider", 0);
    }

    int y = area.y + 1;
    int left = area.x + 1;
    if (y >= bottom(area)) return;
    const char *mode = terminal_mode_title(tab->mode);
    int width = min(area.w - 1, screen_width(mode) + 4);
    char label[32];
    snprintf(label, sizeof(label), "%s ▾", mode);
    button(app, left, y, width, label, ink(p->text, p->panel, 0), "terminal-interface", 0);
    left += width + 1;
    int end = from_right(app, right(area) - 1, left, y, "×", plain, "toggle-terminal");
    end = from_right(app, end, left, y, "⛶", plain, "expand-terminal");
    end = from_right(app, end, left, y, "Places", plain, "places");
    end = from_right(app, end, left, y, "Add name", plain, "add-name");
    if (end - left > 17)
        end = from_right(app, end, left + 8, y, "↔ Files", ink(p->faint, p->rail, 0), NULL);
    ShdiTerminal *shell = tab_terminal(tab);
    const char *directory = shell && shdi_terminal_cwd(shell)[0] ? shdi_terminal_cwd(shell) : tab->browser.cwd;
    char path[PATH_MAX];
    ellipsis(app, left, y, end - left, compact_path(directory, end - left, path), plain);

    if (tab->programs[TERMINAL]) {
        program_view(app, TERMINAL);
        return;
    }
    if (tab->mode == INITIAL_MODE) {
        initial_body(app);
    } else {
        if (tab->mode == SHELL_MODE && app->shell_rows.y - area.y > 2)
            shell_tabs(app, (Rect){area.x, area.y + 2, area.w, 1});
        shell_body(app, shell);
    }
    if (tab->mode == ETERNAL_MODE && area.h > 4) {
        int status_row = bottom(area) - 1;
        int limit = from_right(app, right(area) - 1, area.x + 12, status_row, "Ctrl+? Shortcuts", plain, "shortcut-guide");
        limit = from_right(app, limit, area.x + 7, status_row, "/ Commands", plain, "slash-commands");
        draw(app, area.x + 1, status_row, limit - area.x - 1,
             edition_names[app->edition], ink(p->accent, p->rail, INK_BOLD));
    }
}

static void footer(App *app)
{
    int y = app->view.rows - 1;
    if (y < 0) return;
    Palette *p = &app->colors;
    Tab *tab = active(app);
    uint32_t surface = sidebar(app);
    Ink dim = ink(p->muted, surface, 0);
    int height = footer_height(app);
    screen_fill(&app->view, (Rect){0, y + 1 - height, app->view.cols, height}, dim);
    int end = app->view.cols - 1;
    end = from_right(app, end, 1, y, "logos", ink(p->accent, surface, INK_BOLD), "logos");
    if (tab->document.path) {
        end = from_right(app, end, 1, y, "Auto", dim, "language");
        end = from_right(app, end, 1, y, "UTF-8", dim, NULL);
        size_t row, col;
        document_position(&tab->document, &row, &col);
        char cursor[40];
        snprintf(cursor, sizeof(cursor), "Ln %zu, Col %zu", row + 1, col + 1);
        end = from_right(app, end, 1, y, cursor, dim, "focus-editor");
    } else {
        end = from_right(app, end, 1, y, "Ready", dim, "focus-editor");
    }
    end = from_right(app, end, 1, y, "Need Some Help?", dim, "higher-help");
    end = from_right(app, end, 1, y, "Seed funding", ink(p->faint, surface, 0), "seed-funding");
    if (end > 14) {
        end -= 13;
        draw(app, end + 1, y, 11, "YHWH merch!", dim);
        hit(app, (Rect){end + 1, y, 4, 1}, "merch-fourthwall", 0);
        hit(app, (Rect){end + 6, y, 6, 1}, "merch-shopify", 0);
    }
    int start = app->recording ? 4 : 1;
    const char *label = shdi_content_footer(tab->content);
    if (app->notice[0] && (app->snapshot || app->notice_until > milliseconds()))
        draw(app, start, y, end - start - 1, app->notice, ink(p->gold, surface, 0));
    else {
        int width = draw(app, start, y, end - start - 1, label, dim);
        hit(app, (Rect){start, y, width, 1}, "edit-footer", 0);
    }
}

static const char *editor_keys(const Tab *tab)
{
    switch (tab->editor_keys) {
    case EDIT_VIM:
        switch (tab->vim) {
        case VIM_NORMAL: return "Vim normal";
        case VIM_INSERT: return "Vim insert";
        case VIM_VISUAL: return "Vim visual";
        }
        return "Vim";
    case EDIT_PLAIN: return "Plain";
    }
    return "Plain";
}

static void shaddai_footer(App *app)
{
    const Palette *p = &app->colors;
    const Tab *tab = active(app);
    int y = app->view.rows - 1;
    int start = app->recording ? 4 : 1;
    int end = app->view.cols;
    char status[PATH_MAX + 64];
    Ink bar = ink(p->muted, p->panel, 0);
    if (app->notice[0] && (app->snapshot || app->notice_until > milliseconds())) {
        Ink attention = app->light ? ink(0x663624, 0xf3dcd6, INK_BOLD) : ink(0xffe4cd, 0x632f40, INK_BOLD);
        screen_fill(&app->view, (Rect){0, y, end, 1}, attention);
        ellipsis(app, start, y, end - start, app->notice, attention);
        return;
    }
    screen_fill(&app->view, (Rect){0, y, end, 1}, bar);
    if (tab->focus != NO_PANE && tab->programs[tab->focus]) {
        snprintf(status, sizeof status, "Alt+W Close program   │   Alt+Enter Maximize");
    } else if (tab->focus == FILES) {
        snprintf(status, sizeof status, "%s",
                 end < 56 ? "j/k Move  Enter Open  / Filter  : Cmd  q Quit"
                          : "j/k Move  Enter Open  / Filter  : Command line  q Quit");
    } else if (tab->focus == TERMINAL) {
        char path[PATH_MAX];
        snprintf(status, sizeof status, "%s   │   . %s  @  /", tab->mode == ETERNAL_MODE ? "/dev/llm   F1 Help"
                 : "Alt+Shift+T New shell", compact_path(tab->browser.cwd, end - 25, path));
    } else if (tab->document.view == READING) {
        snprintf(status, sizeof status, "Reading   Esc Back");
    } else {
        size_t row = 0, col = 0;
        if (tab->document.text) document_position(&tab->document, &row, &col);
        const char *save = tab->editor_keys == EDIT_VIM ? ":w" : "Ctrl+S";
        snprintf(status, sizeof status, "Ln %zu, Col %zu   %s   │   %s Save", row + 1, col + 1, editor_keys(tab), save);
    }
    if (end - start > screen_width(status) + 9)
        end = from_right(app, end, start, y, "logos", ink(p->accent, p->panel, INK_BOLD), "logos");
    ellipsis(app, start, y, end - start, status, bar);
}

static void shaddai_focus_frame(App *app)
{
    const Tab *tab = active(app);
    Rect area = tab->focus == FILES ? app->files : tab->focus == TERMINAL ? app->term : app->main;
    if (area.w < 4 || area.h < 3) return;
    const int x[] = {area.x, right(area) - 1};
    const int y[] = {area.y, bottom(area) - 1};
    const wchar_t corners[] = {L'┌', L'┘'};
    for (size_t i = 0; i < sizeof corners / sizeof *corners; ++i) {
        Cell *cell = &app->view.cells[y[i] * app->view.cols + x[i]];
        if (cell->width != 1 || (cell->text[0] != L' ' && cell->text[0] != L'│')) continue;
        cell->text[0] = corners[i];
        cell->ink.fg = app->colors.accent;
    }
}

static void shaddai_grid(App *app, Rect area)
{
    Screen *screen = &app->view;
    for (int y = area.y; y < bottom(area); ++y) {
        Cell *line = screen->cells + y * screen->cols;
        int first_text = right(area), last_text = area.x - 1;
        if (!screen->raster) {
            for (int x = area.x; x < right(area); ++x) {
                if (!line[x].width || line[x].text[0] == L' ') continue;
                if (first_text == right(area)) first_text = x;
                last_text = x;
            }
        }
        for (int x = area.x; x < right(area); ++x) {
            Cell *cell = &line[x];
            if (cell->ink.bg != app->colors.bg) continue;
            cell->ink.attrs |= INK_BACKDROP;
            if (screen->raster) continue;
            uint32_t fg;
            wchar_t mark = shaddai_backdrop_cell(x, y, screen->cols, screen->rows, &cell->ink.bg, &fg);
            if ((x < first_text || x > last_text) && cell->width == 1 && cell->text[0] == L' ' && !cell->text[1]) {
                cell->text[0] = mark;
                cell->ink.fg = fg;
            }
        }
    }
}

static uint32_t toned(uint32_t rgb)
{
    return ((rgb & UINT32_C(0xfefefe)) >> 1) + ((rgb & UINT32_C(0xfcfcfc)) >> 2);
}

static void dim_workspace(App *app)
{
    for (int index = 0; index < app->view.rows * app->view.cols; ++index) {
        Cell *cell = &app->view.cells[index];
        cell->ink.bg = toned(cell->ink.bg);
        cell->ink.fg = toned(cell->ink.fg);
    }
}

static void dialog_border(App *app, Rect area)
{
    Palette *p = &app->colors;
    Ink border = ink(p->line, p->panel, 0);
    rule(app, (Rect){area.x + 1, area.y, area.w - 2, 1}, L'─', border);
    rule(app, (Rect){area.x + 1, bottom(area) - 1, area.w - 2, 1}, L'─', border);
    rule(app, (Rect){area.x, area.y + 1, 1, area.h - 2}, L'│', border);
    rule(app, (Rect){right(area) - 1, area.y + 1, 1, area.h - 2}, L'│', border);
    screen_cell(&app->view, area.x, area.y, (wchar_t[]){L'╭', 0}, 1, border);
    screen_cell(&app->view, right(area) - 1, area.y, (wchar_t[]){L'╮', 0}, 1, border);
    screen_cell(&app->view, area.x, bottom(area) - 1, (wchar_t[]){L'╰', 0}, 1, border);
    screen_cell(&app->view, right(area) - 1, bottom(area) - 1, (wchar_t[]){L'╯', 0}, 1, border);
}

static void dialog_entry(App *app, Rect area, bool search)
{
    Palette *p = &app->colors;
    bool empty = !app->entry[0];
    const char *text = empty && search ? "Search…" : app->entry;
    size_t length = app->entry_at < strlen(text) ? app->entry_at : strlen(text);
    size_t cursor_column = document_width(text, length);
    size_t capacity = (size_t)max(0, area.w - 2);
    size_t skip = cursor_column > capacity ? document_offset(text, length, cursor_column - capacity) : 0;
    text += skip;
    Ink style = ink(empty && search ? p->muted : p->text, p->bg, 0);
    screen_fill(&app->view, area, style);
    draw(app, area.x + 1, area.y, area.w - 2, text, style);
    if (app->overlay != PROMPT && app->overlay != PALETTE && app->overlay != HOTKEYS) return;
    app->view.cursor = true;
    app->view.cursor_x = min(right(area) - 1, area.x + 1 + (int)document_width(text, length - skip));
    app->view.cursor_y = area.y;
}

static size_t message_span(const char *message, int width)
{
    const char *next = strchr(message, '\n');
    size_t length = next ? (size_t)(next - message) : strlen(message);
    if (document_width(message, length) <= (size_t)width) return length;
    size_t fit = document_offset(message, length, (size_t)width);
    for (size_t split = fit; split > fit / 2; --split)
        if (message[split] == ' ') return split;
    return fit ? fit : 1;
}

static const char *next_message(const char *message, size_t span)
{
    message += span;
    return *message == ' ' || *message == '\n' ? message + 1 : message;
}

static void message_lines(App *app, Rect area, const char *message)
{
    Palette *p = &app->colors;
    Ink style = ink(p->text, p->panel, 0);
    if (area.w <= 0 || area.h <= 0) return;
    if (app->overlay == MESSAGE && app->dialog_scroll) {
        size_t count = 0;
        for (const char *line = message; *line; line = next_message(line, message_span(line, area.w)))
            ++count;
        size_t last_page = count > (size_t)area.h ? count - (size_t)area.h : 0;
        if (app->dialog_scroll > last_page) app->dialog_scroll = last_page;
        for (size_t line = 0; line < app->dialog_scroll; ++line)
            message = next_message(message, message_span(message, area.w));
    }
    for (int y = area.y; y < bottom(area) && *message; ++y) {
        char line[2048];
        size_t span = message_span(message, area.w);
        size_t take = span < sizeof(line) - 1 ? span : sizeof(line) - 1;
        memcpy(line, message, take);
        line[take] = 0;
        draw(app, area.x, y, area.w, line, style);
        message = next_message(message, span);
    }
}

static void dialog_results(App *app, Rect area)
{
    Palette *p = &app->colors;
    const char *colors = app->overlay == SETTINGS
        ? shdi_config_value(&active(app)->config, "workspace_ls_colors") : NULL;
    int32_t directory_color = shdi_ls_color(colors, "di"), file_color = shdi_ls_color(colors, "fi");
    size_t first = app->dialog_scroll;
    if (app->dialog_at < first) first = app->dialog_at;
    if (area.h > 0 && app->dialog_at >= first + (size_t)area.h)
        first = app->dialog_at - (size_t)area.h + 1;
    app->dialog_scroll = first;
    for (int offset = 0; offset < area.h; ++offset) {
        size_t index = first + (size_t)offset;
        int y = area.y + offset;
        const struct ShdiBinding *binding = NULL;
        const Action *action = NULL;
        if (app->overlay == HOTKEYS) binding = filtered_binding(app, index);
        else action = filtered_choice(app, index);
        if (!binding && !action) break;
        Ink style = index == app->dialog_at ? ink(p->accent, p->selected, INK_BOLD)
                                             : ink(p->text, p->panel, 0);
        if (app->overlay == SETTINGS && action) {
            int32_t color = !strcmp(action->id, "open-shared-rc") || !strcmp(action->id, "refresh")
                ? file_color : directory_color;
            if (color >= 0) style.fg = (uint32_t)color;
        }
        Rect row = {area.x, y, area.w, 1};
        screen_fill(&app->view, row, style);
        if (binding) {
            int combo = min(22, area.w / 3);
            draw(app, area.x + 1, y, combo - 1, binding->combo, style);
            const char *name = binding->executable ? binding->executable : binding->action;
            draw(app, area.x + combo, y, area.w - combo, name ? name : "Disabled", style);
        } else {
            draw(app, area.x + 1, y, area.w - 2, action->label, style);
        }
        hit(app, row, "@choice", (int)index);
    }
}

static void overlay(App *app)
{
    if (app->overlay == CLOSED || app->overlay == RENAME || app->view.cols < 8 || app->view.rows < 5) return;
    Palette *p = &app->colors;
    int max_width = app->overlay == HOTKEYS ? 100 : 72;
    int width = min(app->view.cols - 2, max_width);
    int height = min(app->view.rows - 2, app->overlay == PROMPT ? 8 : 22);
    if (app->overlay == WORKSPACE_PROMPT)
        height = min(height, active(app)->workspace_shell.output[0] ? 16 : 8);
    if (app->overlay == CHOICE || app->overlay == SETTINGS)
        height = min(height, max(7, (int)app->choice_count + 5));
    if (app->overlay == CONFIRM) height = min(height, 10);
    Rect panel = {(app->view.cols - width) / 2, (app->view.rows - height) / 2, width, height};
    app->hit_count = 0;
    app->view.cursor = false;
    dim_workspace(app);
    screen_fill(&app->view, panel, ink(p->text, p->panel, 0));
    dialog_border(app, panel);
    int x = panel.x + 2;
    int y = panel.y + 1;
    int usable = panel.w - 4;
    int limit = bottom(panel) - 1;
    const char *title = app->dialog_title;
    if (!title) {
        switch (app->overlay) {
        case PALETTE: title = "Commands"; break;
        case HOTKEYS: title = "Hotkeys"; break;
        case SETTINGS: title = "Settings"; break;
        default: title = "YHWH"; break;
        }
    }
    draw(app, x, y, usable - 3, title, ink(p->text, p->panel, INK_BOLD));
    button(app, right(panel) - 4, y, 3, "×", ink(p->muted, p->panel, 0), "@dismiss", 0);
    y += 2;
    if (y >= limit) return;
    if (app->overlay == WORKSPACE_PROMPT) {
        workspace_shell(app, (Rect){x, y, usable, limit - y}, NULL);
        return;
    }
    if (app->overlay == PALETTE || app->overlay == HOTKEYS || app->overlay == PROMPT) {
        dialog_entry(app, (Rect){x, y, usable, 1}, app->overlay != PROMPT);
        y += 2;
    }
    if (y >= limit) return;
    if (app->overlay == MESSAGE) {
        message_lines(app, (Rect){x, y, usable, limit - y - 1}, app->payload);
        button(app, right(panel) - 10, limit - 1, 8, "Close",
               ink(p->accent, p->selected, 0), "@dismiss", 0);
    } else if (app->overlay == PROMPT || app->overlay == CONFIRM) {
        if (app->overlay == CONFIRM)
            message_lines(app, (Rect){x, y, usable, limit - y - 1}, app->payload);
        int end = right(panel) - 2;
        end = from_right(app, end, x, limit - 1, "Cancel", ink(p->muted, p->panel, 0), "@dismiss");
        from_right(app, end, x, limit - 1, "Confirm", ink(p->accent, p->selected, 0), "@submit");
    } else {
        dialog_results(app, (Rect){x, y, usable, limit - y});
    }
}

void app_draw(App *app)
{
    app_layout(app);
    app->colors = theme_palette(app);
    app->view.cursor = false;
    app->view.bitmap_count = 0;
    app->hit_count = 0;
    Palette *p = &app->colors;
    if (app->terminal_only) {
        Rect area = {0, 0, app->view.cols, app->view.rows};
        app->program_rows[DOCUMENT] = area;
        app->view.navigation_grid = false;
        screen_fill(&app->view, area, ink(p->text, p->rail, 0));
        terminal_grid(app, active(app)->programs[DOCUMENT], area, true);
        return;
    }
    const struct shdi_content *content = active_content(app);
    const bool fullscreen = shdi_content_fullscreen(content);
    app->view.navigation_grid = app->shaddai && !app->light && !fullscreen;
    screen_fill(&app->view, (Rect){0, 0, app->view.cols, app->view.rows}, ink(p->text, p->bg, 0));
    if (!fullscreen) {
        if (app->shaddai) shaddai_title(app); else title(app);
        if (!app->shaddai || app->view.rows > 2) tabs(app);
        ribbon(app);
        files_view(app);
        if (!app->shaddai) footer(app);
        else if (app->view.rows > 1) shaddai_footer(app);
    }
    main_view(app);
    terminal_view(app);
    if (app->shaddai && !fullscreen) {
        if (app->view.navigation_grid) {
            shaddai_grid(app, app->main);
            shaddai_grid(app, app->file_preview);
        }
        shaddai_focus_frame(app);
    }
    if (app->overlay != CLOSED) app->view.bitmap_count = 0;
    overlay(app);
    if (app->recording && app->view.cols > 2 && app->view.rows > 0) {
        int row = app->view.rows - 1;
        uint32_t background = app->view.cells[row * app->view.cols + 2].ink.bg;
        draw(app, 2, row, 1, "●", ink(0xf32c3e, background, INK_BOLD));
    }
}
