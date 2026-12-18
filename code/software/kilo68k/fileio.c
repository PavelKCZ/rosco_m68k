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
 * - FIO-SAVE I1 (OD-R1-3): the path is classified with fl_lookup using the
 *   read-only LEGACY_READ policy before it is opened. With the L1 library an
 *   SFN-only entry such as FOO.C matches "/FOO.C" through its display form,
 *   so the former padded-name retry is removed: it could bypass the
 *   fail-closed ambiguity rule (OD-L1-2, S1-R2 finding F-1).
 */
#include <stddef.h>
#include <sdfat.h>
#include "fileio.h"
#include "perf.h"

static char staging[EDITOR_CAPACITY];
static unsigned char chunk[FIO_CHUNK_BYTES];
static char path_buffer[FIO_PATH_MAX + 1U];
typedef char fio_path_max_matches_docid[(FIO_PATH_MAX == DOC_NAME_MAX) ? 1 : -1];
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
    PERF_ADD(crc_bytes, length);
    crc = ~crc;
    while (length--) crc = crc_table[(crc ^ *p++) & 0xFFU] ^ (crc >> 8);
    return ~crc;
}

/* Read-only media callback; SD_FAT_initialize's callbacks are static and
 * always include a write callback, so the mount is done here instead. */
SDCard *fio_card(void) { return &card; }

