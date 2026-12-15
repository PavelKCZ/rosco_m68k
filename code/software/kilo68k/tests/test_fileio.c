/* Native tests of the read-only file loading core (fileio.c, stage O1).
 * BSD-2-Clause; see ../LICENSE.
 *
 * The SD TRAP stubs and the fat_io_lib entry points used by fileio.c are
 * mocked here. The mock follows the contracts audited in FIO0
 * (fat_filelib.c): fl_fread returns bytes, -1 at or past the file length,
 * and a short count when a sector read fails.
 * FIO-SAVE I1: fl_lookup follows the L1 model (ASCII case-insensitive match of
 * the stored name; a query whose 1-2 character extension is padded with
 * spaces matches only through the legacy rule, legacy_match = 1). fileio no
 * longer retries with a padded name and never calls fl_is_dir.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sdfat.h>
#include "editor.h"
#include "fileio.h"

/* ---- editor.c dependencies (no terminal in these tests) ---- */
int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }

/* ---- mocked SD TRAP layer ---- */
static int sd_support, sd_init_status, sd_init_calls, sd_read_calls, sd_read_fail_block;
static uint32_t sd_read_blocks[8];

bool SD_check_support(void) { return sd_support; }

SDInitStatus SD_initialize(SDCard *sd) {
    ++sd_init_calls;
    sd->initialized = sd_init_status == SD_INIT_OK;
    return (SDInitStatus)sd_init_status;
}

bool SD_read_block(SDCard *sd, uint32_t block, void *buf) {
    assert(sd && sd->initialized && buf);
    if (sd_read_calls < 8) sd_read_blocks[sd_read_calls] = block;
    ++sd_read_calls;
    memset(buf, (int)(block & 0xFF), 512);
    return (int)block != sd_read_fail_block;
}

/* ---- mocked FAT library ---- */
struct entry {
    const char *name;           /* exact on-volume name, "/A.TX " for a padded SFN */
    const unsigned char *data;
    uint32_t size;              /* directory-entry size */
    uint32_t readable;          /* bytes before fl_fread starts reporting EOF */
    int is_dir;
};
static struct entry volume[4];
static int entries, attached, attach_status, attach_calls, write_callback_null;
static fn_diskio_read attached_read;
static int open_handles, opens, closes, fopen_calls, is_dir_calls;
static char opened_paths[4][300];
static int fail_seek_end, fail_seek_set, fail_tell;
static uint32_t fail_offset;        /* first byte whose sector read fails; 0 = none */
static int fread_calls, max_request;
static int lookup_calls, lookup_error;      /* FIO-SAVE I1: forced fl_lookup failure code */
static uint32_t position;
static struct entry *current;
static int handle_token;

int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) {
    ++attach_calls;
    write_callback_null = wr == NULL;
    attached_read = rd;
    attached = attach_status == FAT_INIT_OK;
    return attach_status;
}

/* FIO-SAVE I1: the L1 name model (see the header comment). */
static int same_name(const char *a, const char *b) {
    while (*a && *b) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        ++a; ++b;
    }
    return *a == 0 && *b == 0;
}
static struct entry *find(const char *path, int *legacy) {
    char tmp[300];
    size_t n = strlen(path), end = n, dot;
    int i;
    *legacy = 0;
    for (i = 0; i < entries; ++i)
        if (same_name(volume[i].name, path)) return &volume[i];
    while (end > 0 && path[end - 1] == ' ') --end;
    if (end == n || end >= sizeof(tmp)) return NULL;
    for (dot = end; dot > 0 && path[dot - 1] != '.' && path[dot - 1] != '/'; --dot) {}
    if (dot == 0 || path[dot - 1] != '.' || n - dot != 3 || end - dot < 1 || end - dot > 2) return NULL;
    memcpy(tmp, path, end);
    tmp[end] = 0;
    for (i = 0; i < entries; ++i)
        if (same_name(volume[i].name, tmp)) { *legacy = 1; return &volume[i]; }
    return NULL;
}

int fl_lookup(const char *path, int policy, struct fl_lookup_result *out) {
    struct entry *e;
    int legacy;
    assert(policy == FL_LOOKUP_LEGACY_READ && path && out);
    ++lookup_calls;
    memset(out, 0, sizeof(*out));
    if (!attached) { lookup_error = FL_ERR_NOT_MOUNTED; return -1; }
    if (lookup_error) return -1;
    e = find(path, &legacy);
    if (!e) { out->kind = FL_LOOKUP_NONE; return 0; }
    out->kind = e->is_dir ? FL_LOOKUP_DIR : FL_LOOKUP_FILE;
    out->size = e->size;
    out->legacy_match = (uint8_t)legacy;
    return 0;
}

int fl_last_error(void) { return lookup_error; }

void *fl_fopen(const char *path, const char *mode) {
    struct entry *e;
    int legacy;
    assert(strcmp(mode, "r") == 0);
    assert(open_handles == 0);
    if (fopen_calls < 4) strcpy(opened_paths[fopen_calls], path);
    ++fopen_calls;
    if (!attached) return NULL;
    e = find(path, &legacy);
    if (e && !e->is_dir) {
        current = e;
        position = 0;
        ++open_handles;
        ++opens;
        return &handle_token;
    }
    return NULL;
}

