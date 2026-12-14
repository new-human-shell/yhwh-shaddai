#ifndef SHDI_APP_H
#define SHDI_APP_H

#include "config.h"
#include "content.h"
#include "document.h"
#include "files.h"
#include "navigation.h"
#include "record.h"
#include "screen.h"
#include "terminal.h"
#include <limits.h>
#include <sys/types.h>

#define TAB_LIMIT 24
#define SHELL_LIMIT 12
#define HIT_LIMIT 512
#define SHELL_OUTPUT_LIMIT 32768

typedef enum { FILES, DOCUMENT, TERMINAL, NO_PANE } Pane;
typedef enum { SHELL_MODE, INITIAL_MODE, ETERNAL_MODE } TerminalMode;
typedef enum { CLOSED, PALETTE, HOTKEYS, SETTINGS, CHOICE, PROMPT, CONFIRM, MESSAGE, RENAME, WORKSPACE_PROMPT } Overlay;
typedef enum { EDIT_PLAIN, EDIT_VIM } EditorKeys;
typedef enum { VIM_NORMAL, VIM_INSERT, VIM_VISUAL } VimMode;

typedef struct {
    bool open;
    size_t cursor, scroll;
    int page_rows;
    char input[512], output[SHELL_OUTPUT_LIMIT];
} WorkspaceShell;

typedef struct {
    Browser browser;
    Document document;
    struct ShdiConfig config;
    struct shdi_content *content;
    ShdiTerminal *shells[SHELL_LIMIT], *eternal;
    ShdiTerminal *programs[3];
    char *program_names[3], *search;
    Strings playlist;
    size_t playlist_at;
    unsigned long navigation_id;
    size_t shell_count, shell;
    TerminalMode mode;
    EditorKeys editor_keys;
    VimMode vim;
    DocumentView editable_view;
    Pane focus, expanded, recent[3];
    bool files, terminal, zoomed, restore_files, restore_terminal, songs, workspace_preview;
    int files_width, terminal_height, last_click;
    int64_t last_click_at;
    char *preview_path, *preview_text, *preview_image;
    size_t preview_scroll;
    char *shell_sync, *previous_directory;
    int64_t sync_until;
    int64_t autosave_at;
    uint64_t autosave_revision;
    bool autosave_conflict;
    size_t selection_start;
    bool selection_active;
    char initial[512];
    size_t initial_end;
    char initial_output[2048];
    WorkspaceShell workspace_shell;
} Tab;

typedef struct { Rect area; const char *action; int value; } Hit;
typedef struct { const char *id, *label; } Action;

typedef struct {
    uint32_t bg, panel, rail, line, text, muted, faint, accent, selected, gold;
    uint32_t file_bg, file_text, file_muted, file_accent, file_selected, file_line;
} Palette;

typedef struct {
    Screen view;
    Palette colors;
    Navigation navigation;
    LocationHistory locations;
    unsigned long next_tab_id;
    Tab *tabs[TAB_LIMIT], *recently_closed;
    size_t count, current;
    struct shdi_content *player;
    ShdiRecorder *recorder;
    char *font;
    char *root;
    Strings clipboard;
    char *text_clipboard;
    bool cut, light, developer, running, dirty, snapshot, pasting, recording, shaddai;
    bool job_reports_directory;
    bool terminal_only;
    int program_status;
    int edition, resize_cells_x, resize_cells_y;
    int drag, drag_tab, drag_target;
    Rect rail, files, main, term, file_rows, editor_rows, media_rows, shell_rows, song_seek;
    Rect file_places, file_preview;
    Rect program_rows[3];
    Hit hits[HIT_LIMIT];
    size_t hit_count;
    Overlay overlay;
    const char *dialog_title, *dialog_action;
    const Action *choices;
    size_t choice_count, dialog_at, dialog_scroll;
    char entry[4096], payload[4096], notice[256];
    size_t entry_at;
    bool rename_selected;
    Strings completions;
    size_t completion_at, completion_start;
    int64_t notice_until;
    pid_t job;
    Tab *initial_job, *workspace_job;
    int job_fd, job_directory_fd;
    size_t job_length, job_directory_length;
    char job_output[SHELL_OUTPUT_LIMIT], job_title[96];
    char *job_start_directory;
    char job_directory[PATH_MAX + 1];
} App;

extern const Action commands[];
extern const size_t command_count;
extern const char *const edition_ids[], *const edition_names[];

static inline Tab *active(App *app) { return app->tabs[app->current]; }
static inline TerminalSize terminal_size(const App *app, int rows, int cols)
{
    bool pixels = app->view.raster || app->view.kitty;
    return (TerminalSize){.rows = rows, .cols = cols,
                          .cell_width = pixels ? app->view.cell_width : 0,
                          .cell_height = pixels ? app->view.cell_height : 0};
}

static inline struct shdi_content *active_content(App *app)
{
    return active(app)->songs ? app->player : active(app)->content;
}

int64_t milliseconds(void);
void app_notice(App *, const char *, ...);
ShdiTerminal *tab_terminal(Tab *);
const Action *filtered_choice(const App *, size_t);
const struct ShdiBinding *filtered_binding(const App *, size_t);
void app_layout(App *);
void app_draw(App *);
int file_columns(const App *);
int file_row_height(const App *);

#endif