int fio_media_read(uint32 sector, uint8 *buffer, uint32 sector_count) {
    uint32 i;
    for (i = 0; i < sector_count; ++i) {
        PERF_INC(rd_lib);
        if (!PERF_SD_READ(SD_read_block(&card, sector + i, buffer))) return 0;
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
    if (PERF_SD_INIT(SD_initialize(&card)) != SD_INIT_OK) return FIO_ERR_SD_INIT;
    if (PERF_ATTACH(fl_attach_media(fio_media_read, NULL)) != FAT_INIT_OK) return FIO_ERR_MOUNT;
    mounted = 1;
    return FIO_OK;
}

void fio_unmount(void) { mounted = 0; }

int fio_mounted(void) { return mounted; }

/* Errors that may stem from the medium or the transport invalidate the
 * cached mount; content errors keep it. */
static int keeps_mount(enum fio_error error) {
    return error == FIO_OK || error == FIO_ERR_PATH || error == FIO_ERR_IS_DIRECTORY ||
           error == FIO_ERR_TOO_LARGE || error == FIO_ERR_BAD_BYTE || error == FIO_ERR_EDITOR ||
           error == FIO_ERR_AMBIGUOUS || error == FIO_ERR_NOT_DIR;
}

static void clear_result(struct fio_result *r) {
    unsigned int n;
    r->error = FIO_OK;
    r->raw_size = r->raw_read = r->doc_size = 0;
    r->raw_crc32 = r->doc_crc32 = 0;
    r->error_offset = 0;
    r->error_byte = 0;
    r->padded_name = 0;
    r->lf_count = r->crlf_count = r->cr_count = 0;
    r->eol = DOC_EOL_NONE;
    r->start_cluster = 0;
    r->attr = 0;
    for (n = 0; n < 11U; ++n) r->sfn[n] = 0;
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

/* FIO-SAVE I1: classify with fl_lookup (LEGACY_READ, never writes), then
 * open read-only. No retry with a modified name. */
static void *open_file(struct fio_result *r, enum fio_error *error) {
    struct fl_lookup_result lk;
    void *file;
    unsigned int n;
    PERF_PHASE(PP_O_LOOKUP);
    if (fl_lookup(path_buffer, FL_LOOKUP_LEGACY_READ, &lk) != 0) {
        switch (fl_last_error()) {
        case FL_ERR_AMBIGUOUS: *error = FIO_ERR_AMBIGUOUS; break;
        case FL_ERR_NOT_DIR: *error = FIO_ERR_NOT_DIR; break;
        case FL_ERR_READ: case FL_ERR_CHAIN: *error = FIO_ERR_READ; break;
        case FL_ERR_BUSY: *error = FIO_ERR_BUSY; break;
        case FL_ERR_ARG: *error = FIO_ERR_PATH; break;
        default: *error = FIO_ERR_NOT_FOUND; break;
        }
        return NULL;
    }
    if (lk.kind == FL_LOOKUP_DIR) { *error = FIO_ERR_IS_DIRECTORY; return NULL; }
    if (lk.kind != FL_LOOKUP_FILE) { *error = FIO_ERR_NOT_FOUND; return NULL; }
    r->padded_name = (uint8_t)(lk.legacy_match || lk.legacy_parent);
    r->start_cluster = lk.start_cluster;
    r->attr = lk.attr;
    for (n = 0; n < 11U; ++n) r->sfn[n] = lk.sfn[n];
    PERF_PHASE(PP_O_FOPEN);
    file = fl_fopen(path_buffer, "r");
    if (!file) *error = FIO_ERR_NOT_FOUND;
    return file;
}

void fio_disk_identity(const struct fio_result *r, struct doc_disk *d) {
    unsigned int i;
    d->valid = (uint8_t)(r && r->error == FIO_OK && r->raw_read == r->raw_size);
    d->attr = d->valid ? r->attr : 0;
    d->legacy = d->valid ? r->padded_name : 0;
    for (i = 0; i < 11U; ++i) d->sfn[i] = d->valid ? r->sfn[i] : 0;
    d->size = d->valid ? r->raw_size : 0;
    d->crc32 = d->valid ? r->raw_crc32 : 0;
    d->start_cluster = d->valid ? r->start_cluster : 0;
}

enum fio_error fio_read_document(const char *path, char *buffer, uint32_t capacity,
                                 fio_service_fn service, void *context,
                                 struct fio_result *r) {
    enum fio_error error = FIO_OK;
    uint32_t length, remaining, out = 0, offset = 0, raw_crc = 0;
    uint32_t lf = 0, crlf = 0, cr = 0;
    int pending_cr = 0;
    long size;
    void *file;

    if (!r) return FIO_ERR_ARGUMENT;
    clear_result(r);
    if (!path || !buffer || !capacity) return fail(r, FIO_ERR_ARGUMENT);
    length = copy_path(path);
    if (!length) return fail(r, FIO_ERR_PATH);

    file = open_file(r, &error);
    if (!file) return fail(r, error);
    PERF_PHASE(PP_O_READ);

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
    if (service && PERF_SVC(service(context)) < 0) { error = FIO_ERR_SERVICE; goto close; }

    for (remaining = r->raw_size; remaining; ) {
        uint32_t want = remaining < FIO_CHUNK_BYTES ? remaining : FIO_CHUNK_BYTES, i;
        int n = fl_fread(chunk, 1, (int)want, file);
        int read_err = fl_last_error();       /* captured at once (FIO-SAVE R1 RV-I1I4-05) */
        if (n < 0) { error = FIO_ERR_PREMATURE_EOF; goto close; }
        /* a full count with a non-OK error state is inconsistent: a read error */
        if ((uint32_t)n != want || read_err != FL_OK) { error = FIO_ERR_SHORT_READ; goto close; }
        PERF_ADD(open_bytes, want);
        raw_crc = fio_crc32(raw_crc, chunk, want);
        for (i = 0; i < want; ++i, ++offset) {
            unsigned char c = chunk[i];
            if (pending_cr) {
                pending_cr = 0;
                if (c == '\n') { ++crlf; continue; }   /* second half of CR LF */
                ++cr;                                  /* the previous CR was lone */
            }
            if (c == '\r') { pending_cr = 1; c = '\n'; }
            else if (c == '\n') ++lf;
            else if (c < 0x20U || c > 0x7EU) {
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
        if (service && PERF_SVC(service(context)) < 0) { error = FIO_ERR_SERVICE; goto close; }
    }
    if (pending_cr) ++cr;                      /* trailing lone CR */
    r->lf_count = lf;
    r->crlf_count = crlf;
    r->cr_count = cr;
    r->eol = docid_classify(lf, crlf, cr);
    r->doc_size = out;
    r->raw_crc32 = raw_crc;
    r->doc_crc32 = fio_crc32(0, buffer, out);

close:
    PERF_PHASE(PP_O_CLOSE);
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
        PERF_PHASE(PP_O_MOUNT);
        error = fio_mount();
        if (error != FIO_OK) return fail(r, error);
        if (service && PERF_SVC(service(context)) < 0) { mounted = 0; return fail(r, FIO_ERR_SERVICE); }
    }
    error = fio_read_document(path, staging, EDITOR_CAPACITY, service, context, r);
    if (!keeps_mount(error)) mounted = 0;
    if (error != FIO_OK) return error;
    /* Validation above uses the same byte set as editor_load, which leaves
     * the document untouched if it rejects the text. */
    PERF_PHASE(PP_O_LOAD);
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
    case FIO_ERR_AMBIGUOUS: return "AMBIGUOUS NAME";
    case FIO_ERR_NOT_DIR: return "NOT A DIRECTORY";
    case FIO_ERR_READ: return "READ ERROR";
    case FIO_ERR_BUSY: return "CARD BUSY";
    }
    return "UNKNOWN ERROR";
}
