#define _XOPEN_SOURCE 700

#include "raster.h"

#include <errno.h>
#include <stdlib.h>

#ifdef SHDI_HAVE_FREETYPE

#include "backdrop.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H

#include <limits.h>
#include <string.h>
#include <unistd.h>

#if defined(SHDI_HAVE_KMS) && defined(__linux__)
#define USE_KMS
#include "drm_uapi.h"
#include <fcntl.h>
#include <glob.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <signal.h>
#include <sys/ioctl.h>

struct scanout;
struct scanout *shaddai_kms_open(const char *, uint32_t *, uint32_t *);
int shaddai_kms_present(struct scanout *, const uint8_t *, const struct drm_clip_rect *, size_t);
void shaddai_kms_close(struct scanout *);
#endif

enum { FACE_LIMIT = 20, GLYPH_CACHE = 512, PIXEL_LIMIT = 8192, POINTER_PIXELS = 28 };

static bool shaddai_style;

void shdi_raster_set_shaddai(bool enabled)
{
    shaddai_style = enabled;
}

typedef struct {
    wchar_t code;
    unsigned style;
    int width, rows, left, top, advance;
    unsigned char *alpha;
    bool loaded;
} Glyph;

struct ShdiRaster {
    FT_Library library;
    FT_Face faces[FACE_LIMIT];
    unsigned face_count;
    Glyph glyphs[GLYPH_CACHE];
    uint32_t *image, *backdrop;
    Cell *last;
    int font_size;
    int width, height, padding_x, padding_y;
    int cell_width, cell_height, ascent;
    int cols, rows, cursor_x, cursor_y;
    Rect bitmap_damage;
    bool cursor, redraw, shaddai, auto_font, navigation_grid;
#ifdef USE_KMS
    struct scanout *scanout;
    char *card;
    struct vt_mode previous_vt;
    struct sigaction previous_release, previous_acquire;
    int tty, tty_number, events[2];
    bool owns_vt, handlers;
    int pointer_x, pointer_y, painted_x, painted_y;
    bool pointer, pointer_painted;
#endif
};

static bool add_font(ShdiRaster *raster, const char *font)
{
    FT_Face face;
    if (raster->face_count == FACE_LIMIT || !font || !*font ||
        FT_New_Face(raster->library, font, 0, &face))
        return false;
    if (!FT_IS_SCALABLE(face) || FT_Set_Pixel_Sizes(face, 0, (unsigned)raster->font_size)) {
        FT_Done_Face(face);
        return false;
    }
    raster->faces[raster->face_count++] = face;
    return true;
}

static bool add_bundled_font(ShdiRaster *raster, const char *relative)
{
    const char *root = getenv("YHWH_RUNTIME_ROOT");
    if (!root || !*root)
        root = getenv("YHWH_HOME");
    if (!root || !*root)
        return false;
    size_t n = strlen(root) + strlen(relative) + 1;
    char *filename = malloc(n);
    if (!filename)
        return false;
    snprintf(filename, n, "%s%s", root, relative);
    bool okay = add_font(raster, filename);
    free(filename);
    return okay;
}

static void host_fonts(ShdiRaster *raster)
{
    static const char *const fallbacks[] = {
        "/run/current-system/sw/share/fonts/truetype/NotoSansMono[wdth,wght].ttf",
        "/run/current-system/sw/share/fonts/truetype/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/System/Library/Fonts/Menlo.ttc",
    };
    for (size_t i = 0; !raster->face_count && i < sizeof fallbacks / sizeof fallbacks[0]; i++)
        add_font(raster, fallbacks[i]);
    if (!raster->face_count)
        add_bundled_font(raster, "/share/yhwh/fonts/mono-for-yhwh.woff2");
    if (!raster->face_count) {
        FILE *matches = popen("fc-match -f '%{file}\\n' monospace 2>/dev/null", "r");
        if (matches) {
            char *filename = NULL;
            size_t capacity = 0;
            if (getline(&filename, &capacity, matches) >= 0) {
                filename[strcspn(filename, "\r\n")] = '\0';
                add_font(raster, filename);
            }
            free(filename);
            pclose(matches);
        }
    }
    /* Prefer known local assets so a recording never has to rescan system fonts. */
    add_bundled_font(raster, "/share/yhwh/assets/Phoenician.ttf");
    add_bundled_font(raster, "/share/yhwh/fonts/yhwh-han.woff2");
    add_bundled_font(raster, "/share/yhwh/fonts/hebrew-david.ttf");
    add_bundled_font(raster, "/share/yhwh/fonts/noto-sans-cuneiform-regular.ttf");
    add_bundled_font(raster, "/share/yhwh/fonts/arabic-amiri-regular.ttf");
    add_font(raster, "/run/current-system/sw/share/fonts/truetype/NotoSansSymbols[wght].ttf");
    add_font(raster, "/run/current-system/sw/share/fonts/truetype/NotoSansSymbols2-Regular.ttf");
    add_font(raster, "/run/current-system/sw/share/fonts/truetype/DejaVuSans.ttf");
    add_font(raster, "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf");
}

static int ceil_px(FT_Pos value)
{
    return (int)((value + 63) / 64);
}

