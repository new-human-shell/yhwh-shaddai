#ifndef SHDI_DOCUMENT_H
#define SHDI_DOCUMENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

typedef enum { SOURCE, LIVE_PREVIEW, READING } DocumentView;
typedef enum { UTF8, UTF8_BOM, UTF16_LE, UTF16_BE, UTF32_LE, UTF32_BE } DocumentEncoding;

typedef struct {
    char *path, *text, *undo_text;
    size_t length, capacity, cursor, top, left, undo_length, undo_cursor;
    uint64_t revision;
    struct stat version;
    bool exists, modified, undo_modified, redo_available;
    DocumentView view;
    DocumentEncoding encoding;
    size_t bom_length;
} Document;

bool document_open(Document *, const char *, bool create);
void document_close(Document *);
bool document_save(Document *, const char *, bool force);
bool document_insert(Document *, const char *, size_t);
bool document_delete(Document *, bool backward);
bool document_erase(Document *, size_t start, size_t end);
bool document_undo(Document *);
bool document_redo(Document *);
void document_move(Document *, const char *, int);
size_t document_line(const Document *, size_t);
size_t document_line_length(const Document *, size_t);
size_t document_width(const char *, size_t);
size_t document_offset(const char *, size_t, size_t);
void document_position(const Document *, size_t *, size_t *);

#endif
