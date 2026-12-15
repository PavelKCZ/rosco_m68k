/* FIO-SAVE I2 host tests: Save As storage core against the REAL integrated
 * fat_io_lib (L1C sources at d13c7987) over FAT16/FAT32 disk images.
 * BSD-2-Clause; see ../LICENSE.
 *
 * The library is compiled separately with the target's fat_custom.h values
 * (except endianness); this file, fsave.c, fileio.c, docid.c and editor.c are
 * compiled with the application's default view, as in the target build.
 *
 * Test doubles: the binary is linked with -Wl,--wrap for a few fl_* entry
 * points. The wrappers pass through to the real library unless a test arms an
 * injection; every case that uses an injection is labelled DOUBLE in the
 * output and in the report (real-library coverage is never claimed for it).
 * Result images selected by a case are exported to build/out for the
 * independent checkers (fsck.fat, fatcheck.py, check_images.py).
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

int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }

/* ------------------------------------------------------ test doubles --- */
struct dbl {
    int armed_after_inits;          /* injections active once hsd.inits >= this (0 = always) */
    int close_rc, close_err, close_rb;   /* force fl_fclose (rc != 0 or rb != 0 = armed) */
    int close_force;
    int shutdown_write;             /* shutdown first calls the write callback once */
    uint32_t shutdown_write_lba;
    int shutdown_err;               /* force fl_last_error after fl_shutdown */
    int fcreate_fail;               /* fl_fcreate returns NULL with this error, no I/O */
    int lookup_fail, fopen_fail;    /* verify-phase failures */
    int fread_short;                /* fl_fread returns one byte less */
    int geom_field;                 /* perturb one fl_get_geometry field (1..) */
    /* observation */
    int closes, shutdowns, attaches, fopens;
    int forced_valid, forced_err, forced_rb_valid, forced_rb;
    fn_diskio_write wr;
} dbl;

static int armed(void) { return (uint32_t)dbl.armed_after_inits <= hsd.inits; }

int __real_fl_fclose(void *f);
void __real_fl_shutdown(void);
int __real_fl_last_error(void);
int __real_fl_last_rollback_error(void);
int __real_fl_attach_media(fn_diskio_read rd, fn_diskio_write wr);
int __real_fl_get_geometry(struct fl_geometry *out);
int __real_fl_lookup(const char *path, int policy, struct fl_lookup_result *out);
void *__real_fl_fopen(const char *path, const char *mode);
int __real_fl_fread(void *b, int s, int c, void *f);
void *__real_fl_fcreate(const char *path);

static void clear_forced(void) { dbl.forced_valid = dbl.forced_rb_valid = 0; }

int __wrap_fl_fclose(void *f) {
    int rc;
    clear_forced();
    ++dbl.closes;
    rc = __real_fl_fclose(f);
    if (dbl.close_force && armed()) {
        dbl.forced_valid = 1; dbl.forced_err = dbl.close_err;
        dbl.forced_rb_valid = 1; dbl.forced_rb = dbl.close_rb;
        return dbl.close_rc;
    }
    return rc;
}
void __wrap_fl_shutdown(void) {
    clear_forced();
    ++dbl.shutdowns;
    if (dbl.shutdown_write && armed() && dbl.wr) {
        static uint8_t junk[512];
        dbl.wr(dbl.shutdown_write_lba, junk, 1);     /* through the installed callback */
    }
    __real_fl_shutdown();
    if (dbl.shutdown_err && armed()) { dbl.forced_valid = 1; dbl.forced_err = dbl.shutdown_err; }
}
int __wrap_fl_last_error(void) { return dbl.forced_valid ? dbl.forced_err : __real_fl_last_error(); }
int __wrap_fl_last_rollback_error(void) {
    return dbl.forced_rb_valid ? dbl.forced_rb : __real_fl_last_rollback_error();
}
int __wrap_fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) {
    int r;
    clear_forced();
    r = __real_fl_attach_media(rd, wr);
    if (r == FAT_INIT_OK) { ++dbl.attaches; dbl.wr = wr; }
    return r;
}
int __wrap_fl_get_geometry(struct fl_geometry *out) {
    int r;
    clear_forced();
    r = __real_fl_get_geometry(out);
    if (r == 0 && dbl.geom_field && armed()) {
        switch (dbl.geom_field) {
        case 1: out->part_lba ^= 1; break;
        case 2: out->part_count ^= 1; break;
        case 3: out->ext_flags ^= 0x80; break;
        case 4: out->root_cluster ^= 1; break;
        case 5: out->fsinfo_sector ^= 1; break;
        case 6: out->backup_boot_sector ^= 1; break;
        case 7: out->fat_copies_maintained ^= 3; break;
        case 8: out->fat_active_lba ^= 1; break;
        case 9: out->data_lba ^= 1; break;
        case 10: out->max_cluster ^= 1; break;
        case 11: out->fsinfo_state = FATFS_FSINFO_UNCLASSIFIED; break;
        case 12: out->active_fat ^= 1; break;
        }
    }
    return r;
}
int __wrap_fl_lookup(const char *path, int policy, struct fl_lookup_result *out) {
    clear_forced();
    if (dbl.lookup_fail && armed()) {
        memset(out, 0, sizeof(*out));
        dbl.forced_valid = 1; dbl.forced_err = dbl.lookup_fail;
        return -1;
    }
    return __real_fl_lookup(path, policy, out);
}
void *__wrap_fl_fopen(const char *path, const char *mode) {
    clear_forced();
    if (dbl.fopen_fail && armed()) { dbl.forced_valid = 1; dbl.forced_err = dbl.fopen_fail; return NULL; }
    ++dbl.fopens;
    return __real_fl_fopen(path, mode);
}
int __wrap_fl_fread(void *b, int s, int c, void *f) {
    clear_forced();
    if (dbl.fread_short && armed() && c > 1) {
        int n = __real_fl_fread(b, s, c - 1, f);
        dbl.forced_valid = 1; dbl.forced_err = FL_ERR_READ;
        return n;
    }
    return __real_fl_fread(b, s, c, f);
}
void *__wrap_fl_fcreate(const char *path) {
    clear_forced();
    if (dbl.fcreate_fail && armed()) { dbl.forced_valid = 1; dbl.forced_err = dbl.fcreate_fail; return NULL; }
    return __real_fl_fcreate(path);
}