static bool metrics(ShdiRaster *raster)
{
    FT_Face primary = raster->faces[0];
    const FT_Size_Metrics *metrics = &primary->size->metrics;
    raster->cell_width = ceil_px(metrics->max_advance);
    if (FT_Load_Char(primary, 'M', FT_LOAD_DEFAULT) == 0)
        raster->cell_width = ceil_px(primary->glyph->advance.x);
    int ascent = ceil_px(metrics->ascender);
    int descent = ceil_px(-metrics->descender);
    raster->cell_height = ceil_px(metrics->height);
    if (raster->shaddai)
        raster->cell_height = raster->font_size + (raster->font_size / 3 > 5 ? raster->font_size / 3 : 5);
    if (raster->cell_height < ascent + descent)
        raster->cell_height = ascent + descent;
    raster->ascent = ascent + (raster->cell_height - ascent - descent) / 2;
    return raster->cell_width > 0 && raster->cell_height > 0;
}

static void shaddai_fonts(ShdiRaster *raster)
{
    if (add_font(raster, "/run/current-system/sw/share/fonts/truetype/IBMPlexMono-Regular.ttf"))
        return;
    FILE *match = popen("fc-match -f '%{file}\\n' 'IBM Plex Mono:style=Regular' 2>/dev/null", "r");
    if (!match) return;
    char *path = NULL;
    size_t capacity = 0;
    if (getline(&path, &capacity, match) >= 0) {
        path[strcspn(path, "\r\n")] = '\0';
        add_font(raster, path);
    }
    free(path);
    pclose(match);
}

static ShdiRaster *raster_new(const char *font, int pixels)
{
    bool automatic = !pixels;
    if (!pixels)
        pixels = 16;
    if (pixels < 6 || pixels > 128) {
        errno = EINVAL;
        return NULL;
    }
    ShdiRaster *raster = calloc(1, sizeof *raster);
    if (!raster)
        return NULL;
#ifdef USE_KMS
    raster->tty = -1;
    raster->events[0] = raster->events[1] = -1;
#endif
    raster->font_size = pixels;
    raster->shaddai = shaddai_style;
    raster->auto_font = automatic;
    if (FT_Init_FreeType(&raster->library)) {
        free(raster);
        errno = EIO;
        return NULL;
    }
    if (font && *font && !add_font(raster, font)) {
        shdi_raster_close(raster);
        errno = ENOENT;
        return NULL;
    }
    if (!raster->face_count && raster->shaddai)
        shaddai_fonts(raster);
    host_fonts(raster);
    if (!raster->face_count) {
        shdi_raster_close(raster);
        errno = ENOENT;
        return NULL;
    }
    if (!metrics(raster)) {
        shdi_raster_close(raster);
        errno = EINVAL;
        return NULL;
    }
    return raster;
}

static bool raster_buffer(ShdiRaster *raster, int width, int height, int cols, int rows)
{
    if (width < 1 || height < 1 || width > PIXEL_LIMIT || height > PIXEL_LIMIT
        || cols < 1 || rows < 1 || cols > 512 || rows > 256) {
        errno = EINVAL;
        return false;
    }
    uint32_t *image = calloc((size_t)width * height, sizeof *image);
    Cell *last = calloc((size_t)cols * rows, sizeof *last);
    if (!image || !last) {
        free(image);
        free(last);
        return false;
    }
    free(raster->image);
    free(raster->last);
    free(raster->backdrop);
    raster->backdrop = NULL;
    raster->width = width;
    raster->height = height;
    raster->cols = cols;
    raster->rows = rows;
    raster->padding_x = (width - cols * raster->cell_width) / 2;
    raster->padding_y = (height - rows * raster->cell_height) / 2;
    raster->image = image;
    raster->last = last;
    raster->navigation_grid = false;
    raster->redraw = true;
    return true;
}

ShdiRaster *shdi_raster_snapshot(const char *font, int pixels, int cols, int rows)
{
    if (cols < 1 || cols > 512 || rows < 1 || rows > 256) {
        errno = EINVAL;
        return NULL;
    }
    ShdiRaster *raster = raster_new(font, pixels);
    int margin = raster && raster->shaddai ? 24 : 0;
    if (raster && !raster_buffer(raster, cols * raster->cell_width + margin,
                                rows * raster->cell_height + margin, cols, rows)) {
        int error = errno;
        shdi_raster_close(raster);
        errno = error;
        return NULL;
    }
    return raster;
}

#ifdef USE_KMS
static volatile sig_atomic_t console_signal_fd = -1;

static void console_signal(int signal)
{
    int error = errno;
    const char event = signal == SIGUSR1 ? 'r' : 'a';
    int fd = console_signal_fd;
    if (fd >= 0) {
        ssize_t queued = write(fd, &event, 1);
        (void)queued;
    }
    errno = error;
}

static bool active_console(int fd, int tty_number)
{
    struct vt_stat vt;
    return ioctl(fd, VT_GETSTATE, &vt) == 0 && vt.v_active == tty_number;
}

static bool open_console(ShdiRaster *raster)
{
    int number = shdi_console_number(STDIN_FILENO);
    if (!number) {
        errno = ENOTTY;
        return false;
    }
    raster->tty = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
    if (raster->tty < 0)
        return false;
    raster->tty_number = number;
    return true;
}

