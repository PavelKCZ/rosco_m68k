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
    docid_commit_open(&e, "/A.TXT", DOC_EOL_CRLF);
    CHECK(strcmp(d->name, "/A.TXT") == 0 && d->eol == DOC_EOL_CRLF && d->origin == DOC_OPENED);
    CHECK(e.doc->origin == EDITOR_ORIGIN_OPENED && strcmp(e.doc->name, "/A.TXT") == 0);
    /* Save commit: dirty cleared, SAVED, eol as used. */
    e.dirty = 1;
    docid_commit_save(&e, "/B.TXT", DOC_EOL_CRLF);
    CHECK(strcmp(d->name, "/B.TXT") == 0 && d->origin == DOC_SAVED && !e.dirty);
    CHECK(docid_saved_and_clean(&e));
    e.dirty = 1;                                     /* edited after the save */
    CHECK(!docid_saved_and_clean(&e) && d->origin == DOC_SAVED);
    /* NONE rule: stays NONE when no LF was written, else the used format. */
    build("abc", 3, 3);
    docid_reset(&e);
    docid_commit_open(&e, "/N.TXT", DOC_EOL_NONE);
    docid_commit_save(&e, "/N2.TXT", DOC_EOL_LF);
    CHECK(docid_get()->eol == DOC_EOL_NONE);
    build("a\nb", 3, 3);
    docid_reset(&e);
    docid_commit_open(&e, "/N.TXT", DOC_EOL_NONE);
    docid_commit_save(&e, "/N3.TXT", DOC_EOL_LF);
    CHECK(docid_get()->eol == DOC_EOL_LF);
    /* MIXED confirmed: saved as LF. */
    docid_commit_open(&e, "/M.TXT", DOC_EOL_MIXED);
    docid_commit_save(&e, "/M2.TXT", DOC_EOL_LF);
    CHECK(docid_get()->eol == DOC_EOL_LF);
    /* Names longer than DOC_NAME_MAX are bounded (callers never pass them). */
    {
        static char longname[400];
        memset(longname, 'n', sizeof(longname) - 1);
        longname[0] = '/';
        docid_commit_open(&e, longname, DOC_EOL_LF);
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

int main(void) {
    test_classify();
    test_serializer();
    test_maximum();
    test_spans_and_clean();
    test_identity();
    test_roundtrip();
    printf("docid tests passed: %u checks\n", checks);
    return 0;
}