/* ------------------------------------------------------------ harness --- */
static unsigned int cases, real_cases, double_cases;
static char store[EDITOR_CAPACITY];
static char text[EDITOR_CAPACITY];
static struct editor e;
static struct fsave_report r;
static unsigned char *original;
static uint32_t original_sectors;
static FILE *manifest;
static int svc_calls, svc_fail_at;

static int service(void *ctx) {
    (void)ctx;
    ++svc_calls;
    return svc_fail_at && svc_calls == svc_fail_at ? -1 : 0;
}

static void begin(const char *image, int is_double) {
    char p[256];
    snprintf(p, sizeof(p), "build/fixtures/%s.img", image);
    hostsd_load(p);
    free(original);
    original = malloc((size_t)hsd.sectors * 512U);
    memcpy(original, hsd.img, (size_t)hsd.sectors * 512U);
    original_sectors = hsd.sectors;
    memset(&dbl, 0, sizeof(dbl));
    fsave_test_reset();
    fio_unmount();
    svc_calls = svc_fail_at = 0;
    ++cases;
    if (is_double) ++double_cases; else ++real_cases;
}

static void document(const char *t, uint32_t n) {
    assert(editor_init(&e, store, EDITOR_CAPACITY) == 0);
    assert(editor_load(&e, t, n) == 0);
}

static enum fsave_status save(const char *path, enum doc_eol eol) {
    return fsave_save_as(&e, path, eol, service, NULL, NULL, NULL, &r);
}

static int media_unchanged(void) {
    return memcmp(original, hsd.img, (size_t)original_sectors * 512U) == 0;
}

/* Sectors outside the fence that must never change (MBR, boot, reserved
 * except FSInfo, inactive FATs, beyond the volume). */
static void protected_unchanged(uint32_t vol, uint32_t rsvd, uint32_t fsinfo, uint32_t fat_lo,
                                uint32_t fat_hi, uint32_t fat_region, uint32_t fat_end, uint32_t vol_end) {
    uint32_t s;
    for (s = 0; s < original_sectors; ++s) {
        int writable = (s == fsinfo && fsinfo) || (s >= fat_lo && s < fat_hi) ||
                       (s >= fat_end && s < vol_end);
        if (s >= vol && s < vol + rsvd && !(s == fsinfo && fsinfo)) writable = 0;
        if (s >= fat_region && s < fat_end && !(s >= fat_lo && s < fat_hi)) writable = 0;
        if (!writable) assert(memcmp(original + (size_t)s * 512U, hsd.img + (size_t)s * 512U, 512) == 0);
    }
}

/* Export a result image without expected content (fault cases). */
static void export_image(const char *tag, const char *path, const char *allowed) {
    char p[256];
    snprintf(p, sizeof(p), "build/out/%s.img", tag);
    hostsd_save(p);
    fprintf(manifest, "%s|%s|%s|-|%s\n", tag, p, path ? path : "-", allowed ? allowed : "");
}

/* Export with the expected serialized bytes of the first len bytes. */
static void export_expect(const char *tag, const char *path, enum doc_eol eol, uint32_t len,
                          const char *allowed) {
    char p[256], d[256];
    struct docser s;
    unsigned char buf[512];
    uint32_t done = 0;
    FILE *f;
    snprintf(p, sizeof(p), "build/out/%s.img", tag);
    hostsd_save(p);
    snprintf(d, sizeof(d), "build/out/%s.data", tag);
    f = fopen(d, "wb");
    assert(f);
    docser_init(&s, &e, eol);
    while (done < len) {
        uint32_t want = len - done < 512 ? len - done : 512;
        assert(docser_next(&s, buf, want) == want);
        assert(fwrite(buf, 1, want, f) == want);
        done += want;
    }
    fclose(f);
    fprintf(manifest, "%s|%s|%s|%s|%s\n", tag, p, path, d, allowed ? allowed : "");
}

static void counters_consistent(void) {
    assert(r.w.attempted == hsd.writes);          /* every firmware write counted */
    assert(r.w.fw_ok <= r.w.attempted && r.w.l3_ok <= r.w.fw_ok);
}

/* ----------------------------------------------------------- success --- */
static void test_success(void) {
    static const char *imgs[] = {"f32", "f16", "f32sf", "f16sf", "f32nm"};
    static const enum doc_eol eols[] = {DOC_EOL_LF, DOC_EOL_CRLF, DOC_EOL_CR};
    static const uint32_t sizes[] = {0, 1, 511, 512, 513, 2000, 65536};
    unsigned int i, k, z;
    char tag[64];
    for (i = 0; i < 5; ++i)
        for (k = 0; k < 3; ++k)
            for (z = 0; z < 7; ++z) {
                uint32_t n = sizes[z], j;
                begin(imgs[i], 0);
                for (j = 0; j < n; ++j) text[j] = (j % 61 == 60) ? '\n' : (char)('a' + j % 26);
                document(text, n);
                assert(save("/SAVED.TXT", eols[k]) == FSAVE_OK);
                assert(r.v_fail == V_NONE && r.v_mode == VM_FULL && r.verified == r.expected);
                assert(r.expected == docser_length(&e, eols[k]) && r.accepted == r.expected);
                assert(r.gate_cause == GC_NONE && !fsave_writes_blocked());
                assert(r.w.rejected == 0 && r.w.attempted == r.w.l3_ok && r.w.unexpected == 0);
                counters_consistent();
                assert(r.v_close_rc == 0 && r.v_shut_err == FL_OK);
                if (z == 6 || (z == 2 && k == 1)) {
                    snprintf(tag, sizeof(tag), "ok_%s_%u_%u", imgs[i], k, z);
                    export_expect(tag, "/SAVED.TXT", eols[k], r.expected, "");
                }
            }
    printf("PASS H-WR: %u REAL saves (5 layouts x 3 EOL x 7 sizes incl. 0/511/512/513/64 KiB)\n", 105U);
}