static bool claim_console(ShdiRaster *raster)
{
    int number = raster->tty_number;
    if (!active_console(raster->tty, number) || tcgetpgrp(raster->tty) != getpgrp()) {
        errno = EBUSY;
        return false;
    }
    int tty_mode;
    if (ioctl(raster->tty, KDGETMODE, &tty_mode) < 0
        || ioctl(raster->tty, VT_GETMODE, &raster->previous_vt) < 0)
        return false;
    if (tty_mode != KD_TEXT || raster->previous_vt.mode != VT_AUTO) {
        errno = EBUSY;
        return false;
    }
    struct vt_mode mode = { .mode = VT_PROCESS, .relsig = SIGUSR1, .acqsig = SIGUSR2 };
    if (ioctl(raster->tty, VT_SETMODE, &mode) < 0)
        return false;
    raster->owns_vt = true;
    if (!active_console(raster->tty, raster->tty_number)) {
        errno = EBUSY;
        return false;
    }
    return true;
}

static bool track_console(ShdiRaster *raster)
{
    if (console_signal_fd >= 0) {
        errno = EBUSY;
        return false;
    }
    if (pipe(raster->events) < 0)
        return false;
    for (int i = 0; i < 2; i++)
        if (fcntl(raster->events[i], F_SETFD, FD_CLOEXEC) < 0
            || fcntl(raster->events[i], F_SETFL, O_NONBLOCK) < 0)
            return false;
    struct sigaction action = { .sa_handler = console_signal };
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGUSR1, &action, &raster->previous_release) < 0)
        return false;
    if (sigaction(SIGUSR2, &action, &raster->previous_acquire) < 0) {
        int error = errno;
        sigaction(SIGUSR1, &raster->previous_release, NULL);
        errno = error;
        return false;
    }
    raster->handlers = true;
    console_signal_fd = raster->events[1];
    return true;
}

static struct scanout *open_card(const char *card, uint32_t *width, uint32_t *height)
{
    if (card && *card)
        return shaddai_kms_open(card, width, height);
    glob_t cards;
    if (glob("/dev/dri/card[0-9]*", 0, NULL, &cards)) {
        errno = ENODEV;
        return NULL;
    }
    struct scanout *scanout = NULL;
    int error = ENODEV;
    for (size_t i = 0; i < cards.gl_pathc && !scanout; i++) {
        scanout = shaddai_kms_open(cards.gl_pathv[i], width, height);
        if (!scanout && errno != ENODEV)
            error = errno;
    }
    globfree(&cards);
    if (!scanout)
        errno = error;
    return scanout;
}

static int within(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static bool set_console_grid(ShdiRaster *raster, int width, int height)
{
    if (width < 1 || height < 1 || width > PIXEL_LIMIT || height > PIXEL_LIMIT) {
        errno = EINVAL;
        return false;
    }
    if (raster->shaddai && raster->auto_font) {
        int pixels = within((height * 22 + 500) / 1000, 13, 72);
        if (raster->font_size != pixels) {
            raster->font_size = pixels;
            for (unsigned i = 0; i < raster->face_count; i++)
                FT_Set_Pixel_Sizes(raster->faces[i], 0, (unsigned)pixels);
            for (unsigned i = 0; i < GLYPH_CACHE; i++) {
                free(raster->glyphs[i].alpha);
                raster->glyphs[i] = (Glyph){0};
            }
        }
    }
    if (!metrics(raster)) {
        errno = EINVAL;
        return false;
    }
    int margin = raster->shaddai ? (height / 45 > 12 ? height / 45 : 12) : 0;
    int horizontal = width - 2 * margin, vertical = height - 2 * margin;
    int cols = within(horizontal / raster->cell_width, 0, 512);
    int rows = within(vertical / raster->cell_height, 0, 256);
    struct winsize grid;
    if (raster->shaddai && ioctl(raster->tty, TIOCGWINSZ, &grid) == 0) {
        /* Legacy Shaddai gives each console mouse cell room on the display. */
        if (grid.ws_col && cols > grid.ws_col) {
            cols = grid.ws_col;
            raster->cell_width = horizontal / cols;
        }
        if (grid.ws_row && rows > grid.ws_row) {
            int previous = raster->cell_height;
            rows = grid.ws_row;
            raster->cell_height = vertical / rows;
            raster->ascent += (raster->cell_height - previous) / 2;
        }
    }
    raster->pointer = raster->pointer_painted = false;
    return raster_buffer(raster, width, height, cols, rows);
}

static void drop_scanout(ShdiRaster *raster)
{
    if (raster->scanout) {
        shaddai_kms_close(raster->scanout);
        raster->scanout = NULL;
    }
}

static bool start_scanout(ShdiRaster *raster)
{
    uint32_t width, height;
    raster->scanout = open_card(raster->card, &width, &height);
    return raster->scanout && set_console_grid(raster, (int)width, (int)height);
}
#endif

ShdiRaster *shdi_raster_drm(const char *card, const char *font, int pixels)
{
#ifdef USE_KMS
    if (!isatty(STDIN_FILENO)) {
        errno = ENOTTY;
        return NULL;
    }
    ShdiRaster *raster = raster_new(font, pixels);
    if (!raster)
        return NULL;
    if (card && *card)
        raster->card = strdup(card);
    if ((card && *card && !raster->card)
        || !open_console(raster) || !track_console(raster) || !claim_console(raster) || !start_scanout(raster)) {
        int error = errno;
        shdi_raster_close(raster);
        errno = error;
        return NULL;
    }
    return raster;
#else
    (void)card;
    (void)font;
    (void)pixels;
    errno = ENOSYS;
    return NULL;
#endif
}

void shdi_raster_size(const ShdiRaster *raster, int *cols, int *rows)
{
    *cols = raster->cols;
    *rows = raster->rows;
}

void shdi_raster_cell_size(const ShdiRaster *raster, int *width, int *height)
{
    *width = raster->cell_width;
    *height = raster->cell_height;
}

int shdi_raster_event_fd(const ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster)
        return raster->events[0];
#else
    (void)raster;
#endif
    return -1;
}

