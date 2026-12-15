/* FIO-SAVE I1-I4-R1 focused regression tests for the review findings
 * RV-I1I4-01..05. BSD-2-Clause; see ../LICENSE.
 *
 * REAL = the real integrated fat_io_lib (host build of the L1C sources) over
 * FAT images (hostsd.c). DOUBLE = an artificial library result injected by a
 * -Wl,--wrap test double (never claimed as real-library coverage).
 *
 * Every case is evaluated on its own (soft checks) and reported as PASS or
 * FAIL, so the same file can be built against the ORIGINAL I1-I4 candidate
 * (-DKILO_R1_NEGCONTROL) to show which findings the tests detect there.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sdfat.h>
#include "editor.h"
#include "docid.h"
#include "fileio.h"
#include "fsave.h"
#include <fat_table.h>
#include "hostsd.h"

#ifdef KILO_R1_NEGCONTROL
/* the original candidate lacks the R1 additions */
#define FSAVE_FAILED_CLEANUP ((enum fsave_status)99)
#define FSAVE_FIELD_UNAVAILABLE 0xFFU
#define FR_CLEANUP ((enum fsave_reason)99)
#define RO_SHUT(r) (-12345)
#define PRE_SHUT(r) (-12345)
#define CLEANUP_FAILED(r) 0
#else
#define RO_SHUT(r) ((r).ro_shut_err)
#define PRE_SHUT(r) ((r).pre_shut_err)
#define CLEANUP_FAILED(r) ((r).cleanup_failed)
#endif

int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }

/* ------------------------------------------------------ test doubles --- */
struct dbl {
    uint32_t at_init;               /* injections active only while hsd.inits == at_init (0 = off) */
    int close_force, close_rc, close_err, close_rb;
    int shutdown_write; uint32_t shutdown_write_lba;
    int shutdown_err;
    uint32_t shutdown_at_init;      /* shutdown injections only at this init (0 = at_init) */
    int fcreate_fail;
    int lookup_fail;
    int geom_fail;
    int geom_field;                 /* perturb part_lba (a real mismatch) */
    int fread_inconsistent;         /* full count, but fl_last_error = this */
    int fwrite_inconsistent, fwrite_rb;   /* full count, error / rollback state */
    int fwrite_at;                  /* on this fl_fwrite call (1-based) */
    int fwrite_calls;
    uint32_t writes_at_shutdown;    /* hsd.writes when the injected shutdown started */
    int forced_valid, forced_err, forced_rb_valid, forced_rb;
    fn_diskio_write wr;
} dbl;

static int on(uint32_t at) { return at && hsd.inits == at; }
static int armed(void) { return on(dbl.at_init); }
static int shut_armed(void) { return on(dbl.shutdown_at_init ? dbl.shutdown_at_init : dbl.at_init); }

int __real_fl_fclose(void *f);
void __real_fl_shutdown(void);
int __real_fl_last_error(void);
int __real_fl_last_rollback_error(void);
int __real_fl_attach_media(fn_diskio_read rd, fn_diskio_write wr);
int __real_fl_get_geometry(struct fl_geometry *out);
int __real_fl_lookup(const char *path, int policy, struct fl_lookup_result *out);
int __real_fl_fread(void *b, int s, int c, void *f);
int __real_fl_fwrite(const void *b, int s, int c, void *f);
void *__real_fl_fcreate(const char *path);
void *__real_fl_fopen(const char *path, const char *mode);
void *__wrap_fl_fopen(const char *path, const char *mode) { return __real_fl_fopen(path, mode); }

static void clear_forced(void) { dbl.forced_valid = dbl.forced_rb_valid = 0; }
static void force(int err) { dbl.forced_valid = 1; dbl.forced_err = err; }

