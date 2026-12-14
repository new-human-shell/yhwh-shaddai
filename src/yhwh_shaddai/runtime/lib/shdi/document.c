#define _XOPEN_SOURCE 700
#include "document.h"

#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#define DOCUMENT_LIMIT (8u * 1024 * 1024)

static char *transcode(const char *text, size_t length, const char *from,
                       const char *to, size_t *converted)
{
    iconv_t codec = iconv_open(to, from);
    if (codec == (iconv_t)-1) return NULL;
    size_t room = length * 4 + 1;
    char *result = malloc(room), *output = result;
    if (!result) {
        iconv_close(codec);
        return NULL;
    }
    char *input = (char *)text;
    size_t status = iconv(codec, &input, &length, &output, &room);
    int error = errno;
    iconv_close(codec);
    if (status == (size_t)-1) {
        free(result);
        errno = error;
        return NULL;
    }
    *output = '\0';
    *converted = (size_t)(output - result);
    return result;
}

static const struct {
    const char *charset;
    const char *bom;
    size_t length;
} formats[] = {
    [UTF8] = {"UTF-8", "", 0},
    [UTF8_BOM] = {"UTF-8", "\xef\xbb\xbf", 3},
    [UTF16_LE] = {"UTF-16LE", "\xff\xfe", 2},
    [UTF16_BE] = {"UTF-16BE", "\xfe\xff", 2},
    [UTF32_LE] = {"UTF-32LE", "\xff\xfe\0\0", 4},
    [UTF32_BE] = {"UTF-32BE", "\0\0\xfe\xff", 4},
};

static void detect_encoding(Document *document)
{
    // Check the longest byte-order marks first because UTF-16LE and UTF-32LE overlap.
    for (DocumentEncoding encoding = UTF32_BE; encoding > UTF8; --encoding) {
        size_t length = formats[encoding].length;
        if (document->length >= length && !memcmp(document->text, formats[encoding].bom, length)) {
            document->encoding = encoding;
            document->bom_length = length;
            return;
        }
    }
    size_t pairs = document->length / 2;
    if (pairs > 100) pairs = 100;
    size_t even_zeros = 0, odd_zeros = 0;
    for (size_t pair = 0; pair < pairs; ++pair) {
        even_zeros += document->text[2 * pair] == '\0';
        odd_zeros += document->text[2 * pair + 1] == '\0';
    }
    if (pairs < 2) return;
    if (!even_zeros && odd_zeros * 5 >= pairs * 4) document->encoding = UTF16_LE;
    if (!odd_zeros && even_zeros * 5 >= pairs * 4) document->encoding = UTF16_BE;
}

static bool decode(Document *document)
{
    char *text = document->text;
    size_t length = document->length;
    detect_encoding(document);
    size_t bom = document->bom_length;
    const char *from = formats[document->encoding].charset;
    char *decoded = transcode(text + bom, length - bom, from, "UTF-8", &length);
    if (!decoded) {
        if (errno == EINVAL) errno = EILSEQ;
        return false;
    }
    bool binary = length >= 5 && !memcmp(decoded, "%PDF-", 5);
    for (size_t i = 0; !binary && i < length; ++i) {
        unsigned char c = (unsigned char)decoded[i];
        unsigned char next = (unsigned char)decoded[i + 1];
        binary = (c < 32 && (c < 9 || c == 11 || c > 13)) || c == 127 ||
                 (c == 0xc2 && next >= 0x80 && next <= 0x9f);
    }
    if (binary) {
        free(decoded);
        errno = EILSEQ;
        return false;
    }
    free(text);
    document->text = decoded;
    document->length = length;
    document->capacity = length + 1;
    return true;
}

void document_close(Document *document)
{
    free(document->path);
    free(document->text);
    free(document->undo_text);
    *document = (Document){0};
}

bool document_open(Document *document, const char *path, bool create)
{
    Document next = { .path = strdup(path), .view = LIVE_PREVIEW };
    if (!next.path)
        return false;
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        if (create && errno == ENOENT && (next.text = calloc(1, 1))) {
            next.capacity = 1;
            document_close(document);
            *document = next;
            return true;
        }
        free(next.path);
        return false;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        int error = errno;
        close(fd);
        free(next.path);
        errno = error;
        return false;
    }
    if (fstat(fileno(file), &next.version) || !S_ISREG(next.version.st_mode)) {
        errno = EINVAL;
        goto fail;
    }
    if ((uintmax_t)next.version.st_size > DOCUMENT_LIMIT) {
        errno = EFBIG;
        goto fail;
    }
    next.capacity = (size_t)next.version.st_size + 1;
    next.text = malloc(next.capacity);
    if (!next.text)
        goto fail;
    next.length = fread(next.text, 1, next.capacity - 1, file);
    if (ferror(file))
        goto fail;
    if (!decode(&next))
        goto fail;
    next.exists = true;
    fclose(file);
    document_close(document);
    *document = next;
    return true;

