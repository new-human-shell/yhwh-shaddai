#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "content.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

struct token {
    char kind;
    size_t start, end, next;
};

struct json {
    char *text;
    struct token *tokens;
    size_t len, capacity, pos;
};

struct letter {
    char *id, *title, *body, *to, *sender, *verse, *level, *action, *song;
    char *attachment, *action_title;
    char received_to[24];
    time_t received;
    long after_block;
    bool read, discoverable;
};

struct track {
    char *id, *label, *path;
    double start;
    bool video;
};

enum repeat_mode { REPEAT_ALL, REPEAT_ONE, SHUFFLE };
enum { MAX_IMAGE_EDGE = 2048, PDF_EDGE = 768 };

struct playback {
    pid_t pid, decoder;
    int fd, video_fd;
    bool paused, video, has_frame, decoder_paused, decoder_failed;
    char *path;
    int track, speed;
    double start, position, duration, volume, restart_decoder;
    char input[32768];
    size_t input_used, frame_used;
    int frame_width, frame_height;
    unsigned char *frame, *next_frame;
    uint64_t frame_revision;
};

struct viewer {
    char *path, *query, *search_text;
    char search_notice[256];
    int fd, search_fd, width, height, page, loading_page, zoom, rotation;
    int pan_x, pan_y;
    pid_t decoder, search_child;
    unsigned char *image, *incoming;
    uint64_t revision;
    size_t used, capacity, search_used, search_capacity;
    bool search_ready;
};

struct shdi_content {
    char *root, *welcome_heading, *welcome_title, *welcome_body;
    char *footer, *dawkins_footer, *nietzsche_footer, *exodus_footer, *video_path;
    double video_start;
    int video_track;
    char footer_display[512];
    struct edition {
        char *id, *welcome, *lines;
    } *editions;
    size_t edition_count;
    char state_dir[PATH_MAX], status[512], mode[24], catalog_mode[24];
    off_t receipt_size;
    struct letter *letters;
    struct track *tracks;
    size_t letter_count, track_count, mode_track_count;
    bool developer, catalog, dirty, pending, full_video, cuneiform, mail_settings, music_only;
    bool video_finished;
    time_t blocked_at;
    enum shdi_content_view view, previous;
    enum repeat_mode repeat;
    int selected, top, detail, scroll, height, width;
    time_t last_delivery;
    long active_seconds;
    unsigned used_features, actions, reads;
    struct milestones {
        long thresholds[16], interval;
        size_t count;
    } active_milestones, action_milestones, read_milestones;
    double last_input, last_tick;
    struct playback player;
    struct viewer viewer;
};

static size_t min_size(size_t a, size_t b)
{
    return a < b ? a : b;
}

static int limit(int value, int low, int high)
{
    return value < low ? low : value > high ? high : value;
}

static double clock_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

