#define _GNU_SOURCE
#define _XOPEN_SOURCE 700

#include "record.h"
#include "raster.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { FRAME_MS = 100, FRAME_LIMIT = 16 * 1024 * 1024, FINISH_MS = 2000 };

struct ShdiRecorder {
    ShdiRaster *raster;
    Screen canvas;
    char *path, *image;
    size_t image_size, sent;
    int cols, rows, socket;
    int64_t next_frame;
    pid_t encoder;
    bool buffered;
};

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool video_directory(const char *directory)
{
    if (mkdir(directory, 0700) == 0)
        return true;
    if (errno != EEXIST)
        return false;
    struct stat file;
    if (stat(directory, &file) < 0)
        return false;
    if (!S_ISDIR(file.st_mode)) {
        errno = ENOTDIR;
        return false;
    }
    return true;
}

static char *video_path(const char *directory)
{
    char *videos = NULL, *path = NULL;
    if (!directory || !*directory)
        directory = getenv("XDG_VIDEOS_DIR");
    if (!directory || !*directory) {
        const char *home = getenv("HOME");
        if (!home || !*home) {
            errno = ENOENT;
            return NULL;
        }
        if (asprintf(&videos, "%s/Videos", home) < 0)
            return NULL;
        directory = videos;
    }
    if (video_directory(directory)) {
        time_t raw = time(NULL);
        struct tm local;
        char date[32] = "recording";
        if (localtime_r(&raw, &local))
            strftime(date, sizeof date, "%Y-%m-%d_%H-%M-%S", &local);
        if (asprintf(&path, "%s/shdi-%s-XXXXXX.mp4", directory, date) < 0)
            path = NULL;
        else {
            int fd = mkstemps(path, 4);
            if (fd >= 0)
                close(fd);
            else {
                free(path);
                path = NULL;
            }
        }
    }
    int error = errno;
    free(videos);
    errno = error;
    return path;
}

static bool open_encoder(ShdiRecorder *record)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0)
        return false;
    bool ok = fcntl(pair[0], F_SETFD, FD_CLOEXEC) == 0
        && fcntl(pair[1], F_SETFD, FD_CLOEXEC) == 0
        && fcntl(pair[0], F_SETFL, O_NONBLOCK) == 0;
#ifdef SO_NOSIGPIPE
    int enabled = 1;
    ok = ok && setsockopt(pair[0], SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof enabled) == 0;
#endif
    if (ok)
        record->encoder = fork();
    if (ok && record->encoder == 0) {
        close(pair[0]);
        if (dup2(pair[1], STDIN_FILENO) < 0)
            _exit(126);
        if (pair[1] != STDIN_FILENO)
            close(pair[1]);
        else
            fcntl(STDIN_FILENO, F_SETFD, 0);
        int quiet = open("/dev/null", O_WRONLY);
        if (quiet >= 0) {
            dup2(quiet, STDOUT_FILENO);
            dup2(quiet, STDERR_FILENO);
            if (quiet > STDERR_FILENO)
                close(quiet);
        }
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error",
               "-y", "-f", "image2pipe", "-framerate", "10", "-use_wallclock_as_timestamps", "1",
               "-c:v", "ppm", "-i", "pipe:0", "-an", "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2",
               "-c:v", "libx264", "-preset", "ultrafast", "-crf", "18", "-pix_fmt", "yuv420p",
               "-fps_mode", "vfr", "-movflags", "+faststart", record->path, (char *)NULL);
        _exit(127);
    }
    int error = errno;
    close(pair[1]);
    if (!ok || record->encoder < 0) {
        close(pair[0]);
        errno = error;
        return false;
    }
    record->socket = pair[0];
    return true;
}

ShdiRecorder *shdi_record_start(int cols, int rows, const char *font, const char *directory)
{
    if (cols < 1 || cols > 512 || rows < 1 || rows > 256) {
        errno = EINVAL;
        return NULL;
    }
    ShdiRecorder *record = calloc(1, sizeof *record);
    if (!record)
        return NULL;
    record->socket = -1;
    record->cols = cols;
    record->rows = rows;
    int pixels = 14;
    if (pixels > 1400 / cols)
        pixels = 1400 / cols;
    if (pixels > 900 / rows)
        pixels = 900 / rows;
    record->raster = shdi_raster_snapshot(font, pixels < 6 ? 6 : pixels, cols, rows);
    if (!record->raster || !(record->image = malloc(FRAME_LIMIT))
        || !(record->path = video_path(directory)) || !open_encoder(record)) {
        int error = errno;
        if (record->path)
            unlink(record->path);
        free(record->path);
        free(record->image);
        shdi_raster_close(record->raster);
        free(record);
        errno = error;
        return NULL;
    }
    return record;
}

int shdi_record_fd(const ShdiRecorder *record)
{
    return record && record->image_size ? record->socket : -1;
}

const char *shdi_record_path(const ShdiRecorder *record)
{
    return record ? record->path : NULL;
}

