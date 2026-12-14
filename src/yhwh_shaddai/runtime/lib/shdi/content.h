#ifndef SHDI_CONTENT_H
#define SHDI_CONTENT_H

#include <stdbool.h>
#include "screen.h"

struct shdi_content;

enum shdi_content_style {
    SHDI_CONTENT_TEXT,
    SHDI_CONTENT_DIM,
    SHDI_CONTENT_ACCENT,
    SHDI_CONTENT_SELECTED,
    SHDI_CONTENT_TITLE,
    SHDI_CONTENT_ART,
    SHDI_CONTENT_PIXEL = 1 << 24
};

enum shdi_content_view {
    SHDI_CONTENT_NONE,
    SHDI_CONTENT_WELCOME,
    SHDI_CONTENT_INBOX,
    SHDI_CONTENT_SONGS,
    SHDI_CONTENT_VIDEO,
    SHDI_CONTENT_IMAGE,
    SHDI_CONTENT_PDF
};

typedef void (*shdi_content_text)(void *, int row, int col, const char *,
                                  enum shdi_content_style);

struct shdi_content *shdi_content_new(const char *root);
void shdi_content_free(struct shdi_content *);
void shdi_content_music_only(struct shdi_content *);
bool shdi_content_open_external(const char *target);
bool shdi_content_open(struct shdi_content *, enum shdi_content_view, const char *path);
enum shdi_content_view shdi_content_active_view(const struct shdi_content *);
bool shdi_content_action(struct shdi_content *, const char *action);
bool shdi_content_click(struct shdi_content *, int row, int col);
const char *shdi_content_command_at(const struct shdi_content *, int row, int col);
bool shdi_content_tick(struct shdi_content *);
int shdi_content_frame_fd(const struct shdi_content *);
void shdi_content_activity(struct shdi_content *, const char *feature);
void shdi_content_mode(struct shdi_content *, const char *mode, bool developer);
void shdi_content_background(struct shdi_content *, const char *name);
void shdi_content_render(struct shdi_content *, Screen *, Rect, void *context, shdi_content_text);
void shdi_wadi_render(int width, int height, void *context, shdi_content_text);
unsigned shdi_content_unread(const struct shdi_content *);
bool shdi_content_playing(const struct shdi_content *);
bool shdi_content_video_finished(const struct shdi_content *);
bool shdi_content_paused(const struct shdi_content *);
bool shdi_content_fullscreen(const struct shdi_content *);
double shdi_content_progress(const struct shdi_content *);
bool shdi_content_seek(struct shdi_content *, double fraction);
bool shdi_content_pdf_find(struct shdi_content *, const char *query);
const char *shdi_content_status(const struct shdi_content *);
char *shdi_content_word(const struct shdi_content *, const char *key);
const char *shdi_content_footer(const struct shdi_content *);

#endif