static size_t utf8(char *out, unsigned value)
{
    if (value < 0x80) {
        *out = (char)value;
        return 1;
    }
    if (value < 0x800) {
        out[0] = (char)(0xc0 | (value >> 6));
        out[1] = (char)(0x80 | (value & 0x3f));
        return 2;
    }
    if (value < 0x10000) {
        out[0] = (char)(0xe0 | (value >> 12));
        out[1] = (char)(0x80 | ((value >> 6) & 0x3f));
        out[2] = (char)(0x80 | (value & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (value >> 18));
    out[1] = (char)(0x80 | ((value >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((value >> 6) & 0x3f));
    out[3] = (char)(0x80 | (value & 0x3f));
    return 4;
}

static void json_space(struct json *json)
{
    while (isspace((unsigned char)json->text[json->pos]))
        ++json->pos;
}

static bool json_read(struct json *json, unsigned depth)
{
    if (depth > 64)
        return false;
    json_space(json);
    char kind = json->text[json->pos];
    if (!kind)
        return false;
    if (json->len == json->capacity) {
        size_t capacity = json->capacity ? json->capacity * 2 : 256;
        struct token *tokens = realloc(json->tokens, capacity * sizeof *tokens);
        if (!tokens)
            return false;
        json->tokens = tokens;
        json->capacity = capacity;
    }
    size_t id = json->len++;
    json->tokens[id] = (struct token){kind, json->pos, 0, 0};
    if (kind == '{' || kind == '[') {
        char end = kind == '{' ? '}' : ']';
        ++json->pos;
        json_space(json);
        while (json->text[json->pos] != end) {
            if (kind == '{') {
                if (json->text[json->pos] != '"' || !json_read(json, depth + 1))
                    return false;
                json_space(json);
                if (json->text[json->pos++] != ':')
                    return false;
            }
            if (!json_read(json, depth + 1))
                return false;
            json_space(json);
            if (json->text[json->pos] == end)
                break;
            if (json->text[json->pos++] != ',')
                return false;
            json_space(json);
        }
        ++json->pos;
    } else if (kind == '"') {
        while (json->text[++json->pos] && json->text[json->pos] != '"')
            if (json->text[json->pos] == '\\' && json->text[json->pos + 1])
                ++json->pos;
        if (!json->text[json->pos])
            return false;
        ++json->pos;
    } else {
        while (json->text[json->pos] && !strchr(", }]\t\r\n", json->text[json->pos]))
            ++json->pos;
        if (json->pos == json->tokens[id].start)
            return false;
    }
    json->tokens[id].end = json->pos;
    json->tokens[id].next = json->len;
    return true;
}

static void json_free(struct json *json)
{
    free(json->text);
    free(json->tokens);
    *json = (struct json){0};
}

static bool json_file(struct json *json, const char *root, const char *relative)
{
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", root, relative) >= (int)sizeof path)
        return false;
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long size = ftell(file);
    if (size < 1 || size > 16 * 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    json->text = calloc((size_t)size + 1, 1);
    bool copied = json->text && fread(json->text, 1, (size_t)size, file) == (size_t)size;
    fclose(file);
    if (copied && json_read(json, 0))
        return true;
    json_free(json);
    return false;
}

static bool json_equal(const struct json *json, size_t index, const char *value)
{
    struct token id = json->tokens[index];
    size_t count = id.end - id.start - 2;
    return id.kind == '"' && strlen(value) == count &&
        !memcmp(json->text + id.start + 1, value, count);
}

static size_t json_get(const struct json *json, size_t object, const char *key)
{
    if (object >= json->len || json->tokens[object].kind != '{')
        return SIZE_MAX;
    for (size_t i = object + 1; i + 1 < json->tokens[object].next; i = json->tokens[i + 1].next)
        if (json_equal(json, i, key))
            return i + 1;
    return SIZE_MAX;
}

static unsigned hex4(const char *digits)
{
    unsigned value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        char ch = digits[i];
        if (ch >= '0' && ch <= '9')
            value = value * 16 + (unsigned)(ch - '0');
        else if (ch >= 'a' && ch <= 'f')
            value = value * 16 + (unsigned)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F')
            value = value * 16 + (unsigned)(ch - 'A' + 10);
        else
            return 0xfffd;
    }
    return value;
}

static char *json_token_string(const struct json *json, size_t index)
{
    if (index >= json->len || json->tokens[index].kind != '"')
        return NULL;
    struct token item = json->tokens[index];
    char *string = malloc(item.end - item.start);
    if (!string)
        return NULL;
    size_t len = 0;
    for (size_t i = item.start + 1; i < item.end - 1; ++i) {
        char ch = json->text[i];
        if (ch == '\\' && ++i < item.end - 1) {
            ch = json->text[i];
            if (ch == 'n')
                ch = '\n';
            else if (ch == 't')
                ch = '\t';
            else if (ch == 'r')
                ch = '\n';
            else if (ch == 'u' && i + 4 < item.end - 1) {
                unsigned value = hex4(json->text + i + 1);
                i += 4;
                if (value >= 0xd800 && value <= 0xdbff && i + 6 < item.end - 1 &&
                    json->text[i + 1] == '\\' && json->text[i + 2] == 'u') {
                    unsigned low = hex4(json->text + i + 3);
                    if (low >= 0xdc00 && low <= 0xdfff) {
                        value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
                        i += 6;
                    }
                }
                if (value >= 0xd800 && value <= 0xdfff)
                    value = 0xfffd;
                if (value >= 0x20)
                    len += utf8(string + len, value);
                continue;
            }
        }
        if ((unsigned char)ch >= 0x20 || ch == '\n' || ch == '\t')
            string[len++] = ch;
    }
    string[len] = 0;
    return string;
}

static char *json_string(const struct json *json, size_t object, const char *key)
{
    return json_token_string(json, json_get(json, object, key));
}

static const char *use(const char *value, const char *fallback)
{
    return value ? value : fallback;
}

static void free_letter(struct letter *letter)
{
    free(letter->id);
    free(letter->title);
    free(letter->body);
    free(letter->to);
    free(letter->sender);
    free(letter->verse);
    free(letter->level);
    free(letter->action);
    free(letter->song);
    free(letter->attachment);
    free(letter->action_title);
}

static int find_letter(const struct shdi_content *content, const char *id)
{
    for (size_t i = 0; i < content->letter_count; ++i)
        if (!strcmp(content->letters[i].id, id))
            return (int)i;
    return -1;
}

static long json_number(const struct json *json, size_t node);

static void add_letter(struct shdi_content *content, const struct json *words, const struct json *citations,
                       const struct json *json, size_t node, char *id, bool discoverable)
{
    if (!id)
        return;
    if (find_letter(content, id) >= 0) {
        free(id);
        return;
    }
    struct letter letter = {.id = id, .discoverable = discoverable};
    char *key = json_string(json, node, "textKey");
    if (key)
        letter.body = json_string(words, 0, key);
    free(key);
    letter.title = json_string(json, node, "title");
    letter.to = json_string(json, node, "to");
    letter.sender = json_string(json, node, "sender");
    letter.verse = json_string(citations, 0, id);
    if (!letter.verse)
        letter.verse = json_string(json, node, "verse");
    letter.level = json_string(json, node, "level");
    letter.action = json_string(json, node, "command");
    letter.action_title = json_string(json, node, "action");
    letter.after_block = json_number(json, json_get(json, node, "afterBlockMinutes"));
    letter.song = json_string(json, node, "songId");
    size_t attachments = json_get(json, node, "attachments");
    if (attachments < json->len && json->tokens[attachments].kind == '[') {
        size_t first = attachments + 1;
        if (first < json->tokens[attachments].next)
            letter.attachment = json_string(json, first, "alt");
    }
    if (!letter.title || !letter.body) {
        free_letter(&letter);
        return;
    }
    struct letter *letters = realloc(content->letters, (content->letter_count + 1) * sizeof *letters);
    if (!letters) {
        free_letter(&letter);
        return;
    }
    content->letters = letters;
    content->letters[content->letter_count++] = letter;
}

static void load_messages(struct shdi_content *content, const struct json *words, const struct json *citations,
                          const char *path, const char *group, bool discoverable)
{
    struct json json = {0};
    if (!json_file(&json, content->root, path))
        return;
    size_t array = json_get(&json, 0, group);
    if (array < json.len && json.tokens[array].kind == '[')
        for (size_t i = array + 1; i < json.tokens[array].next; i = json.tokens[i].next)
            add_letter(content, words, citations, &json, i, json_string(&json, i, "id"), discoverable);
    json_free(&json);
}

static void load_mail(struct shdi_content *content, const struct json *words)
{
    struct json actions = {0}, citations = {0};
    json_file(&citations, content->root, "etc/default/mail-sources.json");
    if (json_file(&actions, content->root, "etc/default/action-letters.json")) {
        for (size_t i = 1; i + 1 < actions.len; i = actions.tokens[i + 1].next)
            add_letter(content, words, &citations, &actions, i + 1,
                       json_token_string(&actions, i), false);
        json_free(&actions);
    }
    load_messages(content, words, &citations, "etc/default/yhwh-emails.json", "messages", true);
    load_messages(content, words, &citations, "etc/default/mode-mail.json", "messages", true);
    load_messages(content, words, &citations, "etc/default/mail-use.json", "invitations", true);
    load_messages(content, words, &citations, "etc/default/mail-use.json", "special", false);
    json_free(&citations);
}

static int find_track(const struct shdi_content *content, const char *id)
{
    for (size_t i = 0; i < content->track_count; ++i)
        if (!strcmp(content->tracks[i].id, id))
            return (int)i;
    return -1;
}

static void add_track(struct shdi_content *content, const struct json *json, size_t i)
{
    struct track track = {
        .id = json_string(json, i, "id"),
        .label = json_string(json, i, "label"),
        .path = json_string(json, i, "song")
    };
    char *asset = json_string(json, i, "asset");
    if (asset && *asset && !strchr(asset, '/') && strcmp(asset, ".") && strcmp(asset, "..")) {
        size_t size = strlen(content->root) + strlen(asset) + sizeof "/share/yhwh/assets/songs/";
        free(track.path);
        track.path = malloc(size);
        if (track.path)
            snprintf(track.path, size, "%s/share/yhwh/assets/songs/%s", content->root, asset);
        track.video = true;
    }
    free(asset);
    if (track.path && !track.video && strncmp(track.path, "https://", 8) && strncmp(track.path, "http://", 7)) {
        free(track.path);
        track.path = NULL;
    }
    if (track.path && !track.video) {
        const char *offset = strstr(track.path, "&t=");
        if (!offset)
            offset = strstr(track.path, "?t=");
        if (offset)
            track.start = strtod(offset + 3, NULL);
    }
    if (track.id && track.label && track.path) {
        struct track *tracks = realloc(content->tracks, (content->track_count + 1) * sizeof *tracks);
        if (tracks) {
            content->tracks = tracks;
            content->tracks[content->track_count++] = track;
            return;
        }
    }
    free(track.id);
    free(track.label);
    free(track.path);
}

static char *json_lines(const struct json *json, size_t node)
{
    if (node >= json->len || json->tokens[node].kind != '[')
        return NULL;
    char *result = NULL;
    size_t used = 0;
    for (size_t index = node + 1; index < json->tokens[node].next; index = json->tokens[index].next) {
        char *part = json_token_string(json, index);
        if (!part)
            continue;
        size_t size = strlen(part);
        char *larger = realloc(result, used + size + 3);
        if (!larger) {
            free(part);
            break;
        }
        result = larger;
        if (used) {
            result[used++] = '\n';
            result[used++] = '\n';
        }
        memcpy(result + used, part, size + 1);
        used += size;
        free(part);
    }
    return result;
}

static void add_edition(struct shdi_content *content, const struct json *json, size_t node)
{
    struct edition edition = {
        .id = json_string(json, node, "id"),
        .welcome = json_string(json, node, "welcome"),
        .lines = json_lines(json, json_get(json, node, "lines"))
    };
    if (edition.id && !strcmp(edition.id, "exodus")) {
        size_t asides = json_get(json, node, "asides");
        if (asides < json->len && json->tokens[asides].kind == '[' &&
            asides + 1 < json->tokens[asides].next)
            content->exodus_footer = json_token_string(json, asides + 1);
    }
    if (edition.id) {
        struct edition *editions = realloc(content->editions, (content->edition_count + 1) * sizeof *editions);
        if (editions) {
            content->editions = editions;
            content->editions[content->edition_count++] = edition;
            return;
        }
    }
    free(edition.id);
    free(edition.welcome);
    free(edition.lines);
}

static void load_tracks(struct shdi_content *content)
{
    struct json json = {0};
    if (json_file(&json, content->root, "etc/default/levels.json")) {
        content->welcome_heading = json_string(&json, 0, "welcomeHeading");
        size_t array = json_get(&json, 0, "levels");
        if (array < json.len && json.tokens[array].kind == '[')
            for (size_t i = array + 1; i < json.tokens[array].next; i = json.tokens[i].next) {
                add_track(content, &json, i);
                add_edition(content, &json, i);
            }
        json_free(&json);
    }
    content->mode_track_count = content->track_count;
    if (json_file(&json, content->root, "etc/default/songs.json")) {
        if (json.tokens[0].kind == '[')
            for (size_t i = 1; i < json.len; i = json.tokens[i].next)
                add_track(content, &json, i);
        json_free(&json);
    }
}

static long json_number(const struct json *json, size_t node)
{
    if (node >= json->len || !isdigit((unsigned char)json->tokens[node].kind))
        return 0;
    return strtol(json->text + json->tokens[node].start, NULL, 10);
}

static void read_milestones(struct milestones *milestones, const struct json *json,
                            const char *thresholds, const char *interval, long unit)
{
    size_t array = json_get(json, 0, thresholds);
    if (array < json->len && json->tokens[array].kind == '[')
        for (size_t i = array + 1; i < json->tokens[array].next && milestones->count < 16;
             i = json->tokens[i].next) {
            long value = json_number(json, i);
            if (value > 0 && value <= LONG_MAX / unit)
                milestones->thresholds[milestones->count++] = value * unit;
        }
    long value = json_number(json, json_get(json, 0, interval));
    if (value > 0 && value <= LONG_MAX / unit)
        milestones->interval = value * unit;
}

static void load_milestones(struct shdi_content *content)
{
    struct json json = {0};
    if (!json_file(&json, content->root, "etc/default/mail-use.json"))
        return;
    read_milestones(&content->active_milestones, &json, "lifetimeMinutes", "laterLifetimeMinutes", 60);
    read_milestones(&content->action_milestones, &json, "modeActions", "laterModeActions", 1);
    read_milestones(&content->read_milestones, &json, "readCounts", "laterReadCount", 1);
    json_free(&json);
}

static bool reached(const struct milestones *milestones, long value)
{
    if (!milestones->count)
        return false;
    for (size_t i = 0; i < milestones->count; ++i)
        if (value == milestones->thresholds[i])
            return true;
    long last = milestones->thresholds[milestones->count - 1];
    return value > last && milestones->interval > 0 && (value - last) % milestones->interval == 0;
}

static bool make_parents(char *dir)
{
    for (char *part = dir + 1; *part; ++part) {
        if (*part != '/')
            continue;
        *part = 0;
        int result = mkdir(dir, 0700);
        int error = errno;
        *part = '/';
        if (result < 0 && error != EEXIST)
            return false;
    }
    return mkdir(dir, 0700) == 0 || errno == EEXIST;
}

static void record_mail(struct shdi_content *content, const char *event, long value, const char *id)
{
    if (!*content->state_dir || !make_parents(content->state_dir))
        return;
    char path[PATH_MAX], line[512];
    int len = snprintf(line, sizeof line, "%s\t%ld\t%s\n", event, value, use(id, "-"));
    if (len < 0 || len >= (int)sizeof line ||
        snprintf(path, sizeof path, "%s/inbox", content->state_dir) >= (int)sizeof path)
        return;
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd >= 0) {
        struct stat info;
        if (fstat(fd, &info) == 0 && S_ISREG(info.st_mode)) {
            ssize_t written;
            do {
                written = write(fd, line, (size_t)len);
            } while (written < 0 && errno == EINTR);
        }
        close(fd);
    }
}

static void load_receipts(struct shdi_content *content)
{
    const char *state = getenv("XDG_STATE_HOME");
    int len;
    if (state && *state == '/')
        len = snprintf(content->state_dir, sizeof content->state_dir, "%s/shdi", state);
    else if (getenv("HOME"))
        len = snprintf(content->state_dir, sizeof content->state_dir, "%s/.local/state/shdi", getenv("HOME"));
    else
        return;
    if (len >= (int)sizeof content->state_dir) {
        content->state_dir[0] = 0;
        return;
    }
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/inbox", content->state_dir) >= (int)sizeof path)
        return;
    struct stat state_info;
    if (lstat(path, &state_info) != 0 || !S_ISREG(state_info.st_mode) ||
        state_info.st_size == content->receipt_size)
        return;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return;
    FILE *file = fstat(fd, &state_info) == 0 && S_ISREG(state_info.st_mode) ? fdopen(fd, "r") : NULL;
    if (!file) {
        close(fd);
        return;
    }
    content->receipt_size = state_info.st_size;
    content->last_delivery = 0;
    content->blocked_at = 0;
    content->used_features = content->actions = content->reads = 0;
    content->active_seconds %= 30;
    content->pending = false;
    for (size_t i = 0; i < content->letter_count; ++i) {
        content->letters[i].received = 0;
        content->letters[i].read = false;
        content->letters[i].received_to[0] = 0;
    }
    char row[512], event[32], id[256], recipient[24];
    long value;
    while (fgets(row, sizeof row, file)) {
        recipient[0] = 0;
        if (sscanf(row, "%31s %ld %255s %23s", event, &value, id, recipient) < 3)
            continue;
        int index = find_letter(content, id);
        if (!strcmp(event, "receive") && index >= 0) {
            content->letters[index].received = (time_t)value;
            if (*recipient)
                snprintf(content->letters[index].received_to, sizeof content->letters[index].received_to, "%s", recipient);
            if (content->last_delivery < (time_t)value)
                content->last_delivery = (time_t)value;
        } else if (!strcmp(event, "read") && index >= 0) {
            if (!content->letters[index].read)
                ++content->reads;
            content->letters[index].read = true;
        } else if (!strcmp(event, "feature") && value >= 0) {
            content->used_features |= (unsigned)value;
        } else if (!strcmp(event, "active") && value >= 0 && value <= 60) {
            content->active_seconds += value;
        } else if (!strcmp(event, "block")) {
            content->blocked_at = (time_t)value;
        } else if (!strcmp(event, "pending")) {
            content->pending = value != 0;
        } else if (!strcmp(event, "action") && value >= 0 && value <= 100) {
            content->actions += (unsigned)value;
        }
    }
    fclose(file);
}

static bool mode_letter(const struct shdi_content *content, const struct letter *letter)
{
    if (letter->level)
        return !strcmp(letter->level, content->mode);
    return strcmp(content->mode, "samuel") && strcmp(content->mode, "exodus") &&
        strcmp(content->mode, "dawkins") &&
        (strcmp(content->mode, "nietzsche") || !strcmp(letter->id, "inspect"));
}

static const char *mode_name(const struct shdi_content *content);

static void deliver_mail(struct shdi_content *content, const char *preferred)
{
    if (content->catalog || (!content->pending && !content->blocked_at) ||
        !strcmp(use(getenv("yhwh_inbox"), ""), "false"))
        return;
    time_t now = time(NULL);
    if (content->last_delivery && now - content->last_delivery < 300)
        return;
    int first = -1;
    if (content->blocked_at) {
        for (size_t i = 0; first < 0 && i < content->letter_count; ++i) {
            const struct letter *letter = content->letters + i;
            if (!letter->received && letter->after_block > 0 &&
                (now - content->blocked_at) / 60 >= letter->after_block)
                first = (int)i;
        }
    } else {
        first = preferred ? find_letter(content, preferred) : -1;
        if (first < 0 || content->letters[first].received || !mode_letter(content, content->letters + first))
            first = -1;
        for (size_t i = 0; first < 0 && i < content->letter_count; ++i) {
            const struct letter *letter = content->letters + i;
            if (letter->discoverable && !letter->received && mode_letter(content, letter))
                first = (int)i;
        }
    }
    if (first < 0)
        return;
    struct letter *letter = content->letters + first;
    letter->received = now;
    const char *name = use(letter->to, mode_name(content));
    snprintf(letter->received_to, sizeof letter->received_to, "%s", name);
    content->last_delivery = now;
    content->pending = false;
    content->dirty = true;
    char receipt[256];
    snprintf(receipt, sizeof receipt, "%s\t%s", letter->id, name);
    record_mail(content, "receive", (long)now, receipt);
    record_mail(content, "pending", 0, NULL);
}

static void earn_mail(struct shdi_content *content)
{
    if (!content->pending) {
        content->pending = true;
        record_mail(content, "pending", 1, NULL);
    }
}

void shdi_content_activity(struct shdi_content *content, const char *feature)
{
    if (!content || content->music_only)
        return;
    content->last_input = clock_seconds();
    if (!feature)
        return;
    if (!strcmp(feature, "files"))
        feature = "open";
    load_receipts(content);
    static const char *const features[] = {"open", "save", "terminal", "places", "tabs", "inbox", "songs"};
    static const char *const related[] = {"house", "bread", "inspect", "seed", "covenant", NULL, NULL};
    const char *preferred = NULL;
    for (size_t i = 0; i < sizeof features / sizeof features[0]; ++i) {
        unsigned bit = 1U << i;
        if (!strcmp(feature, features[i]) && !(content->used_features & bit)) {
            content->used_features |= bit;
            earn_mail(content);
            preferred = related[i];
            record_mail(content, "feature", (long)bit, NULL);
            break;
        }
    }
    ++content->actions;
    record_mail(content, "action", 1, NULL);
    if (reached(&content->action_milestones, content->actions))
        earn_mail(content);
    deliver_mail(content, preferred);
}

unsigned shdi_content_unread(const struct shdi_content *content)
{
    unsigned unread = 0;
    if (content)
        for (size_t i = 0; i < content->letter_count; ++i)
            if (content->letters[i].received && !content->letters[i].read)
                ++unread;
    return unread;
}

static void mark_read(struct shdi_content *content, struct letter *letter)
{
    if (content->catalog || !letter->received || letter->read)
        return;
    letter->read = true;
    record_mail(content, "read", 0, letter->id);
    if (reached(&content->read_milestones, ++content->reads))
        earn_mail(content);
    deliver_mail(content, NULL);
}

static void quiet_stdio(int minimum)
{
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
        for (int i = 0; i < 3; ++i)
            if (i != minimum)
                (void)dup2(null, i);
        if (null > 2)
            close(null);
    }
}

static void wait_child(pid_t child)
{
    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
}

static void stop_decoder(struct playback *player)
{
    if (player->video_fd >= 0)
        close(player->video_fd);
    player->video_fd = -1;
    if (player->decoder > 0) {
        kill(player->decoder, SIGKILL);
        wait_child(player->decoder);
    }
    player->decoder = 0;
    player->decoder_paused = false;
    player->frame_used = 0;
}

static bool viewer_tick(struct shdi_content *content);
static void viewer_reset(struct viewer *viewer);

static void stop_player(struct playback *player)
{
    stop_decoder(player);
    if (player->fd >= 0)
        close(player->fd);
    if (player->pid > 0) {
        if (kill(-player->pid, SIGKILL) < 0)
            kill(player->pid, SIGKILL);
        wait_child(player->pid);
    }
    free(player->path);
    free(player->frame);
    free(player->next_frame);
    *player = (struct playback){.fd = -1, .video_fd = -1, .track = -1, .volume = 100, .speed = 100};
}

static bool media_message(struct playback *player, const char *line)
{
    if (player->fd < 0)
        return false;
#ifdef MSG_NOSIGNAL
    return send(player->fd, line, strlen(line), MSG_NOSIGNAL) == (ssize_t)strlen(line);
#else
    return write(player->fd, line, strlen(line)) == (ssize_t)strlen(line);
#endif
}

static void start_decoder(struct playback *player, double at)
{
    stop_decoder(player);
    int pipefd[2];
    player->decoder_failed = true;
    player->restart_decoder = 0;
    if (!player->next_frame)
        return;
    if (pipe(pipefd) < 0)
        return;
    char seek[32], speed[32], filter[200];
    snprintf(seek, sizeof seek, "%.0f", at);
    snprintf(speed, sizeof speed, "%d.%02d", player->speed / 100, player->speed % 100);
    snprintf(filter, sizeof filter, "fps=%d,scale=%d:%d:force_original_aspect_ratio=decrease,format=rgb24,"
             "pad=%d:%d:(ow-iw)/2:(oh-ih)/2", player->frame_width > 64 ? 15 : 8,
             player->frame_width, player->frame_height, player->frame_width, player->frame_height);
    pid_t pid = fork();
    if (!pid) {
        close(pipefd[0]);
        if (dup2(pipefd[1], STDOUT_FILENO) < 0)
            _exit(126);
        close(pipefd[1]);
        quiet_stdio(STDOUT_FILENO);
        execlp("ffmpeg", "ffmpeg", "-nostdin", "-v", "error", "-filter_threads", "1",
               "-protocol_whitelist", "file,pipe",
               "-readrate", speed, "-ss", seek, "-i", player->path, "-an", "-sn", "-dn",
               "-vf", filter,
               "-threads", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "pipe:1", (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    if (pid < 0) {
        close(pipefd[0]);
        return;
    }
    (void)fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
    player->video_fd = pipefd[0];
    player->decoder = pid;
    player->decoder_failed = false;
}

static bool start_player(struct shdi_content *content, const char *path, int track,
                         double at, bool video)
{
    char *copy = strdup(path);
    if (!copy)
        return false;
    stop_player(&content->player);
    struct playback *player = &content->player;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) {
        free(copy);
        snprintf(content->status, sizeof content->status, "Could not connect to mpv: %s", strerror(errno));
        return false;
    }
    char offset[64];
    bool remote = !strncmp(copy, "https://", 8) || !strncmp(copy, "http://", 7);
    snprintf(offset, sizeof offset, "--start=%.0f", at);
    pid_t pid = fork();
    if (pid == 0) {
        (void)setpgid(0, 0);
        close(pair[0]);
        if (dup2(pair[1], 3) < 0)
            _exit(126);
        if (pair[1] != 3)
            close(pair[1]);
        quiet_stdio(-1);
        execlp("mpv", "mpv", "--no-config", "--no-load-scripts", "--no-autoload-files",
               "--no-terminal", video ? "--vo=null" : "--vid=no", "--audio-display=no", "--input-ipc-client=fd://3",
               remote ? "--ytdl=yes" : "--ytdl=no", remote ? "--access-references=yes" : "--access-references=no",
               "--load-unsafe-playlists=no", "--ytdl-format=bestaudio/best", offset, "--", copy, (char *)NULL);
        _exit(127);
    }
    close(pair[1]);
    if (pid < 0) {
        close(pair[0]);
        free(copy);
        snprintf(content->status, sizeof content->status, "Could not start mpv: %s", strerror(errno));
        return false;
    }
#ifdef SO_NOSIGPIPE
    int nosigpipe = 1;
    (void)setsockopt(pair[0], SOL_SOCKET, SO_NOSIGPIPE, &nosigpipe, sizeof nosigpipe);
#endif
    (void)setpgid(pid, pid);
    (void)fcntl(pair[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pair[0], F_SETFL, O_NONBLOCK);
    player->path = copy;
    player->pid = pid;
    player->fd = pair[0];
    player->track = track;
    player->video = video;
    content->video_finished = false;
    player->start = player->position = at;
    snprintf(content->status, sizeof content->status, "%s",
             track >= 0 ? content->tracks[track].label : use(strrchr(path, '/') ? strrchr(path, '/') + 1 : path, ""));
    static const char *const lines[] = {
        "{\"command\":[\"observe_property\",1,\"time-pos\"]}\n",
        "{\"command\":[\"observe_property\",2,\"duration\"]}\n",
        "{\"command\":[\"observe_property\",3,\"pause\"]}\n"
    };
    for (size_t i = 0; i < sizeof lines / sizeof lines[0]; ++i)
        media_message(player, lines[i]);
    return true;
}

static void pause_player(struct playback *player, bool paused)
{
    media_message(player, paused ?
                  "{\"command\":[\"set_property\",\"pause\",true]}\n" :
                  "{\"command\":[\"set_property\",\"pause\",false]}\n");
    player->paused = paused;
}

static void seek_player(struct playback *player, double position)
{
    if (position < player->start)
        position = player->start;
    if (player->duration > 0 && position > player->duration)
        position = player->duration;
    char line[128];
    snprintf(line, sizeof line, "{\"command\":[\"seek\",%.0f,\"absolute+exact\"]}\n", position);
    media_message(player, line);
    player->position = position;
    if (player->video) {
        player->restart_decoder = clock_seconds() + 0.10;
        player->has_frame = false;
    }
}

static void media_volume(struct playback *player, double value)
{
    player->volume = value < 0 ? 0 : value > 130 ? 130 : value;
    char line[128];
    snprintf(line, sizeof line, "{\"command\":[\"set_property\",\"volume\",%.0f]}\n", player->volume);
    media_message(player, line);
}

static void media_speed(struct playback *player, int delta)
{
    static const int speeds[] = {25, 50, 75, 100, 125, 150, 175, 200, 250, 300, 400};
    int count = (int)(sizeof speeds / sizeof speeds[0]);
    int index = 0;
    while (index < count - 1 && speeds[index] < player->speed)
        ++index;
    player->speed = delta ? speeds[limit(index + delta, 0, count - 1)] : 100;
    char line[128];
    snprintf(line, sizeof line, "{\"command\":[\"set_property\",\"speed\",%d.%02d]}\n",
             player->speed / 100, player->speed % 100);
    media_message(player, line);
    player->restart_decoder = clock_seconds() + 0.10;
}

static void media_response(struct playback *player, const char *line)
{
    if (!strstr(line, "\"event\":\"property-change\""))
        return;
    const char *value = strstr(line, "\"data\":");
    if (!value)
        return;
    value += sizeof "\"data\":" - 1;
    if (strstr(line, "\"name\":\"pause\"")) {
        if (!strncmp(value, "true", 4))
            player->paused = true;
        else if (!strncmp(value, "false", 5))
            player->paused = false;
    } else if (isdigit((unsigned char)*value)) {
        if (strstr(line, "\"name\":\"time-pos\""))
            player->position = strtod(value, NULL);
        else if (strstr(line, "\"name\":\"duration\""))
            player->duration = strtod(value, NULL);
    }
}

static bool media_responses(struct playback *player)
{
    if (player->fd < 0)
        return false;
    ssize_t bytes = read(player->fd, player->input + player->input_used,
                         (sizeof player->input - 1) - player->input_used);
    if (bytes <= 0)
        return false;
    player->input_used += (size_t)bytes;
    player->input[player->input_used] = 0;
    char *next, *line = player->input;
    while ((next = strchr(line, '\n'))) {
        *next = 0;
        media_response(player, line);
        line = next + 1;
    }
    size_t size = player->input_used - (size_t)(line - player->input);
    if (size == sizeof player->input - 1)
        size = 0;
    memmove(player->input, line, size);
    player->input_used = size;
    return true;
}

static bool media_frame(struct playback *player)
{
    if (player->video_fd < 0)
        return false;
    size_t size = (size_t)player->frame_width * player->frame_height * 3;
    ssize_t amount = read(player->video_fd, player->next_frame + player->frame_used,
                          size - player->frame_used);
    if (amount < 0)
        return false;
    if (amount == 0) {
        close(player->video_fd);
        player->video_fd = -1;
        player->decoder_failed = !player->has_frame;
        return player->decoder_failed;
    }
    player->frame_used += (size_t)amount;
    if (player->frame_used < size)
        return false;
    unsigned char *previous = player->frame;
    player->frame = player->next_frame;
    player->next_frame = previous;
    player->frame_used = 0;
    player->frame_revision = screen_bitmap_revision();
    return player->has_frame = true;
}

int shdi_content_frame_fd(const struct shdi_content *content)
{
    if (!content)
        return -1;
    return content->view == SHDI_CONTENT_IMAGE || content->view == SHDI_CONTENT_PDF ?
        content->viewer.fd : content->player.video_fd;
}

bool shdi_content_playing(const struct shdi_content *content)
{
    return content && content->player.pid > 0;
}

bool shdi_content_video_finished(const struct shdi_content *content)
{
    return content && content->video_finished;
}

bool shdi_content_paused(const struct shdi_content *content)
{
    return content && content->player.paused;
}

double shdi_content_progress(const struct shdi_content *content)
{
    if (!content || content->player.duration <= content->player.start)
        return 0;
    double span = content->player.duration - content->player.start;
    double elapsed = content->player.position - content->player.start;
    return elapsed < 0 ? 0 : elapsed > span ? 1 : elapsed / span;
}

bool shdi_content_seek(struct shdi_content *content, double fraction)
{
    if (!shdi_content_playing(content) || content->player.duration <= content->player.start)
        return false;
    double span = content->player.duration - content->player.start;
    seek_player(&content->player, content->player.start + span * fraction);
    return true;
}

const char *shdi_content_status(const struct shdi_content *content)
{
    return content ? content->status : "";
}

bool shdi_content_tick(struct shdi_content *content)
{
    if (!content)
        return false;
    double now = clock_seconds();
    if (!content->music_only && now - content->last_tick >= 1.0) {
        content->last_tick = now;
        if (content->view == SHDI_CONTENT_INBOX) {
            off_t receipt_size = content->receipt_size;
            load_receipts(content);
            content->dirty |= receipt_size != content->receipt_size;
        }
        if (now - content->last_input < 45.0 && !content->catalog) {
            ++content->active_seconds;
            if (content->active_seconds % 30 == 0)
                record_mail(content, "active", 30, NULL);
            if (reached(&content->active_milestones, content->active_seconds))
                earn_mail(content);
        }
        deliver_mail(content, NULL);
    }
    struct playback *player = &content->player;
    bool changed = viewer_tick(content) || content->dirty;
    content->dirty = false;
    if (player->pid <= 0)
        return changed;
    int status;
    pid_t finished = waitpid(player->pid, &status, WNOHANG);
    if (finished == player->pid) {
        int track = player->track;
        bool video = player->video;
        content->video_finished = video && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        player->pid = 0;
        stop_player(player);
        if (WIFEXITED(status) && !WEXITSTATUS(status) && track >= 0 && !video) {
            int next = track;
            if (content->repeat == SHUFFLE && content->track_count > 1)
                next = (track + 1 + (int)(now * 1000) % ((int)content->track_count - 1)) % (int)content->track_count;
            else if (content->repeat == REPEAT_ALL)
                next = (track + 1) % (int)content->track_count;
            struct track *song = content->tracks + next;
            start_player(content, song->path, next, song->start, false);
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == 127)
            snprintf(content->status, sizeof content->status, "Install mpv to play YHWH songs and videos.");
        else if (!WIFEXITED(status) || WEXITSTATUS(status))
            snprintf(content->status, sizeof content->status, "Playback stopped. Check the media source and yt-dlp.");
        else
            snprintf(content->status, sizeof content->status, "Playback finished.");
        return true;
    }
    changed |= media_responses(player);
    if (player->video) {
        if (player->restart_decoder > 0 && now >= player->restart_decoder)
            start_decoder(player, player->position);
        changed |= media_frame(player);
        if (player->decoder > 0 && player->paused != player->decoder_paused &&
            (!player->paused || player->has_frame)) {
            kill(player->decoder, player->paused ? SIGSTOP : SIGCONT);
            player->decoder_paused = player->paused;
        }
    }
    return changed;
}

static bool inbox_visible(const struct shdi_content *content, const struct letter *letter)
{
    if (!content->catalog)
        return letter->received != 0;
    const char *mode = content->catalog_mode;
    if (!strcmp(mode, "dawkins"))
        return false;
    if (!strcmp(mode, "nietzsche"))
        return !strcmp(letter->id, "inspect");
    if (letter->level)
        return !strcmp(mode, letter->level);
    if (!strcmp(mode, "samuel") || !strcmp(mode, "exodus"))
        return letter->after_block > 0 || !strncmp(letter->id, "try-", 4);
    return true;
}

static int inbox_count(const struct shdi_content *content)
{
    int count = 0;
    for (size_t i = 0; i < content->letter_count; ++i)
        count += inbox_visible(content, content->letters + i);
    return count;
}

static int inbox_index(const struct shdi_content *content, int wanted)
{
    if (content->catalog) {
        for (size_t i = 0; i < content->letter_count; ++i)
            if (inbox_visible(content, content->letters + i) && wanted-- == 0)
                return (int)i;
        return -1;
    }
    for (size_t i = 0; i < content->letter_count; ++i) {
        const struct letter *letter = content->letters + i;
        if (!inbox_visible(content, letter))
            continue;
        int rank = 0;
        for (size_t other = 0; other < content->letter_count; ++other) {
            time_t received = content->letters[other].received;
            if (received > letter->received || (received == letter->received && other > i))
                ++rank;
        }
        if (rank == wanted)
            return (int)i;
    }
    return -1;
}

static int song_index(const struct shdi_content *content, int index)
{
    if (index < 0 || (size_t)index >= content->track_count)
        return -1;
    int mode = find_track(content, content->mode);
    if (mode >= 0 && (size_t)mode < content->mode_track_count &&
        (size_t)index < content->mode_track_count)
        return (index + mode) % (int)content->mode_track_count;
    return index;
}

static const char *mode_name(const struct shdi_content *content)
{
    const char *mode = content->catalog ? content->catalog_mode : content->mode;
    if (!strcmp(mode, "exodus"))
        return "Mo";
    if (!strcmp(mode, "samuel"))
        return "Dave";
    if (!strcmp(mode, "yue"))
        return "Josh";
    return "Abe";
}

static int body_wrap(void *context, shdi_content_text draw, int y, int x, int width,
                     int rows, int skip, const char *text)
{
    char line[4096];
    int number = 0, used = 0, cells = 0;
    mbstate_t conversion = {0};
    const char *cursor = text, *word = text;
    int word_cell = 0, word_index = 0;
    if (width < 1)
        return 0;
    while (*cursor) {
        wchar_t ch;
        size_t len = mbrtowc(&ch, cursor, MB_CUR_MAX, &conversion);
        if (len == (size_t)-1 || len == (size_t)-2) {
            memset(&conversion, 0, sizeof conversion);
            ch = L'?';
            len = 1;
        }
        int columns = wcwidth(ch);
        if (ch == L'\n' || (used && (columns + cells > width || used + (int)len >= (int)sizeof line - 1))) {
            bool wrap_word = ch != L'\n' && word > text && word < cursor && word_cell > 0 && word_index > 0;
            line[wrap_word ? word_index : used] = 0;
            if (draw && number >= skip && number - skip < rows)
                draw(context, y + number - skip, x, line, SHDI_CONTENT_TEXT);
            ++number;
            if (wrap_word)
                cursor = word;
            else if (ch == L'\n')
                ++cursor;
            while (*cursor == ' ' && ch != L'\n')
                ++cursor;
            cells = used = word_cell = word_index = 0;
            word = cursor;
            memset(&conversion, 0, sizeof conversion);
            continue;
        }
        if (ch == L' ' || ch == L'\t') {
            word = cursor + len;
            word_cell = cells;
            word_index = used;
        }
        if (columns >= 0) {
            memcpy(line + used, cursor, len);
            cells += columns;
            used += (int)len;
        }
        cursor += len;
    }
    if (used) {
        line[used] = 0;
        if (draw && number >= skip && number - skip < rows)
            draw(context, y + number - skip, x, line, SHDI_CONTENT_TEXT);
        ++number;
    }
    return number;
}

static bool viewer_action(struct shdi_content *content, const char *action);
static void render_viewer(struct shdi_content *content, Screen *, Rect, void *context, shdi_content_text draw);
static bool viewer_open(struct shdi_content *content, enum shdi_content_view view, const char *path);

static bool viewer_active(enum shdi_content_view view)
{
    return view == SHDI_CONTENT_IMAGE || view == SHDI_CONTENT_PDF;
}

bool shdi_content_open_external(const char *target)
{
    if (!target || (*target != '/' && strncmp(target, "https://", 8) && strncmp(target, "http://", 7)))
        return false;
    pid_t child = fork();
    if (child < 0)
        return false;
    if (!child) {
        pid_t detached = fork();
        if (detached != 0)
            _exit(detached < 0 ? 1 : 0);
        (void)setsid();
        quiet_stdio(-1);
        execlp("xdg-open", "xdg-open", target, (char *)NULL);
#ifdef __APPLE__
        execlp("open", "open", target, (char *)NULL);
#endif
        _exit(127);
    }
    wait_child(child);
    return true;
}

static bool open_letter_link(struct shdi_content *content)
{
    if (content->detail < 0)
        return false;
    const char *body = content->letters[content->detail].body;
    const char *link = strstr(body, "https://");
    if (!link)
        link = strstr(body, "http://");
    if (!link)
        return false;
    size_t length = strcspn(link, " \t\r\n<>\"'()[]");
    while (length && strchr(".,;", link[length - 1]))
        --length;
    char *url = strndup(link, length);
    bool opened = url && shdi_content_open_external(url);
    free(url);
    return opened;
}

static bool play_video(struct shdi_content *content, const char *path, int track, double start)
{
    char *remember = strdup(path);
    if (!remember)
        return false;
    if (!start_player(content, path, track, start, true)) {
        free(remember);
        return false;
    }
    free(content->video_path);
    content->video_path = remember;
    content->video_track = track;
    content->video_start = start;
    return true;
}

static bool play_track(struct shdi_content *content, int index, bool view)
{
    if (index < 0 || (size_t)index >= content->track_count)
        return false;
    const struct track *track = content->tracks + index;
    if (view && !track->video)
        return shdi_content_open_external(track->path);
    if (!view)
        return start_player(content, track->path, index, track->start, false);
    if (!play_video(content, track->path, index, track->start))
        return false;
    content->previous = content->view;
    content->view = SHDI_CONTENT_VIDEO;
    return true;
}

static void restore_view(struct shdi_content *content)
{
    if (content->view == SHDI_CONTENT_VIDEO)
        stop_player(&content->player);
    if (viewer_active(content->view))
        viewer_reset(&content->viewer);
    content->view = content->previous;
    content->previous = SHDI_CONTENT_WELCOME;
    content->full_video = false;
}

bool shdi_content_open(struct shdi_content *content, enum shdi_content_view view, const char *path)
{
    if (!content)
        return false;
    if (view == SHDI_CONTENT_INBOX)
        load_receipts(content);
    if (view == content->view && view != SHDI_CONTENT_VIDEO && !viewer_active(view))
        return true;
    if (view == SHDI_CONTENT_VIDEO) {
        if (!path || !play_video(content, path, -1, 0))
            return false;
    } else if (content->view == SHDI_CONTENT_VIDEO && content->player.video) {
        pause_player(&content->player, true);
    }
    if (viewer_active(view)) {
        if (!path || !viewer_open(content, view, path))
            return false;
    } else if (viewer_active(content->view)) {
        viewer_reset(&content->viewer);
    }
    if (content->view != view)
        content->previous = content->view;
    content->view = view;
    content->selected = content->top = content->scroll = 0;
    content->detail = -1;
    content->catalog = false;
    content->mail_settings = false;
    content->full_video = false;
    if (view == SHDI_CONTENT_INBOX)
        shdi_content_activity(content, "inbox");
    if (view == SHDI_CONTENT_SONGS)
        shdi_content_activity(content, "songs");
    if (view == SHDI_CONTENT_VIDEO || viewer_active(view))
        shdi_content_activity(content, "open");
    return true;
}

enum shdi_content_view shdi_content_active_view(const struct shdi_content *content)
{
    return content ? content->view : SHDI_CONTENT_NONE;
}

bool shdi_content_fullscreen(const struct shdi_content *content)
{
    return content && (content->view == SHDI_CONTENT_VIDEO || viewer_active(content->view)) &&
        content->full_video;
}

static void update_footer(struct shdi_content *content)
{
    static const char fallback[] = "I'm giving this land to your seed Abe.";
    const char *message = use(content->footer, fallback);
    if (!strcmp(content->mode, "exodus"))
        message = use(content->exodus_footer, message);
    else if (!strcmp(content->mode, "dawkins"))
        message = use(content->dawkins_footer, message);
    else if (!strcmp(content->mode, "nietzsche"))
        message = use(content->nietzsche_footer, message);
    const char *recipient = !strcmp(content->mode, "exodus") ? "Mo" :
        !strcmp(content->mode, "samuel") ? "Dave" : !strcmp(content->mode, "yue") ? "Josh" : "Abe";
    const char *address = strcmp(recipient, "Abe") ? strstr(message, "Abe") : NULL;
    if (address)
        snprintf(content->footer_display, sizeof content->footer_display, "%.*s%s%s",
                 (int)(address - message), message, recipient, address + 3);
    else
        snprintf(content->footer_display, sizeof content->footer_display, "%s", message);
}

const char *shdi_content_footer(const struct shdi_content *content)
{
    return content ? content->footer_display : "I'm giving this land to your seed Abe.";
}

void shdi_content_mode(struct shdi_content *content, const char *mode, bool developer)
{
    if (!content)
        return;
    if (mode && strcmp(content->mode, mode)) {
        snprintf(content->mode, sizeof content->mode, "%s", mode);
        update_footer(content);
        content->selected = content->top = 0;
        content->detail = -1;
    }
    content->developer = developer;
    if (!developer && content->catalog) {
        content->catalog = false;
        content->detail = -1;
        content->selected = content->top = 0;
    }
}

static bool select_content(struct shdi_content *content)
{
    if (content->view == SHDI_CONTENT_INBOX) {
        if (content->detail >= 0) {
            struct letter *letter = content->letters + content->detail;
            if (letter->song && play_track(content, find_track(content, letter->song), true))
                return true;
            return open_letter_link(content);
        }
        content->detail = inbox_index(content, content->selected);
        content->scroll = 0;
        if (content->detail >= 0)
            mark_read(content, content->letters + content->detail);
        return true;
    }
    if (content->view == SHDI_CONTENT_SONGS) {
        int index = song_index(content, content->selected);
        if (index >= 0) {
            bool is_video = content->tracks[index].video;
            if (play_track(content, index, is_video) && !is_video)
                restore_view(content);
        }
        return true;
    }
    return false;
}

static bool list_action(struct shdi_content *content, const char *action)
{
    int rows = content->height > 3 ? content->height - 3 : 1;
    int move = 0;
    if (!strcmp(action, "up") || !strcmp(action, "k"))
        move = -1;
    else if (!strcmp(action, "down") || !strcmp(action, "j"))
        move = 1;
    else if (!strcmp(action, "page-up") || !strcmp(action, "pageup"))
        move = -rows;
    else if (!strcmp(action, "page-down") || !strcmp(action, "pagedown"))
        move = rows;
    else if (!strcmp(action, "home"))
        move = -10000;
    else if (!strcmp(action, "end"))
        move = 10000;
    else if (!strcmp(action, "enter") || !strcmp(action, "select"))
        return select_content(content);
    else
        return false;
    if (content->detail >= 0) {
        int max_scroll = body_wrap(NULL, NULL, 0, 0, content->width - 4, 0, 0,
                                   content->letters[content->detail].body) + 5;
        content->scroll = limit(content->scroll + move, 0, max_scroll);
    } else {
        int count = content->view == SHDI_CONTENT_SONGS ? (int)content->track_count : inbox_count(content);
        content->selected = limit(content->selected + move, 0, count > 0 ? count - 1 : 0);
        if (content->selected < content->top)
            content->top = content->selected;
        if (content->selected >= content->top + rows)
            content->top = content->selected - rows + 1;
    }
    return true;
}

static bool video_action(struct shdi_content *content, const char *action)
{
    struct playback *player = &content->player;
    if (!strcmp(action, "video-close") || !strcmp(action, "q")) {
        restore_view(content);
        return true;
    }
    if (!strcmp(action, "video-toggle-fullscreen") || !strcmp(action, "f")) {
        content->full_video = !content->full_video;
        return true;
    }
    if (!strcmp(action, "video-exit-fullscreen") || !strcmp(action, "escape")) {
        if (content->full_video)
            content->full_video = false;
        else
            restore_view(content);
        return true;
    }
    if (!strcmp(action, "video-toggle-playback") || !strcmp(action, "video-toggle-play") || !strcmp(action, "space")) {
        if (!shdi_content_playing(content) && content->video_path)
            return start_player(content, content->video_path, content->video_track, content->video_start, true);
        pause_player(player, !player->paused);
    } else if (!strcmp(action, "video-system-open")) {
        if (shdi_content_open_external(content->video_path)) {
            pause_player(player, true);
            return true;
        }
        return false;
    } else if (!strcmp(action, "video-volume-up") || !strcmp(action, "up") || !strcmp(action, "wheel-up"))
        media_volume(player, player->volume + 5);
    else if (!strcmp(action, "video-volume-down") || !strcmp(action, "down") || !strcmp(action, "wheel-down"))
        media_volume(player, player->volume - 5);
    else if (!strcmp(action, "video-toggle-mute") || !strcmp(action, "m"))
        media_message(player, "{\"command\":[\"cycle\",\"mute\"]}\n");
    else if (!strcmp(action, "video-speed-up") || !strcmp(action, "bracketright"))
        media_speed(player, 1);
    else if (!strcmp(action, "video-speed-down") || !strcmp(action, "bracketleft"))
        media_speed(player, -1);
    else if (!strcmp(action, "video-speed-reset") || !strcmp(action, "backspace"))
        media_speed(player, 0);
    else {
        int seconds = 0;
        if (!strcmp(action, "right") || !strcmp(action, "video-forward"))
            seconds = 10;
        else if (!strcmp(action, "left") || !strcmp(action, "video-back"))
            seconds = -10;
        else if (sscanf(action, "video-seek-forward-%d", &seconds) != 1 &&
                 sscanf(action, "video-seek-backward-%d", &seconds) == 1)
            seconds = -seconds;
        if (!seconds)
            return false;
        seek_player(player, player->position + seconds);
    }
    return true;
}

bool shdi_content_action(struct shdi_content *content, const char *action)
{
    if (!content || !action)
        return false;
    if (!strcmp(action, "inbox"))
        return shdi_content_open(content, SHDI_CONTENT_INBOX, NULL);
    if (!strcmp(action, "yhwh-songs"))
        return shdi_content_open(content, SHDI_CONTENT_SONGS, NULL);
    struct playback *player = &content->player;
    if (!strcmp(action, "play-mode-song")) {
        if (player->pid > 0 && !player->video)
            pause_player(player, !player->paused);
        else
            return play_track(content, find_track(content, content->mode), false);
        return true;
    }
    if (!strcmp(action, "pause-mode-song")) {
        if (player->pid > 0 && !player->video)
            pause_player(player, true);
        return true;
    }
    if (!strcmp(action, "stop-mode-song") || !strcmp(action, "stop-yhwh-songs")) {
        stop_player(player);
        content->status[0] = 0;
        return true;
    }
    if (!strcmp(action, "repeat-mode-song") || !strcmp(action, "song-repeat")) {
        content->repeat = (enum repeat_mode)((content->repeat + 1) % 3);
        static const char *const names[] = {"Repeat all", "Repeat one", "Shuffle"};
        snprintf(content->status, sizeof content->status, "%s", names[content->repeat]);
        return true;
    }
    if (!strcmp(action, "open-song-video") || !strcmp(action, "song-video"))
        return play_track(content, player->track, true);
    if (content->view == SHDI_CONTENT_VIDEO)
        return video_action(content, action);
    if (viewer_active(content->view))
        return viewer_action(content, action);
    if (content->view != SHDI_CONTENT_INBOX && content->view != SHDI_CONTENT_SONGS)
        return false;
    if (!strcmp(action, "mail-settings") && content->view == SHDI_CONTENT_INBOX) {
        content->mail_settings = !content->mail_settings;
        return true;
    }
    if (content->mail_settings) {
        if (!strcmp(action, "escape") || !strcmp(action, "mail-back") || !strcmp(action, "q")) {
            content->mail_settings = false;
            return true;
        }
        if (!strcmp(action, "enter") || !strcmp(action, "space") || !strcmp(action, "mail-block")) {
            content->blocked_at = content->blocked_at ? 0 : time(NULL);
            record_mail(content, "block", (long)content->blocked_at, NULL);
            content->mail_settings = false;
            return true;
        }
        return false;
    }
    if (!strcmp(action, "mail-catalog") && content->view == SHDI_CONTENT_INBOX && content->developer) {
        content->catalog = !content->catalog;
        snprintf(content->catalog_mode, sizeof content->catalog_mode, "%s", content->mode);
        content->selected = content->top = 0;
        content->detail = -1;
        return true;
    }
    if (content->catalog && content->detail < 0 && content->edition_count &&
        (!strcmp(action, "mail-previous-mode") || !strcmp(action, "left") ||
         !strcmp(action, "mail-next-mode") || !strcmp(action, "right"))) {
        int count = (int)content->edition_count;
        int index = 0;
        while (index < count - 1 && strcmp(content->editions[index].id, content->catalog_mode))
            ++index;
        int step = !strcmp(action, "mail-previous-mode") || !strcmp(action, "left") ? -1 : 1;
        snprintf(content->catalog_mode, sizeof content->catalog_mode, "%s",
                 content->editions[(index + step + count) % count].id);
        content->selected = content->top = 0;
        return true;
    }
    if (!strcmp(action, "open-link") && content->view == SHDI_CONTENT_INBOX)
        return open_letter_link(content);
    if (!strcmp(action, "escape") || !strcmp(action, "mail-back") ||
        !strcmp(action, "files-back") || !strcmp(action, "q")) {
        if (content->detail >= 0) {
            content->detail = -1;
            content->scroll = 0;
        } else if (content->catalog) {
            content->catalog = false;
            content->top = content->selected = 0;
        } else
            restore_view(content);
        return true;
    }
    return list_action(content, action);
}

bool shdi_content_click(struct shdi_content *content, int row, int col)
{
    if (!content || row < 0 || col < 0 || row >= content->height || col >= content->width)
        return false;
    if (viewer_active(content->view)) {
        if (row == 0 && col < 4)
            return viewer_action(content, "viewer-close");
        if (row == 0 && col >= content->width - 13)
            return viewer_action(content, "viewer-system-open");
        if (row == content->height - 1 && col < 18)
            return viewer_action(content, col < 9 ? "viewer-prev" : "viewer-next");
        if (row == content->height - 1 && col >= content->width - 5)
            return viewer_action(content, "viewer-fullscreen");
        return false;
    }
    if (content->view == SHDI_CONTENT_VIDEO) {
        if (content->player.decoder_failed && row == content->height / 2 + 1)
            return video_action(content, "video-system-open");
        if (row == content->height - 2 && col >= 2 && col < content->width - 2)
            return shdi_content_seek(content, (double)(col - 2) / (double)(content->width - 4));
        if (row == content->height - 1) {
            if (col < 10)
                return video_action(content, "video-toggle-playback");
            if (content->width <= 42)
                return false;
            if (col >= content->width - 5)
                return video_action(content, "video-toggle-fullscreen");
            if (col >= content->width - 12)
                return video_action(content, "video-speed-up");
            if (col >= content->width - 18)
                return video_action(content, "video-volume-up");
            if (col >= content->width - 23)
                return video_action(content, "video-volume-down");
        }
        return video_action(content, "video-toggle-playback");
    }
    if (content->view != SHDI_CONTENT_INBOX && content->view != SHDI_CONTENT_SONGS)
        return false;
    if (row == 0 && content->view == SHDI_CONTENT_INBOX && col >= content->width - 4)
        return shdi_content_action(content, "mail-settings");
    if (content->mail_settings) {
        if (row == 1)
            return shdi_content_action(content, "escape");
        if (row == 5)
            return shdi_content_action(content, "mail-block");
        return false;
    }
    if (row == 0 && col < 24) {
        content->detail = -1;
        content->catalog = false;
        restore_view(content);
        return true;
    }
    if (content->detail >= 0) {
        if (row == 1 && col < 25)
            return shdi_content_action(content, "mail-back");
        if (row == content->height - 1)
            return select_content(content);
        return false;
    }
    if (row == 1 && content->catalog && col >= content->width - 28 && col >= 24)
        return shdi_content_action(content, col < content->width - 13 ? "mail-previous-mode" : "mail-next-mode");
    if (row == 1 && col < 24 && content->developer && content->view == SHDI_CONTENT_INBOX)
        return shdi_content_action(content, "mail-catalog");
    int index = content->top + row - 2;
    int count = content->view == SHDI_CONTENT_SONGS ? (int)content->track_count : inbox_count(content);
    if (row < 2 || index >= count)
        return false;
    content->selected = index;
    return select_content(content);
}

static void render_mail(struct shdi_content *content, void *context, shdi_content_text draw)
{
    char line[1024];
    draw(context, 0, 1, "‹ Back to workspace", SHDI_CONTENT_ACCENT);
    snprintf(line, sizeof line, "Inbox · %u unread", shdi_content_unread(content));
    draw(context, 0, content->width > 48 ? content->width / 2 - 8 : 23, line, SHDI_CONTENT_TITLE);
    if (content->width > 12)
        draw(context, 0, content->width - 3, "⚙", SHDI_CONTENT_ACCENT);
    if (content->mail_settings) {
        draw(context, 1, 2, "‹ Inbox", SHDI_CONTENT_ACCENT);
        draw(context, 3, 2, "Mail settings", SHDI_CONTENT_TITLE);
        draw(context, 4, 2, "Sender controls", SHDI_CONTENT_DIM);
        draw(context, 5, 2, content->blocked_at ?
             "☑ Block yhwh@thedynamiclinker.com" : "☐ Block yhwh@thedynamiclinker.com", SHDI_CONTENT_ACCENT);
        draw(context, 7, 2, "Applies to this exact address. Earlier letters stay in your inbox.", SHDI_CONTENT_TEXT);
        return;
    }
    if (content->detail >= 0) {
        const struct letter *letter = content->letters + content->detail;
        draw(context, 1, 2, content->catalog ? "‹ All emails" : "‹ Inbox", SHDI_CONTENT_ACCENT);
        draw(context, 3, 2, letter->title, SHDI_CONTENT_TITLE);
        const char *recipient = !content->catalog && *letter->received_to ?
            letter->received_to : use(letter->to, mode_name(content));
        char date[72] = "";
        struct tm local;
        if (!content->catalog && letter->received && localtime_r(&letter->received, &local))
            strftime(date, sizeof date, " · %b %e, %H:%M", &local);
        snprintf(line, sizeof line, "YHWH <%s> · to %s%s",
                 use(letter->sender, "yhwh@thedynamiclinker.com"), recipient, date);
        draw(context, 4, 2, line, SHDI_CONTENT_DIM);
        int body_rows = content->height - 7;
        int length = body_wrap(context, draw, 6, 2, content->width - 4, body_rows,
                               content->scroll, letter->body);
        int after = 6 + length - content->scroll;
        if (letter->attachment && after >= 6 && after < content->height - 1)
            draw(context, after++, 2, letter->attachment, SHDI_CONTENT_DIM);
        if (letter->verse && after >= 6 && after < content->height - 1) {
            snprintf(line, sizeof line, "YHWH’s sources · %s", letter->verse);
            draw(context, after, 2, line, SHDI_CONTENT_ACCENT);
        }
        if (letter->song || strstr(letter->body, "https://") || strstr(letter->body, "http://"))
            draw(context, content->height - 1, 2, letter->song ? "Watch Astounding ↗" : "Open link ↗", SHDI_CONTENT_ACCENT);
        if (!content->catalog && letter->action && letter->action_title && content->height > 2)
            draw(context, content->height - 2, 2, letter->action_title, SHDI_CONTENT_ACCENT);
        return;
    }
    if (content->developer)
        draw(context, 1, 2, content->catalog ? "‹ Inbox · All emails" : "All emails ›", SHDI_CONTENT_ACCENT);
    if (content->catalog && content->width >= 50) {
        snprintf(line, sizeof line, "‹ Preview mode: %s ›", content->catalog_mode);
        draw(context, 1, content->width - 28, line, SHDI_CONTENT_ACCENT);
    }
    int count = inbox_count(content);
    if (!count)
        draw(context, 3, 2, content->catalog ? "No letters in this mode." :
             "No letters. A quiet miracle, Abe.", SHDI_CONTENT_DIM);
    for (int row = 2; row < content->height && row - 2 + content->top < count; ++row) {
        int index = row - 2 + content->top;
        int id = inbox_index(content, index);
        if (id < 0)
            continue;
        const struct letter *letter = content->letters + id;
        char preview[210];
        size_t length = min_size(strcspn(letter->body, "\n"), sizeof preview - 1);
        memcpy(preview, letter->body, length);
        preview[length] = 0;
        snprintf(line, sizeof line, "%s YHWH    %s  —  %s",
                 !content->catalog && !letter->read ? "●" : " ", letter->title, preview);
        draw(context, row, 1, line, index == content->selected ? SHDI_CONTENT_SELECTED : SHDI_CONTENT_TEXT);
    }
}

static void render_songs(struct shdi_content *content, void *context, shdi_content_text draw)
{
    draw(context, 0, 1, "‹ Back to workspace", SHDI_CONTENT_ACCENT);
    draw(context, 0, content->width > 46 ? content->width / 2 - 5 : 23, "YHWH songs", SHDI_CONTENT_TITLE);
    char line[512];
    for (int row = 2; row < content->height; ++row) {
        int index = row - 2 + content->top;
        int track = song_index(content, index);
        if (track < 0)
            break;
        snprintf(line, sizeof line, "%s  %s", content->player.track == track ? "▶" :
                 content->tracks[track].video ? "▣" : "♪", content->tracks[track].label);
        draw(context, row, 2, line, index == content->selected ? SHDI_CONTENT_SELECTED : SHDI_CONTENT_TEXT);
    }
}

static void render_video_cells(Bitmap frame, int width, int height, void *context,
                               shdi_content_text draw)
{
    int area_width = width;
    int area_height = (int)((double)width * frame.height / frame.width / 2 + .5);
    if (area_height > height) {
        area_height = height;
        area_width = area_height * 2 * frame.width / frame.height;
    }
    frame.destination = (Rect){(width - area_width) / 2, (height - area_height) / 2,
                               area_width, area_height};
    for (int y = 0; y < area_height; ++y)
        for (int x = 0; x < area_width; ++x) {
            int row = frame.destination.y + y, col = frame.destination.x + x;
            unsigned rgb = bitmap_pixel(&frame, col, row, 0);
            draw(context, row, col, " ", (enum shdi_content_style)(SHDI_CONTENT_PIXEL | rgb));
        }
}

static void render_media(struct shdi_content *content, Screen *screen, Rect area,
                         void *context, shdi_content_text draw)
{
    struct playback *player = &content->player;
    int width = content->width, height = content->height;
    Rect picture = {area.x, area.y, area.w, height - 2};
    if (player->video && !player->frame_width && picture.h > 0) {
        int pixels = 64;
        if (screen && (screen->raster || screen->kitty)) {
            Rect bounds = screen_pixel_rect(screen, picture);
            pixels = limit(bounds.w, 64, 1280);
            if (pixels * 9 / 16 > bounds.h)
                pixels = limit(bounds.h * 16 / 9, 64, 1280);
        }
        player->frame_width = pixels;
        player->frame_height = pixels * 9 / 16;
        size_t bytes = (size_t)player->frame_width * player->frame_height * 3;
        player->frame = malloc(bytes);
        player->next_frame = malloc(bytes);
        if (player->frame && player->next_frame)
            start_decoder(player, player->position);
        else {
            free(player->frame);
            free(player->next_frame);
            player->frame = player->next_frame = NULL;
            player->decoder_failed = true;
        }
    }
    if (player->has_frame && height > 3) {
        Bitmap bitmap = {.pixels = player->frame, .width = player->frame_width,
                         .height = player->frame_height, .channels = 3, .revision = player->frame_revision};
        if (!screen_fit_bitmap(screen, picture, bitmap, 100, NULL, NULL))
            render_video_cells(bitmap, width, picture.h, context, draw);
    } else {
        int middle = width > 32 ? (width - 32) / 2 : 0;
        const char *message = shdi_content_playing(content) ? "Loading video…" : shdi_content_status(content);
        if (player->decoder_failed && height > 4) {
            message = "Video frames unavailable.";
            draw(context, height / 2 + 1, middle, "Open in system player ↗", SHDI_CONTENT_ACCENT);
        }
        draw(context, height / 2, middle, message, SHDI_CONTENT_DIM);
    }
    if (height < 3 || width < 8)
        return;
    int track_width = width - 4;
    int done = (int)(track_width * shdi_content_progress(content));
    for (int x = 0; x < track_width; ++x)
        draw(context, height - 2, 2 + x, x == done ? "●" : "━",
             x <= done ? SHDI_CONTENT_ACCENT : SHDI_CONTENT_DIM);
    char line[128];
    unsigned elapsed = (unsigned)(player->position >= 0 ? player->position : 0);
    unsigned duration = (unsigned)(player->duration >= 0 ? player->duration : 0);
    snprintf(line, sizeof line, "%s  %u:%02u / %u:%02u", player->paused ? "▶" : "Ⅱ",
             elapsed / 60, elapsed % 60, duration / 60, duration % 60);
    draw(context, height - 1, 2, line, SHDI_CONTENT_TEXT);
    if (width > 42) {
        draw(context, height - 1, width - 23, "−", SHDI_CONTENT_ACCENT);
        snprintf(line, sizeof line, "%d%% +", (int)player->volume);
        draw(context, height - 1, width - 21, line, SHDI_CONTENT_TEXT);
        snprintf(line, sizeof line, "%g×", player->speed / 100.0);
        draw(context, height - 1, width - 12, line, SHDI_CONTENT_TEXT);
        draw(context, height - 1, width - 5, "⛶", SHDI_CONTENT_ACCENT);
    }
}

static const char welcome_device[] = "/dev";

static bool welcome_device_pos(const struct shdi_content *content, int *row, int *col)
{
    int width = content->width;
    *row = limit(content->height / 3 - 2, 0, content->height) + 6;
    *col = (width - limit(width - 4, 1, 53)) / 2;
    return *row < content->height;
}

const char *shdi_content_command_at(const struct shdi_content *content, int row, int col)
{
    if (!content)
        return NULL;
    if (content->view == SHDI_CONTENT_INBOX && !content->mail_settings && !content->catalog &&
        content->detail >= 0 && row == content->height - 2 && col >= 2) {
        const struct letter *letter = content->letters + content->detail;
        if (letter->action_title && col - 2 < (int)strlen(letter->action_title))
            return letter->action;
    }
    if (content->view != SHDI_CONTENT_WELCOME)
        return NULL;
    int y, x;
    if (welcome_device_pos(content, &y, &x) && row == y && col >= x &&
        col < x + (int)sizeof welcome_device - 1)
        return "eternal";
    return NULL;
}

static void draw_sinai(int width, int height, void *context, shdi_content_text draw);

static void draw_cuneiform(int width, int height, void *context, shdi_content_text draw)
{
    static const char *const lines[] = {
        "𒅇 𒁍𒇻𒄴𒌈 𒊏𒁉𒌈 𒊭 𒅅𒇷𒁴",
        "𒅅𒁉𒋳",
        "𒀊𒊏𒄩𒄠 𒀊𒊏𒄩𒄠 𒋼𒁉𒈠 𒀀𒇷𒅅",
        "𒍢𒂊𒊏𒄠 𒊭 𒀝𒁍𒄣 𒆠𒈾𒄠 𒋫𒄠𒈠𒅈",
        "𒄿𒉡𒈠 𒄿𒇻 𒅁𒉡𒌑 𒀀𒉿𒇻𒁮",
        "𒀀𒈾𒆪𒈠 𒀊𒉌",
        "𒈬𒁮 𒅖𒆪𒉡 𒀀𒉿𒇻𒁴",
        "𒀀𒈾𒆪𒈠 𒀸𒆪𒌦",
        "𒁀𒆷𒁮 𒄿𒈾 𒋡𒋾𒋗𒉡 𒄑𒍝𒀊𒌅",
        "𒁀𒆷𒁮 𒁕𒊑𒀀𒄠 𒀀𒈾 𒅀𒋾 𒊍𒁀𒀜"
    };
    int rows = limit(height - 3, 0, (int)(sizeof lines / sizeof lines[0]));
    int column = limit(width / 2, 0, width - 1);
    for (int i = 0; i < rows; ++i)
        draw(context, height - 1 - rows + i, column, lines[i], SHDI_CONTENT_ART);
}

static void draw_zarathustra(int width, int height, void *context, shdi_content_text draw)
{
    if (width < 30 || height < 10)
        return;
    int indent = width * 35 / 100;
    body_wrap(context, draw, height - 5, indent, width - indent - 2, 4, 0,
        "When Zarathustra was thirty years old, he left his home and the lake "
        "of his home, and went into the mountains. 山");
}

void shdi_content_background(struct shdi_content *content, const char *name)
{
    if (content)
        content->cuneiform = name && !strcmp(name, "cuneiform");
}

static void render_welcome(struct shdi_content *content, void *context, shdi_content_text draw)
{
    int width = content->width, height = content->height;
    int block = limit(width - 4, 1, 53);
    int x = (width - block) / 2;
    int y = limit(height / 3 - 2, 0, height);
    bool genesis = !strcmp(content->mode, "genesis");
    if (genesis) {
        if (content->cuneiform)
            draw_cuneiform(width, height, context, draw);
        else
            shdi_wadi_render(width, height, context, draw);
    } else if (!strcmp(content->mode, "exodus")) {
        draw_sinai(width, height, context, draw);
    } else if (!strcmp(content->mode, "nietzsche")) {
        draw_zarathustra(width, height, context, draw);
    }
    const struct edition *edition = NULL;
    for (size_t i = 0; i < content->edition_count; ++i)
        if (!strcmp(content->editions[i].id, content->mode)) {
            edition = content->editions + i;
            break;
        }
    draw(context, y, x, "◳   𐤉𐤄𐤅𐤄   山三", SHDI_CONTENT_ACCENT);
    if (y + 2 < height)
        draw(context, y + 2, x, use(content->welcome_heading, "Welcome to We."), SHDI_CONTENT_TITLE);
    const char *intro = genesis ? use(content->welcome_title, "Where are you?") :
        edition ? use(edition->welcome, edition->lines) : NULL;
    if (intro)
        body_wrap(context, draw, y + 4, x, block, limit(height - y - 4, 0, 2), 0, intro);
    int row, col;
    if (welcome_device_pos(content, &row, &col))
        draw(context, row, col, welcome_device, SHDI_CONTENT_SELECTED);
    const char *body = genesis || !strcmp(content->mode, "yue") ?
        use(content->welcome_body, "Ah! There you are.\n\nHey Abe, can I stay with you for a bit?") :
        edition && edition->welcome ? edition->lines : NULL;
    int body_y = y + 8;
    if (body && body_y < height)
        body_wrap(context, draw, body_y, x, block, height - body_y, 0, body);
}

void shdi_content_render(struct shdi_content *content, Screen *screen, Rect area,
                         void *context, shdi_content_text draw)
{
    if (!content || !draw || area.w < 1 || area.h < 1)
        return;
    content->width = area.w;
    content->height = area.h;
    switch (content->view) {
    case SHDI_CONTENT_INBOX:
        render_mail(content, context, draw);
        break;
    case SHDI_CONTENT_SONGS:
        render_songs(content, context, draw);
        break;
    case SHDI_CONTENT_VIDEO:
        render_media(content, screen, area, context, draw);
        break;
    case SHDI_CONTENT_IMAGE:
    case SHDI_CONTENT_PDF:
        render_viewer(content, screen, area, context, draw);
        break;
    case SHDI_CONTENT_WELCOME:
        render_welcome(content, context, draw);
        break;
    case SHDI_CONTENT_NONE:
        break;
    }
}

struct shdi_content *shdi_content_new(const char *root)
{
    if (!root)
        return NULL;
    struct shdi_content *content = calloc(1, sizeof *content);
    if (!content)
        return NULL;
    content->root = strdup(root);
    if (!content->root) {
        free(content);
        return NULL;
    }
    content->player = (struct playback){.fd = -1, .video_fd = -1, .track = -1, .volume = 100, .speed = 100};
    content->detail = -1;
    content->viewer = (struct viewer){.fd = -1, .search_fd = -1, .zoom = 100};
    content->last_tick = clock_seconds();
    shdi_content_mode(content, "genesis", false);
    struct json words = {0};
    if (json_file(&words, root, "etc/default/words.json")) {
        content->welcome_title = json_string(&words, 0, "welcomeTitle");
        content->welcome_body = json_string(&words, 0, "welcomeBody");
        content->footer = json_string(&words, 0, "footer");
        content->dawkins_footer = json_string(&words, 0, "dawkins");
        content->nietzsche_footer = json_string(&words, 0, "nietzsche");
        load_mail(content, &words);
        json_free(&words);
    }
    load_tracks(content);
    load_milestones(content);
    load_receipts(content);
    update_footer(content);
    return content;
}

void shdi_content_music_only(struct shdi_content *content)
{
    if (content)
        content->music_only = true;
}

void shdi_content_free(struct shdi_content *content)
{
    if (!content)
        return;
    stop_player(&content->player);
    viewer_reset(&content->viewer);
    for (size_t i = 0; i < content->letter_count; ++i)
        free_letter(content->letters + i);
    for (size_t i = 0; i < content->track_count; ++i) {
        free(content->tracks[i].id);
        free(content->tracks[i].label);
        free(content->tracks[i].path);
    }
    free(content->letters);
    free(content->tracks);
    for (size_t i = 0; i < content->edition_count; ++i) {
        free(content->editions[i].id);
        free(content->editions[i].welcome);
        free(content->editions[i].lines);
    }
    free(content->editions);
    free(content->welcome_heading);
    free(content->welcome_title);
    free(content->welcome_body);
    free(content->footer);
    free(content->dawkins_footer);
    free(content->nietzsche_footer);
    free(content->exodus_footer);
    free(content->video_path);
    free(content->root);
    free(content);
}

/* One-bit samples of the two tracings from the bundled 1080 × 966 attachment.
   Crop coordinates and the upright clip match the shared Wadi el-Hol stylesheet. */
static const char wadi_long[] =
    "00000000000000000000000000"
    "00000000000000000000000000"
    "0001cc0f000000000000000000"
    "0607c988800000000000000000"
    "1f866bd8c00000000000000000"
    "18847bd8400000000000000000"
    "3887f749c08000000000000000"
    "309f97cf038000000000000000"
    "3fb21fbee60000000000000000"
    "1f230e7ffc00f0000000000000"
    "003638fff801f8000000000000"
    "001c70fdec013e030000000000"
    "003c60f9cc03370f8000000000"
    "00342003e603630cc000000000"
    "0016600346626308c800000000"
    "001ac0030336466f8c00000000"
    "000e400207dec6460600000000"
    "001e00000ce4c66c4c6c000000"
    "000000001870c63c48e6000000"
    "000000003018860fd886000000"
    "00000000600e8219d8cc778000"
    "000000006007831818c9dfe000"
    "000000003001830c13999860c0"
    "000000003000031c1b09be43f0"
    "00000000300003301b09f7c638"
    "00000000700001301b08f08618"
    "0000000050000118198c31bc18"
    "0000000000000180098c3fb838"
    "00000000000001800b0c3f1ff0"
    "00000000000000800f04300f00"
    "00000000000000000f06200000"
    "00000000000000000586200000"
    "00000000000000000683000000"
    "00000000000000000001000000"
    "00000000000000000000000000"
    "00000000000000000000000000";

static const char wadi_tall[] =
    "00000000000000"
    "00000000000000"
    "00000000004000"
    "0000000000c000"
    "0000000000c000"
    "0000000000d800"
    "0000000000f800"
    "00000000009f00"
    "0000000001dfc0"
    "000000000363e8"
    "0000000003637c"
    "0000000003e066"
    "0000000003c706"
    "00000000010f00"
    "00000000018f00"
    "0000000000fe00"
    "00000000007e00"
    "000000000ec000"
    "00000000078000"
    "00000000038000"
    "000000003fc000"
    "000000007e0000"
    "00000000730000"
    "00000000730000"
    "00000000670000"
    "000000003f0000"
    "00000000180000"
    "00000000780000"
    "00000000f80000"
    "00000001d80000"
    "00000003780000"
    "0000000e700000"
    "0000000f600000"
    "00000003f00000"
    "00000007b00000"
    "00000007f00000"
    "0000001ec00000"
    "0000007e000000"
    "000001fc000000"
    "000001f4000000"
    "00000274000000"
    "0000033e000000"
    "000001cf000000"
    "000000f2000000"
    "000000ff000000"
    "000002dd800000"
    "000003c7c00000"
    "000001f3c00000"
    "000001b0000000"
    "00000180000000"
    "00003800000000"
    "00003c00000000"
    "00003600000000"
    "0003fb00000000"
    "0103cd80000000"
    "0323d680000000"
    "1233bf80000000"
    "1b13bd80000000"
    "0b31fd00000000"
    "0de04b00000000"
    "3ce01b00000000"
    "7df00600000000"
    "6ff00400000000"
    "27700000000000"
    "3fe00000000000"
    "1fc00000000000"
    "00000000000000"
    "00000000000000";

static unsigned hex_digit(char ch)
{
    return (unsigned)(ch <= '9' ? ch - '0' : ch - 'a' + 10);
}

static bool tracing_sample(const char *bits, int sw, int sh, int dw, int dh, int x, int y)
{
    int x0 = x * sw / dw, x1 = (x + 1) * sw / dw;
    int y0 = y * sh / dh, y1 = (y + 1) * sh / dh;
    if (x1 <= x0)
        x1 = x0 + 1;
    if (y1 <= y0)
        y1 = y0 + 1;
    int dark = 0;
    for (int sy = y0; sy < y1; ++sy)
        for (int sx = x0; sx < x1; ++sx) {
            unsigned digit = hex_digit(bits[sy * (sw / 4) + sx / 4]);
            dark += (int)((digit >> (3 - sx % 4)) & 1U);
        }
    return dark * 4 >= (x1 - x0) * (y1 - y0);
}

static void draw_tracing(void *context, shdi_content_text draw, const char *bits,
                         int source_width, int source_height, int left, int top, int width, int height)
{
    static const unsigned braille[2][4] = {{1, 2, 4, 64}, {8, 16, 32, 128}};
    for (int row = 0; row < height; ++row)
        for (int col = 0; col < width; ++col) {
            unsigned dots = 0;
            for (int dx = 0; dx < 2; ++dx)
                for (int dy = 0; dy < 4; ++dy)
                    if (tracing_sample(bits, source_width, source_height, width * 2,
                                       height * 4, col * 2 + dx, row * 4 + dy))
                        dots |= braille[dx][dy];
            if (dots) {
                char glyph[5];
                glyph[utf8(glyph, 0x2800 | dots)] = 0;
                draw(context, top + row, left + col, glyph, SHDI_CONTENT_ART);
            }
        }
}

void shdi_wadi_render(int width, int height, void *context, shdi_content_text draw)
{
    if (!draw || width < 27 || height < 8)
        return;
    int long_width = limit(width * 55 / 100, 12, 52);
    int tall_width = limit(width * 26 / 100, 7, 28);
    int long_height = limit(long_width * 257 / 1460, 3, height - 2);
    int tall_height = limit(tall_width * 632 / 1034, 4, height - 2);
    int inset = limit(width * 4 / 100, 2, 6);
    int tall_x = width - tall_width - inset;
    int long_x = tall_x - long_width - inset;
    if (long_x >= 0)
        draw_tracing(context, draw, wadi_long, 104, 36, long_x, height - long_height - 1, long_width, long_height);
    draw_tracing(context, draw, wadi_tall, 56, 68, tall_x, height - tall_height - 1, tall_width, tall_height);
}

/* RGB444 samples of the bundled Exodus Sinai photograph. */
static const char sinai[] =
    "000000000000000000000000000000000000000000000001001001001001001011011111111111122122222222211111111111211521411111111111"
    "000000000000000000000000000000000000000000000001001001001001001001001011111111222222333333211111211211421931521111111111"
    "000000000000000000000000000000000000000000001001001001001001001001011011111112222444444333222111211411521a41621111111111"
    "000000000000000000000000000000000000000000001001001001001001001001011011111222111222333444322111211311a41a41421211111111"
    "000000000000000000000000000000000000000000001001001001001011111111011011111111111111222444322211311831e72831311211111111"
    "000000000000000000000000000000000000001001001001001001011011111111111111111111222222222433222211521b41c51731421211111111"
    "000000000000000000000000000000000001001001001001001001011011011111111111111222222222333433211211521831c51731421321211111"
    "000000000000000000000000000000001001001001001001011011011111111111111111111222222222544544211311421831e61831421321221211"
    "000000000000000000000000000000000001001001001001011011111111111111112111112222222222333544422321521c62f82831321321221211"
    "000000000000000000000000000000001001001001001011011111111111111111111111111112222222333755422421731d61e61831422321222221"
    "000000000000000000000000000001001001001001011011111111111111111111111112112112222322433644432532732d62a42422422322322222"
    "000000000000000000000001001001001001001001011011111111111111111111112112222222322222433754643732a52f82842532532422322322"
    "000000000000000000001001001001001001001001011111111111111111112122222222222222222222433754743853b53e73b52742632632432432"
    "000000000000000001001001001001001001011011111111111111111111112222222222322333322332543754853b63c63d73b63a53953743643532"
    "000000000001001001001001001001001001011111111111111111112112222222322333433433333433433533533642953b53b63b63953742632532"
    "000000000001001001001001001001001001111111111111111112222222222222222222222222222322433433533532432532632742742632532532"
    "000001001001001001001001001001011011111111111111111112112222222222222222222222322332433533543533533532532432432432432432"
    "000000001001001001001001001001001001011111111111111111111111111112222222222222222222322322322322322322322322222211211111"
    "000000000000001001001001001001001001001001001101111111111111111111111111111111111111111111111111111111111111111111111111"
    "000000000000000000000000000000000000000000000000000000001101000000000000000000000100100101111111111111100000100100000000"
    "000000000000000000000000000000000000000000000000000000000000000000000100100100000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000";

static void draw_sinai(int width, int height, void *context, shdi_content_text draw)
{
    if (width < 28 || height < 10)
        return;
    int left = width / 2;
    int bottom = height;
    for (int row = 0; row < bottom; ++row)
        for (int col = left; col < width; ++col) {
            int x = col * 40 / width, y = row * 22 / height;
            const char *sample = sinai + (y * 40 + x) * 3;
            int opacity = (col - left) * 69 / (width - left);
            unsigned rgb = 0;
            for (int component = 0; component < 3; ++component) {
                unsigned foreground = hex_digit(sample[component]) * 17;
                rgb = (rgb << 8) | ((foreground * opacity + 20 * (100 - opacity)) / 100);
            }
            draw(context, row, col, " ", (enum shdi_content_style)(SHDI_CONTENT_PIXEL | rgb));
        }
}

static void viewer_stop(struct viewer *viewer)
{
    if (viewer->fd >= 0)
        close(viewer->fd);
    viewer->fd = -1;
    if (viewer->decoder > 0) {
        (void)kill(viewer->decoder, SIGKILL);
        wait_child(viewer->decoder);
    }
    viewer->decoder = 0;
    viewer->used = 0;
}

static void search_stop(struct viewer *viewer)
{
    if (viewer->search_fd >= 0)
        close(viewer->search_fd);
    viewer->search_fd = -1;
    if (viewer->search_child > 0) {
        (void)kill(viewer->search_child, SIGKILL);
        wait_child(viewer->search_child);
    }
    viewer->search_child = 0;
}

static void viewer_reset(struct viewer *viewer)
{
    viewer_stop(viewer);
    search_stop(viewer);
    free(viewer->path);
    free(viewer->image);
    free(viewer->incoming);
    free(viewer->query);
    free(viewer->search_text);
    *viewer = (struct viewer){.fd = -1, .search_fd = -1, .zoom = 100};
}

static bool viewer_decode(struct viewer *viewer, bool pdf, int page)
{
    viewer_stop(viewer);
    int pipes[2];
    if (pipe(pipes) < 0)
        return false;
    char number[20], pdf_edge[20], filter[100];
    snprintf(number, sizeof number, "%d", page);
    snprintf(pdf_edge, sizeof pdf_edge, "%d", PDF_EDGE);
    snprintf(filter, sizeof filter, "scale='min(iw,%d)':'min(ih,%d)':force_original_aspect_ratio=decrease:flags=lanczos",
             MAX_IMAGE_EDGE, MAX_IMAGE_EDGE);
    pid_t pid = fork();
    if (!pid) {
        close(pipes[0]);
        if (dup2(pipes[1], STDOUT_FILENO) < 0)
            _exit(126);
        close(pipes[1]);
        quiet_stdio(STDOUT_FILENO);
        if (pdf)
            execlp("pdftoppm", "pdftoppm", "-f", number, "-l", number, "-singlefile",
                   "-scale-to", pdf_edge, viewer->path, (char *)NULL);
        else
            execlp("ffmpeg", "ffmpeg", "-nostdin", "-v", "error", "-filter_threads", "1",
                   "-protocol_whitelist", "file,pipe", "-i", viewer->path, "-an", "-sn", "-dn",
                   "-vf", filter,
                   "-frames:v", "1", "-threads", "1", "-c:v", "ppm",
                   "-f", "image2pipe", "pipe:1", (char *)NULL);
        _exit(127);
    }
    close(pipes[1]);
    if (pid < 0) {
        close(pipes[0]);
        return false;
    }
    (void)fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    viewer->fd = pipes[0];
    viewer->decoder = pid;
    viewer->loading_page = page;
    return true;
}

static bool viewer_open(struct shdi_content *content, enum shdi_content_view view, const char *path)
{
    char *absolute = realpath(path, NULL);
    if (!absolute) {
        snprintf(content->status, sizeof content->status, "Cannot open %s: %s", path, strerror(errno));
        return false;
    }
    struct viewer next = {.path = absolute, .fd = -1, .search_fd = -1, .zoom = 100};
    if (!viewer_decode(&next, view == SHDI_CONTENT_PDF, 1)) {
        snprintf(content->status, sizeof content->status, "Cannot start preview: %s", strerror(errno));
        free(absolute);
        return false;
    }
    viewer_reset(&content->viewer);
    content->viewer = next;
    content->status[0] = 0;
    return true;
}

static unsigned ppm_number(const unsigned char **position, const unsigned char *limit)
{
    const unsigned char *cursor = *position;
    for (;;) {
        while (cursor < limit && isspace(*cursor))
            ++cursor;
        if (cursor >= limit || *cursor != '#')
            break;
        while (cursor < limit && *cursor != '\n')
            ++cursor;
    }
    unsigned value = 0;
    while (cursor < limit && isdigit(*cursor) && value <= MAX_IMAGE_EDGE)
        value = value * 10 + (unsigned)(*cursor++ - '0');
    *position = cursor;
    return value;
}

static bool viewer_ppm(struct viewer *viewer)
{
    if (viewer->used < 12 || memcmp(viewer->incoming, "P6", 2))
        return false;
    const unsigned char *start = viewer->incoming + 2, *end = viewer->incoming + viewer->used;
    unsigned width = ppm_number(&start, end), height = ppm_number(&start, end);
    unsigned maximum = ppm_number(&start, end);
    if (!width || width > MAX_IMAGE_EDGE || !height || height > MAX_IMAGE_EDGE || maximum != 255 ||
        start >= end || !isspace(*start++))
        return false;
    size_t length = (size_t)width * height * 3;
    if ((size_t)(end - start) != length)
        return false;
    unsigned char *image = realloc(viewer->image, length);
    if (!image)
        return false;
    memcpy(image, start, length);
    viewer->image = image;
    viewer->width = (int)width;
    viewer->height = (int)height;
    viewer->page = viewer->loading_page;
    viewer->revision = screen_bitmap_revision();
    return true;
}

static bool viewer_search_tick(struct shdi_content *content);

static bool viewer_tick(struct shdi_content *content)
{
    struct viewer *viewer = &content->viewer;
    bool changed = viewer_search_tick(content);
    if (viewer->fd < 0)
        return changed;
    for (int chunk = 0; chunk < 8; ++chunk) {
        unsigned char bytes[32768];
        ssize_t received = read(viewer->fd, bytes, sizeof bytes);
        if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (received < 0 && errno == EINTR)
            continue;
        if (received > 0 && viewer->used + (size_t)received <= MAX_IMAGE_EDGE * MAX_IMAGE_EDGE * 3 + 8192) {
            size_t need = viewer->used + (size_t)received;
            if (need > viewer->capacity) {
                unsigned char *in = realloc(viewer->incoming, need + 8192);
                if (in) {
                    viewer->incoming = in;
                    viewer->capacity = need + 8192;
                }
            }
            if (need <= viewer->capacity) {
                memcpy(viewer->incoming + viewer->used, bytes, (size_t)received);
                viewer->used = need;
                continue;
            }
        }
        bool success = received == 0 && viewer_ppm(viewer);
        if (success)
            content->status[0] = 0;
        else if (content->view == SHDI_CONTENT_PDF)
            snprintf(content->status, sizeof content->status, "Page %d unavailable. Open in System app.",
                     viewer->loading_page);
        else
            snprintf(content->status, sizeof content->status, "Image preview unavailable. Open in System app.");
        viewer_stop(viewer);
        return true;
    }
    return changed;
}

static bool image_extension(const char *name)
{
    const char *suffix = strrchr(name, '.');
    static const char *const image[] = {
        ".avif", ".bmp", ".gif", ".heic", ".ico", ".jpeg", ".jpg", ".png",
        ".ppm", ".svg", ".tif", ".tiff", ".webp"
    };
    if (!suffix)
        return false;
    for (size_t i = 0; i < sizeof image / sizeof image[0]; ++i)
        if (!strcasecmp(suffix, image[i]))
            return true;
    return false;
}

static bool adjacent_image(struct shdi_content *content, int direction)
{
    const char *path = content->viewer.path;
    const char *base = path ? strrchr(path, '/') : NULL;
    if (!base)
        return false;
    char *directory = strndup(path, base == path ? 1 : (size_t)(base - path));
    if (!directory)
        return false;
    ++base;
    DIR *dir = opendir(directory);
    if (!dir) {
        free(directory);
        return false;
    }
    char best[PATH_MAX] = "";
    for (struct dirent *entry = readdir(dir); entry; entry = readdir(dir)) {
        const char *name = entry->d_name;
        if (!image_extension(name) || direction * strcasecmp(name, base) <= 0)
            continue;
        if (!*best || direction * strcasecmp(name, best) < 0)
            snprintf(best, sizeof best, "%s", name);
    }
    closedir(dir);
    char next[PATH_MAX];
    bool found = *best && snprintf(next, sizeof next, "%s/%s", directory, best) < (int)sizeof next;
    free(directory);
    return found && viewer_open(content, SHDI_CONTENT_IMAGE, next);
}

static bool viewer_page(struct shdi_content *content, int direction)
{
    struct viewer *viewer = &content->viewer;
    if (content->view == SHDI_CONTENT_IMAGE)
        return adjacent_image(content, direction);
    int page = viewer->fd >= 0 ? viewer->loading_page : viewer->page;
    if (page < 1)
        page = 1;
    if (page + direction < 1 || page + direction > 99999)
        return true;
    return viewer_decode(viewer, true, page + direction);
}

static bool search_page(struct shdi_content *content, int direction);

static bool viewer_action(struct shdi_content *content, const char *action)
{
    struct viewer *viewer = &content->viewer;
    if (!strcmp(action, "viewer-close") || !strcmp(action, "q") || !strcmp(action, "escape")) {
        if (content->full_video && !strcmp(action, "escape"))
            content->full_video = false;
        else
            restore_view(content);
        return true;
    }
    if (!strcmp(action, "viewer-system-open") || !strcmp(action, "o"))
        return shdi_content_open_external(viewer->path);
    if (content->view == SHDI_CONTENT_PDF && viewer->query &&
        (!strcmp(action, "pdf-next-match") || !strcmp(action, "n")))
        return search_page(content, 1);
    if (content->view == SHDI_CONTENT_PDF && viewer->query &&
        (!strcmp(action, "pdf-previous-match") || !strcmp(action, "N")))
        return search_page(content, -1);
    if (!strcmp(action, "viewer-fullscreen") || !strcmp(action, "f"))
        content->full_video = !content->full_video;
    else if (!strcmp(action, "image-rotate") || !strcmp(action, "r"))
        viewer->rotation = (viewer->rotation + 1) % 4;
    else if (!strcmp(action, "viewer-zoom-in") || !strcmp(action, "image-zoom-in") ||
             !strcmp(action, "pdf-zoom-in") || !strcmp(action, "plus") || !strcmp(action, "equal") ||
             (!strcmp(action, "wheel-up") && content->view == SHDI_CONTENT_IMAGE))
        viewer->zoom = limit(viewer->zoom + 25, 25, 400);
    else if (!strcmp(action, "viewer-zoom-out") || !strcmp(action, "image-zoom-out") ||
             !strcmp(action, "pdf-zoom-out") || !strcmp(action, "minus") ||
             (!strcmp(action, "wheel-down") && content->view == SHDI_CONTENT_IMAGE))
        viewer->zoom = limit(viewer->zoom - 25, 25, 400);
    else if (!strcmp(action, "viewer-fit") || !strcmp(action, "0") || !strcmp(action, "home"))
        viewer->zoom = 100, viewer->pan_x = viewer->pan_y = 0;
    else if (!strcmp(action, "viewer-next") || !strcmp(action, "image-next") || !strcmp(action, "pdf-next") ||
             !strcmp(action, "pagedown") || !strcmp(action, "bracketright") ||
             (content->view == SHDI_CONTENT_PDF && !strcmp(action, "wheel-down")))
        return viewer_page(content, 1);
    else if (!strcmp(action, "viewer-prev") || !strcmp(action, "image-prev") || !strcmp(action, "pdf-previous") ||
             !strcmp(action, "pageup") || !strcmp(action, "bracketleft") ||
             (content->view == SHDI_CONTENT_PDF && !strcmp(action, "wheel-up")))
        return viewer_page(content, -1);
    else if (!strcmp(action, "left"))
        viewer->pan_x -= 4;
    else if (!strcmp(action, "right"))
        viewer->pan_x += 4;
    else if (!strcmp(action, "up"))
        viewer->pan_y -= 2;
    else if (!strcmp(action, "down"))
        viewer->pan_y += 2;
    else
        return false;
    return true;
}

static void render_viewer(struct shdi_content *content, Screen *screen, Rect area,
                          void *context, shdi_content_text draw)
{
    int width = content->width, height = content->height;
    struct viewer *viewer = &content->viewer;
    if (height < 3)
        return;
    bool pdf = content->view == SHDI_CONTENT_PDF;
    int top = pdf ? 1 : 0, image_height = height - top - 1;
    Bitmap bitmap = {.pixels = viewer->image, .width = viewer->width, .height = viewer->height,
                     .channels = 3, .rotation = viewer->rotation, .revision = viewer->revision};
    if (!viewer->image) {
        draw(context, height / 2, width > 44 ? (width - 44) / 2 : 0,
             viewer->fd >= 0 ? "Loading preview…" : content->status, SHDI_CONTENT_DIM);
    } else if (!screen_fit_bitmap(screen, (Rect){area.x, area.y + 1, width, height - 2},
                                  bitmap, viewer->zoom, &viewer->pan_x, &viewer->pan_y)) {
        int source_w = viewer->rotation % 2 ? viewer->height : viewer->width;
        int source_h = viewer->rotation % 2 ? viewer->width : viewer->height;
        int area_w = width;
        int area_h = width * source_h / (2 * source_w);
        if (area_h > image_height) {
            area_h = image_height;
            area_w = area_h * 2 * source_w / source_h;
        }
        area_w = limit(area_w * viewer->zoom / 100, 1, width * 4);
        area_h = limit(area_h * viewer->zoom / 100, 1, height * 4);
        int max_x = area_w > width ? (area_w - width) / 2 : 0;
        int max_y = area_h > image_height ? (area_h - image_height) / 2 : 0;
        viewer->pan_x = limit(viewer->pan_x, -max_x, max_x);
        viewer->pan_y = limit(viewer->pan_y, -max_y, max_y);
        int origin_x = (width - area_w) / 2 - viewer->pan_x;
        int origin_y = top + (image_height - area_h) / 2 - viewer->pan_y;
        for (int y = top; y < height - 1; ++y)
            for (int x = 0; x < width; ++x) {
                if (x < origin_x || x >= origin_x + area_w || y < origin_y || y >= origin_y + area_h)
                    continue;
                int u = (x - origin_x) * source_w / area_w, v = (y - origin_y) * source_h / area_h;
                int sx = u, sy = v;
                switch (viewer->rotation) {
                case 1: sx = v; sy = viewer->height - 1 - u; break;
                case 2: sx = viewer->width - 1 - u; sy = viewer->height - 1 - v; break;
                case 3: sx = viewer->width - 1 - v; sy = u; break;
                }
                const unsigned char *p = viewer->image + (sy * viewer->width + sx) * 3;
                unsigned rgb = ((unsigned)p[0] << 16) | ((unsigned)p[1] << 8) | p[2];
                draw(context, y, x, " ", (enum shdi_content_style)(SHDI_CONTENT_PIXEL | rgb));
            }
    }
    draw(context, 0, 1, "‹", SHDI_CONTENT_ACCENT);
    if (width > 30) {
        const char *path = viewer->path ? strrchr(viewer->path, '/') : NULL;
        char title[256];
        if (pdf && path) {
            int avail = width - 20;
            snprintf(title, sizeof title, "%.*s", avail, path + 1);
            draw(context, 0, 4, title, SHDI_CONTENT_TITLE);
        }
        draw(context, 0, width - 13, "System app ↗", SHDI_CONTENT_ACCENT);
    }
    if (viewer->image && *content->status)
        draw(context, height - 2, 1, content->status, SHDI_CONTENT_DIM);
    if (*viewer->search_notice && height > 4)
        draw(context, height - 2, 1, viewer->search_notice, SHDI_CONTENT_ACCENT);
    draw(context, height - 1, 1, "‹ Prev    Next ›", SHDI_CONTENT_ACCENT);
    draw(context, height - 1, width > 22 ? width - 4 : width - 1, "⛶", SHDI_CONTENT_ACCENT);
    if (width > 45) {
        char buffer[64];
        if (content->view == SHDI_CONTENT_PDF)
            snprintf(buffer, sizeof buffer, "Page %d  ·  %d%%", viewer->page ? viewer->page : 1, viewer->zoom);
        else
            snprintf(buffer, sizeof buffer, "%d%%  ·  Rotate %d°", viewer->zoom, viewer->rotation * 90);
        draw(context, height - 1, width / 2 - 7, buffer, SHDI_CONTENT_DIM);
    }
}

static bool search_page(struct shdi_content *content, int direction)
{
    struct viewer *viewer = &content->viewer;
    if (!viewer->search_ready || !viewer->query || !viewer->search_text)
        return false;
    size_t length = strlen(viewer->query);
    int current = viewer->fd >= 0 ? viewer->loading_page : viewer->page;
    int page = 1, first = 0, last = 0, found = 0, next = 0, previous = 0;
    bool matching_here = false, hit = false;
    const char *text = viewer->search_text, *end = text + viewer->search_used;
    for (const char *cursor = text; cursor <= end; ++cursor) {
        if (cursor == end || *cursor == '\f') {
            if (hit) {
                if (!first)
                    first = page;
                if (!next && page > current)
                    next = page;
                if (page < current)
                    previous = page;
                if (page == current)
                    matching_here = true;
                last = page;
                ++found;
            }
            ++page;
            hit = false;
        } else if (!hit && (size_t)(end - cursor) >= length &&
                   !strncasecmp(cursor, viewer->query, length)) {
            hit = true;
        }
        if (cursor == end)
            break;
    }
    if (!found) {
        snprintf(viewer->search_notice, sizeof viewer->search_notice, "No matches for “%.150s”.", viewer->query);
        return true;
    }
    int target = direction < 0 ? previous ? previous : last :
        direction > 0 ? next ? next : first : matching_here ? current : next ? next : first;
    if (target != current && !viewer_decode(viewer, true, target))
        return false;
    snprintf(viewer->search_notice, sizeof viewer->search_notice,
             "“%.130s” · page %d · %d matching %s", viewer->query, target, found,
             found == 1 ? "page" : "pages");
    return true;
}

bool shdi_content_pdf_find(struct shdi_content *content, const char *query)
{
    if (!content || content->view != SHDI_CONTENT_PDF || !query || !*query || strlen(query) > 1024)
        return false;
    struct viewer *viewer = &content->viewer;
    char *copy = strdup(query);
    if (!copy)
        return false;
    free(viewer->query);
    viewer->query = copy;
    if (viewer->search_ready)
        return search_page(content, 0);
    if (viewer->search_fd >= 0)
        return true;
    int pipes[2];
    if (pipe(pipes) < 0)
        return false;
    pid_t pid = fork();
    if (!pid) {
        close(pipes[0]);
        if (dup2(pipes[1], STDOUT_FILENO) < 0)
            _exit(126);
        close(pipes[1]);
        quiet_stdio(STDOUT_FILENO);
        execlp("pdftotext", "pdftotext", "-layout", viewer->path, "-", (char *)NULL);
        _exit(127);
    }
    close(pipes[1]);
    if (pid < 0) {
        close(pipes[0]);
        return false;
    }
    (void)fcntl(pipes[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
    viewer->search_fd = pipes[0];
    viewer->search_child = pid;
    viewer->search_used = 0;
    snprintf(viewer->search_notice, sizeof viewer->search_notice, "Searching for “%.150s”…", copy);
    return true;
}

static bool viewer_search_tick(struct shdi_content *content)
{
    struct viewer *viewer = &content->viewer;
    if (viewer->search_fd < 0)
        return false;
    for (int block = 0; block < 8; ++block) {
        char buffer[16384];
        ssize_t count = read(viewer->search_fd, buffer, sizeof buffer);
        if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return false;
        if (count < 0 && errno == EINTR)
            continue;
        if (count > 0 && viewer->search_used + (size_t)count <= 8 * 1024 * 1024) {
            size_t needed = viewer->search_used + (size_t) count;
            if (needed > viewer->search_capacity) {
                char *larger = realloc(viewer->search_text, needed + 8192);
                if (larger) {
                    viewer->search_text = larger;
                    viewer->search_capacity = needed + 8192;
                }
            }
            if (needed <= viewer->search_capacity) {
                memcpy(viewer->search_text + viewer->search_used, buffer, (size_t) count);
                viewer->search_used = needed;
                continue;
            }
        }
        search_stop(viewer);
        if (count == 0 && viewer->search_used) {
            viewer->search_ready = true;
            search_page(content, 0);
        } else {
            snprintf(viewer->search_notice, sizeof viewer->search_notice,
                     "PDF text unavailable. Search in the system app.");
        }
        return true;
    }
    return false;
}

char *shdi_content_word(const struct shdi_content *content, const char *key)
{
    struct json words = {0};
    if (!content || !key || !json_file(&words, content->root, "etc/default/words.json"))
        return NULL;
    char *word = json_string(&words, 0, key);
    json_free(&words);
    return word;
}