bool shdi_raster_service(ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster && raster->owns_vt) {
        unsigned char requests[16];
        ssize_t count;
        while ((count = read(raster->events[0], requests, sizeof requests)) > 0) {
            for (ssize_t i = 0; i < count; i++) {
                if (requests[i] == 'r') {
                    drop_scanout(raster);
                    if (ioctl(raster->tty, VT_RELDISP, 1) < 0)
                        return false;
                } else {
                    if (ioctl(raster->tty, VT_RELDISP, VT_ACKACQ) < 0)
                        return false;
                    if (!raster->scanout && !start_scanout(raster))
                        return false;
                    raster->redraw = true;
                }
            }
        }
        if (count < 0 && errno != EAGAIN && errno != EINTR)
            return false;
    }
#else
    (void)raster;
#endif
    return true;
}

bool shdi_raster_suspend(ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster && raster->owns_vt) {
        drop_scanout(raster);
        if (ioctl(raster->tty, VT_SETMODE, &raster->previous_vt) < 0)
            return false;
        raster->owns_vt = false;
        char pending[16];
        while (read(raster->events[0], pending, sizeof pending) > 0) {}
    }
#else
    (void)raster;
#endif
    return true;
}

bool shdi_raster_resume(ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster && raster->handlers && !raster->owns_vt)
        return claim_console(raster) && start_scanout(raster);
#else
    (void)raster;
#endif
    return true;
}

void shdi_raster_close(ShdiRaster *raster)
{
    if (!raster)
        return;
#ifdef USE_KMS
    shdi_raster_suspend(raster);
    if (raster->handlers) {
        console_signal_fd = -1;
        sigaction(SIGUSR1, &raster->previous_release, NULL);
        sigaction(SIGUSR2, &raster->previous_acquire, NULL);
    }
    for (int i = 0; i < 2; i++)
        if (raster->events[i] >= 0)
            close(raster->events[i]);
    if (raster->tty >= 0)
        close(raster->tty);
    free(raster->card);
#endif
    for (size_t i = 0; i < GLYPH_CACHE; i++)
        free(raster->glyphs[i].alpha);
    for (unsigned i = 0; i < raster->face_count; i++)
        FT_Done_Face(raster->faces[i]);
    FT_Done_FreeType(raster->library);
    free(raster->last);
    free(raster->image);
    free(raster->backdrop);
    free(raster);
}

static FT_GlyphSlot load_glyph(ShdiRaster *raster, wchar_t code, unsigned style)
{
    for (unsigned i = 0; i < raster->face_count; i++) {
        FT_Face face = raster->faces[i];
        FT_UInt index = FT_Get_Char_Index(face, (FT_ULong)code);
        if (!index || FT_Load_Glyph(face, index, FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP))
            continue;
        if (style & INK_BOLD)
            FT_GlyphSlot_Embolden(face->glyph);
        if (style & INK_ITALIC)
            FT_GlyphSlot_Oblique(face->glyph);
        if (!FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL))
            return face->glyph;
    }
    return NULL;
}

static const Glyph *cached_glyph(ShdiRaster *raster, wchar_t code, unsigned style)
{
    style &= INK_BOLD | INK_ITALIC;
    unsigned index = ((uint32_t)code * 37 + style) % GLYPH_CACHE;
    Glyph *glyph = &raster->glyphs[index];
    if (glyph->loaded && glyph->code == code && glyph->style == style)
        return glyph;

    free(glyph->alpha);
    *glyph = (Glyph){ .code = code, .style = style, .loaded = true };
    FT_GlyphSlot slot = load_glyph(raster, code, style);
    if (!slot && code == 0xff0b)
        slot = load_glyph(raster, L'+', style);
    if (!slot && code > 127 && wcwidth(code) != 0)
        slot = load_glyph(raster, '?', style);
    if (!slot)
        return glyph;

    const FT_Bitmap *bitmap = &slot->bitmap;
    if (bitmap->width > 512 || bitmap->rows > 512 ||
        (bitmap->pixel_mode != FT_PIXEL_MODE_GRAY && bitmap->pixel_mode != FT_PIXEL_MODE_MONO))
        return glyph;
    glyph->left = slot->bitmap_left;
    glyph->top = slot->bitmap_top;
    glyph->advance = ceil_px(slot->advance.x);
    glyph->width = (int)bitmap->width;
    glyph->rows = (int)bitmap->rows;
    if (!glyph->width || !glyph->rows)
        return glyph;
    glyph->alpha = malloc((size_t)glyph->width * glyph->rows);
    if (!glyph->alpha)
        return glyph;

    int stride = bitmap->pitch;
    for (int row = 0; row < glyph->rows; row++) {
        const unsigned char *src = bitmap->buffer +
            (stride < 0 ? (size_t)(glyph->rows - 1 - row) * -stride : (size_t)row * stride);
        unsigned char *dest = glyph->alpha + (size_t)row * glyph->width;
        if (bitmap->pixel_mode == FT_PIXEL_MODE_GRAY)
            memcpy(dest, src, (size_t)glyph->width);
        else
            for (int col = 0; col < glyph->width; col++)
                dest[col] = (src[col / 8] & (0x80 >> (col % 8))) ? 255 : 0;
    }
    return glyph;
}