int __wrap_fl_fclose(void *f) {
    int rc;
    clear_forced();
    rc = __real_fl_fclose(f);
    if (dbl.close_force && armed()) {
        force(dbl.close_err);
        dbl.forced_rb_valid = 1; dbl.forced_rb = dbl.close_rb;
        return dbl.close_rc;
    }
    return rc;
}
void __wrap_fl_shutdown(void) {
    clear_forced();
    if (dbl.shutdown_write && shut_armed() && dbl.wr) {
        static uint8_t junk[512];
        dbl.writes_at_shutdown = hsd.writes;
        dbl.wr(dbl.shutdown_write_lba, junk, 1);
    }
    __real_fl_shutdown();
    if (dbl.shutdown_err && shut_armed()) force(dbl.shutdown_err);
}
int __wrap_fl_last_error(void) { return dbl.forced_valid ? dbl.forced_err : __real_fl_last_error(); }
int __wrap_fl_last_rollback_error(void) {
    return dbl.forced_rb_valid ? dbl.forced_rb : __real_fl_last_rollback_error();
}
int __wrap_fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) {
    int r;
    clear_forced();
    r = __real_fl_attach_media(rd, wr);
    if (r == FAT_INIT_OK) dbl.wr = wr;
    return r;
}
int __wrap_fl_get_geometry(struct fl_geometry *out) {
    int r;
    clear_forced();
    if (dbl.geom_fail && armed()) { force(FL_ERR_NOT_MOUNTED); return -1; }
    r = __real_fl_get_geometry(out);
    if (r == 0 && dbl.geom_field && armed()) out->part_lba ^= 1;
    return r;
}
int __wrap_fl_lookup(const char *path, int policy, struct fl_lookup_result *out) {
    clear_forced();
    if (dbl.lookup_fail && armed()) { memset(out, 0, sizeof(*out)); force(dbl.lookup_fail); return -1; }
    return __real_fl_lookup(path, policy, out);
}
int __wrap_fl_fread(void *b, int s, int c, void *f) {
    int n;
    clear_forced();
    n = __real_fl_fread(b, s, c, f);
    if (dbl.fread_inconsistent && armed() && n == c) force(dbl.fread_inconsistent);
    return n;
}
int __wrap_fl_fwrite(const void *b, int s, int c, void *f) {
    int n;
    clear_forced();
    n = __real_fl_fwrite(b, s, c, f);
    ++dbl.fwrite_calls;
    if ((dbl.fwrite_inconsistent || dbl.fwrite_rb) && dbl.fwrite_calls == dbl.fwrite_at && n == c) {
        if (dbl.fwrite_inconsistent) force(dbl.fwrite_inconsistent);
        if (dbl.fwrite_rb) { dbl.forced_rb_valid = 1; dbl.forced_rb = dbl.fwrite_rb; }
    }
    return n;
}
void *__wrap_fl_fcreate(const char *path) {
    clear_forced();
    if (dbl.fcreate_fail && armed()) { force(dbl.fcreate_fail); return NULL; }
    return __real_fl_fcreate(path);
}

/* ------------------------------------------------------------ harness --- */
static unsigned int cases, passed, failed_cases, real_n, double_n, unit_n;
static int case_ok;
static const char *case_id;
static char store[EDITOR_CAPACITY], text[8192];
static struct editor e;
static struct fsave_report r;
static unsigned char *orig_img;

#define CHECK(c) do { if (!(c)) { if (case_ok) fprintf(stderr, "  %s: check failed: %s (line %d)\n", case_id, #c, __LINE__); case_ok = 0; } } while (0)

static void begin(const char *id, const char *image, int is_double) {
    char p[256];
    case_id = id;
    case_ok = 1;
    snprintf(p, sizeof(p), "build/fixtures/%s.img", image);
    hostsd_load(p);
    free(orig_img);
    orig_img = malloc((size_t)hsd.sectors * 512U);
    memcpy(orig_img, hsd.img, (size_t)hsd.sectors * 512U);
    memset(&dbl, 0, sizeof(dbl));
    fsave_test_reset();
    fio_unmount();
    ++cases;
    if (is_double) ++double_n; else ++real_n;
}
static void end(const char *what) {
    if (case_ok) ++passed; else ++failed_cases;
    printf("%s %s: %s\n", case_ok ? "PASS" : "FAIL", case_id, what);
}
static void doc(uint32_t n, char c) {
    uint32_t i;
    for (i = 0; i < n; ++i) text[i] = (i % 60 == 59) ? '\n' : c;
    assert(editor_init(&e, store, EDITOR_CAPACITY) == 0);
    assert(editor_load(&e, text, n) == 0);
}
static enum fsave_status save(const char *p) { return fsave_save_as(&e, p, DOC_EOL_LF, NULL, NULL, NULL, NULL, &r); }
static int media_unchanged(void) { return memcmp(orig_img, hsd.img, (size_t)hsd.sectors * 512U) == 0; }
/* Independent image validation: with KILO_R1_EXPORT set, result images are
 * exported to build/out-r1 with a check_images.py manifest
 * ("tag|image|path|datafile|allowed"). */
