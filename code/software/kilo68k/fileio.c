/* Kilo68k read-only SD/FAT document loading (M3 Open, stage O1).
 * BSD-2-Clause; see LICENSE.
 *
 * Contracts of the linked fat_io_lib (code/software/libs/src/sdfat, audited
 * in FIO0) that this module relies on:
 * - fl_attach_media(read, NULL) mounts without any media write path, and
 *   fl_fopen then removes all create/write/append flags.
 * - fl_fread(buf, 1, n, f) returns the number of bytes read, -1 when the
 *   position is already at or past the file length (also for an empty file),
 *   and a short count (possibly 0) when a sector read fails. There is no
 *   error flag, so completeness is checked against the size from the
 *   directory entry.
 * - SFN-only entries whose extension has fewer than three characters only
 *   match a name padded with spaces to three extension characters; the SD
 *   menu retries with such a name, and so does this module.
 */
#include <stddef.h>
#include <sdfat.h>
#include "fileio.h"

static char staging[EDITOR_CAPACITY];
static unsigned char chunk[FIO_CHUNK_BYTES];
static char path_buffer[FIO_PATH_MAX + 3U];
static SDCard card;
static uint32_t crc_table[256];
static int crc_ready;
/* O2 addition: cached read-only mount (see fio_open_document). */
static int mounted;