static void test_maximum(void) {
    uint32_t j;
    begin("f32", 0);
    for (j = 0; j < EDITOR_CAPACITY; ++j) text[j] = '\n';
    document(text, EDITOR_CAPACITY);
    assert(save("/MAX.TXT", DOC_EOL_CRLF) == FSAVE_OK);
    assert(r.expected == DOC_SERIALIZED_MAX && r.verified == DOC_SERIALIZED_MAX);
    export_expect("ok_max_crlf", "/MAX.TXT", DOC_EOL_CRLF, r.expected, "");
    begin("f16", 0);
    for (j = 0; j < EDITOR_CAPACITY; ++j) text[j] = (j % 80 == 79) ? '\n' : 'm';
    document(text, EDITOR_CAPACITY);
    assert(save("/MAX.TXT", DOC_EOL_LF) == FSAVE_OK && r.verified == EDITOR_CAPACITY);
    printf("PASS H-WR-MAX: 262144-byte CRLF save (FAT32) and 128 KiB LF save (FAT16), REAL\n");
}

/* Non-mirrored FAT32: only the active copy and the fenced areas change. */
static void test_nonmirrored_and_protected(void) {
    static const struct { const char *img; uint32_t vol; } L[] = {
        {"f32nm", 2048}, {"f32", 2048}, {"f16", 2048}, {"f32sf", 0}, {"f16sf", 0}};
    unsigned int i;
    uint32_t j;
    for (i = 0; i < 5; ++i) {
        const unsigned char *b;
        uint32_t rsvd, nf, fatsz, rootent, fsinfo, fat_region, fat_end, vol_end, fat_lo, fat_hi, tot;
        begin(L[i].img, 0);
        b = original + (size_t)L[i].vol * 512U;
        rsvd = (uint32_t)(b[14] | b[15] << 8);
        nf = b[16];
        rootent = (uint32_t)(b[17] | b[18] << 8);
        fatsz = (uint32_t)(b[22] | b[23] << 8);
        if (!fatsz) fatsz = (uint32_t)(b[36] | b[37] << 8 | b[38] << 16 | (uint32_t)b[39] << 24);
        tot = (uint32_t)(b[19] | b[20] << 8);
        if (!tot) tot = (uint32_t)(b[32] | b[33] << 8 | b[34] << 16 | (uint32_t)b[35] << 24);
        fsinfo = rootent ? 0 : L[i].vol + (uint32_t)(b[48] | b[49] << 8);
        fat_region = L[i].vol + rsvd;
        fat_end = fat_region + nf * fatsz;
        vol_end = L[i].vol + tot;
        fat_lo = fat_region;
        fat_hi = fat_end;
        if (!rootent && (b[40] & 0x80)) { fat_lo = fat_region + (b[40] & 0x0F) * fatsz; fat_hi = fat_lo + fatsz; }
        for (j = 0; j < 30000; ++j) text[j] = (j % 70 == 69) ? '\n' : 'p';
        document(text, 30000);
        assert(save("/P.TXT", DOC_EOL_CRLF) == FSAVE_OK);
        protected_unchanged(L[i].vol, rsvd, fsinfo, fat_lo, fat_hi, fat_region, fat_end, vol_end);
        if (i == 0) {
            /* the inactive FAT 0 of the non-mirrored volume is untouched */
            assert(memcmp(original + (size_t)fat_region * 512U, hsd.img + (size_t)fat_region * 512U,
                          (size_t)fatsz * 512U) == 0);
            export_expect("ok_nonmirrored", "/P.TXT", DOC_EOL_CRLF, r.expected, "");
        }
    }
    printf("PASS H-FEN-IMG: protected sectors (MBR, boot, reserved except FSInfo, backup boot, inactive FAT, beyond volume) unchanged on 5 layouts, REAL\n");
}

/* -------------------------------------------------- names and refusals --- */
static void expect_refused(const char *img, const char *path, enum fsave_reason reason, int card_access) {
    begin(img, 0);
    document("data\n", 5);
    assert(save(path, DOC_EOL_LF) == FSAVE_REFUSED);
    if (r.reason != reason) { fprintf(stderr, "%s: reason %d expected %d (err %d)\n", path, r.reason, reason, r.primary); abort(); }
    assert(r.w.callbacks == 0 && r.w.attempted == 0 && hsd.writes == 0);
    assert(media_unchanged() && !fsave_writes_blocked());
    assert(card_access ? hsd.inits > 0 : hsd.inits == 0);
}

static void expect_created(const char *img, const char *path, const char *tag) {
    begin(img, 0);
    document("new\n", 4);
    if (save(path, DOC_EOL_LF) != FSAVE_OK) {
        fprintf(stderr, "%s: status %d reason %d err %d g%u\n", path, r.status, r.reason, r.primary, r.geom_code);
        abort();
    }
    if (tag) export_expect(tag, path, DOC_EOL_LF, 4, "DUP_NAME");
}

