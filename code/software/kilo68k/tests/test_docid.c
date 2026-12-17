/* FIO-SAVE I1 host tests: document identity, line-ending model, streaming
 * serializer and the Open round trip (S1-R2 §11, tests H-EOL, H-SER, H-RT,
 * H-DOC). BSD-2-Clause; see ../LICENSE.
 *
 * Links the real editor.c, docid.c and fileio.c. The FAT layer is a minimal
 * in-memory mock: one file whose bytes are the serializer output, so the
 * round trip runs through the production Open normaliser.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sdfat.h>
#include "editor.h"
#include "docid.h"
#include "fileio.h"
#include "terminal.h"

int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }

/* ---- in-memory single-file FAT mock for fio_read_document ---- */
static unsigned char file_data[DOC_SERIALIZED_MAX + 16];
static uint32_t file_size, file_pos;
/* Stage 3C: directory metadata returned by the lookup mock */
static uint32_t file_cluster = 77;
static uint8_t file_attr = 0x20;
static const uint8_t file_sfn[11] = { 'R', ' ', ' ', ' ', ' ', ' ', ' ', ' ', 'T', 'X', 'T' };
static int handle;
bool SD_check_support(void) { return true; }
SDInitStatus SD_initialize(SDCard *sd) { sd->initialized = true; return SD_INIT_OK; }
bool SD_read_block(SDCard *sd, uint32_t block, void *buf) { (void)sd; (void)block; (void)buf; return false; }
int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) { (void)rd; assert(!wr); return FAT_INIT_OK; }
int fl_lookup(const char *path, int policy, struct fl_lookup_result *out) {
    (void)path; (void)policy;
    memset(out, 0, sizeof(*out));
    out->kind = FL_LOOKUP_FILE;
    out->size = file_size;
    out->start_cluster = file_size ? file_cluster : 0;
    out->attr = file_attr;
    memcpy(out->sfn, file_sfn, 11);
    return 0;
}
int fl_last_error(void) { return FL_OK; }
void *fl_fopen(const char *path, const char *mode) { (void)path; (void)mode; file_pos = 0; return &handle; }
int fl_fclose(void *f) { assert(f == &handle); return 0; }
int fl_fseek(void *f, long offset, int origin) {
    (void)f; (void)offset;
    file_pos = origin == SEEK_END ? file_size : 0;
    return 0;
}
long fl_ftell(void *f) { (void)f; return (long)file_pos; }
int fl_fread(void *buffer, int size, int count, void *f) {
    uint32_t n = (uint32_t)(size * count);
    (void)f;
    if (file_pos >= file_size) return -1;
    if (n > file_size - file_pos) n = file_size - file_pos;
    memcpy(buffer, file_data + file_pos, n);
    file_pos += n;
    return (int)n;
}

static unsigned int checks;
#define CHECK(c) do { assert(c); ++checks; } while (0)

static char store[EDITOR_CAPACITY];
static char staging[EDITOR_CAPACITY];
static struct editor e;
static unsigned char chunk[512];

/* Build a document from text and place the gap at logical offset gap. */
static void build(const char *text, uint32_t n, uint32_t gap) {
    uint32_t i;
    assert(editor_init(&e, store, EDITOR_CAPACITY) == 0);
    assert(editor_load(&e, text, n) == 0);
    /* Move the gap with editing primitives: insert and delete one byte at gap. */
    if (gap < n) {
        uint32_t line = 0, col = 0;
        for (i = 0; i < gap; ++i) {
            if (text[i] == '\n') { ++line; col = 0; } else ++col;
        }
        assert(editor_goto(&e, line, col) == 0);
        assert(editor_key(&e, 'Q') == 1);
        assert(editor_key(&e, KEY_BACKSPACE) == 1);
    } else if (n) {
        uint32_t line = 0, col = 0;
        for (i = 0; i < n; ++i) {
            if (text[i] == '\n') { ++line; col = 0; } else ++col;
        }
        assert(editor_goto(&e, line, col) == 0);
        assert(editor_key(&e, 'Q') == 1);
        assert(editor_key(&e, KEY_BACKSPACE) == 1);
    }
    assert(editor_check(&e) == 0 && editor_length(&e) == n);
}

/* Reference serialization of text. */
static uint32_t reference(const char *text, uint32_t n, enum doc_eol eol, unsigned char *out) {
    uint32_t i, k = 0;
    for (i = 0; i < n; ++i) {
        if (text[i] != '\n') out[k++] = (unsigned char)text[i];
        else if (eol == DOC_EOL_CR) out[k++] = '\r';
        else if (eol == DOC_EOL_CRLF) { out[k++] = '\r'; out[k++] = '\n'; }
        else out[k++] = '\n';
    }
    return k;
}