static FILE *manifest;
static void export_img(const char *tag, const char *path, uint32_t len, const char *allowed) {
    char p[256], d[256] = "-";
    if (!manifest) return;
    snprintf(p, sizeof(p), "build/out-r1/%s.img", tag);
    hostsd_save(p);
    if (path && len != 0xFFFFFFFFUL) {
        struct docser ds;
        unsigned char buf[512];
        uint32_t done = 0;
        FILE *f;
        snprintf(d, sizeof(d), "build/out-r1/%s.data", tag);
        f = fopen(d, "wb");
        assert(f);
        docser_init(&ds, &e, DOC_EOL_LF);
        while (done < len) {
            uint32_t want = len - done < 512 ? len - done : 512;
            assert(docser_next(&ds, buf, want) == want);
            assert(fwrite(buf, 1, want, f) == want);
            done += want;
        }
        fclose(f);
    }
    fprintf(manifest, "%s|%s|%s|%s|%s\n", tag, p, path ? path : "-", d, allowed);
}
#define NOCONTENT 0xFFFFFFFFUL

static int not_ok_refused_clean(enum fsave_status s) {
    return s != FSAVE_OK && s != FSAVE_REFUSED && s != FSAVE_FAILED_CLEAN_PARTIAL;
}

/* ------------------------------------------------------------ RV-01 --- */
static void rv01(void) {
    enum fsave_status s;
    begin("R1-01a", "f32", 1);                          /* DOUBLE */
    doc(700, 'c');
    /* RW phase = init 2: fl_fclose returns 0 but fl_last_error() != FL_OK;
     * the following shutdown then asks for a FAT write */
    dbl.at_init = 2;
    dbl.close_force = 1; dbl.close_rc = 0; dbl.close_err = FL_ERR_WRITE; dbl.close_rb = FL_OK;
    dbl.shutdown_write = 1; dbl.shutdown_write_lba = 2048 + 32;
    s = save("/C1.TXT");
    CHECK(not_ok_refused_clean(s));
    CHECK(r.gate_cause == GC_LIB);                      /* closed before the shutdown */
    CHECK(r.w.rejected >= 1);                           /* the shutdown write was refused */
    CHECK(r.w.attempted == hsd.writes);                 /* no write beyond the counted ones */
    CHECK(hsd.writes == dbl.writes_at_shutdown);          /* no physical write from the shutdown on */
    CHECK(r.close_rc == 0 && r.close_err == FL_ERR_WRITE);   /* original close error kept */
    CHECK(fsave_writes_blocked());
    export_img("r1_01a_close_inconsistent", "/C1.TXT", NOCONTENT, "");
    end("close rc 0 with a non-OK error state closes the gate before shutdown (DOUBLE)");
}