static uint32_t blend(uint32_t from, uint32_t to, unsigned alpha)
{
    uint32_t color = 0;
    for (unsigned shift = 0; shift <= 16; shift += 8) {
        unsigned a = (from >> shift) & 0xff;
        unsigned b = (to >> shift) & 0xff;
        color |= ((a * (255 - alpha) + b * alpha + 127) / 255) << shift;
    }
    return color;
}

static void fill(ShdiRaster *raster, int x, int y, int width, int height, uint32_t color)
{
    for (int row = y; row < y + height; row++) {
        uint32_t *pixel = raster->image + (size_t)row * raster->width + x;
        for (int col = 0; col < width; col++)
            pixel[col] = color;
    }
}

static void paint_glyph(ShdiRaster *raster, const Glyph *glyph, Rect cell, uint32_t ink, bool mark)
{
    if (!glyph->alpha)
        return;
    int origin = cell.x + (mark ? cell.w / 2 : (cell.w - glyph->advance) / 2);
    int glyph_x = origin + glyph->left;
    int glyph_y = cell.y + raster->ascent - glyph->top;
    for (int row = 0; row < glyph->rows; row++) {
        int dy = glyph_y + row;
        if (dy < cell.y || dy >= cell.y + cell.h)
            continue;
        for (int col = 0; col < glyph->width; col++) {
            int dx = glyph_x + col;
            if (dx < cell.x || dx >= cell.x + cell.w)
                continue;
            unsigned alpha = glyph->alpha[(size_t)row * glyph->width + col];
            if (alpha) {
                uint32_t *pixel = raster->image + (size_t)dy * raster->width + dx;
                *pixel = blend(*pixel, ink, alpha);
            }
        }
    }
}

static void paint_braille(ShdiRaster *raster, Rect cell, unsigned dots, uint32_t ink)
{
    static const unsigned masks[4][2] = {{1, 8}, {2, 16}, {4, 32}, {64, 128}};
    /* Draw the Wadi grid identically even when the font lacks Braille. */
    int radius = cell.w * 3;
    if (radius > cell.h * 3 / 2)
        radius = cell.h * 3 / 2;
    int inner = radius > 8 ? (radius - 8) * (radius - 8) : 0;
    int outer = (radius + 8) * (radius + 8);
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 2; col++) {
            if (!(dots & masks[row][col]))
                continue;
            int cx = (col * 2 + 1) * cell.w * 4;
            int cy = (row * 2 + 1) * cell.h * 2;
            int left = (cx - radius - 8) / 16, top = (cy - radius - 8) / 16;
            int right = (cx + radius + 8) / 16, bottom = (cy + radius + 8) / 16;
            for (int y = top < 0 ? 0 : top; y <= bottom && y < cell.h; y++) {
                int dy = y * 16 + 8 - cy;
                for (int x = left < 0 ? 0 : left; x <= right && x < cell.w; x++) {
                    int dx = x * 16 + 8 - cx, distance = dx * dx + dy * dy;
                    if (distance < outer) {
                        unsigned alpha = distance <= inner ? 255 : 255 * (outer - distance) / (outer - inner);
                        uint32_t *pixel = raster->image + (size_t)(cell.y + y) * raster->width + cell.x + x;
                        *pixel = blend(*pixel, ink, alpha);
                    }
                }
            }
        }
    }
}

static bool paint_rule(ShdiRaster *raster, Rect cell, wchar_t code, uint32_t ink)
{
    /* A line still reaches the cell edge when adjacent cells use different fonts. */
    int x = cell.x, y = cell.y, width = cell.w, height = cell.h;
    if (code == L'─' || code == L'━')
        fill(raster, x, y + height / 2, width, code == L'━' && height > 2 ? 2 : 1, ink);
    else if (code == L'│')
        fill(raster, x + width / 2, y, 1, height, ink);
    else if (code == L'▏')
        fill(raster, x, y, width / 8 > 1 ? width / 8 : 1, height, ink);
    else return false;
    return true;
}

static void paint_cell(ShdiRaster *raster, const Cell *cell, int x, int y)
{
    if (!cell->width)
        return;
    unsigned columns = cell->width > 1 && x + 1 < raster->cols ? 2 : 1;
    Rect area = {
        raster->padding_x + x * raster->cell_width,
        raster->padding_y + y * raster->cell_height,
        raster->cell_width * (int)columns,
        raster->cell_height,
    };
    uint32_t ink = cell->ink.attrs & INK_DIM ? blend(cell->ink.bg, cell->ink.fg, 145) : cell->ink.fg;
    for (unsigned i = 0; i < 4 && cell->text[i]; i++) {
        wchar_t code = cell->text[i];
        if (code >= 0x2800 && code <= 0x28ff)
            paint_braille(raster, area, (unsigned)code - 0x2800, ink);
        else if (code != L' ' && !paint_rule(raster, area, code, ink))
            paint_glyph(raster, cached_glyph(raster, code, cell->ink.attrs), area, ink, i > 0);
    }
    if (cell->ink.attrs & INK_UNDERLINE)
        fill(raster, area.x, area.y + area.h - 2, area.w, 1, ink);
    if (cell->ink.attrs & INK_STRIKE)
        fill(raster, area.x, area.y + area.h / 2, area.w, 1, ink);
}