static unsigned char ref_out[DOC_SERIALIZED_MAX];
static unsigned char ser_out[DOC_SERIALIZED_MAX];

/* Serialize with the given chunk size and compare with the reference. */
static void serialize_check(const char *text, uint32_t n, enum doc_eol eol, uint32_t step) {
    struct docser s;
    uint32_t total = 0, got, expect = reference(text, n, eol, ref_out);
    CHECK(docser_length(&e, eol) == expect);
    docser_init(&s, &e, eol);
    while ((got = docser_next(&s, chunk, step)) != 0) {
        assert(got <= step && total + got <= expect);
        memcpy(ser_out + total, chunk, got);
        total += got;
    }
    CHECK(total == expect && memcmp(ser_out, ref_out, expect) == 0);
    CHECK(docser_next(&s, chunk, 1) == 0);           /* stays exhausted */
}

static void test_classify(void) {
    CHECK(docid_classify(0, 0, 0) == DOC_EOL_NONE);
    CHECK(docid_classify(3, 0, 0) == DOC_EOL_LF);
    CHECK(docid_classify(0, 1, 0) == DOC_EOL_CRLF);
    CHECK(docid_classify(0, 0, 9) == DOC_EOL_CR);
    CHECK(docid_classify(1, 1, 0) == DOC_EOL_MIXED);
    CHECK(docid_classify(1, 0, 1) == DOC_EOL_MIXED);
    CHECK(docid_classify(0, 1, 1) == DOC_EOL_MIXED);
    CHECK(docid_classify(1, 1, 1) == DOC_EOL_MIXED);
    CHECK(docid_save_format(DOC_EOL_NONE) == DOC_EOL_LF);
    CHECK(docid_save_format(DOC_EOL_CR) == DOC_EOL_CR);
    CHECK(docid_save_format(DOC_EOL_MIXED) == DOC_EOL_MIXED);
    CHECK(strcmp(docid_eol_text(DOC_EOL_CRLF), "CRLF") == 0);
}

static void test_serializer(void) {
    static const char *texts[] = {
        "", "a", "\n", "\n\n", "ab\ncd", "ab\ncd\n", "\nab", "x\n\ny\n\n", "line one\nline two\nend",
    };
    static const enum doc_eol eols[] = {DOC_EOL_LF, DOC_EOL_CRLF, DOC_EOL_CR};
    static const uint32_t steps[] = {1, 2, 3, 7, 512};
    unsigned int t, g, k, st;
    for (t = 0; t < sizeof(texts) / sizeof(texts[0]); ++t) {
        uint32_t n = (uint32_t)strlen(texts[t]);
        for (g = 0; g <= n; ++g) {                   /* every gap position */
            build(texts[t], n, g);
            for (k = 0; k < 3; ++k)
                for (st = 0; st < sizeof(steps) / sizeof(steps[0]); ++st)
                    serialize_check(texts[t], n, eols[k], steps[st]);
        }
    }
    /* CRLF straddling every chunk boundary: LF at offset 511 of the output. */
    {
        static char text[2000];
        uint32_t i;
        memset(text, 'a', sizeof(text));
        for (i = 0; i < 4; ++i) text[300 + i * 400] = '\n';
        text[511] = '\n';
        build(text, sizeof(text), 700);
        serialize_check(text, sizeof(text), DOC_EOL_CRLF, 512);
        serialize_check(text, sizeof(text), DOC_EOL_CRLF, 511);
    }
    /* No final newline is ever added. */
    build("abc", 3, 1);
    CHECK(docser_length(&e, DOC_EOL_CRLF) == 3);
    build("abc\n", 4, 0);
    CHECK(docser_length(&e, DOC_EOL_CRLF) == 5);
}