fail:
    {
        int error = errno;
        fclose(file);
        document_close(&next);
        errno = error;
        return false;
    }
}

static bool unchanged(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

static bool write_bytes(int fd, const char *bytes, size_t length)
{
    for (size_t written = 0; written < length;) {
        ssize_t n = write(fd, bytes + written, length - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        written += (size_t)n;
    }
    return true;
}

static bool write_text(int fd, const Document *document)
{
    DocumentEncoding encoding = document->encoding;
    if (!write_bytes(fd, formats[encoding].bom, document->bom_length)) return false;
    if (encoding == UTF8 || encoding == UTF8_BOM)
        return write_bytes(fd, document->text, document->length);
    size_t length;
    char *body = transcode(document->text, document->length, "UTF-8", formats[encoding].charset, &length);
    if (!body) return false;
    bool okay = write_bytes(fd, body, length);
    int error = errno;
    free(body);
    errno = error;
    return okay;
}

bool document_save(Document *document, const char *path, bool force)
{
    if (!document->text || !path) {
        errno = EINVAL;
        return false;
    }
    bool same = !strcmp(path, document->path);
    struct stat current;
    bool exists = stat(path, &current) == 0;
    if ((!exists && errno != ENOENT) || (exists && !S_ISREG(current.st_mode))) {
        if (exists) errno = EINVAL;
        return false;
    }
    if (!force && ((same && document->exists && (!exists || !unchanged(&current, &document->version))) ||
                   (exists && (!same || !document->exists)))) {
        errno = EEXIST;
        return false;
    }
    char *target = exists ? realpath(path, NULL) : strdup(path);
    char *new_path = strdup(path);
    if (!target || !new_path) {
        free(target);
        free(new_path);
        return false;
    }
    size_t name_length = strlen(target) + sizeof ".shdi.XXXXXX";
    char *temp = malloc(name_length);
    if (!temp) {
        free(target);
        free(new_path);
        return false;
    }
    snprintf(temp, name_length, "%s.shdi.XXXXXX", target);
    int fd = mkstemp(temp);
    bool okay = fd >= 0;
    int error = errno;
    struct stat version;
    if (okay) {
        if (exists && fchmod(fd, current.st_mode & 0777) < 0)
            okay = false;
        if (okay && (!write_text(fd, document) || fsync(fd) || fstat(fd, &version)))
            okay = false;
        error = errno;
        if (close(fd) && okay) {
            error = errno;
            okay = false;
        }
        if (okay && !force) {
            struct stat latest;
            bool present = stat(path, &latest) == 0;
            if (present != exists || (present && !unchanged(&current, &latest))) {
                error = EEXIST;
                okay = false;
            }
        }
        if (okay && (exists || force ? rename(temp, target) : link(temp, target))) {
            error = errno;
            okay = false;
        }
        unlink(temp);
    }
    if (okay) {
        free(document->path);
        document->path = new_path;
        document->version = version;
        document->modified = false;
        if (document->undo_text)
            document->undo_modified = strcmp(document->undo_text, document->text) != 0;
        document->exists = true;
    } else {
        free(new_path);
    }
    free(temp);
    free(target);
    if (!okay) errno = error;
    return okay;
}

static bool reserve(Document *document, size_t required)
{
    if (required <= document->capacity)
        return true;
    size_t capacity = document->capacity ? document->capacity * 2 : 64;
    if (capacity < required)
        capacity = required;
    char *text = realloc(document->text, capacity);
    if (!text)
        return false;
    document->text = text;
    document->capacity = capacity;
    return true;
}

static void snapshot(Document *document)
{
    free(document->undo_text);
    document->undo_text = NULL;
    document->redo_available = false;
    /* Keep a single undo step, with no full-document copy on large edits. */
    if (document->length > 65536)
        return;
    char *copy = strdup(document->text);
    if (!copy)
        return;
    document->undo_text = copy;
    document->undo_length = document->length;
    document->undo_cursor = document->cursor;
    document->undo_modified = document->modified;
}

bool document_insert(Document *document, const char *text, size_t n)
{
    if (!document->text || !n || n > DOCUMENT_LIMIT - document->length ||
        !reserve(document, document->length + n + 1))
        return false;
    snapshot(document);
    memmove(document->text + document->cursor + n, document->text + document->cursor,
            document->length - document->cursor + 1);
    memcpy(document->text + document->cursor, text, n);
    document->length += n;
    document->cursor += n;
    document->modified = true;
    ++document->revision;
    return true;
}

static size_t next_character(const Document *document, size_t pos)
{
    if (pos < document->length)
        do { pos++; } while (pos < document->length && ((unsigned char)document->text[pos] & 0xc0) == 0x80);
    return pos;
}

static size_t previous_character(const Document *document, size_t pos)
{
    if (pos)
        do { pos--; } while (pos && ((unsigned char)document->text[pos] & 0xc0) == 0x80);
    return pos;
}

bool document_erase(Document *document, size_t start, size_t end)
{
    if (!document->text || start >= end || end > document->length)
        return false;
    snapshot(document);
    memmove(document->text + start, document->text + end, document->length - end + 1);
    document->length -= end - start;
    document->cursor = start;
    document->modified = true;
    ++document->revision;
    return true;
}

bool document_delete(Document *document, bool backward)
{
    if (!document->text) return false;
    size_t start = backward ? previous_character(document, document->cursor) : document->cursor;
    size_t end = backward ? document->cursor : next_character(document, document->cursor);
    return document_erase(document, start, end);
}

static bool swap_edit(Document *document, bool redo)
{
    if (!document->undo_text || document->redo_available != redo)
        return false;
    char *text = document->text;
    size_t length = document->length, cursor = document->cursor;
    bool modified = document->modified;
    document->text = document->undo_text;
    document->length = document->undo_length;
    document->capacity = document->length + 1;
    document->cursor = document->undo_cursor;
    document->modified = document->undo_modified;
    document->undo_text = text;
    document->undo_length = length;
    document->undo_cursor = cursor;
    document->undo_modified = modified;
    document->redo_available = !redo;
    ++document->revision;
    return true;
}

bool document_undo(Document *document) { return swap_edit(document, false); }
bool document_redo(Document *document) { return swap_edit(document, true); }

size_t document_line(const Document *document, size_t line)
{
    size_t offset = 0;
    while (line && offset < document->length)
        if (document->text[offset++] == '\n') line--;
    return offset;
}

size_t document_line_length(const Document *document, size_t offset)
{
    size_t n = 0;
    while (offset + n < document->length && document->text[offset + n] != '\n') n++;
    return n;
}

static size_t glyph(const char *text, size_t length, size_t col, size_t *width)
{
    if (*text == '\t') {
        *width = 4 - col % 4;
        return 1;
    }
    mbstate_t state = {0};
    wchar_t code;
    size_t n = mbrtowc(&code, text, length, &state);
    if (n == (size_t)-1 || n == (size_t)-2 || !n) {
        *width = 1;
        return 1;
    }
    int cols = wcwidth(code);
    *width = cols < 0 ? 1 : (size_t)cols;
    return n;
}

size_t document_width(const char *text, size_t length)
{
    size_t offset = 0, col = 0;
    while (offset < length) {
        size_t width;
        offset += glyph(text + offset, length - offset, col, &width);
        col += width;
    }
    return col;
}

size_t document_offset(const char *text, size_t length, size_t col)
{
    size_t offset = 0, columns = 0;
    while (offset < length) {
        size_t width;
        size_t n = glyph(text + offset, length - offset, columns, &width);
        if (columns + width > col)
            break;
        columns += width;
        offset += n;
    }
    return offset;
}

void document_position(const Document *document, size_t *line, size_t *col)
{
    size_t start = 0;
    *line = 0;
    for (size_t i = 0; i < document->cursor; i++) {
        if (document->text[i] == '\n') {
            (*line)++;
            start = i + 1;
        }
    }
    *col = document_width(document->text + start, document->cursor - start);
}

void document_move(Document *document, const char *direction, int lines)
{
    if (!document->text)
        return;
    size_t cursor = document->cursor;
    if (!strcmp(direction, "left"))
        document->cursor = previous_character(document, cursor);
    else if (!strcmp(direction, "right"))
        document->cursor = next_character(document, cursor);
    else {
        size_t line, col;
        document_position(document, &line, &col);
        if (!strcmp(direction, "up") || !strcmp(direction, "pageup"))
            line = line >= (size_t)lines ? line - (size_t)lines : 0;
        else if (!strcmp(direction, "down") || !strcmp(direction, "pagedown"))
            line += (size_t)lines;
        size_t offset = document_line(document, line);
        size_t length = document_line_length(document, offset);
        if (!strcmp(direction, "home"))
            document->cursor = offset;
        else if (!strcmp(direction, "end"))
            document->cursor = offset + length;
        else if (offset < document->length || (offset && document->text[offset - 1] == '\n'))
            document->cursor = offset + document_offset(document->text + offset, length, col);
    }
}