static bool same_cell(const Cell *a, const Cell *b)
{
    return a->width == b->width && a->ink.fg == b->ink.fg && a->ink.bg == b->ink.bg
        && a->ink.attrs == b->ink.attrs && !wcscmp(a->text, b->text);
}

#ifdef USE_KMS
static Rect pointer_rect(const ShdiRaster *raster, int x, int y)
{
    int pixels = within(raster->cell_height, 13, POINTER_PIXELS);
    return (Rect){x, y, within(raster->width - x, 0, pixels), within(raster->height - y, 0, pixels)};
}

static struct drm_clip_rect clip(Rect area)
{
    return (struct drm_clip_rect){area.x, area.y, area.x + area.w, area.y + area.h};
}

static bool pointer_pixel(int x, int y)
{
    return x >= 0 && y >= 0 &&
        ((x * 2 <= y * 3 && y < 13) || (x * 3 <= (22 - y) * 2 && y >= 13 && x <= 4) ||
         (y >= 11 && y <= 24 && x >= (y - 11) / 2 && x <= (y - 11) / 2 + 4));
}

static bool present_damage(ShdiRaster *raster, struct drm_clip_rect *damage, size_t count)
{
    if (!raster->scanout || !active_console(raster->tty, raster->tty_number)) {
        if (raster->owns_vt && !raster->scanout)
            raster->redraw = true;
        return true;
    }
    int x = raster->pointer_x / 100, y = raster->pointer_y / 100;
    bool moved = raster->pointer != raster->pointer_painted ||
        (raster->pointer && (x != raster->painted_x || y != raster->painted_y));
    if (moved && raster->pointer_painted)
        damage[count++] = clip(pointer_rect(raster, raster->painted_x, raster->painted_y));
    Rect area = pointer_rect(raster, x, y);
    if (moved && raster->pointer)
        damage[count++] = clip(area);
    if (!count)
        return true;

    /* Composite the pointer for scanout and keep the backing image unchanged. */
    uint32_t under[POINTER_PIXELS * POINTER_PIXELS];
    if (raster->pointer) {
        int scale = within(raster->cell_height, 13, POINTER_PIXELS);
        uint32_t color = raster->shaddai ? 0x7ce8e0 : 0xefefef;
        for (int py = 0; py < area.h; py++) {
            uint32_t *pixels = raster->image + (size_t)(area.y + py) * raster->width + area.x;
            memcpy(under + py * POINTER_PIXELS, pixels, (size_t)area.w * sizeof *under);
            for (int px = 0; px < area.w; px++) {
                int sx = px * 26 / scale - 1, sy = py * 26 / scale - 1;
                if (pointer_pixel(sx, sy))
                    pixels[px] = color;
                else if (pointer_pixel(sx - 1, sy) || pointer_pixel(sx + 1, sy) ||
                         pointer_pixel(sx, sy - 1) || pointer_pixel(sx, sy + 1))
                    pixels[px] = 0x0a1624;
            }
        }
    }

    bool okay = shaddai_kms_present(raster->scanout, (const uint8_t *)raster->image, damage, count) == 0;
    if (raster->pointer)
        for (int py = 0; py < area.h; py++) {
            uint32_t *pixels = raster->image + (size_t)(area.y + py) * raster->width + area.x;
            memcpy(pixels, under + py * POINTER_PIXELS, (size_t)area.w * sizeof *under);
        }
    if (okay) {
        raster->pointer_painted = raster->pointer;
        raster->painted_x = x;
        raster->painted_y = y;
    }
    return okay;
}
#endif

void shdi_raster_pointer(ShdiRaster *raster, int grid_cols, int grid_rows, int x, int y,
                         int dx, int dy, int sensitivity, int *col, int *row)
{
#ifdef USE_KMS
    if (raster && raster->owns_vt) {
        int width = raster->cell_width * raster->cols, height = raster->cell_height * raster->rows;
        int ox = raster->padding_x * 100, oy = raster->padding_y * 100;
        if (!raster->pointer) {
            int cols = grid_cols > 0 ? grid_cols : raster->cols;
            int rows = grid_rows > 0 ? grid_rows : raster->rows;
            raster->pointer_x = ox + (int)((int64_t)(2 * within(x, 1, cols) - 1) * width * 50 / cols);
            raster->pointer_y = oy + (int)((int64_t)(2 * within(y, 1, rows) - 1) * height * 50 / rows);
        } else {
            sensitivity = within(sensitivity, 50, 400);
            int step_x = raster->cell_width / 3, step_y = raster->cell_height / 3;
            raster->pointer_x += dx * (step_x > 0 ? step_x : 1) * sensitivity;
            raster->pointer_y += dy * (step_y > 0 ? step_y : 1) * sensitivity;
        }
        raster->pointer_x = within(raster->pointer_x, ox, ox + width * 100 - 1);
        raster->pointer_y = within(raster->pointer_y, oy, oy + height * 100 - 1);
        raster->pointer = true;
        *col = (raster->pointer_x - ox) / (raster->cell_width * 100);
        *row = (raster->pointer_y - oy) / (raster->cell_height * 100);
        return;
    }
#endif
    (void)raster;
    (void)grid_cols;
    (void)grid_rows;
    (void)dx;
    (void)dy;
    (void)sensitivity;
    *col = x - 1;
    *row = y - 1;
}