static void test_maximum(void) {
    static char text[EDITOR_CAPACITY];
    /* A full document of LF bytes saved as CRLF: the 262144-byte maximum. */
    memset(text, '\n', sizeof(text));
    assert(editor_init(&e, store, EDITOR_CAPACITY) == 0);
    assert(editor_load(&e, text, EDITOR_CAPACITY) == 0);
    CHECK(editor_lf_count(&e) == EDITOR_CAPACITY);
    CHECK(docser_length(&e, DOC_EOL_CRLF) == DOC_SERIALIZED_MAX);
    CHECK(DOC_SERIALIZED_MAX == 262144UL);
    serialize_check(text, EDITOR_CAPACITY, DOC_EOL_CRLF, 512);
    serialize_check(text, EDITOR_CAPACITY, DOC_EOL_CR, 512);
    /* Full printable document: no LF. */
    memset(text, 'z', sizeof(text));
    assert(editor_load(&e, text, EDITOR_CAPACITY) == 0);
    CHECK(docser_length(&e, DOC_EOL_CRLF) == EDITOR_CAPACITY);
    serialize_check(text, EDITOR_CAPACITY, DOC_EOL_CRLF, 512);
}

static void test_spans_and_clean(void) {
    const char *d[2];
    uint32_t l[2];
    build("hello\nworld", 11, 3);
    editor_spans(&e, d, l);
    CHECK(l[0] + l[1] == 11 && memcmp(d[0], "hel", l[0]) == 0 && memcmp(d[1], "lo\nworld", l[1]) == 0);
    CHECK(editor_lf_count(&e) == 1);
    {
        struct editor snapshot = e;
        CHECK(e.dirty == 1);
        editor_mark_clean(&e);
        snapshot.dirty = 0;
        CHECK(memcmp(&snapshot, &e, sizeof(e)) == 0);   /* only dirty changed */
    }
}

static void test_identity(void) {
    const struct docid *d;
    build("ab", 2, 2);
    docid_reset(&e);
    d = docid_get();
    CHECK(d->name[0] == 0 && d->eol == DOC_EOL_LF && d->origin == DOC_NEW);
    CHECK(e.doc && e.doc->origin == EDITOR_ORIGIN_NEW && e.doc->name[0] == 0);
    CHECK(!docid_saved_and_clean(&e));
    docid_commit_open(&e, "/A.TXT", DOC_EOL_CRLF, NULL);
    CHECK(strcmp(d->name, "/A.TXT") == 0 && d->eol == DOC_EOL_CRLF && d->origin == DOC_OPENED);
    CHECK(e.doc->origin == EDITOR_ORIGIN_OPENED && strcmp(e.doc->name, "/A.TXT") == 0);
    /* Save commit: dirty cleared, SAVED, eol as used. */
    e.dirty = 1;
    docid_commit_save(&e, "/B.TXT", DOC_EOL_CRLF, NULL);
    CHECK(strcmp(d->name, "/B.TXT") == 0 && d->origin == DOC_SAVED && !e.dirty);
    CHECK(docid_saved_and_clean(&e));
    e.dirty = 1;                                     /* edited after the save */
    CHECK(!docid_saved_and_clean(&e) && d->origin == DOC_SAVED);
    /* NONE rule: stays NONE when no LF was written, else the used format. */
    build("abc", 3, 3);
    docid_reset(&e);
    docid_commit_open(&e, "/N.TXT", DOC_EOL_NONE, NULL);
    docid_commit_save(&e, "/N2.TXT", DOC_EOL_LF, NULL);
    CHECK(docid_get()->eol == DOC_EOL_NONE);
    build("a\nb", 3, 3);
    docid_reset(&e);
    docid_commit_open(&e, "/N.TXT", DOC_EOL_NONE, NULL);
    docid_commit_save(&e, "/N3.TXT", DOC_EOL_LF, NULL);
    CHECK(docid_get()->eol == DOC_EOL_LF);
    /* MIXED confirmed: saved as LF. */
    docid_commit_open(&e, "/M.TXT", DOC_EOL_MIXED, NULL);
    docid_commit_save(&e, "/M2.TXT", DOC_EOL_LF, NULL);
    CHECK(docid_get()->eol == DOC_EOL_LF);
    /* Names longer than DOC_NAME_MAX are bounded (callers never pass them). */
    {
        static char longname[400];
        memset(longname, 'n', sizeof(longname) - 1);
        longname[0] = '/';
        docid_commit_open(&e, longname, DOC_EOL_LF, NULL);
        CHECK(strlen(docid_get()->name) == DOC_NAME_MAX);
    }
    docid_set_writes_blocked(1);
    CHECK(e.doc->writes_blocked == 1);
    docid_reset(&e);
    CHECK(e.doc->writes_blocked == 0);
}