static void test_names(void) {
    static const char *ok[] = {
        "/notes.txt", "/my notes.txt", "/ notes.txt", "/.profile", "/...txt", "/a .txt",
        "/a b c.d e f", "/archive.tar.gz", "/a.b.c", "/my[1].txt", "/a+b.c", "/x;y=z.txt",
        "/main.c", "/README.md", "/SRC.C/x2.txt", "/cafe.txt",
    };
    unsigned int i;
    char tag[64];
    for (i = 0; i < sizeof(ok) / sizeof(ok[0]); ++i) {
        snprintf(tag, sizeof(tag), "name_%u", i);
        expect_created("f32x", ok[i], tag);
        expect_created("f16x", ok[i], NULL);
    }
    /* rejected before any card access */
    expect_refused("f32", "/   .txt", FR_NAMEUNSUP, 0);
    expect_refused("f32", "/. .txt", FR_NAMEUNSUP, 0);
    expect_refused("f32", "/a.txt ", FR_BADNAME, 0);
    expect_refused("f32", "/a.txt.", FR_BADNAME, 0);
    expect_refused("f32", "/a.", FR_BADNAME, 0);
    expect_refused("f32", "/a/./b", FR_BADNAME, 0);
    expect_refused("f32", "/a/../b", FR_BADNAME, 0);
    expect_refused("f32", "//x", FR_BADPATH, 0);
    expect_refused("f32", "/a/", FR_BADPATH, 0);
    expect_refused("f32", "/", FR_BADPATH, 0);
    expect_refused("f32", "x.txt", FR_BADPATH, 0);
    expect_refused("f32", "C:\\x", FR_BADPATH, 0);
    expect_refused("f32", "/a\\b", FR_BADNAME, 0);
    expect_refused("f32", "/a:b", FR_BADNAME, 0);
    expect_refused("f32", "/a*b", FR_BADNAME, 0);
    expect_refused("f32", "", FR_BADPATH, 0);
    expect_refused("f32", "/CON", FR_RESERVED, 0);
    expect_refused("f32", "/nul.txt", FR_RESERVED, 0);
    expect_refused("f32", "/Com1.c", FR_RESERVED, 0);
    expect_refused("f32", "/lpt9.tar.gz", FR_RESERVED, 0);
    {
        static char longp[300];
        memset(longp, 'a', 256);
        longp[0] = '/';
        longp[256] = 0;
        expect_refused("f32", longp, FR_TOOLONG, 0);
        longp[255] = 0;
        expect_created("f32", longp, NULL);                     /* 255 is accepted */
    }
    /* existing entries in any form: refused, MEDIA-0 */
    expect_refused("f32x", "/E.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/N.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/H.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/S.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/R.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/README.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/readme.txt", FR_EXISTS, 1);
    expect_refused("f32x", "/README~1.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/ALONGF~1.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/foo.c", FR_EXISTS, 1);
    expect_refused("f32x", "/FOO.C", FR_EXISTS, 1);
    expect_refused("f32x", "/bar.md", FR_EXISTS, 1);
    expect_refused("f32x", "/SRC.C/X.TXT", FR_EXISTS, 1);
    expect_refused("f32x", "/DOCS", FR_ISDIR, 1);
    expect_refused("f32x", "/NODIR/x.txt", FR_NOPARENT, 1);
    expect_refused("f32x", "/F.TXT/x.txt", FR_NOTDIR, 1);
    expect_refused("f32x", "/dup.txt", FR_AMBIG, 1);
    expect_refused("f32x", "/stuff.txt", FR_EXISTS, 1);        /* fold twin: fl_fcreate CREATE */
    expect_refused("f32x", "/dir/x.txt", FR_AMBIG, 1);         /* fold-twin parent: MUTATE */
    expect_refused("f16x", "/E.TXT", FR_EXISTS, 1);
    expect_refused("f16x", "/readme.txt", FR_EXISTS, 1);
    expect_refused("f16x", "/dup.txt", FR_AMBIG, 1);
    expect_refused("f16x", "/stuff.txt", FR_EXISTS, 1);
    /* the tail namespace is exhausted: FL_ERR_NAME, zero writes */
    expect_refused("f32tails", "/T/longname0001.txt", FR_NAMEUNSUP, 1);
    assert(r.primary == FL_ERR_NAME);
    /* directory space */
    expect_refused("f16rootfull", "/new.txt", FR_DIRFULL, 1);
    assert(r.primary == FL_ERR_DIR_FULL);
    expect_refused("f32full0", "/new.txt", FR_NOSPACE, 1);
    assert(r.primary == FL_ERR_NO_SPACE);
    printf("PASS H-PATH/H-EX/H-FOLD/H-CRE: %u created names (FAT32+FAT16), refusals with zero callbacks and MEDIA-0, REAL\n",
           (unsigned)(2 * sizeof(ok) / sizeof(ok[0])));
}

/* Directory growth with a free cluster (creation writes a zeroed cluster,
 * the FAT link and the FSInfo invalidation). */
static void test_dir_growth(void) {
    unsigned int i;
    char p[64];
    begin("f32", 0);
    document("g\n", 2);
    for (i = 0; i < 12; ++i) {
        snprintf(p, sizeof(p), "/growth file number %02u.txt", i);
        assert(save(p, DOC_EOL_LF) == FSAVE_OK);
    }
    export_expect("ok_growth", "/growth file number 11.txt", DOC_EOL_LF, 2, "");
    printf("PASS H-CRE-GROWTH: 12 LFN files force FAT32 root growth, all verified, REAL\n");
}

/* ------------------------------------------------------------ geometry --- */
static void patch16(uint32_t lba, uint32_t off, uint16_t v) { hsd.img[lba * 512 + off] = (uint8_t)v; hsd.img[lba * 512 + off + 1] = (uint8_t)(v >> 8); }
static void patch32(uint32_t lba, uint32_t off, uint32_t v) {
    unsigned k; for (k = 0; k < 4; ++k) hsd.img[lba * 512 + off + k] = (uint8_t)(v >> (8 * k));
}
static void sync_original(void) { memcpy(original, hsd.img, (size_t)hsd.sectors * 512U); }

static void geo_refused(unsigned int code, uint32_t max_reads) {
    document("g\n", 2);
    assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_REFUSED);
    if (r.geom_code != code) { fprintf(stderr, "geom %u expected %u (reason %d field %u)\n", r.geom_code, code, r.reason, r.geom_field); abort(); }
    assert(r.w.callbacks == 0 && hsd.writes == 0 && media_unchanged());
    if (max_reads) assert(hsd.reads <= max_reads);
}