/* ------------------------------------------------------------ RV-02 --- */
static void rv02(void) {
    enum fsave_status s;
    static const struct { const char *id; uint32_t init; const char *what; } c[] = {
        {"R1-02a", 1, "fl_get_geometry fails in the RO preflight"},
        {"R1-02b", 2, "fl_get_geometry fails in the RW validation"},
        {"R1-02c", 3, "fl_get_geometry fails in L2"},
    };
    unsigned int i;
    for (i = 0; i < 3; ++i) {
        begin(c[i].id, "f32", 1);                       /* DOUBLE */
        doc(100, 'g');
        dbl.at_init = c[i].init;
        dbl.geom_fail = 1;
        s = save("/G2.TXT");
        if (c[i].init < 3) {
            CHECK(s == FSAVE_REFUSED);
            CHECK(r.reason == FR_GEOM && r.geom_code == 6);
            CHECK(r.geom_field == FSAVE_FIELD_UNAVAILABLE);
            CHECK(r.w.callbacks == 0 && hsd.writes == 0 && media_unchanged());
            CHECK(r.stage == (c[i].init == 1 ? FS_RO_GEOMETRY : FS_RW_GEOMETRY));
            CHECK(!fsave_writes_blocked());
        } else {
            CHECK(s == FSAVE_FAILED_VERIFY && r.v_fail == V_MEDIA);
            CHECK(r.geom_field == FSAVE_FIELD_UNAVAILABLE);
            CHECK(fsave_writes_blocked());
        }
        end(c[i].what);
    }
    /* a real field mismatch keeps its field index ... */
    begin("R1-02d", "f32", 1);
    doc(100, 'g');
    dbl.at_init = 2; dbl.geom_field = 1;
    s = save("/G2.TXT");
    CHECK(s == FSAVE_REFUSED && r.geom_code == 6 && r.geom_field == 4);   /* part_lba */
    /* ... and does not leak into a later acquisition failure */
    memset(&dbl, 0, sizeof(dbl));
    dbl.at_init = hsd.inits + 1;                        /* the next RO preflight */
    dbl.geom_fail = 1;
    s = save("/G2.TXT");
    CHECK(s == FSAVE_REFUSED && r.geom_field == FSAVE_FIELD_UNAVAILABLE);
    end("a field mismatch reports its index; a later acquisition failure does not reuse it (DOUBLE)");
}

/* ------------------------------------------------------------ RV-03 --- */
static void rv03(void) {
    enum fsave_status s;
    begin("R1-03a", "f32x", 1);                         /* lookup EXISTS + RO shutdown error */
    doc(10, 'x');
    dbl.at_init = 1; dbl.shutdown_err = FL_ERR_WRITE;
    s = save("/E.TXT");
    CHECK(s == FSAVE_FAILED_CLEANUP);
    CHECK(r.reason == FR_EXISTS);                       /* primary kept */
    CHECK(RO_SHUT(r) == FL_ERR_WRITE && CLEANUP_FAILED(r));
    CHECK(r.w.callbacks == 0 && hsd.writes == 0 && fsave_writes_blocked());
    end("primary lookup error plus RO shutdown failure: both observable, not REFUSED, latch");

    begin("R1-03b", "f32", 1);                          /* clean preflight + RO shutdown error */
    doc(10, 'x');
    dbl.at_init = 1; dbl.shutdown_err = FL_ERR_READ;
    s = save("/N3.TXT");
    CHECK(s == FSAVE_FAILED_CLEANUP && r.reason == FR_CLEANUP && r.stage == FS_RO_SHUTDOWN);
    CHECK(RO_SHUT(r) == FL_ERR_READ);
    CHECK(hsd.inits == 1 && hsd.writes == 0 && fsave_writes_blocked());   /* no RW attach */
    end("successful RO preflight followed by a shutdown failure: CLEANUP, no RW phase, latch");

    begin("R1-03c", "f32", 1);                          /* zero-callback create refusal + RW shutdown error */
    doc(10, 'x');
    dbl.at_init = 2; dbl.fcreate_fail = FL_ERR_EXISTS; dbl.shutdown_err = FL_ERR_WRITE;
    s = save("/N3.TXT");
    CHECK(s == FSAVE_FAILED_CLEANUP && r.primary == FL_ERR_EXISTS && r.shut_err == FL_ERR_WRITE);
    CHECK(r.w.callbacks == 0 && hsd.writes == 0 && fsave_writes_blocked());
    end("zero-callback create refusal plus RW shutdown failure: CLEANUP, both errors kept");

    begin("R1-03d", "f32", 0);                          /* REAL gate failure + DOUBLE shutdown error */
    ++double_n; --real_n;
    doc(1500, 'x');
    hsd.fail_write_at = 3;
    dbl.at_init = 2; dbl.shutdown_err = FL_ERR_WRITE;
    s = save("/N3.TXT");
    CHECK(s == FSAVE_FAILED_GATE && r.gate_cause == GC_FW);   /* first cause kept */
    CHECK(r.shut_err == FL_ERR_WRITE && hsd.writes == 3);
    export_img("r1_03d_gate_then_shutdown", "/N3.TXT", NOCONTENT, "");
    end("gate failure followed by a shutdown failure: GATE kept, shutdown error recorded");

    begin("R1-03e", "f32", 1);                          /* L2 primary + cleanup failure */
    doc(1200, 'x');
    dbl.at_init = 3; dbl.lookup_fail = FL_ERR_READ; dbl.shutdown_err = FL_ERR_WRITE;
    s = save("/N3.TXT");
    CHECK(s == FSAVE_FAILED_VERIFY && r.v_fail == V_LOOKUP && r.v_err == FL_ERR_READ);
    CHECK(r.v_shut_err == FL_ERR_WRITE);
    end("L2 primary failure plus cleanup failure: first failure and cleanup error both kept");

    begin("R1-03f", "f32", 1);                          /* later Save refused; Open still works */
    doc(10, 'x');
    dbl.at_init = 1; dbl.shutdown_err = FL_ERR_READ;
    (void)save("/N3.TXT");
    {
        uint32_t inits = hsd.inits;
        static char d2[EDITOR_CAPACITY];
        struct editor e2;
        struct fio_result fr;
        s = save("/N4.TXT");
        CHECK(s == FSAVE_REFUSED && r.reason == FR_BLOCKED && hsd.inits == inits);
        memset(&dbl, 0, sizeof(dbl));
        assert(editor_init(&e2, d2, EDITOR_CAPACITY) == 0);
        CHECK(fio_open_document(&e2, "/NONE.TXT", NULL, NULL, &fr) == FIO_ERR_NOT_FOUND);
        CHECK(hsd.writes == 0);
    }
    end("after a cleanup failure Save As is refused without card access; read-only Open still attaches");

    begin("R1-03g", "f32x", 1);                         /* cached Open mount: release fails */
    {
        struct fio_result fr;
        doc(10, 'x');
        CHECK(fio_open_document(&e, "/N.TXT", NULL, NULL, &fr) == FIO_OK && fio_mounted());
        dbl.shutdown_at_init = 1; dbl.shutdown_err = FL_ERR_READ;
        s = save("/N5.TXT");
        CHECK(s == FSAVE_FAILED_CLEANUP && PRE_SHUT(r) == FL_ERR_READ && CLEANUP_FAILED(r));
        CHECK(r.stage == FS_RO_SHUTDOWN && r.reason == FR_CLEANUP);
        CHECK(hsd.inits == 1 && hsd.writes == 0 && fsave_writes_blocked());   /* no new card access */
    }
    end("release of a cached Open mount fails: CLEANUP before any preflight, latch, no card access");
}