bool shdi_raster_pointer_present(ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster && (raster->pointer || raster->pointer_painted) && !raster->redraw) {
        struct drm_clip_rect damage[2];
        return present_damage(raster, damage, 0);
    }
#else
    (void)raster;
#endif
    return true;
}

bool shdi_raster_pointer_clear(ShdiRaster *raster)
{
#ifdef USE_KMS
    if (raster) raster->pointer = false;
#endif
    return shdi_raster_pointer_present(raster);
}

static Rect bitmap_damage(const Screen *screen)
{
    int left = screen->cols, top = screen->rows, right = 0, bottom = 0;
    for (unsigned i = 0; i < screen->bitmap_count; ++i) {
        Rect clip = screen->bitmaps[i].clip;
        int x = clip.x / screen->cell_width, y = clip.y / screen->cell_height;
        int end_x = (clip.x + clip.w + screen->cell_width - 1) / screen->cell_width;
        int end_y = (clip.y + clip.h + screen->cell_height - 1) / screen->cell_height;
        if (x < left) left = x;
        if (y < top) top = y;
        if (end_x > right) right = end_x;
        if (end_y > bottom) bottom = end_y;
    }
    return right > left && bottom > top ? (Rect){left, top, right - left, bottom - top} : (Rect){0};
}

static Rect raster_rect(const ShdiRaster *raster, const Screen *screen, Rect rect)
{
    int x = rect.x * raster->cell_width / screen->cell_width;
    int y = rect.y * raster->cell_height / screen->cell_height;
    int right = (rect.x + rect.w) * raster->cell_width / screen->cell_width;
    int bottom = (rect.y + rect.h) * raster->cell_height / screen->cell_height;
    return (Rect){x, y, right - x, bottom - y};
}

static void paint_bitmaps(ShdiRaster *raster, const Screen *screen)
{
    Rect bounds = {0, 0, raster->cols * raster->cell_width, raster->rows * raster->cell_height};
    for (unsigned i = 0; i < screen->bitmap_count; ++i) {
        Bitmap bitmap = screen->bitmaps[i];
        bitmap.destination = raster_rect(raster, screen, bitmap.destination);
        Rect clip = rect_intersection(raster_rect(raster, screen, bitmap.clip), bounds);
        for (int y = clip.y; y < clip.y + clip.h; ++y) {
            uint32_t *line = raster->image +
                (size_t)(raster->padding_y + y) * raster->width + raster->padding_x;
            for (int x = clip.x; x < clip.x + clip.w; ++x)
                line[x] = bitmap_pixel(&bitmap, x, y, line[x]);
        }
    }
}

bool shdi_raster_present(ShdiRaster *raster, const Screen *screen)
{
    if (!screen->cells || screen->cols != raster->cols || screen->rows != raster->rows) {
        errno = EINVAL;
        return false;
    }
#ifdef USE_KMS
    if (raster->owns_vt && (!raster->scanout || !active_console(raster->tty, raster->tty_number))) {
        raster->redraw = true;
        return true;
    }
    struct drm_clip_rect damage[256 + 2];
    size_t damaged = 0;
#endif
    bool full = raster->redraw || raster->navigation_grid != screen->navigation_grid;
    if (raster->navigation_grid != screen->navigation_grid) {
        raster->navigation_grid = screen->navigation_grid;
        if (screen->navigation_grid) {
            raster->backdrop = malloc((size_t)raster->width * raster->height * sizeof *raster->backdrop);
            if (raster->backdrop)
                shaddai_backdrop(raster->backdrop, raster->width, raster->height, raster->padding_x,
                                raster->padding_y, raster->cell_width, raster->cell_height,
                                raster->cols, raster->rows);
        } else {
            free(raster->backdrop);
            raster->backdrop = NULL;
        }
    }
    if (full) {
        if (raster->backdrop)
            memcpy(raster->image, raster->backdrop, (size_t)raster->width * raster->height * sizeof *raster->image);
        else
            fill(raster, 0, 0, raster->width, raster->height, screen->cells[0].ink.bg);
    }
    Rect image = bitmap_damage(screen);
    for (int y = 0; y < screen->rows; y++) {
        const Cell *cells = screen->cells + y * screen->cols;
        const Cell *prior = raster->last + y * screen->cols;
        int first = full ? 0 : screen->cols;
        int last = full ? screen->cols - 1 : -1;
        if (!full) {
            for (int x = 0; x < screen->cols; x++) {
                bool cursor = screen->cursor && screen->cursor_x == x && screen->cursor_y == y;
                bool before = raster->cursor && raster->cursor_x == x && raster->cursor_y == y;
                if (!inside(image, x, y) && !inside(raster->bitmap_damage, x, y) &&
                    same_cell(&cells[x], &prior[x]) && cursor == before)
                    continue;
                if (x < first)
                    first = x;
                last = x;
            }
        }
        if (first > last)
            continue;
        if (first && (!cells[first].width || !prior[first].width))
            first--;
        if (last + 1 < screen->cols && (cells[last].width == 2 || prior[last].width == 2))
            last++;
        int top = raster->padding_y + y * raster->cell_height;
        for (int x = first; x <= last; x++) {
            int left = raster->padding_x + x * raster->cell_width;
            if ((cells[x].ink.attrs & INK_BACKDROP) && raster->backdrop) {
                for (int py = top; py < top + raster->cell_height; py++) {
                    size_t offset = (size_t)py * raster->width + left;
                    memcpy(raster->image + offset, raster->backdrop + offset,
                           (size_t)raster->cell_width * sizeof *raster->image);
                }
            } else
                fill(raster, left, top, raster->cell_width, raster->cell_height, cells[x].ink.bg);
        }
        for (int x = first; x <= last; x++)
            paint_cell(raster, &cells[x], x, y);
        if (screen->cursor && screen->cursor_y == y && screen->cursor_x >= first && screen->cursor_x <= last) {
            int x = raster->padding_x + screen->cursor_x * raster->cell_width;
            fill(raster, x, top + 1, 2, raster->cell_height - 2, cells[screen->cursor_x].ink.fg);
        }
#ifdef USE_KMS
        damage[damaged++] = (struct drm_clip_rect){
            (uint16_t)(raster->padding_x + first * raster->cell_width), (uint16_t)top,
            (uint16_t)(raster->padding_x + (last + 1) * raster->cell_width),
            (uint16_t)(top + raster->cell_height),
        };
#endif
    }
    paint_bitmaps(raster, screen);
    raster->bitmap_damage = image;
#ifdef USE_KMS
    if (raster->scanout) {
        if (full) {
            damage[0] = (struct drm_clip_rect){0, 0, (uint16_t)raster->width, (uint16_t)raster->height};
            damaged = 1;
        }
        if (!present_damage(raster, damage, damaged)) {
            raster->redraw = true;
            return false;
        }
    }
#endif
    memcpy(raster->last, screen->cells, (size_t)screen->cols * screen->rows * sizeof *raster->last);
    raster->cursor = screen->cursor;
    raster->cursor_x = screen->cursor_x;
    raster->cursor_y = screen->cursor_y;
    raster->redraw = false;
    return true;
}