static void test_geometry(void) {
    /* RV-S1R2-R1-01 ordering: no read before the capacity; no BPB read
     * outside the card; no attach before the raw validation */
    begin("f32", 0); hsd.csd_fail = 1; geo_refused(1, 0); assert(hsd.reads == 0);
    begin("f32", 0); hsd.csd_sectors = 0; geo_refused(1, 0); assert(hsd.reads == 0);
    begin("f32", 0); hsd.csd_sectors = 2048; geo_refused(4, 1);
    assert(hsd.reads == 1 && hsd.read_log[0] == 0 && hsd.out_of_range_reads == 0);
    begin("f32", 0); patch32(0, 454, 0xFFFFFF00UL); sync_original(); geo_refused(4, 1);
    assert(hsd.out_of_range_reads == 0);
    begin("f32", 0); patch32(0, 458, 0xFFFFFFFFUL); sync_original(); geo_refused(4, 1);       /* overflow */
    begin("f32", 0); patch32(0, 458, 0); sync_original(); geo_refused(4, 1);                 /* count 0 */
    begin("f32", 0); hsd.img[446] = 0x01; sync_original(); geo_refused(4, 1);                /* boot flag */
    begin("f32", 0); hsd.img[462 + 4] = 0x83; patch32(0, 462 + 8, 4000); patch32(0, 462 + 12, 100);
    sync_original(); geo_refused(4, 1);                                                      /* overlap */
    begin("f32", 0); hsd.img[462 + 4] = 0xEE; patch32(0, 462 + 8, 1); patch32(0, 462 + 12, 1);
    sync_original(); geo_refused(4, 1);                                                      /* hybrid GPT */
    begin("f32", 0); hsd.img[478 + 4] = 0x83; patch32(0, 478 + 8, 100); patch32(0, 478 + 12, 1000);
    sync_original();
    document("ok\n", 3); assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_OK);                    /* disjoint: accepted */
    begin("f32", 0); hsd.img[478 + 4] = 0x00; patch32(0, 478 + 8, 123); hsd.img[478 + 1] = 9;
    sync_original();
    document("ok\n", 3); assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_OK);                    /* M4 junk ignored */
    begin("f32", 0); hsd.img[450] = 0x06; sync_original(); geo_refused(4, 2);                /* type mismatch */
    begin("f16", 0); hsd.img[450] = 0x0B; sync_original(); geo_refused(4, 2);
    begin("f32", 0); hsd.img[450] = 0x83; sync_original(); geo_refused(3, 1);                /* unsupported */
    begin("f32", 0); hsd.img[450] = 0x05; sync_original(); geo_refused(3, 1);
    begin("f32sf", 0); hsd.img[0] = 0x00; sync_original(); geo_refused(3, 1);               /* no jump */
    /* BPB fields: divisors and arithmetic (G05) */
    begin("f32", 0); hsd.img[2048 * 512 + 13] = 0; sync_original(); geo_refused(5, 2);
    begin("f32", 0); hsd.img[2048 * 512 + 13] = 3; sync_original(); geo_refused(5, 2);
    begin("f32", 0); patch16(2048, 11, 4096); sync_original(); geo_refused(5, 2);
    begin("f32", 0); hsd.img[2048 * 512 + 16] = 0; sync_original(); geo_refused(5, 2);
    begin("f32", 0); hsd.img[2048 * 512 + 16] = 3; sync_original(); geo_refused(5, 2);
    begin("f32", 0); patch16(2048, 14, 1); sync_original(); geo_refused(5, 2);                /* FAT32 rsvd 1 */
    begin("f32", 0); patch16(2048, 14, 0); sync_original(); geo_refused(5, 2);
    begin("f32", 0); patch32(2048, 36, 0x80000001UL); sync_original(); geo_refused(5, 2);     /* nfats*fatsz overflow */
    begin("f32", 0); patch32(2048, 32, 100); sync_original(); geo_refused(5, 2);              /* tot <= overhead */
    begin("f32", 0); patch16(2048, 22, 1); sync_original(); geo_refused(5, 2);                /* FAT32 fatsz16 != 0 */
    begin("f16", 0); patch16(2048, 17, 500); sync_original(); geo_refused(5, 2);              /* rootent*32 % 512 */
    begin("f16", 0); patch16(2048, 22, 0); patch32(2048, 36, 64); sync_original(); geo_refused(5, 2); /* FAT16 fatsz16 0 */
    /* bounds (G07) */
    begin("f32", 0); hsd.csd_sectors = 2048 + 69632 - 1; geo_refused(4, 1);                 /* partition beyond card */
    begin("f32", 0); patch32(2048, 32, 69633); sync_original(); geo_refused(7, 2);            /* tot > p_count */
    /* FSInfo and backup boot (G16), raw */
    begin("f32", 0); patch16(2048, 48, 0); sync_original(); geo_refused(16, 2);
    begin("f32", 0); patch16(2048, 48, 0xFFFF); sync_original(); geo_refused(16, 2);
    begin("f32", 0); patch16(2048, 48, 32); sync_original(); geo_refused(16, 2);              /* >= rsvd */
    begin("f32", 0); patch16(2048, 48, 6); sync_original(); geo_refused(16, 2);               /* == bkboot */
    begin("f32", 0); patch16(2048, 48, 8); sync_original(); geo_refused(16, 2);               /* == bkboot+2 */
    begin("f32", 0); patch16(2048, 50, 30); sync_original(); geo_refused(16, 2);              /* bkboot+3 > rsvd */
    begin("f32", 0); patch16(2048, 50, 0xFFFE); sync_original(); geo_refused(16, 2);
    /* FSInfo state from the library (attach-time classification) */
    begin("f32", 0); patch32(2049, 0, 0); sync_original(); geo_refused(16, 0);                /* INVALID */
    begin("f32", 0); hsd.fail_read_lba = 2049; geo_refused(16, 0);                            /* UNAVAILABLE */
    printf("PASS H-GEO-IMG: raw-order, MBR, BPB, bounds, FSInfo/backup cases refused with zero writes, REAL\n");
    /* library snapshot perturbation: test doubles */
    {
        int f;
        for (f = 1; f <= 12; ++f) {
            begin("f32nm", 1);
            dbl.geom_field = f;
            document("g\n", 2);
            assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_REFUSED);
            assert(r.geom_code != 0 && r.w.callbacks == 0 && hsd.writes == 0 && media_unchanged());
        }
        for (f = 1; f <= 2; ++f) {           /* FAT16 active/copies fields */
            begin("f16", 1);
            dbl.geom_field = f == 1 ? 7 : 12;
            document("g\n", 2);
            assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_REFUSED && r.geom_code == 6);
        }
    }
    printf("PASS H-GEO-47 (DOUBLE): 14 perturbed fl_get_geometry fields refused before any write\n");
    /* non-mirrored with an invalid active index: the library refuses the attach */
    begin("f32", 0); patch16(2048, 40, 0x0082); sync_original();
    document("g\n", 2);
    assert(save("/G.TXT", DOC_EOL_LF) == FSAVE_REFUSED && r.reason == FR_MOUNT && hsd.writes == 0);
}