/* Uniform files survive Open -> serialize byte for byte (H-RT). */
static void roundtrip(const char *raw, uint32_t n, enum doc_eol expect_eol) {
    struct fio_result r;
    struct docser s;
    uint32_t total = 0, got;
    memcpy(file_data, raw, n);
    file_size = n;
    assert(fio_mount() == FIO_OK);
    CHECK(fio_read_document("/R.TXT", staging, EDITOR_CAPACITY, NULL, NULL, &r) == FIO_OK);
    CHECK(r.eol == expect_eol);
    assert(editor_init(&e, store, EDITOR_CAPACITY) == 0 && editor_load(&e, staging, r.doc_size) == 0);
    docser_init(&s, &e, docid_save_format(r.eol));
    while ((got = docser_next(&s, ser_out + total, 512)) != 0) total += got;
    CHECK(total == n && memcmp(ser_out, raw, n) == 0);
    CHECK(docser_length(&e, docid_save_format(r.eol)) == n);
}

static void test_roundtrip(void) {
    static char big[DOC_SERIALIZED_MAX];
    uint32_t i;
    roundtrip("", 0, DOC_EOL_NONE);
    roundtrip("abc", 3, DOC_EOL_NONE);
    roundtrip("a\nb\n", 4, DOC_EOL_LF);
    roundtrip("a\r\nb\r\n", 6, DOC_EOL_CRLF);
    roundtrip("a\rb\r", 4, DOC_EOL_CR);
    roundtrip("no final\r\nnewline", 17, DOC_EOL_CRLF);
    /* The largest uniform CRLF file: 131072 lines of CR LF. */
    for (i = 0; i < DOC_SERIALIZED_MAX; i += 2) { big[i] = '\r'; big[i + 1] = '\n'; }
    roundtrip(big, DOC_SERIALIZED_MAX, DOC_EOL_CRLF);
    /* Mixed files are not reproducible (confirmed conversion to LF instead). */
    {
        struct fio_result r;
        memcpy(file_data, "a\nb\r\n", 5);
        file_size = 5;
        assert(fio_mount() == FIO_OK);
        CHECK(fio_read_document("/R.TXT", staging, EDITOR_CAPACITY, NULL, NULL, &r) == FIO_OK);
        CHECK(r.eol == DOC_EOL_MIXED && docid_save_format(r.eol) == DOC_EOL_MIXED);
    }
}

/* ---------------- Stage 3C: on-disk identity ---------------- */
static int disk_equal(const struct doc_disk *a, const struct doc_disk *b) {
    return a->valid == b->valid && a->attr == b->attr && a->legacy == b->legacy &&
           memcmp(a->sfn, b->sfn, 11) == 0 && a->size == b->size && a->crc32 == b->crc32 &&
           a->start_cluster == b->start_cluster;
}

/* Read raw bytes through the real fileio path; return the baseline. */
static struct fio_result last;
static void read_identity(const char *raw, uint32_t n, struct doc_disk *d) {
    memcpy(file_data, raw, n);
    file_size = n;
    assert(fio_mount() == FIO_OK);
    CHECK(fio_read_document("/R.TXT", staging, EDITOR_CAPACITY, NULL, NULL, &last) == FIO_OK);
    fio_disk_identity(&last, d);
}