/* ------------------------------------------------------------ RV-04 --- */
static uint8_t s0[512], bpb[512];
static int reader(void *ctx, uint32_t lba, uint8_t *buf) {
    (void)ctx;
    memcpy(buf, lba == 0 ? s0 : bpb, 512);
    return 1;
}
static void p32(uint8_t *b, unsigned o, uint32_t v) { unsigned k; for (k = 0; k < 4; ++k) b[o + k] = (uint8_t)(v >> (8 * k)); }
static void p16(uint8_t *b, unsigned o, unsigned v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
static void fat32_sectors(void) {
    memset(s0, 0, 512); memset(bpb, 0, 512);
    s0[450] = 0x0C; p32(s0, 454, 2048); p32(s0, 458, 69632); s0[510] = 0x55; s0[511] = 0xAA;
    bpb[0] = 0xEB; p16(bpb, 11, 512); bpb[13] = 1; p16(bpb, 14, 32); bpb[16] = 2;
    p32(bpb, 32, 69632); p32(bpb, 36, 536); p32(bpb, 44, 2); p16(bpb, 48, 1); p16(bpb, 50, 6);
    bpb[510] = 0x55; bpb[511] = 0xAA;
}
static void entry(uint8_t *b, unsigned k, uint8_t type, uint32_t lba, uint32_t count) {
    b[446 + 16 * k + 4] = type; p32(b, 446 + 16 * k + 8, lba); p32(b, 446 + 16 * k + 12, count);
}
static unsigned int probe(uint32_t card) {
    struct fsave_raw a;
    uint8_t buf[512];
    return fsave_probe_raw(1, card, reader, NULL, buf, &a);
}
static void rv04(void) {
    /* card 200000 sectors: partition 1 = [2048, 71680) */
    static const struct { const char *id; uint32_t l2, c2, l3, c3, l4, c4; unsigned int want; const char *what; } t[] = {
        {"R1-04a", 80000, 1000, 80500, 1000, 0, 0, 4, "partition 2 overlaps partition 3"},
        {"R1-04b", 80000, 1000, 0, 0, 80999, 10, 4, "partition 2 overlaps partition 4"},
        {"R1-04c", 0, 0, 90000, 1000, 90500, 5000, 4, "partition 3 overlaps partition 4"},
        {"R1-04d", 80000, 10000, 82000, 100, 0, 0, 4, "partition 3 contained in partition 2"},
        {"R1-04e", 80000, 1000, 80000, 1000, 0, 0, 4, "identical non-empty intervals"},
        {"R1-04f", 80000, 1000, 81000, 1000, 82000, 1000, 0, "adjacent intervals are accepted"},
        {"R1-04g", 100, 1000, 80000, 1000, 150000, 1000, 0, "disjoint intervals are accepted"},
        {"R1-04h", 80000, 0xFFFFFFFFUL, 0, 0, 0, 0, 4, "overflowing entry"},
        {"R1-04i", 199000, 1001, 0, 0, 0, 0, 4, "entry beyond the card"},
        {"R1-04j", 199000, 1000, 0, 0, 0, 0, 0, "entry ending exactly at the card end"},
        {"R1-04k", 60000, 100, 0, 0, 0, 0, 4, "overlap with partition 1 (retained)"},
    };
    unsigned int i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); ++i) {
        unsigned int g;
        case_id = t[i].id; case_ok = 1; ++cases; ++unit_n;     /* pure validator */
        fat32_sectors();
        if (t[i].c2) entry(s0, 1, 0x83, t[i].l2, t[i].c2);
        if (t[i].c3) entry(s0, 2, 0x83, t[i].l3, t[i].c3);
        if (t[i].c4) entry(s0, 3, 0x83, t[i].l4, t[i].c4);
        g = probe(200000);
        CHECK(g == t[i].want);
        end(t[i].what);
    }
    /* representative real-image preflight: entries 2 and 3 overlap inside
     * the free space before partition 1 (LBA 1..2047) */
    begin("R1-04-img", "f32", 0);
    hsd.img[462 + 4] = 0x83; p32(hsd.img, 462 + 8, 100); p32(hsd.img, 462 + 12, 500);
    hsd.img[478 + 4] = 0x83; p32(hsd.img, 478 + 8, 400); p32(hsd.img, 478 + 12, 500);
    memcpy(orig_img, hsd.img, (size_t)hsd.sectors * 512U);
    doc(10, 'm');
    {
        enum fsave_status s = save("/M4.TXT");
        CHECK(s == FSAVE_REFUSED && r.geom_code == 4);
        CHECK(hsd.reads == 1 && hsd.writes == 0 && media_unchanged());   /* sector 0 only: no attach */
    }
    end("real image: overlapping entries 2 and 3 refused before attach, zero writes");
    begin("R1-04-img2", "f32", 0);
    hsd.img[462 + 4] = 0x83; p32(hsd.img, 462 + 8, 100); p32(hsd.img, 462 + 12, 300);
    hsd.img[478 + 4] = 0x83; p32(hsd.img, 478 + 8, 400); p32(hsd.img, 478 + 12, 500);
    doc(10, 'm');
    CHECK(save("/M4.TXT") == FSAVE_OK);
    export_img("r1_04_img2_disjoint_ok", "/M4.TXT", 10, "");
    end("real image: disjoint entries 2 and 3 accepted, save verified");
}