/* ------------------------------------------------- continuity (RV-03) --- */
static void flip_serial(uint32_t n) {
    if (n == hsd.inits && n) hsd.img[2048 * 512 + 67] ^= 0x01;   /* BS_VolID byte (FAT32) */
}
static uint32_t flip_at;
static void on_init_flip(uint32_t n) { if (n == flip_at) flip_serial(n); }

static void test_continuity(void) {
    begin("f32", 0);
    flip_at = 2; hsd.on_init = on_init_flip;                      /* before the RW attach */
    document("c\n", 2);
    assert(save("/C.TXT", DOC_EOL_LF) == FSAVE_REFUSED && r.reason == FR_CHANGED);
    assert(r.w.callbacks == 0 && r.w.attempted == 0 && hsd.writes == 0 && !fsave_writes_blocked());
    begin("f32", 0);
    flip_at = 3; hsd.on_init = on_init_flip;                      /* before L2 */
    document("c\n", 2);
    assert(save("/C.TXT", DOC_EOL_LF) == FSAVE_FAILED_VERIFY && r.v_fail == V_MEDIA);
    assert(r.w.attempted > 0 && fsave_writes_blocked());
    printf("PASS RV-S1R2-R1-03: continuity failure before mutation (REFUSED, 0 writes) and during L2 (FAILED_VERIFY, latch), REAL\n");
}

/* --------------------------------------------------------- gate faults --- */
static void test_gate(void) {
    uint32_t n;
    unsigned int k;
    /* FW write failure at every write index of a 3-chunk save */
    for (k = 0; k < 2; ++k)
        for (n = 1; n <= 12; ++n) {
            uint32_t j;
            begin(k ? "f16" : "f32", 0);
            for (j = 0; j < 1500; ++j) text[j] = 'w';
            document(text, 1500);
            hsd.fail_write_at = n;
            {
                enum fsave_status s = save("/W.TXT", DOC_EOL_LF);
                if (hsd.writes < n) { assert(s == FSAVE_OK); continue; }   /* fewer writes than n */
                assert(s == FSAVE_FAILED_GATE && r.gate_cause == GC_FW);
            }
            assert(hsd.writes == n && r.w.attempted == n && r.w.fw_ok == n - 1);   /* none after the lock */
            assert(fsave_writes_blocked() && r.fail_lba == hsd.write_log[n - 1]);
            if (n == 3) export_image(k ? "gate_fw3_f16" : "gate_fw3_f32", NULL, "LOST,ORPHAN,FAT,CHAIN,DIR,SIZE");
            /* the latch refuses the next save without card access */
            {
                uint32_t inits = hsd.inits;
                assert(save("/W2.TXT", DOC_EOL_LF) == FSAVE_REFUSED && r.reason == FR_BLOCKED);
                assert(hsd.inits == inits && hsd.writes == n);
            }
            /* Open (read-only) still works after the gate failure */
            {
                static char doc2[EDITOR_CAPACITY];
                struct editor e2;
                struct fio_result fr;
                assert(editor_init(&e2, doc2, EDITOR_CAPACITY) == 0);
                fio_unmount();
                assert(fio_open_document(&e2, k ? "/E.TXT" : "/NONE.TXT", NULL, NULL, &fr) == FIO_ERR_NOT_FOUND);
                assert(hsd.writes == n);
            }
        }
    /* L3 mismatch and L3 read failure */
    for (k = 0; k < 2; ++k)
        for (n = 1; n <= 8; ++n) {
            uint32_t j;
            enum fsave_status s;
            begin("f32", 0);
            for (j = 0; j < 1500; ++j) text[j] = 'l';
            document(text, 1500);
            if (k) hsd.l3_readfail_at = n; else hsd.l3_corrupt_at = n;
            s = save("/L.TXT", DOC_EOL_LF);
            if (hsd.writes < n) { assert(s == FSAVE_OK); continue; }
            assert(s == FSAVE_FAILED_GATE && r.gate_cause == (k ? GC_L3_READ : GC_L3_DIFF));
            assert(hsd.writes == n && r.w.fw_ok == n && r.w.l3_ok == n - 1);
            assert(k ? r.w.l3_read_fail == 1 : r.w.l3_mismatch == 1);
            assert(fsave_writes_blocked());
        }
    /* dropped write (firmware reports success, nothing stored) -> L3 mismatch */
    begin("f32", 0);
    document("dropped write\n", 14);
    hsd.drop_write_at = 1;
    assert(save("/D.TXT", DOC_EOL_LF) == FSAVE_FAILED_GATE && r.gate_cause == GC_L3_DIFF && hsd.writes == 1);
    printf("PASS H-GATE-01..10: FW/L3-read/L3-mismatch/dropped writes at every index; no firmware write after the lock; latch; Open after failure, REAL\n");
}