static void crc_init(void) {
    uint32_t i, j, c;
    for (i = 0; i < 256U; ++i) {
        c = i;
        for (j = 0; j < 8U; ++j) c = (c & 1U) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
    crc_ready = 1;
}

uint32_t fio_crc32(uint32_t crc, const void *data, uint32_t length) {
    const unsigned char *p = data;
    if (!crc_ready) crc_init();
    crc = ~crc;
    while (length--) crc = crc_table[(crc ^ *p++) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

/* Read-only media callback; SD_FAT_initialize's callbacks are static and
 * always include a write callback, so the mount is done here instead. */
static int media_read(uint32 sector, uint8 *buffer, uint32 sector_count) {
    uint32 i;
    for (i = 0; i < sector_count; ++i) {
        if (!SD_read_block(&card, sector + i, buffer)) return 0;
        buffer += FAT_SECTOR_SIZE;
    }
    return 1;
}

/* fl_attach_media re-runs fatfs_init, which invalidates the directory
 * sector buffer and every FAT buffer, so a remount never reuses state of an
 * earlier mount. fileio never keeps a file open between calls. */
enum fio_error fio_mount(void) {
    mounted = 0;
    if (!SD_check_support()) return FIO_ERR_NO_SD_SUPPORT;
    if (SD_initialize(&card) != SD_INIT_OK) return FIO_ERR_SD_INIT;
    if (fl_attach_media(media_read, NULL) != FAT_INIT_OK) return FIO_ERR_MOUNT;
    mounted = 1;
    return FIO_OK;
}

void fio_unmount(void) { mounted = 0; }

int fio_mounted(void) { return mounted; }

/* Errors that may stem from the medium or the transport invalidate the
 * cached mount; content errors keep it. */
static int keeps_mount(enum fio_error error) {
    return error == FIO_OK || error == FIO_ERR_PATH || error == FIO_ERR_IS_DIRECTORY ||
           error == FIO_ERR_TOO_LARGE || error == FIO_ERR_BAD_BYTE || error == FIO_ERR_EDITOR;
}

static void clear_result(struct fio_result *r) {
    r->error = FIO_OK;
    r->raw_size = r->raw_read = r->doc_size = 0;
    r->raw_crc32 = r->doc_crc32 = 0;
    r->error_offset = 0;
    r->error_byte = 0;
    r->padded_name = 0;
}

static enum fio_error fail(struct fio_result *r, enum fio_error error) {
    r->error = error;
    return error;
}

/* Copy and validate an absolute path into path_buffer; returns its length
 * or 0 if the path is not acceptable. */
static uint32_t copy_path(const char *path) {
    uint32_t n = 0;
    if (path[0] != '/') return 0;
    while (path[n]) {
        unsigned char c = (unsigned char)path[n];
        if (n == FIO_PATH_MAX || c < 0x20U || c > 0x7EU) return 0;
        path_buffer[n] = (char)c;
        ++n;
    }
    if (path_buffer[n - 1U] == '/') return 0;
    path_buffer[n] = '\0';
    return n;
}

/* Pad an extension of one or two characters to three with spaces, as the
 * SD menu does; returns 1 if the name was changed. */
static int pad_extension(uint32_t length) {
    uint32_t dot = length, i;
    for (i = length; i > 0; --i) {
        char c = path_buffer[i - 1U];
        if (c == '/') break;
        if (c == '.') { dot = i - 1U; break; }
    }
    if (dot == length || dot == 0 || path_buffer[dot - 1U] == '/') return 0;
    i = length - dot - 1U;
    if (i < 1U || i > 2U) return 0;
    while (i++ < 3U) path_buffer[length++] = ' ';
    path_buffer[length] = '\0';
    return 1;
}

static void *open_file(uint32_t length, struct fio_result *r, enum fio_error *error) {
    void *file = fl_fopen(path_buffer, "r");
    if (file) return file;
    if (fl_is_dir(path_buffer)) { *error = FIO_ERR_IS_DIRECTORY; return NULL; }
    if (pad_extension(length)) {
        file = fl_fopen(path_buffer, "r");
        if (file) { r->padded_name = 1; return file; }
    }
    *error = FIO_ERR_NOT_FOUND;
    return NULL;
}

enum fio_error fio_read_document(const char *path, char *buffer, uint32_t capacity,
                                 fio_service_fn service, void *context,
                                 struct fio_result *r) {
    enum fio_error error = FIO_OK;
    uint32_t length, remaining, out = 0, offset = 0, raw_crc = 0;
    int pending_cr = 0;
    long size;
    void *file;

    if (!r) return FIO_ERR_ARGUMENT;
    clear_result(r);
    if (!path || !buffer || !capacity) return fail(r, FIO_ERR_ARGUMENT);
    length = copy_path(path);
    if (!length) return fail(r, FIO_ERR_PATH);

    file = open_file(length, r, &error);
    if (!file) return fail(r, error);

    if (fl_fseek(file, 0, SEEK_END) != 0 || (size = fl_ftell(file)) < 0 ||
        fl_fseek(file, 0, SEEK_SET) != 0) {
        error = FIO_ERR_SIZE;
        goto close;
    }
    r->raw_size = (uint32_t)size;
    /* Every normalised byte consumes at most two raw bytes (CR LF), so a
     * file larger than twice the capacity can never fit. */
    if (r->raw_size / 2U + (r->raw_size & 1U) > capacity) {
        r->error_offset = r->raw_size;
        error = FIO_ERR_TOO_LARGE;
        goto close;
    }
    if (service && service(context) < 0) { error = FIO_ERR_SERVICE; goto close; }

    for (remaining = r->raw_size; remaining; ) {
        uint32_t want = remaining < FIO_CHUNK_BYTES ? remaining : FIO_CHUNK_BYTES, i;
        int n = fl_fread(chunk, 1, (int)want, file);
        if (n < 0) { error = FIO_ERR_PREMATURE_EOF; goto close; }
        if ((uint32_t)n != want) { error = FIO_ERR_SHORT_READ; goto close; }
        raw_crc = fio_crc32(raw_crc, chunk, want);
        for (i = 0; i < want; ++i, ++offset) {
            unsigned char c = chunk[i];
            if (pending_cr) {
                pending_cr = 0;
                if (c == '\n') continue;    /* second half of CR LF */
            }
            if (c == '\r') { pending_cr = 1; c = '\n'; }
            else if (c != '\n' && (c < 0x20U || c > 0x7EU)) {
                r->error_offset = offset;
                r->error_byte = c;
                error = FIO_ERR_BAD_BYTE;
                goto close;
            }
            if (out == capacity) {
                r->error_offset = offset;
                error = FIO_ERR_TOO_LARGE;
                goto close;
            }
            buffer[out++] = (char)c;
        }
        remaining -= want;
        r->raw_read += want;
        if (service && service(context) < 0) { error = FIO_ERR_SERVICE; goto close; }
    }
    r->doc_size = out;
    r->raw_crc32 = raw_crc;
    r->doc_crc32 = fio_crc32(0, buffer, out);

close:
    fl_fclose(file);
    return fail(r, error);
}

enum fio_error fio_open_document(struct editor *e, const char *path,
                                 fio_service_fn service, void *context,
                                 struct fio_result *r) {
    enum fio_error error;
    if (!r) return FIO_ERR_ARGUMENT;
    clear_result(r);
    if (!e || !path) return fail(r, FIO_ERR_ARGUMENT);
    if (e->capacity != EDITOR_CAPACITY) return fail(r, FIO_ERR_ARGUMENT);
    if (!mounted) {
        error = fio_mount();
        if (error != FIO_OK) return fail(r, error);
        if (service && service(context) < 0) { mounted = 0; return fail(r, FIO_ERR_SERVICE); }
    }
    error = fio_read_document(path, staging, EDITOR_CAPACITY, service, context, r);
    if (!keeps_mount(error)) mounted = 0;
    if (error != FIO_OK) return error;
    /* Validation above uses the same byte set as editor_load, which leaves
     * the document untouched if it rejects the text. */
    if (editor_load(e, staging, r->doc_size) < 0) return fail(r, FIO_ERR_EDITOR);
    return FIO_OK;
}

/* O2: texts claim no more than the library can establish (fl_fopen NULL
 * can mean a missing file, a bad directory or a media error). */
const char *fio_error_text(enum fio_error error) {
    switch (error) {
    case FIO_OK: return "OK";
    case FIO_ERR_ARGUMENT: return "INTERNAL ERROR";
    case FIO_ERR_PATH: return "INVALID PATH";
    case FIO_ERR_NO_SD_SUPPORT: return "NO SD SUPPORT";
    case FIO_ERR_SD_INIT: return "SD INIT FAILED";
    case FIO_ERR_MOUNT: return "FAT MOUNT FAILED";
    case FIO_ERR_NOT_FOUND: return "CANNOT OPEN FILE";
    case FIO_ERR_IS_DIRECTORY: return "IS A DIRECTORY";
    case FIO_ERR_SIZE: return "SIZE ERROR";
    case FIO_ERR_TOO_LARGE: return "FILE TOO LARGE";
    case FIO_ERR_BAD_BYTE: return "UNSUPPORTED BYTE";
    case FIO_ERR_SHORT_READ: return "READ ERROR";
    case FIO_ERR_PREMATURE_EOF: return "UNEXPECTED EOF";
    case FIO_ERR_SERVICE: return "SERIAL ERROR";
    case FIO_ERR_EDITOR: return "INTERNAL ERROR";
    }
    return "UNKNOWN ERROR";
}