int fl_is_dir(const char *path) {
    int i;
    ++is_dir_calls;
    for (i = 0; i < entries; ++i)
        if (volume[i].is_dir && strcmp(volume[i].name, path) == 0) return 1;
    return 0;
}

int fl_fclose(void *f) {
    assert(f == &handle_token && open_handles == 1);
    --open_handles;
    ++closes;
    return 0;
}

int fl_fseek(void *f, long offset, int origin) {
    assert(f == &handle_token && offset == 0);
    if (origin == SEEK_END) {
        if (fail_seek_end) return -1;
        position = current->size;
    } else {
        assert(origin == SEEK_SET);
        if (fail_seek_set) return -1;
        position = 0;
    }
    return 0;
}

long fl_ftell(void *f) {
    assert(f == &handle_token);
    return fail_tell ? -1L : (long)position;
}

int fl_fread(void *buffer, int size, int count, void *f) {
    uint32_t n;
    assert(f == &handle_token && size == 1 && count > 0 && buffer);
    ++fread_calls;
    if (count > max_request) max_request = count;
    if (position >= current->size || position >= current->readable) return -1;
    n = (uint32_t)count;
    if (position + n > current->size) n = current->size - position;
    if (fail_offset && position + n > fail_offset) n = fail_offset > position ? fail_offset - position : 0;
    memcpy(buffer, current->data + position, n);
    position += n;
    return (int)n;
}

/* ---- helpers ---- */
static char out[EDITOR_CAPACITY + 16];
static int service_calls, service_fail_at;

static int service(void *context) {
    assert(context == &service_calls);
    ++service_calls;
    return service_fail_at && service_calls == service_fail_at ? -1 : 0;
}

static void reset(void) {
    sd_support = 1;
    sd_init_status = SD_INIT_OK;
    sd_init_calls = sd_read_calls = 0;
    sd_read_fail_block = -1;
    entries = 0;
    attached = 0;
    attach_status = FAT_INIT_OK;
    attach_calls = 0;
    write_callback_null = 0;
    attached_read = NULL;
    open_handles = opens = closes = fopen_calls = is_dir_calls = 0;
    fail_seek_end = fail_seek_set = fail_tell = 0;
    fail_offset = 0;
    fread_calls = max_request = 0;
    lookup_calls = lookup_error = 0;
    service_calls = service_fail_at = 0;
    memset(out, 0x55, sizeof(out));
    fio_unmount();                                      /* O2: no cached mount between cases */
}

static void add(const char *name, const void *data, uint32_t size) {
    assert(entries < 4);
    volume[entries].name = name;
    volume[entries].data = data;
    volume[entries].size = size;
    volume[entries].readable = size;
    volume[entries].is_dir = 0;
    ++entries;
}

static void add_dir(const char *name) {
    add(name, NULL, 0);
    volume[entries - 1].is_dir = 1;
}

/* Mount and read path into out[0..capacity). */
static enum fio_error load(const char *path, uint32_t capacity, struct fio_result *r) {
    assert(fio_mount() == FIO_OK);
    assert(write_callback_null);
    return fio_read_document(path, out, capacity, service, &service_calls, r);
}

static uint32_t crc_of(const char *s, uint32_t n) { return fio_crc32(0, s, n); }

/* Common checks of a successful load against the expected normalised text. */
static void expect_ok(const char *path, const void *raw, uint32_t raw_len,
                      const char *expected, uint32_t expected_len) {
    struct fio_result r;
    assert(load(path, EDITOR_CAPACITY, &r) == FIO_OK);
    assert(r.error == FIO_OK);
    assert(r.raw_size == raw_len && r.raw_read == raw_len);
    assert(r.doc_size == expected_len);
    assert(memcmp(out, expected, expected_len) == 0);
    assert((unsigned char)out[expected_len] == 0x55);   /* nothing written past the text */
    assert(r.raw_crc32 == fio_crc32(0, raw, raw_len));
    assert(r.doc_crc32 == crc_of(expected, expected_len));
    assert(opens == 1 && closes == 1 && open_handles == 0);
    assert(max_request <= (int)FIO_CHUNK_BYTES);
    /* One service after sizing plus one after every chunk. */
    assert(service_calls == 1 + (int)((raw_len + FIO_CHUNK_BYTES - 1U) / FIO_CHUNK_BYTES));
}

static void expect_fail(const char *path, uint32_t capacity, enum fio_error error, struct fio_result *r) {
    assert(load(path, capacity, r) == error);
    assert(r->error == error);
    assert(open_handles == 0 && opens == closes);
    assert(r->raw_crc32 == 0 && r->doc_crc32 == 0 && r->doc_size == 0);
}

static unsigned int checks;
/* The argument only documents the case. */
#define CASE(...) do { reset(); ++checks; } while (0)