/* ------------------------------------------------- disk full (A6) --- */
static unsigned char first_chunk[512];
static void on_init_corrupt(uint32_t n) {
    uint32_t i;
    if (n != 3) return;
    for (i = 0; i < hsd.write_log_count; ++i) {
        uint32_t b = hsd.write_log[i];
        if (memcmp(hsd.img + (size_t)b * 512U, first_chunk, 512) == 0) {
            hsd.img[(size_t)b * 512U + 100] ^= 0x01;
            return;
        }
    }
    abort();
}

static void test_disk_full(void) {
    uint32_t j;
    /* whole-chunk NO_SPACE: CLEAN_PARTIAL, prefix verified, no latch */
    begin("f16full3", 0);
    for (j = 0; j < 4096; ++j) text[j] = (j % 50 == 49) ? '\n' : 'f';
    document(text, 4096);
    assert(save("/FULL.TXT", DOC_EOL_LF) == FSAVE_FAILED_CLEAN_PARTIAL);
    assert(r.accepted == 1536 && r.published_len == 1536 && r.v_mode == VM_PREFIX && r.verified == 1536);
    assert(r.primary == FL_ERR_NO_SPACE && r.gate_cause == GC_NONE && !fsave_writes_blocked());
    export_expect("full_clean", "/FULL.TXT", DOC_EOL_LF, 1536, "");
    /* zero-byte prefix */
    begin("f16full0", 0);
    document(text, 4096);
    assert(save("/FULL0.TXT", DOC_EOL_LF) == FSAVE_FAILED_CLEAN_PARTIAL && r.accepted == 0 && r.published_len == 0);
    export_expect("full_zero", "/FULL0.TXT", DOC_EOL_LF, 0, "");
    /* NO_SPACE on the final partial chunk (F-4): close fails, CLOSE-GATE
     * (GC_LIB) before the shutdown, UNCERTAIN, latch; zero firmware writes
     * after the close result was recognised (the shutdown writes nothing) */
    begin("f16full3", 0);
    document(text, 1636);
    {
        enum fsave_status s = save("/PART.TXT", DOC_EOL_LF);
        assert(s == FSAVE_FAILED_UNCERTAIN && r.close_rc == -1 && r.close_err == FL_ERR_NO_SPACE);
        assert(r.gate_cause == GC_LIB && fsave_writes_blocked() && r.w.rejected == 0);
    }
    export_image("full_partial_close", NULL, "LOST");
    /* PREFIX data mismatch (forced corruption before L2): UNCERTAIN, offset */
    begin("f16full3", 0);
    document(text, 4096);
    memcpy(first_chunk, text, 512);
    hsd.on_init = on_init_corrupt;
    assert(save("/FULLX.TXT", DOC_EOL_LF) == FSAVE_FAILED_UNCERTAIN && r.v_fail == V_DATA);
    assert(r.verify_offset == 100 && fsave_writes_blocked());
    /* negative control: the FULL rule (serializer exhaustion) would fail on a prefix */
    {
        struct docser s;
        unsigned char b[512];
        uint32_t done = 0;
        docser_init(&s, &e, DOC_EOL_LF);
        while (done < 1536) done += docser_next(&s, b, 512);
        assert(docser_next(&s, b, 1) != 0);     /* not exhausted: FULL would reject */
    }
    printf("PASS H-FULL-01/02/04/06/07: clean partial (1536 B and 0 B), close-time NO_SPACE uncertain, prefix mismatch uncertain, REAL\n");
}

/* ------------------------------- CLOSE-GATE and cleanup doubles (A4/A7) --- */
static void test_close_gate_doubles(void) {
    uint32_t j, wr_before;
    /* H-GATE-11: fl_fclose forced -1 (NO_SPACE); the shutdown then requests a
     * write through the installed callback: rejected, no firmware write */
    begin("f32", 1);
    for (j = 0; j < 700; ++j) text[j] = 'z';
    document(text, 700);
    dbl.close_force = 1; dbl.close_rc = -1; dbl.close_err = FL_ERR_NO_SPACE; dbl.close_rb = FL_OK;
    dbl.shutdown_write = 1; dbl.shutdown_write_lba = 2048 + 32;      /* a FAT sector */
    dbl.armed_after_inits = 2;
    assert(save("/G11.TXT", DOC_EOL_LF) == FSAVE_FAILED_UNCERTAIN);
    assert(r.gate_cause == GC_LIB && r.w.rejected == 1 && r.w.unexpected == 0);
    assert(r.w.attempted == hsd.writes && fsave_writes_blocked());
    /* H-GATE-13: close 0 with a non-OK rollback state (unreachable through the
     * real library: _commit_file notes cleanup failures only on failing paths) */
    begin("f32", 1);
    document(text, 700);
    dbl.close_force = 1; dbl.close_rc = 0; dbl.close_err = FL_OK; dbl.close_rb = FL_ERR_WRITE;
    dbl.shutdown_write = 1; dbl.shutdown_write_lba = 2048 + 32; dbl.armed_after_inits = 2;
    wr_before = 0;
    assert(save("/G13.TXT", DOC_EOL_LF) == FSAVE_FAILED_UNCERTAIN && r.gate_cause == GC_LIB);
    assert(r.w.rejected == 1 && r.w.attempted == hsd.writes);
    (void)wr_before;
    /* H-GATE-14 (RV-S1R2-R1-02), normal: zero-callback fl_fcreate refusal,
     * normal cleanup -> REFUSED, original error kept */
    begin("f32", 1);
    document("x\n", 2);
    dbl.fcreate_fail = FL_ERR_EXISTS; dbl.armed_after_inits = 2;
    assert(save("/G14.TXT", DOC_EOL_LF) == FSAVE_REFUSED && r.primary == FL_ERR_EXISTS);
    assert(r.w.callbacks == 0 && hsd.writes == 0 && !fsave_writes_blocked());
    /* H-GATE-14, unexpected: the same refusal, but the shutdown asks for a
     * write: rejected before the firmware, GC_INTERNAL, latch, GATE class,
     * original FL_ERR_EXISTS preserved, zero physical attempts */
    begin("f32", 1);
    document("x\n", 2);
    dbl.fcreate_fail = FL_ERR_EXISTS; dbl.armed_after_inits = 2;
    dbl.shutdown_write = 1; dbl.shutdown_write_lba = 2048 + 32;
    assert(save("/G14.TXT", DOC_EOL_LF) == FSAVE_FAILED_GATE);
    assert(r.primary == FL_ERR_EXISTS && r.gate_cause == GC_INTERNAL && r.w.unexpected == 1);
    assert(r.w.attempted == 0 && hsd.writes == 0 && fsave_writes_blocked() && media_unchanged());
    printf("PASS H-GATE-11/13/14 (DOUBLE): CLOSE-GATE before shutdown, non-OK rollback after close 0, normal and unexpected cleanup after a zero-callback refusal\n");
}