bool shdi_raster_write_ppm(const ShdiRaster *raster, FILE *stream)
{
    unsigned char *row = malloc((size_t)raster->width * 3);
    if (!row)
        return false;
    bool ok = fprintf(stream, "P6\n%d %d\n255\n", raster->width, raster->height) > 0;
    for (int y = 0; ok && y < raster->height; y++) {
        for (int x = 0; x < raster->width; x++) {
            uint32_t color = raster->image[y * raster->width + x];
            row[x * 3] = (unsigned char)(color >> 16);
            row[x * 3 + 1] = (unsigned char)(color >> 8);
            row[x * 3 + 2] = (unsigned char)color;
        }
        ok = fwrite(row, 3, (size_t)raster->width, stream) == (size_t)raster->width;
    }
    free(row);
    return ok && fflush(stream) == 0;
}

#else

void shdi_raster_set_shaddai(bool enabled)
{
    (void)enabled;
}

ShdiRaster *shdi_raster_snapshot(const char *font, int pixels, int cols, int rows)
{
    (void)font;
    (void)pixels;
    (void)cols;
    (void)rows;
    errno = ENOSYS;
    return NULL;
}

ShdiRaster *shdi_raster_drm(const char *card, const char *font, int pixels)
{
    (void)card;
    return shdi_raster_snapshot(font, pixels, 0, 0);
}

void shdi_raster_size(const ShdiRaster *raster, int *cols, int *rows)
{
    (void)raster;
    *cols = *rows = 0;
}

void shdi_raster_cell_size(const ShdiRaster *raster, int *width, int *height)
{
    (void)raster;
    *width = *height = 0;
}

int shdi_raster_event_fd(const ShdiRaster *raster)
{
    (void)raster;
    return -1;
}

bool shdi_raster_service(ShdiRaster *raster)
{
    (void)raster;
    return true;
}

bool shdi_raster_suspend(ShdiRaster *raster)
{
    (void)raster;
    return true;
}

bool shdi_raster_resume(ShdiRaster *raster)
{
    (void)raster;
    return true;
}

void shdi_raster_pointer(ShdiRaster *raster, int grid_cols, int grid_rows, int x, int y,
                         int dx, int dy, int sensitivity, int *col, int *row)
{
    (void)raster;
    (void)grid_cols;
    (void)grid_rows;
    (void)dx;
    (void)dy;
    (void)sensitivity;
    *col = x - 1;
    *row = y - 1;
}

bool shdi_raster_pointer_present(ShdiRaster *raster)
{
    (void)raster;
    return true;
}

bool shdi_raster_pointer_clear(ShdiRaster *raster)
{
    (void)raster;
    return true;
}

bool shdi_raster_present(ShdiRaster *raster, const Screen *screen)
{
    (void)raster;
    (void)screen;
    errno = ENOSYS;
    return false;
}

bool shdi_raster_write_ppm(const ShdiRaster *raster, FILE *stream)
{
    (void)raster;
    (void)stream;
    errno = ENOSYS;
    return false;
}

void shdi_raster_close(ShdiRaster *raster)
{
    (void)raster;
}

#endif