static void test_disk_identity(void) {
    struct doc_disk lf, crlf, cr, mixed, empty, other, now;
    const struct docid *d = docid_get();
    static char big[DOC_SERIALIZED_MAX];
    uint32_t i;

    /* new document: no baseline; NULL commits give none */
    build("ab", 2, 2);
    docid_reset(&e);
    CHECK(!d->disk.valid && docid_disk_compare(&d->disk, NULL, 1) == DOC_DISK_NO_BASELINE);
    docid_commit_open(&e, "/X.TXT", DOC_EOL_LF, NULL);
    CHECK(!d->disk.valid);

    /* raw versus normalised: equal documents, different raw files */
    read_identity("a\nb\n", 4, &lf);
    CHECK(lf.valid && lf.size == 4 && lf.crc32 == fio_crc32(0, "a\nb\n", 4));
    CHECK(lf.start_cluster == 77 && lf.attr == 0x20 && memcmp(lf.sfn, file_sfn, 11) == 0 && !lf.legacy);
    CHECK(last.doc_crc32 == fio_crc32(0, "a\nb\n", 4));
    read_identity("a\r\nb\r\n", 6, &crlf);
    CHECK(crlf.size == 6 && crlf.crc32 == fio_crc32(0, "a\r\nb\r\n", 6));
    CHECK(last.doc_crc32 == fio_crc32(0, "a\nb\n", 4) && crlf.crc32 != last.doc_crc32);   /* raw != doc */
    read_identity("a\rb\r", 4, &cr);
    CHECK(cr.size == 4 && cr.crc32 != lf.crc32 && docid_disk_compare(&lf, &cr, 1) == DOC_DISK_CRC_CHANGED);
    read_identity("a\nb\r\n", 5, &mixed);
    CHECK(mixed.valid && mixed.crc32 == fio_crc32(0, "a\nb\r\n", 5) && last.eol == DOC_EOL_MIXED);
    read_identity("", 0, &empty);
    CHECK(empty.valid && empty.size == 0 && empty.start_cluster == 0 && empty.crc32 == 0);
    /* maximum: the largest raw file (131072 CR LF pairs) */
    for (i = 0; i < DOC_SERIALIZED_MAX; i += 2) { big[i] = '\r'; big[i + 1] = '\n'; }
    read_identity(big, DOC_SERIALIZED_MAX, &other);
    CHECK(other.valid && other.size == DOC_SERIALIZED_MAX && other.crc32 == fio_crc32(0, big, DOC_SERIALIZED_MAX));
    /* a failed read gives no baseline */
    memcpy(file_data, "a\tb", 3);
    file_size = 3;
    CHECK(fio_read_document("/R.TXT", staging, EDITOR_CAPACITY, NULL, NULL, &last) == FIO_ERR_BAD_BYTE);
    fio_disk_identity(&last, &now);
    CHECK(!now.valid && docid_disk_compare(&lf, &now, 1) == DOC_DISK_UNAVAILABLE);
    fio_disk_identity(NULL, &now);
    CHECK(!now.valid);

    /* lifecycle: Open commits, editing keeps, Save As replaces, NULL clears */
    build("a\nb", 3, 3);
    docid_reset(&e);
    docid_commit_open(&e, "/R.TXT", DOC_EOL_CRLF, &crlf);
    CHECK(disk_equal(&d->disk, &crlf));
    CHECK(editor_key(&e, 'z') == 1 && editor_key(&e, KEY_ENTER) == 1 && editor_key(&e, KEY_BACKSPACE) == 1 &&
          editor_key(&e, KEY_BACKSPACE) == 1 && e.dirty);
    CHECK(disk_equal(&d->disk, &crlf) && d->origin == DOC_OPENED);
    docid_commit_open(&e, "/R2.TXT", DOC_EOL_LF, &lf);           /* another Open replaces */
    CHECK(disk_equal(&d->disk, &lf));
    docid_commit_save(&e, "/S.TXT", DOC_EOL_LF, &mixed);         /* any verified record */
    CHECK(disk_equal(&d->disk, &mixed) && d->origin == DOC_SAVED && !e.dirty);
    {
        struct doc_disk bad = lf;
        bad.valid = 0;
        docid_commit_save(&e, "/S2.TXT", DOC_EOL_LF, &bad);      /* invalid record: none kept */
        CHECK(!d->disk.valid);
    }
    docid_commit_open(&e, "/R.TXT", DOC_EOL_LF, &lf);
    docid_reset(&e);
    CHECK(!d->disk.valid);

    /* comparison semantics */
    CHECK(docid_disk_compare(&lf, &lf, 1) == DOC_DISK_MATCH);
    CHECK(docid_disk_compare(&empty, &empty, 1) == DOC_DISK_MATCH);
    CHECK(docid_disk_compare(&lf, NULL, 1) == DOC_DISK_UNAVAILABLE);
    now = lf; now.size = 5;
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_SIZE_CHANGED);
    now = lf; now.start_cluster = 78;
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_META_CHANGED);
    now = lf; now.sfn[0] = 'Q';
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_META_CHANGED);
    now = lf; now.attr = 0x21;                                    /* READ_ONLY */
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_META_CHANGED);
    now = lf; now.attr = 0x00;                                    /* ARCHIVE only: ignored */
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_MATCH);
    now = lf; now.legacy = 1;
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_META_CHANGED);
    now = lf; now.crc32 ^= 1;                                     /* same size and metadata */
    CHECK(docid_disk_compare(&lf, &now, 1) == DOC_DISK_CRC_CHANGED);
    CHECK(docid_disk_compare(&lf, &now, 0) == DOC_DISK_MATCH);    /* metadata-only check */
    now = empty; now.start_cluster = 5;
    CHECK(docid_disk_compare(&empty, &now, 1) == DOC_DISK_META_CHANGED);
}

int main(void) {
    test_classify();
    test_serializer();
    test_maximum();
    test_spans_and_clean();
    test_identity();
    test_roundtrip();
    test_disk_identity();
    printf("docid tests passed: %u checks\n", checks);
    return 0;
}