static void test_crc(void) {
    CASE(crc);
    assert(fio_crc32(0, "", 0) == 0);
    assert(fio_crc32(0, "a", 1) == 0xE8B7BE43UL);
    assert(fio_crc32(0, "123456789", 9) == 0xCBF43926UL);
    assert(fio_crc32(0, "The quick brown fox jumps over the lazy dog", 43) == 0x414FA339UL);
    /* Incremental use equals one pass. */
    assert(fio_crc32(fio_crc32(0, "12345", 5), "6789", 4) == 0xCBF43926UL);
}

static void test_mount(void) {
    unsigned char buffer[1024];
    CASE(mount ok);
    assert(fio_mount() == FIO_OK);
    assert(sd_init_calls == 1 && attach_calls == 1 && write_callback_null);
    /* The media callback reads consecutive SD blocks into consecutive buffers. */
    assert(attached_read(7, buffer, 2) == 1);
    assert(sd_read_calls == 2 && sd_read_blocks[0] == 7 && sd_read_blocks[1] == 8);
    assert(buffer[0] == 7 && buffer[511] == 7 && buffer[512] == 8 && buffer[1023] == 8);
    sd_read_fail_block = 21;
    assert(attached_read(20, buffer, 3) == 0);          /* stops at the failing block */
    assert(sd_read_calls == 4);

    CASE(no sd support);
    sd_support = 0;
    assert(fio_mount() == FIO_ERR_NO_SD_SUPPORT && sd_init_calls == 0 && attach_calls == 0);

    CASE(sd init failure);
    sd_init_status = SD_INIT_CMD8_FAILED;
    assert(fio_mount() == FIO_ERR_SD_INIT && attach_calls == 0);

    CASE(attach failure);
    attach_status = FAT_INIT_INVALID_SIGNATURE;
    assert(fio_mount() == FIO_ERR_MOUNT && attach_calls == 1 && write_callback_null);
}

static void test_basic(void) {
    static const char crlf[] = "one\r\ntwo\r\n";
    static const char cr[] = "one\rtwo\r";
    static const char mixed[] = "a\nb\r\nc\rd\r\r\ne";
    static const char trailing_cr[] = "end\r";
    static const char no_newline[] = "last line";

    CASE(empty file);
    add("/EMPTY.TXT", "", 0);
    expect_ok("/EMPTY.TXT", "", 0, "", 0);
    assert(fread_calls == 0);                           /* fl_fread would return -1 */

    CASE(single line);
    add("/ONE.TXT", "hello world", 11);
    expect_ok("/ONE.TXT", "hello world", 11, "hello world", 11);

    CASE(lf);
    add("/LF.TXT", "one\ntwo\n", 8);
    expect_ok("/LF.TXT", "one\ntwo\n", 8, "one\ntwo\n", 8);

    CASE(crlf);
    add("/CRLF.TXT", crlf, 10);
    expect_ok("/CRLF.TXT", crlf, 10, "one\ntwo\n", 8);

    CASE(standalone cr);
    add("/CR.TXT", cr, 8);
    expect_ok("/CR.TXT", cr, 8, "one\ntwo\n", 8);

    CASE(mixed);
    add("/MIX.TXT", mixed, sizeof(mixed) - 1U);
    expect_ok("/MIX.TXT", mixed, sizeof(mixed) - 1U, "a\nb\nc\nd\n\ne", 10);

    CASE(trailing cr);
    add("/T.TXT", trailing_cr, 4);
    expect_ok("/T.TXT", trailing_cr, 4, "end\n", 4);

    CASE(no final newline);
    add("/N.TXT", no_newline, 9);
    expect_ok("/N.TXT", no_newline, 9, no_newline, 9);

    CASE(subdirectory and long name);
    add("/DOCS/A LONG FILE NAME.TEXT", "x\n", 2);
    expect_ok("/DOCS/A LONG FILE NAME.TEXT", "x\n", 2, "x\n", 2);
    assert(strcmp(opened_paths[0], "/DOCS/A LONG FILE NAME.TEXT") == 0);
}

static void test_chunk_boundaries(void) {
    static unsigned char raw[1200];
    static char expected[1200];
    uint32_t i, n;

    /* CR as the last byte of chunk 1 and LF as the first byte of chunk 2. */
    CASE(crlf across chunk boundary);
    for (i = 0; i < 1200; ++i) raw[i] = 'a' + (unsigned char)(i % 26);
    raw[511] = '\r'; raw[512] = '\n';
    raw[1023] = '\r'; raw[1024] = 'z';                  /* CR then non-LF across 2nd boundary */
    for (i = 0, n = 0; i < 1200; ++i) {
        if (i == 512) continue;
        expected[n++] = raw[i] == '\r' ? '\n' : (char)raw[i];
    }
    add("/B.TXT", raw, 1200);
    expect_ok("/B.TXT", raw, 1200, expected, n);
    assert(n == 1199 && fread_calls == 3);

    /* Unsupported byte at the first byte of a chunk and at the last one. */
    CASE(bad byte at chunk start);
    for (i = 0; i < 1200; ++i) raw[i] = 'q';
    raw[512] = '\t';
    add("/B.TXT", raw, 1200);
    {
        struct fio_result r;
        expect_fail("/B.TXT", EDITOR_CAPACITY, FIO_ERR_BAD_BYTE, &r);
        assert(r.error_offset == 512 && r.error_byte == '\t' && r.raw_read == 512);
    }
    CASE(bad byte at chunk end);
    raw[512] = 'q'; raw[511] = 0x80;
    add("/B.TXT", raw, 1200);
    {
        struct fio_result r;
        expect_fail("/B.TXT", EDITOR_CAPACITY, FIO_ERR_BAD_BYTE, &r);
        assert(r.error_offset == 511 && r.error_byte == 0x80 && r.raw_read == 0);
    }
}