static bool flush_frame(ShdiRecorder *record)
{
    for (int attempt = 0; record->image_size && attempt < 8; attempt++) {
#ifdef MSG_NOSIGNAL
        int flags = MSG_NOSIGNAL;
#else
        int flags = 0;
#endif
        ssize_t written = send(record->socket, record->image + record->sent,
                               record->image_size - record->sent, flags);
        if (written < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            return true;
        if (written <= 0)
            return false;
        record->sent += (size_t)written;
        if (record->sent == record->image_size)
            record->image_size = record->sent = 0;
    }
    return true;
}

static const Screen *fixed_canvas(ShdiRecorder *record, const Screen *source)
{
    if (source->cols == record->cols && source->rows == record->rows)
        return source;
    Screen *canvas = &record->canvas;
    if (!screen_size(canvas, record->cols, record->rows)) {
        errno = ENOMEM;
        return NULL;
    }
    screen_fill(canvas, (Rect){0, 0, canvas->cols, canvas->rows}, source->cells[0].ink);
    int cols = source->cols < canvas->cols ? source->cols : canvas->cols;
    int rows = source->rows < canvas->rows ? source->rows : canvas->rows;
    for (int line = 0; line < rows; line++)
        memcpy(canvas->cells + line * canvas->cols, source->cells + line * source->cols,
               (size_t)cols * sizeof *canvas->cells);
    canvas->navigation_grid = source->navigation_grid;
    canvas->cursor = source->cursor && source->cursor_x < cols && source->cursor_y < rows;
    canvas->cursor_x = source->cursor_x;
    canvas->cursor_y = source->cursor_y;
    canvas->cell_width = source->cell_width;
    canvas->cell_height = source->cell_height;
    canvas->bitmap_count = source->bitmap_count;
    memcpy(canvas->bitmaps, source->bitmaps, sizeof canvas->bitmaps);
    return canvas;
}

bool shdi_record_frame(ShdiRecorder *record, const Screen *screen)
{
    if (!record || !screen || !screen->cells || screen->cols < 1 || screen->rows < 1) {
        errno = EINVAL;
        return false;
    }
    if (!flush_frame(record))
        return false;
    int64_t when = now_ms();
    if (record->image_size || when < record->next_frame)
        return true;
    const Screen *frame = fixed_canvas(record, screen);
    if (!frame || !shdi_raster_present(record->raster, frame))
        return false;
    FILE *stream = fmemopen(record->image, FRAME_LIMIT, "wb");
    if (!stream)
        return false;
    bool ok = shdi_raster_write_ppm(record->raster, stream);
    long size = ftell(stream);
    int close_status = fclose(stream);
    if (!ok || size <= 0 || close_status) {
        if (!errno)
            errno = EIO;
        return false;
    }
    record->image_size = (size_t)size;
    record->buffered = true;
    record->next_frame = when + FRAME_MS;
    return flush_frame(record);
}

static bool finish_stream(ShdiRecorder *record)
{
    int64_t deadline = now_ms() + FINISH_MS;
    while (record->image_size) {
        if (!flush_frame(record))
            return false;
        if (!record->image_size)
            break;
        int64_t remaining = deadline - now_ms();
        if (remaining <= 0)
            return false;
        struct pollfd writer = { .fd = record->socket, .events = POLLOUT };
        if (poll(&writer, 1, (int)remaining) < 0 && errno != EINTR)
            return false;
    }
    return record->buffered;
}

static bool wait_encoder(pid_t encoder, int *status, int duration)
{
    int64_t deadline = now_ms() + duration;
    for (;;) {
        pid_t waited = waitpid(encoder, status, WNOHANG);
        if (waited > 0)
            return true;
        if (waited < 0 && errno != EINTR)
            return false;
        if (now_ms() >= deadline) {
            errno = ETIMEDOUT;
            return false;
        }
        struct timespec pause = { .tv_nsec = 10000000 };
        nanosleep(&pause, NULL);
    }
}

bool shdi_record_stop(ShdiRecorder *record, char *path, size_t length)
{
    if (!record) {
        errno = EINVAL;
        return false;
    }
    bool ok = finish_stream(record);
    close(record->socket);
    int status;
    if (!wait_encoder(record->encoder, &status, FINISH_MS)) {
        ok = false;
        if (errno != ECHILD) {
            kill(record->encoder, SIGTERM);
            if (!wait_encoder(record->encoder, &status, 250) && errno != ECHILD) {
                kill(record->encoder, SIGKILL);
                while (waitpid(record->encoder, &status, 0) < 0 && errno == EINTR) {}
            }
        }
    } else
        ok = ok && WIFEXITED(status) && WEXITSTATUS(status) == 0;

    struct stat output;
    ok = ok && stat(record->path, &output) == 0 && output.st_size > 0;
    if (ok && path && length)
        snprintf(path, length, "%s", record->path);
    if (!ok)
        unlink(record->path);
    shdi_raster_close(record->raster);
    screen_free(&record->canvas);
    free(record->image);
    free(record->path);
    free(record);
    if (!ok)
        errno = EIO;
    return ok;
}