/* ------------------------------------------------------------ RV-05 --- */
static void rv05(void) {
    enum fsave_status s;
    begin("R1-05a", "f32", 1);                          /* FULL read inconsistent */
    doc(1500, 'r');
    dbl.at_init = 3; dbl.fread_inconsistent = FL_ERR_READ;
    s = save("/R5.TXT");
    CHECK(s == FSAVE_FAILED_VERIFY && r.v_fail == V_READ && r.v_err == FL_ERR_READ);
    CHECK(r.verify_offset == 512);                      /* end of the first (inconsistent) read */
    CHECK(fsave_writes_blocked());
    end("FULL verification: full count with a non-OK error fails, offset and error kept (DOUBLE)");

    begin("R1-05b", "f16full3", 1);                     /* PREFIX read inconsistent */
    doc(4096, 'r');
    dbl.at_init = 3; dbl.fread_inconsistent = FL_ERR_READ;
    s = save("/R5.TXT");
    CHECK(s == FSAVE_FAILED_UNCERTAIN && r.v_mode == VM_PREFIX && r.v_fail == V_READ);
    export_img("r1_05b_prefix_inconsistent", "/R5.TXT", r.accepted, "");
    CHECK(fsave_writes_blocked());
    end("PREFIX verification: full count with a non-OK error is not a clean partial (DOUBLE)");

    begin("R1-05c", "f32", 1);                          /* RW write inconsistent */
    doc(1500, 'w');
    dbl.fwrite_inconsistent = FL_ERR_WRITE; dbl.fwrite_at = 2;
    s = save("/R5.TXT");
    CHECK(not_ok_refused_clean(s) && s != FSAVE_FAILED_VERIFY);
    CHECK(r.primary == FL_ERR_WRITE && r.gate_cause == GC_LIB && r.accepted == 1024);
    export_img("r1_05c_write_inconsistent", "/R5.TXT", NOCONTENT, "");
    CHECK(fsave_writes_blocked());
    end("RW write: full count with a non-OK error closes the gate (GC_LIB), accepted bytes kept (DOUBLE)");

    begin("R1-05d", "f32", 1);                          /* RW write rollback inconsistent */
    doc(1500, 'w');
    dbl.fwrite_rb = FL_ERR_CHAIN; dbl.fwrite_at = 1;
    s = save("/R5.TXT");
    CHECK(not_ok_refused_clean(s) && r.gate_cause == GC_LIB && r.primary_rb == FL_ERR_CHAIN);
    CHECK(r.primary == FL_OK && r.stage == FS_WRITE && r.accepted == 512);   /* real states kept */
    end("RW write: full count with a non-OK rollback state is not a success (DOUBLE)");

    begin("R1-05e", "f32x", 1);                         /* Open read inconsistent */
    {
        struct fio_result fr;
        doc(5, 'k');
        dbl.at_init = 1; dbl.fread_inconsistent = FL_ERR_READ;
        CHECK(fio_open_document(&e, "/N.TXT", NULL, NULL, &fr) == FIO_ERR_SHORT_READ);
        CHECK(editor_length(&e) == 5 && editor_check(&e) == 0 && e.dirty == 0);
        memset(&dbl, 0, sizeof(dbl));
        CHECK(fio_open_document(&e, "/N.TXT", NULL, NULL, &fr) == FIO_OK && fr.doc_size == 10);
    }
    end("Open: an inconsistent full-count read is rejected, the RAM document is kept (DOUBLE)");

    begin("R1-05f", "f32", 0);                          /* ordinary full-count I/O */
    doc(3000, 'o');
    CHECK(save("/R5.TXT") == FSAVE_OK && r.verified == 3000 && r.v_fail == V_NONE);
    export_img("r1_05f_ok", "/R5.TXT", 3000, "");
    end("ordinary successful full-count write and read, REAL");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (getenv("KILO_R1_EXPORT")) {
        assert(system("rm -rf build/out-r1 && mkdir -p build/out-r1") == 0);
        manifest = fopen("build/out-r1/manifest.txt", "w");
        assert(manifest);
    }
    rv01();
    rv02();
    rv03();
    rv04();
    rv05();
    hostsd_free();
    free(orig_img);
    if (manifest) fclose(manifest);
    printf("R1 focused tests: %u cases, %u PASS, %u FAIL (%u REAL, %u DOUBLE, %u UNIT)%s\n",
           cases, passed, failed_cases, real_n, double_n, unit_n,
#ifdef KILO_R1_NEGCONTROL
           " [NEGATIVE CONTROL against the original candidate]"
#else
           ""
#endif
           );
    return failed_cases ? 1 : 0;
}