static void test_bad_bytes(void) {
    static const unsigned char bad[] = { '\t', 0x00, 0x7F, 0x80, 0xFF, 0x01, 0x1B, 0x0C, 0x1F };
    unsigned int i;
    for (i = 0; i < sizeof(bad); ++i) {
        unsigned char raw[6] = { 'o', 'k', '\n', 'x', 0, 'y' };
        struct fio_result r;
        CASE(bad byte);
        raw[4] = bad[i];
        add("/BAD.TXT", raw, 6);
        expect_fail("/BAD.TXT", EDITOR_CAPACITY, FIO_ERR_BAD_BYTE, &r);
        assert(r.error_offset == 4 && r.error_byte == bad[i]);
        assert(r.raw_size == 6);
    }
}

static void test_capacity(void) {
    unsigned char *raw = malloc(2U * EDITOR_CAPACITY + 8U);
    char *expected = malloc(EDITOR_CAPACITY + 8U);
    uint32_t i, n;
    struct fio_result r;
    assert(raw && expected);

    CASE(exactly capacity);
    for (i = 0; i < EDITOR_CAPACITY; ++i) raw[i] = (i % 64U == 63U) ? '\n' : 'A' + (unsigned char)(i % 26U);
    add("/MAX.TXT", raw, EDITOR_CAPACITY);
    expect_ok("/MAX.TXT", raw, EDITOR_CAPACITY, (const char *)raw, EDITOR_CAPACITY);

    CASE(capacity plus one);
    raw[EDITOR_CAPACITY] = 'Z';
    add("/BIG.TXT", raw, EDITOR_CAPACITY + 1U);
    expect_fail("/BIG.TXT", EDITOR_CAPACITY, FIO_ERR_TOO_LARGE, &r);
    assert(r.error_offset == EDITOR_CAPACITY && r.raw_size == EDITOR_CAPACITY + 1U);

    /* "ab\r\n" lines: raw 4/3 of the normalised size. */
    CASE(raw above capacity normalised within);
    for (i = 0, n = 0; i + 4U <= 160000U; i += 4U) {
        raw[i] = 'a'; raw[i + 1] = 'b'; raw[i + 2] = '\r'; raw[i + 3] = '\n';
        expected[n++] = 'a'; expected[n++] = 'b'; expected[n++] = '\n';
    }
    add("/CRLF.TXT", raw, 160000U);
    expect_ok("/CRLF.TXT", raw, 160000U, expected, n);
    assert(n == 120000U);

    /* Exactly 2 * capacity of CRLF pairs normalises to capacity. */
    CASE(all crlf at the raw bound);
    for (i = 0; i < 2U * EDITOR_CAPACITY; i += 2U) { raw[i] = '\r'; raw[i + 1] = '\n'; }
    memset(expected, '\n', EDITOR_CAPACITY);
    add("/NL.TXT", raw, 2U * EDITOR_CAPACITY);
    expect_ok("/NL.TXT", raw, 2U * EDITOR_CAPACITY, expected, EDITOR_CAPACITY);

    CASE(raw bound exceeded without reading);
    raw[2U * EDITOR_CAPACITY] = '\r';
    add("/NL.TXT", raw, 2U * EDITOR_CAPACITY + 1U);
    expect_fail("/NL.TXT", EDITOR_CAPACITY, FIO_ERR_TOO_LARGE, &r);
    assert(fread_calls == 0 && service_calls == 0 && r.error_offset == 2U * EDITOR_CAPACITY + 1U);

    CASE(small capacity);
    add("/S.TXT", "abc", 3);
    expect_fail("/S.TXT", 2, FIO_ERR_TOO_LARGE, &r);
    assert(r.error_offset == 2);
    free(raw);
    free(expected);
}