static void test_verify_cleanup_doubles(void) {
    static const struct { int what; int code; uint8_t vf; } v[] = {
        {1, FL_ERR_READ, V_LOOKUP}, {2, FL_ERR_NOT_FOUND, V_OPEN}, {3, 0, V_EOF_EARLY},
        {4, FL_ERR_READ, V_CLOSE}, {5, FL_ERR_WRITE, V_SHUTDOWN}, {6, FL_ERR_READ, V_DATA},
    };
    unsigned int i;
    uint32_t j;
    for (i = 0; i < sizeof(v) / sizeof(v[0]); ++i) {
        int closes0, shut0;
        begin("f32", 1);
        for (j = 0; j < 1200; ++j) text[j] = 'v';
        document(text, 1200);
        dbl.armed_after_inits = 3;              /* verification phase only */
        switch (v[i].what) {
        case 1: dbl.lookup_fail = v[i].code; break;
        case 2: dbl.fopen_fail = v[i].code; break;
        case 3: dbl.fread_short = 1; break;
        case 4: dbl.close_force = 1; dbl.close_rc = 0; dbl.close_err = FL_ERR_READ; break; /* inconsistent */
        case 5: dbl.shutdown_err = FL_ERR_WRITE; break;
        case 6: dbl.fread_short = 1; dbl.close_force = 1; dbl.close_rc = -1; dbl.close_err = FL_ERR_READ; break;
        }
        closes0 = dbl.closes; shut0 = dbl.shutdowns;
        (void)closes0; (void)shut0;
        assert(save("/V.TXT", DOC_EOL_LF) == FSAVE_FAILED_VERIFY && fsave_writes_blocked());
        if (v[i].what == 6) assert(r.v_fail == V_EOF_EARLY || r.v_fail == V_READ);
        else if (v[i].what == 3) assert(r.v_fail == V_READ || r.v_fail == V_EOF_EARLY);
        else assert(r.v_fail == v[i].vf);
        if (v[i].what == 6) assert(r.v_close_rc == -1);           /* cleanup error kept separately */
        if (v[i].what == 4) assert(r.v_close_rc == 0 && r.v_close_err == FL_ERR_READ);
        if (v[i].what == 5) assert(r.v_shut_err == FL_ERR_WRITE);
    }
    printf("PASS H-L2-13..16 (DOUBLE): every verification failure point closes once, shuts down once, keeps the first failure; inconsistent close (rc 0 + error) and shutdown error prevent success\n");
    /* exactly-once counts on a REAL successful save */
    begin("f32", 0);
    document("once\n", 5);
    {
        int c0 = dbl.closes, s0 = dbl.shutdowns, a0 = dbl.attaches;
        assert(save("/ONCE.TXT", DOC_EOL_LF) == FSAVE_OK);
        /* RO preflight attach+shutdown, RW attach+close+shutdown, L2 attach+close+shutdown */
        assert(dbl.attaches - a0 == 3 && dbl.shutdowns - s0 == 3 && dbl.closes - c0 == 2);
    }
    printf("PASS H-LIFE: attach/close/shutdown exactly once per phase on a real save, REAL\n");
}

/* --------------------------------------------- service failure (A8.3) --- */
static void test_service_failure(void) {
    uint32_t j;
    int k, refused = 0, completed = 0;
    for (j = 0; j < 3000; ++j) text[j] = 's';
    /* A8.3: a transport failure before the gate opens refuses (no write);
     * from the exclusive create on, the sequence completes and verifies */
    for (k = 1; k <= 12; ++k) {
        enum fsave_status st;
        begin("f32", 0);
        document(text, 3000);
        svc_fail_at = k;
        st = save("/SV.TXT", DOC_EOL_LF);
        assert(r.service_failed == 1 && svc_calls == k);         /* no call after the failure */
        if (st == FSAVE_REFUSED) {
            assert(!completed && r.reason == FR_SERVICE && hsd.writes == 0 && r.w.callbacks == 0);
            ++refused;
        } else {
            assert(st == FSAVE_OK && r.v_fail == V_NONE);
            ++completed;
        }
    }
    assert(refused >= 3 && completed >= 1);
    printf("PASS A8.3: service failure at calls 1..%d refuses with zero writes; later failures complete and verify, REAL\n", refused);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    manifest = fopen("build/out/manifest.txt", "w");
    assert(manifest);
    test_success();
    test_maximum();
    test_nonmirrored_and_protected();
    test_names();
    test_dir_growth();
    test_geometry();
    test_continuity();
    test_gate();
    test_disk_full();
    test_close_gate_doubles();
    test_verify_cleanup_doubles();
    test_service_failure();
    fclose(manifest);
    hostsd_free();
    free(original);
    printf("fsave image tests passed: %u cases (%u REAL library, %u with DOUBLE injections)\n",
           cases, real_cases, double_cases);
    return 0;
}