static void test_errors(void) {
    static unsigned char raw[2000];
    struct fio_result r;
    memset(raw, 'k', sizeof(raw));

    CASE(missing file);
    add("/OTHER.TXT", "x", 1);
    expect_fail("/MISSING.TXT", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    /* FIO-SAVE I1 (delta D-I1-01): classified by fl_lookup, not opened */
    assert(opens == 0 && fopen_calls == 0 && is_dir_calls == 0 && lookup_calls == 1);

    CASE(missing file with short extension is not retried padded);
    /* FIO-SAVE I1 (delta D-I1-02): the padded retry is removed (F-1) */
    expect_fail("/MISSING.TX", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    assert(fopen_calls == 0 && lookup_calls == 1);

    CASE(directory);
    add_dir("/DOCS");
    expect_fail("/DOCS", EDITOR_CAPACITY, FIO_ERR_IS_DIRECTORY, &r);
    assert(fopen_calls == 0 && is_dir_calls == 0);

    CASE(invalid paths);
    {
        static char long_path[FIO_PATH_MAX + 2U];
        memset(long_path, 'a', sizeof(long_path) - 1U);
        long_path[0] = '/';
        long_path[sizeof(long_path) - 1U] = '\0';               /* 256 characters */
        assert(fio_mount() == FIO_OK);
        assert(fio_read_document("", out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        assert(fio_read_document("NOTES.TXT", out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        assert(fio_read_document("/", out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        assert(fio_read_document("/DIR/", out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        assert(fio_read_document("/A\tB", out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        assert(fio_read_document(long_path, out, 10, NULL, NULL, &r) == FIO_ERR_PATH);
        long_path[FIO_PATH_MAX] = '\0';                         /* 255 characters: accepted path */
        assert(fio_read_document(long_path, out, 10, NULL, NULL, &r) == FIO_ERR_NOT_FOUND);
        assert(fio_read_document(NULL, out, 10, NULL, NULL, &r) == FIO_ERR_ARGUMENT);
        assert(fio_read_document("/X", NULL, 10, NULL, NULL, &r) == FIO_ERR_ARGUMENT);
        assert(fio_read_document("/X", out, 0, NULL, NULL, &r) == FIO_ERR_ARGUMENT);
        assert(fio_read_document("/X", out, 10, NULL, NULL, NULL) == FIO_ERR_ARGUMENT);
        assert(opens == closes);
    }

    CASE(not mounted);
    add("/A.TXT", "x", 1);
    attach_status = FAT_INIT_MEDIA_ACCESS_ERROR;
    assert(fio_mount() == FIO_ERR_MOUNT);
    assert(fio_read_document("/A.TXT", out, 10, NULL, NULL, &r) == FIO_ERR_NOT_FOUND);

    CASE(size failures);
    add("/A.TXT", raw, 100);
    fail_seek_end = 1;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SIZE, &r);
    CASE(tell failure);
    add("/A.TXT", raw, 100);
    fail_tell = 1;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SIZE, &r);
    CASE(rewind failure);
    add("/A.TXT", raw, 100);
    fail_seek_set = 1;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SIZE, &r);
    assert(fread_calls == 0);

    CASE(read failure on first chunk);
    add("/A.TXT", raw, 2000);
    fail_offset = 1;                                    /* short count 1 instead of 512 */
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SHORT_READ, &r);
    assert(r.raw_read == 0 && r.raw_size == 2000);

    CASE(read failure after partial progress, zero count);
    add("/A.TXT", raw, 2000);
    fail_offset = 1024;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SHORT_READ, &r);
    assert(r.raw_read == 1024 && fread_calls == 3);

    CASE(read failure after partial progress, short count);
    add("/A.TXT", raw, 2000);
    fail_offset = 1500;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_SHORT_READ, &r);
    assert(r.raw_read == 1024);

    CASE(premature eof);
    add("/A.TXT", raw, 2000);
    volume[0].readable = 1536;                          /* EOF reported before the entry size */
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_PREMATURE_EOF, &r);
    assert(r.raw_read == 1536);

    CASE(premature eof at start);
    add("/A.TXT", raw, 2000);
    volume[0].readable = 0;
    expect_fail("/A.TXT", EDITOR_CAPACITY, FIO_ERR_PREMATURE_EOF, &r);
    assert(r.raw_read == 0);
}

/* FIO-SAVE I1 (delta D-I1-03): short extensions after L1. An SFN-only entry
 * matches its display form directly; a typed padded name matches only
 * through the legacy rule; nothing is ever retried with a changed name. */
static void test_short_extension(void) {
    struct fio_result r;
    CASE(sfn-only short extension opens directly);
    add("/NOTE.TX", "pad\n", 4);
    expect_ok("/NOTE.TX", "pad\n", 4, "pad\n", 4);
    assert(fopen_calls == 1 && strcmp(opened_paths[0], "/NOTE.TX") == 0);

    CASE(case-insensitive display match);
    add("/A.C", "c", 1);
    assert(load("/a.c", EDITOR_CAPACITY, &r) == FIO_OK && r.padded_name == 0 && fopen_calls == 1);

    CASE(typed padded name uses the legacy rule);
    add("/A.C", "c", 1);
    assert(load("/A.C  ", EDITOR_CAPACITY, &r) == FIO_OK && r.padded_name == 1);
    assert(lookup_calls == 1 && fopen_calls == 1 && strcmp(opened_paths[0], "/A.C  ") == 0);

    CASE(missing names are never retried);
    expect_fail("/NOTE.TXT", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    assert(fopen_calls == 0 && lookup_calls == 1);
    reset();
    expect_fail("/README", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    assert(fopen_calls == 0 && lookup_calls == 1);
    reset();
    expect_fail("/V1.0/README", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    assert(fopen_calls == 0);
    reset();
    expect_fail("/.ab", EDITOR_CAPACITY, FIO_ERR_NOT_FOUND, &r);
    assert(fopen_calls == 0);
}

/* FIO-SAVE I1: fl_lookup error mapping; ambiguity fails closed (OD-L1-2). */
static void test_lookup_errors(void) {
    static const struct { int code; enum fio_error error; int keeps; } map[] = {
        {FL_ERR_AMBIGUOUS, FIO_ERR_AMBIGUOUS, 1},
        {FL_ERR_NOT_DIR, FIO_ERR_NOT_DIR, 1},
        {FL_ERR_READ, FIO_ERR_READ, 0},
        {FL_ERR_CHAIN, FIO_ERR_READ, 0},
        {FL_ERR_BUSY, FIO_ERR_BUSY, 0},
        {FL_ERR_ARG, FIO_ERR_PATH, 1},
        {FL_ERR_NOT_FOUND, FIO_ERR_NOT_FOUND, 0},
    };
    struct fio_result r;
    unsigned int i;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        CASE(lookup error mapping);
        add("/FOO.C", "x", 1);
        lookup_error = 0;
        assert(fio_mount() == FIO_OK);
        lookup_error = map[i].code;
        assert(fio_read_document("/FOO.C", out, EDITOR_CAPACITY, NULL, NULL, &r) == map[i].error);
        assert(fopen_calls == 0 && lookup_calls == 1);     /* no retry, no open */
    }
    CASE(open document keeps or drops the mount per lookup result);
    for (i = 0; i < sizeof(map) / sizeof(map[0]); ++i) {
        static char doc[EDITOR_CAPACITY];
        struct editor d;
        reset();
        add("/FOO.C", "x", 1);
        assert(editor_init(&d, doc, EDITOR_CAPACITY) == 0 && editor_load(&d, "keep", 4) == 0);
        lookup_error = 0;
        assert(fio_mount() == FIO_OK);
        lookup_error = map[i].code;
        assert(fio_open_document(&d, "/FOO.C", NULL, NULL, &r) == map[i].error);
        assert(fio_mounted() == map[i].keeps);
        assert(editor_length(&d) == 4 && editor_check(&d) == 0);      /* document untouched */
    }
}

/* FIO-SAVE I1: raw line-ending counts and classification (S1-R2 §11.3). */
static void test_eol_counts(void) {
    static unsigned char big[1100];
    static const struct { const char *raw; uint32_t lf, crlf, cr; enum doc_eol eol; } c[] = {
        {"", 0, 0, 0, DOC_EOL_NONE},
        {"abc", 0, 0, 0, DOC_EOL_NONE},
        {"a\nb\n", 2, 0, 0, DOC_EOL_LF},
        {"a\r\nb\r\n", 0, 2, 0, DOC_EOL_CRLF},
        {"a\rb\r", 0, 0, 2, DOC_EOL_CR},
        {"a\rb", 0, 0, 1, DOC_EOL_CR},
        {"end\r", 0, 0, 1, DOC_EOL_CR},
        {"\r\r\n", 0, 1, 1, DOC_EOL_MIXED},
        {"a\nb\r\nc", 1, 1, 0, DOC_EOL_MIXED},
        {"a\nb\rc", 1, 0, 1, DOC_EOL_MIXED},
        {"a\r\nb\rc\n", 1, 1, 1, DOC_EOL_MIXED},
    };
    struct fio_result r;
    unsigned int i, split;
    for (i = 0; i < sizeof(c) / sizeof(c[0]); ++i) {
        CASE(eol counts);
        add("/E.TXT", c[i].raw, (uint32_t)strlen(c[i].raw));
        assert(load("/E.TXT", EDITOR_CAPACITY, &r) == FIO_OK);
        assert(r.lf_count == c[i].lf && r.crlf_count == c[i].crlf && r.cr_count == c[i].cr);
        assert(r.eol == c[i].eol);
    }
    /* CR LF split across the 512-byte chunk boundary, and CR as the last byte
     * of a chunk followed by a non-LF byte. */
    for (split = 510; split <= 513; ++split) {
        CASE(eol counts across chunk boundary);
        memset(big, 'x', sizeof(big));
        big[split - 1] = '\r';
        big[split] = '\n';
        add("/B.TXT", big, sizeof(big));
        assert(load("/B.TXT", EDITOR_CAPACITY, &r) == FIO_OK);
        assert(r.crlf_count == 1 && r.lf_count == 0 && r.cr_count == 0 && r.eol == DOC_EOL_CRLF);
        reset();
        memset(big, 'x', sizeof(big));
        big[split - 1] = '\r';
        add("/B.TXT", big, sizeof(big));
        assert(load("/B.TXT", EDITOR_CAPACITY, &r) == FIO_OK);
        assert(r.cr_count == 1 && r.crlf_count == 0 && r.eol == DOC_EOL_CR);
    }
}

static void test_service(void) {
    static unsigned char raw[1500];
    struct fio_result r;
    memset(raw, 's', sizeof(raw));

    CASE(service failure before first read);
    add("/S.TXT", raw, 1500);
    service_fail_at = 1;
    expect_fail("/S.TXT", EDITOR_CAPACITY, FIO_ERR_SERVICE, &r);
    assert(fread_calls == 0);

    CASE(service failure between chunks);
    add("/S.TXT", raw, 1500);
    service_fail_at = 3;
    expect_fail("/S.TXT", EDITOR_CAPACITY, FIO_ERR_SERVICE, &r);
    assert(fread_calls == 2 && r.raw_read == 1024);

    CASE(no service callback);
    add("/S.TXT", raw, 1500);
    assert(fio_mount() == FIO_OK);
    assert(fio_read_document("/S.TXT", out, EDITOR_CAPACITY, NULL, NULL, &r) == FIO_OK);
    assert(r.doc_size == 1500 && service_calls == 0 && closes == 1);
}

/* ---- fio_open_document: transactional replacement of the editor text ---- */
static char storage[EDITOR_CAPACITY];
static char snapshot_text[EDITOR_CAPACITY];

static void editor_fixture(struct editor *e) {
    static const char text[] = "first line\nsecond line\nthird";
    assert(editor_init(e, storage, EDITOR_CAPACITY) == 0);
    assert(editor_load(e, text, sizeof(text) - 1U) == 0);
    assert(editor_goto(e, 1, 4) == 0);
    assert(editor_key(e, 'X') == 1);                    /* moves the gap into the text */
    assert(editor_check(e) == 0);
}

static void expect_editor_unchanged(const struct editor *e, const struct editor *before, uint32_t length) {
    uint32_t i;
    assert(memcmp(e, before, sizeof(*e)) == 0);
    for (i = 0; i < length; ++i) {
        char c;
        assert(editor_read(e, i, &c, 1) == 1 && c == snapshot_text[i]);
    }
    assert(editor_check(e) == 0);
}

static void test_open_document(void) {
    struct editor e, before;
    struct fio_result r;
    uint32_t length, i;
    static const char crlf[] = "new\r\ntext\r\n";
    static unsigned char tab[3] = { 'a', '\t', 'b' };

    CASE(open replaces the document);
    editor_fixture(&e);
    add("/NEW.TXT", crlf, 11);
    assert(fio_open_document(&e, "/NEW.TXT", service, &service_calls, &r) == FIO_OK);
    assert(r.doc_size == 9 && editor_length(&e) == 9 && e.line_count == 3);
    assert(e.cy == 0 && e.cx == 0 && e.rowoff == 0 && e.coloff == 0);
    assert(e.line_length == 3 && editor_check(&e) == 0);
    for (i = 0; i < 9; ++i) {
        char c;
        assert(editor_read(&e, i, &c, 1) == 1 && c == "new\ntext\n"[i]);
    }
    assert(r.doc_crc32 == fio_crc32(0, "new\ntext\n", 9));
    assert(service_calls == 3);                         /* mount, sizing, one chunk */

    CASE(open of an empty file gives an empty document);
    editor_fixture(&e);
    add("/E.TXT", "", 0);
    assert(fio_open_document(&e, "/E.TXT", NULL, NULL, &r) == FIO_OK);
    assert(editor_length(&e) == 0 && e.line_count == 1 && editor_check(&e) == 0);

    /* Every failure leaves the text, cursor, viewport and diagnostic untouched. */
    for (i = 0; i < 9; ++i) {
        enum fio_error expected;
        CASE(failure preserves document);
        editor_fixture(&e);
        length = editor_length(&e);
        assert(editor_read(&e, 0, snapshot_text, length) == length);
        before = e;
        add("/T.TXT", tab, 3);
        add("/OK.TXT", "fine", 4);
        switch (i) {
        case 0: sd_support = 0; expected = FIO_ERR_NO_SD_SUPPORT; break;
        case 1: sd_init_status = SD_INIT_IDLE_FAILED; expected = FIO_ERR_SD_INIT; break;
        case 2: attach_status = FAT_INIT_WRONG_FILESYS_TYPE; expected = FIO_ERR_MOUNT; break;
        case 3: expected = FIO_ERR_BAD_BYTE; break;
        case 4: fail_offset = 2; expected = FIO_ERR_SHORT_READ; break;
        case 5: volume[1].readable = 0; expected = FIO_ERR_PREMATURE_EOF; break;
        case 6: service_fail_at = 1; expected = FIO_ERR_SERVICE; break;
        case 7: service_fail_at = 2; expected = FIO_ERR_SERVICE; break;
        default: expected = FIO_ERR_NOT_FOUND; break;
        }
        assert(fio_open_document(&e, i == 3 ? "/T.TXT" : i == 8 ? "/NONE.TXT" : "/OK.TXT",
                                 service, &service_calls, &r) == expected);
        assert(r.error == expected && open_handles == 0 && opens == closes);
        expect_editor_unchanged(&e, &before, length);
    }

    CASE(wrong editor capacity is rejected);
    assert(editor_init(&e, storage, 100) == 0);
    before = e;
    assert(fio_open_document(&e, "/OK.TXT", NULL, NULL, &r) == FIO_ERR_ARGUMENT);
    assert(memcmp(&e, &before, sizeof(e)) == 0 && sd_init_calls == 0);
    assert(fio_open_document(NULL, "/OK.TXT", NULL, NULL, &r) == FIO_ERR_ARGUMENT);
    assert(fio_open_document(&e, "/OK.TXT", NULL, NULL, NULL) == FIO_ERR_ARGUMENT);
}

/* O2: cached mount lifecycle of fio_open_document. */
static void test_mount_cache(void) {
    static char doc[EDITOR_CAPACITY];
    static unsigned char tab[2] = { 'a', '\t' };
    struct editor e;
    struct fio_result r;
    CASE(mount is cached across successful opens);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "one\n", 4);
    add("/B.TXT", "two", 3);
    add("/T.TXT", tab, 2);
    assert(!fio_mounted());
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK && fio_mounted());
    assert(fio_open_document(&e, "/B.TXT", NULL, NULL, &r) == FIO_OK);
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK);
    assert(sd_init_calls == 1 && attach_calls == 1 && opens == 3 && closes == 3);
    /* Content errors keep the mount. */
    assert(fio_open_document(&e, "/T.TXT", NULL, NULL, &r) == FIO_ERR_BAD_BYTE && fio_mounted());
    assert(fio_open_document(&e, "C.TXT", NULL, NULL, &r) == FIO_ERR_PATH && fio_mounted());
    assert(sd_init_calls == 1);
    /* A missing file may be a media problem: the next open remounts. */
    assert(fio_open_document(&e, "/NONE.TXT", NULL, NULL, &r) == FIO_ERR_NOT_FOUND && !fio_mounted());
    assert(fio_open_document(&e, "/B.TXT", NULL, NULL, &r) == FIO_OK);
    assert(sd_init_calls == 2 && attach_calls == 2 && open_handles == 0);

    CASE(retry after a read failure remounts);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "abcdef", 6);
    fail_offset = 3;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_ERR_SHORT_READ && !fio_mounted());
    fail_offset = 0;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK && editor_length(&e) == 6);
    assert(sd_init_calls == 2 && opens == closes && opens == 2);

    CASE(retry after premature eof remounts);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "abcdef", 6);
    volume[0].readable = 0;                             /* EOF reported at the first read */
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_ERR_PREMATURE_EOF && !fio_mounted());
    volume[0].readable = 6;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK && sd_init_calls == 2);

    CASE(retry after sd init and attach failures);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "x", 1);
    sd_init_status = SD_INIT_ACMD41_FAILED;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_ERR_SD_INIT && !fio_mounted());
    sd_init_status = SD_INIT_OK;
    attach_status = FAT_INIT_INVALID_SIGNATURE;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_ERR_MOUNT && !fio_mounted());
    assert(fopen_calls == 0);                           /* never reads without a mount */
    attach_status = FAT_INIT_OK;
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK && fio_mounted());
    assert(sd_init_calls == 3 && attach_calls == 2 && write_callback_null);

    CASE(service failure after mount drops the mount);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "x", 1);
    service_fail_at = 1;
    assert(fio_open_document(&e, "/A.TXT", service, &service_calls, &r) == FIO_ERR_SERVICE && !fio_mounted());
    service_fail_at = 0;
    assert(fio_open_document(&e, "/A.TXT", service, &service_calls, &r) == FIO_OK && sd_init_calls == 2);

    CASE(explicit unmount);
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    add("/A.TXT", "x", 1);
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK);
    fio_unmount();
    assert(!fio_mounted());
    assert(fio_open_document(&e, "/A.TXT", NULL, NULL, &r) == FIO_OK && sd_init_calls == 2);
}

static void test_error_text(void) {
    int i;
    CASE(error text);
    for (i = FIO_OK; i <= FIO_ERR_EDITOR; ++i) {
        const char *s = fio_error_text((enum fio_error)i);
        assert(s && strlen(s) > 0 && strlen(s) <= 24);
    }
    assert(strcmp(fio_error_text(FIO_ERR_NOT_FOUND), "CANNOT OPEN FILE") == 0);
}

int main(void) {
    test_crc();
    test_mount();
    test_basic();
    test_chunk_boundaries();
    test_bad_bytes();
    test_capacity();
    test_errors();
    test_short_extension();
    test_lookup_errors();
    test_eol_counts();
    test_service();
    test_open_document();
    test_mount_cache();
    test_error_text();
    printf("fileio tests passed: %u cases\n", checks);
    return 0;
}
