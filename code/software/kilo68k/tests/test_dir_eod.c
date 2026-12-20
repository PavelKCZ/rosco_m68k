/* Stage 6A.4-D / 6A.5: host tests of end-of-directory termination (FATFS_DIR_EOD)
 * against the REAL fat_io_lib over disposable copies of the mkfat fixture
 * images (512-byte clusters: 16 slots per directory cluster), with an
 * in-memory medium. With FATFS_DIR_EOD == 0 the same cases check the
 * reference behaviour (every physical slot is examined), so the two builds
 * document the intended semantic difference. Test-only. BSD-2-Clause. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <fat_filelib.h>
#include <fat_access.h>

#ifndef FATFS_DIR_EOD
#define FATFS_DIR_EOD 0
#endif

static unsigned char *img;
static uint32_t sectors, reads, writes;
static uint32_t dir_lo, dir_hi;   /* LBA range counted as "directory reads" */
static uint32_t dir_reads;

static int m_read(uint32 lba, uint8 *buf, uint32 count) {
    uint32_t i;
    for (i = 0; i < count; ++i) {
        ++reads;
        if (lba + i >= dir_lo && lba + i < dir_hi) ++dir_reads;
        if (lba + i >= sectors) return 0;
        memcpy(buf + i * 512U, img + (size_t)(lba + i) * 512U, 512);
    }
    return 1;
}
static int m_write(uint32 lba, uint8 *buf, uint32 count) {
    uint32_t i;
    for (i = 0; i < count; ++i) {
        ++writes;
        assert(lba + i < sectors);
        memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 512);
    }
    return 1;
}

static char fixture_dir[512];
static unsigned checks;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); abort(); } ++checks; } while (0)

static void load(const char *name) {
    char path[600];
    FILE *f;
    long n;
    snprintf(path, sizeof(path), "%s/%s.img", fixture_dir, name);
    f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    free(img);
    img = malloc((size_t)n);
    assert(img && fread(img, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    sectors = (uint32_t)(n / 512);
}

static struct fl_geometry geo;
static void attach(void) {
    fl_shutdown();
    CHECK(fl_attach_media(m_read, m_write) == FAT_INIT_OK);
    CHECK(fl_get_geometry(&geo) == 0);
}

static uint32_t clus_lba(uint32_t c) { return geo.data_lba + (c - 2) * geo.sectors_per_cluster; }

static void make(const char *path) {
    void *h = fl_fcreate(path);
    if (!h) { fprintf(stderr, "fl_fcreate(%s): error %d\n", path, fl_last_error()); abort(); }
    CHECK(fl_fwrite("x\n", 1, 2, h) == 2);
    CHECK(fl_fclose(h) == 0);
}

static int kind(const char *path) {
    struct fl_lookup_result r;
    if (fl_lookup(path, FL_LOOKUP_STRICT, &r) != 0) return -fl_last_error();
    return r.kind;
}

static uint32_t dir_cluster(const char *path) {
    struct fl_lookup_result r;
    CHECK(fl_lookup(path, FL_LOOKUP_STRICT, &r) == 0 && r.kind == FL_LOOKUP_DIR);
    return r.start_cluster;
}

static int count_listing(const char *path, const char *must_not) {
    FL_DIR d;
    fl_dirent e;
    int n = 0;
    CHECK(fl_opendir(path, &d) != NULL);
    while (fl_readdir(&d, &e) == 0) {
        if (!strcmp(e.filename, ".") || !strcmp(e.filename, "..")) continue;
        if (must_not) CHECK(strcasecmp(e.filename, must_not) != 0);
        ++n;
    }
    fl_closedir(&d);
    return n;
}

/* slot address (byte offset in img) of slot k of a one-sector-per-cluster
 * directory chain whose clusters are given */
static unsigned char *slot_at(uint32_t lba, int k) { return img + (size_t)lba * 512U + (size_t)k * 32U; }

static int first_blank(uint32_t lba) {
    int k;
    for (k = 0; k < 16; ++k) if (slot_at(lba, k)[0] == 0x00) return k;
    return -1;
}

static void raw_sfn(unsigned char *e, const char *sfn11) {
    memset(e, 0, 32);
    memcpy(e, sfn11, 11);
    e[11] = 0x20;
}

/* ---------------------------------------------------------------- cases */

/* 1: empty and partially occupied directories, deleted entries before live */
static void case_basic(void) {
    load("f32");
    attach();
    CHECK(fl_createdirectory("/D") == 1);
    CHECK(kind("/D/NONE.TXT") == FL_LOOKUP_NONE);          /* empty directory */
    CHECK(count_listing("/D", NULL) == 0);
    make("/D/A.TXT"); make("/D/B.TXT"); make("/D/C.TXT");
    CHECK(fl_remove("/D/B.TXT") == 0);                      /* 0xE5 before live C */
    attach();
    CHECK(kind("/D/A.TXT") == FL_LOOKUP_FILE);
    CHECK(kind("/D/B.TXT") == FL_LOOKUP_NONE);
    CHECK(kind("/D/C.TXT") == FL_LOOKUP_FILE);              /* scan continues past 0xE5 */
    CHECK(count_listing("/D", NULL) == 2);
    make("/D/D.TXT");                                       /* reuses the deleted run */
    CHECK(kind("/D/D.TXT") == FL_LOOKUP_FILE && kind("/D/C.TXT") == FL_LOOKUP_FILE);
    CHECK(count_listing("/D", NULL) == 3);
    CHECK(fl_fcreate("/D/c.txt") == NULL && fl_last_error() == FL_ERR_EXISTS);
    fl_shutdown();
}

/* 2: LFN runs across sector and cluster boundaries; collisions; SFN tails */
static void case_lfn(void) {
    char p[64];
    int i;
    load("f32");
    attach();
    CHECK(fl_createdirectory("/L") == 1);
    for (i = 0; i < 9; ++i) {        /* 3 slots each (2 LFN + SFN): runs cross clusters */
        snprintf(p, sizeof(p), "/L/a fairly long name %02d.txt", i);
        make(p);
    }
    attach();
    for (i = 0; i < 9; ++i) {
        snprintf(p, sizeof(p), "/L/A FAIRLY LONG NAME %02d.TXT", i);
        CHECK(kind(p) == FL_LOOKUP_FILE);
    }
    CHECK(fl_fcreate("/L/A Fairly Long Name 08.txt") == NULL && fl_last_error() == FL_ERR_EXISTS);
    for (i = 0; i < 4; ++i) {        /* lossy names: numeric tails must stay unique */
        snprintf(p, sizeof(p), "/L/x+%d.txt", i);
        make(p);
    }
    attach();
    for (i = 0; i < 4; ++i) {
        snprintf(p, sizeof(p), "/L/x+%d.txt", i);
        CHECK(kind(p) == FL_LOOKUP_FILE);
    }
    CHECK(count_listing("/L", NULL) == 13);
    fl_shutdown();
}

/* 3: a directory with no end marker before the end of its chain, and growth
 * (the run crosses into the new, zeroed cluster) */
static void case_full_and_growth(void) {
    char p[32];
    uint32_t c;
    int i;
    load("f32");
    attach();
    CHECK(fl_createdirectory("/G") == 1);
    for (i = 0; i < 8; ++i) {        /* 8 x (LFN + SFN) = 16 slots: cluster full */
        snprintf(p, sizeof(p), "/G/F%d.TXT", i);
        make(p);
    }
    attach();
    c = dir_cluster("/G");
    CHECK(first_blank(clus_lba(c)) == -1);                  /* no marker in the chain */
    CHECK(kind("/G/F7.TXT") == FL_LOOKUP_FILE);
    CHECK(kind("/G/MISSING.TXT") == FL_LOOKUP_NONE);
    make("/G/F8.TXT");                                      /* growth */
    attach();
    for (i = 0; i < 9; ++i) {
        snprintf(p, sizeof(p), "/G/F%d.TXT", i);
        CHECK(kind(p) == FL_LOOKUP_FILE);
    }
    CHECK(count_listing("/G", NULL) == 9);
    /* trailing partial run + growth: 15 used slots, marker at slot 15 */
    CHECK(fl_createdirectory("/H") == 1);
    for (i = 0; i < 7; ++i) { snprintf(p, sizeof(p), "/H/F%d.TXT", i); make(p); }
    snprintf(p, sizeof(p), "/H/F7.TXT");
    { void *h = fl_fcreate(p); CHECK(h != NULL); CHECK(fl_fclose(h) == 0); }   /* 16 slots */
    CHECK(fl_remove("/H/F7.TXT") == 0);
    attach();
    c = dir_cluster("/H");
    slot_at(clus_lba(c), 15)[0] = 0x00;                     /* last slot blank: marker */
    slot_at(clus_lba(c), 14)[0] = 0xE5;
    attach();
    make("/H/A LONGER NAME.TXT");                           /* 2 LFN + SFN: T = 2, grows */
    attach();
    CHECK(kind("/H/a longer name.txt") == FL_LOOKUP_FILE);
    CHECK(kind("/H/F6.TXT") == FL_LOOKUP_FILE);
    CHECK(count_listing("/H", NULL) == 8);
    fl_shutdown();
}

/* 4: stale entries beyond the end marker */
static void case_stale(void) {
    uint32_t lba, w;
    int m;
    void *h;
    load("f32");
    attach();
    CHECK(fl_createdirectory("/S") == 1);
    make("/S/A.TXT");                                       /* slots 0-1 */
    attach();
    lba = clus_lba(dir_cluster("/S"));
    m = first_blank(lba);
    CHECK(m == 2);
    raw_sfn(slot_at(lba, m + 3), "STALE   TXT");            /* beyond the marker */
    attach();
#if FATFS_DIR_EOD
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_NONE);          /* not a live entry */
    CHECK(count_listing("/S", "STALE.TXT") == 1);
    make("/S/N.TXT");                                       /* slots 2-3; slot 4 blank */
    attach();
    CHECK(kind("/S/N.TXT") == FL_LOOKUP_FILE);
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_NONE);          /* still beyond the marker */
    w = writes;
    h = fl_fcreate("/S/O.TXT");                             /* slots 4-5: slot 5 is stale */
    CHECK(h == NULL && fl_last_error() == FL_ERR_CHAIN);
    CHECK(writes == w);                                     /* refused before any write */
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_NONE);
#else
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_FILE);          /* reference: every slot */
    CHECK(count_listing("/S", NULL) == 2);
    (void)w; (void)h;
#endif
    fl_shutdown();

    /* successor rule: the slot after the run is stale */
    load("f32");
    attach();
    CHECK(fl_createdirectory("/S") == 1);
    make("/S/A.TXT");
    attach();
    lba = clus_lba(dir_cluster("/S"));
    raw_sfn(slot_at(lba, 4), "STALE   TXT");                /* run 2-3, successor 4 */
    attach();
    w = writes;
    h = fl_fcreate("/S/N.TXT");
#if FATFS_DIR_EOD
    CHECK(h == NULL && fl_last_error() == FL_ERR_CHAIN && writes == w);
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_NONE);
#else
    CHECK(h != NULL && fl_fclose(h) == 0);
    CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_FILE && kind("/S/N.TXT") == FL_LOOKUP_FILE);
#endif
    fl_shutdown();

    /* successor in the next sector (run ends at the cluster boundary) */
    load("f32");
    attach();
    CHECK(fl_createdirectory("/S") == 1);
    {
        char p[16];
        int i;
        for (i = 0; i < 7; ++i) { snprintf(p, sizeof(p), "/S/F%d.TXT", i); make(p); }  /* 14 slots */
    }
    make("/S/F7.TXT");                                      /* 16: full, then grow */
    make("/S/F8.TXT");                                      /* new cluster, slots 0-1 */
    attach();
    {
        uint32_t c1 = dir_cluster("/S"), c2 = 0;
        uint32_t v;
        /* second cluster of the chain from the FAT (FAT32 entries) */
        v = *(uint32_t *)(img + (size_t)geo.fat_active_lba * 512U + (size_t)c1 * 4U) & 0x0FFFFFFFu;
        c2 = v;
        CHECK(c2 >= 2 && c2 < 0x0FFFFFF0u);
        CHECK(fl_remove("/S/F8.TXT") == 0);                 /* slots 0-1 deleted */
        CHECK(fl_remove("/S/F7.TXT") == 0);                 /* slots 14-15 deleted */
        attach();
        slot_at(clus_lba(c2), 0)[0] = 0x00;                 /* marker at cluster 2 slot 0 */
        slot_at(clus_lba(c2), 1)[0] = 0x00;
        raw_sfn(slot_at(clus_lba(c2), 0), "STALE   TXT");   /* ...but the slot is stale */
        attach();
        w = writes;
        /* run = slots 14-15 of cluster 1 (deleted); successor = slot 0 of
         * cluster 2 (stale, before any marker): reference and EOD both use
         * the deleted run; no marker is moved, so the create succeeds */
        h = fl_fcreate("/S/Q.TXT");
        CHECK(h != NULL && fl_fclose(h) == 0);
        CHECK(kind("/S/Q.TXT") == FL_LOOKUP_FILE);
        CHECK(kind("/S/STALE.TXT") == FL_LOOKUP_FILE);      /* live: no marker before it */
        (void)w;
    }
    fl_shutdown();
}

/* 5: early termination reads fewer directory sectors; correctness of a
 * multi-cluster directory whose trailing clusters are empty */
static void case_reads(void) {
    char p[24];
    uint32_t c, lba, r0;
    int i;
    load("f32");
    attach();
    CHECK(fl_createdirectory("/R") == 1);
    for (i = 0; i < 24; ++i) { snprintf(p, sizeof(p), "/R/F%02d.TXT", i); make(p); } /* 3 clusters */
    for (i = 3; i < 24; ++i) { snprintf(p, sizeof(p), "/R/F%02d.TXT", i); CHECK(fl_remove(p) == 0); }
    attach();
    c = dir_cluster("/R");
    (void)c;
    /* zero every slot from slot 6 of the first cluster on: a marker followed
     * by empty space, as in a directory created with zeroed clusters */
    {
        uint32_t cc = c;
        int first = 1;
        while (cc >= 2 && cc < 0x0FFFFFF0u) {
            lba = clus_lba(cc);
            memset(img + (size_t)lba * 512U + (first ? 6U * 32U : 0U), 0, first ? 512U - 6U * 32U : 512U);
            first = 0;
            cc = *(uint32_t *)(img + (size_t)geo.fat_active_lba * 512U + (size_t)cc * 4U) & 0x0FFFFFFFu;
        }
    }
    attach();
    dir_lo = geo.data_lba; dir_hi = sectors;                /* count data-area reads */
    r0 = dir_reads;
    CHECK(kind("/R/MISSING.TXT") == FL_LOOKUP_NONE);
#if FATFS_DIR_EOD
    CHECK(dir_reads - r0 <= 2);                             /* root sector + first cluster */
#else
    CHECK(dir_reads - r0 >= 4);                             /* every cluster of the chain */
#endif
    printf("  missing-name lookup in a 3-cluster directory: %u data-area reads\n",
           (unsigned)(dir_reads - r0));
    for (i = 0; i < 3; ++i) { snprintf(p, sizeof(p), "/R/F%02d.TXT", i); CHECK(kind(p) == FL_LOOKUP_FILE); }
    make("/R/NEW.TXT");
    attach();
    CHECK(kind("/R/NEW.TXT") == FL_LOOKUP_FILE);
    CHECK(count_listing("/R", NULL) == 4);
    dir_lo = dir_hi = 0;
    fl_shutdown();
}

/* 6: FAT16 fixed root: marker, stale entry beyond it, full root */
static void case_fat16(void) {
    uint32_t w;
    int m;
    void *h;
    load("f16");
    attach();
    make("/A.TXT");
    attach();
    m = first_blank(geo.root_lba);
    CHECK(m > 0);
    raw_sfn(slot_at(geo.root_lba, m + 3), "STALE   TXT");
    attach();
#if FATFS_DIR_EOD
    CHECK(kind("/STALE.TXT") == FL_LOOKUP_NONE);
    make("/N.TXT");
    CHECK(kind("/N.TXT") == FL_LOOKUP_FILE);
    w = writes;
    h = fl_fcreate("/O.TXT");
    CHECK(h == NULL && fl_last_error() == FL_ERR_CHAIN && writes == w);
#else
    CHECK(kind("/STALE.TXT") == FL_LOOKUP_FILE);
    (void)w; (void)h;
#endif
    fl_shutdown();

    load("f16rootfull");                                    /* no marker anywhere */
    attach();
    CHECK(kind("/R000000.TXT") == FL_LOOKUP_FILE);
    CHECK(kind("/MISSING.TXT") == FL_LOOKUP_NONE);
    CHECK(fl_fcreate("/NEW.TXT") == NULL && fl_last_error() == FL_ERR_DIR_FULL);
    fl_shutdown();

    load("f32full0");                                       /* FAT32 root full, no space */
    attach();
    CHECK(kind("/MISSING.TXT") == FL_LOOKUP_NONE);
    CHECK(fl_fcreate("/NEW.TXT") == NULL &&
          (fl_last_error() == FL_ERR_NO_SPACE || fl_last_error() == FL_ERR_DIR_FULL));
    fl_shutdown();
}

/* 7: the special-entry fixture (volume label, hidden/system, aliases) */
static void case_specials(void) {
    load("f32x");
    attach();
    CHECK(kind("/a long filename.txt") == FL_LOOKUP_FILE);
    CHECK(kind("/ALONGF~1.TXT") == FL_LOOKUP_FILE);
    CHECK(kind("/NOPE.TXT") == FL_LOOKUP_NONE);
    make("/another long name.txt");
    attach();
    CHECK(kind("/ANOTHER LONG NAME.TXT") == FL_LOOKUP_FILE);
    fl_shutdown();
}

/* 8 (Stage 6A.5-A): a run that consumes the marker and ends at the last slot
 * of a sector: the successor is slot 0 of the next sector -- a cluster
 * boundary (FAT32, 512-byte clusters), the end of the chain, and a sector
 * boundary inside the FAT16 fixed root */
static uint32_t next_cluster(uint32_t c) {
    return *(uint32_t *)(img + (size_t)geo.fat_active_lba * 512U + (size_t)c * 4U) & 0x0FFFFFFFu;
}
static void two_cluster_dir(uint32_t *c1, uint32_t *c2) {
    char p[16];
    int i;
    load("f32");
    attach();
    CHECK(fl_createdirectory("/B") == 1);
    for (i = 0; i < 9; ++i) { snprintf(p, sizeof(p), "/B/F%d.TXT", i); make(p); }   /* 18 slots: 2 clusters */
    attach();
    *c1 = dir_cluster("/B");
    *c2 = next_cluster(*c1);
    CHECK(*c2 >= 2 && *c2 < 0x0FFFFFF0u && next_cluster(*c2) >= 0x0FFFFFF8u);
    /* marker at slot 14 of cluster 1 (F7 removed by zeroing), cluster 2 empty */
    memset(slot_at(clus_lba(*c1), 14), 0, 64);
    memset(img + (size_t)clus_lba(*c2) * 512U, 0, 512);
    attach();
    CHECK(kind("/B/F6.TXT") == FL_LOOKUP_FILE && kind("/B/F7.TXT") == FL_LOOKUP_NONE);
}
static void case_boundary(void) {
    uint32_t c1, c2, w;
    void *h;
    int m, k;

    /* successor = blank slot 0 of the next cluster: accepted, marker moves there */
    two_cluster_dir(&c1, &c2);
    make("/B/N.TXT");                                       /* slots 14-15 of cluster 1 */
    attach();
    CHECK(slot_at(clus_lba(c1), 15)[0] != 0 && slot_at(clus_lba(c2), 0)[0] == 0x00);
    CHECK(kind("/B/N.TXT") == FL_LOOKUP_FILE && count_listing("/B", NULL) == 8);
    fl_shutdown();

    /* successor = stale entry in slot 0 of the next cluster */
    two_cluster_dir(&c1, &c2);
    raw_sfn(slot_at(clus_lba(c2), 0), "STALE   TXT");
    attach();
    w = writes;
    h = fl_fcreate("/B/N.TXT");
#if FATFS_DIR_EOD
    CHECK(h == NULL && fl_last_error() == FL_ERR_CHAIN && writes == w);
    CHECK(kind("/B/STALE.TXT") == FL_LOOKUP_NONE);
#else
    CHECK(h != NULL && fl_fclose(h) == 0 && kind("/B/STALE.TXT") == FL_LOOKUP_FILE);
#endif
    fl_shutdown();

    /* a stale entry farther beyond: accepted, and it stays beyond the marker */
    two_cluster_dir(&c1, &c2);
    raw_sfn(slot_at(clus_lba(c2), 5), "STALE   TXT");
    attach();
    make("/B/N.TXT");
    attach();
    CHECK(kind("/B/N.TXT") == FL_LOOKUP_FILE);
#if FATFS_DIR_EOD
    CHECK(kind("/B/STALE.TXT") == FL_LOOKUP_NONE);
    make("/B/O.TXT");                                       /* cluster 2 slots 0-1; slot 2 blank */
    attach();
    CHECK(kind("/B/O.TXT") == FL_LOOKUP_FILE && kind("/B/STALE.TXT") == FL_LOOKUP_NONE);
#else
    CHECK(kind("/B/STALE.TXT") == FL_LOOKUP_FILE);
#endif
    fl_shutdown();

    /* the run ends at the last slot of the chain: no successor, no marker
     * remains, no growth; the full directory is then scanned to its end */
    two_cluster_dir(&c1, &c2);
    memset(slot_at(clus_lba(c2), 0), 0xE5, 1);             /* keep cluster 2 as a used region */
    for (k = 0; k < 14; ++k) raw_sfn(slot_at(clus_lba(c2), k), "FILLER  TXT");
    for (k = 0; k < 14; ++k) slot_at(clus_lba(c2), k)[6] = (unsigned char)('A' + k);
    attach();
#if FATFS_DIR_EOD
    CHECK(kind("/B/FILLERA.TXT") == FL_LOOKUP_NONE);        /* beyond the marker in cluster 1 */
#else
    CHECK(kind("/B/FILLERA.TXT") == FL_LOOKUP_FILE);        /* reference: every slot */
#endif
    fl_shutdown();
    two_cluster_dir(&c1, &c2);                              /* clean variant: cluster 1 full */
    raw_sfn(slot_at(clus_lba(c1), 14), "P14     TXT");
    raw_sfn(slot_at(clus_lba(c1), 15), "P15     TXT");
    for (k = 0; k < 14; ++k) { raw_sfn(slot_at(clus_lba(c2), k), "FILLER  TXT"); slot_at(clus_lba(c2), k)[6] = (unsigned char)('A' + k); }
    attach();                                               /* marker at cluster 2 slot 14 */
    w = writes;
    make("/B/N.TXT");                                       /* slots 14-15: run ends the chain */
    attach();
    CHECK(kind("/B/N.TXT") == FL_LOOKUP_FILE && kind("/B/FILLERN.TXT") == FL_LOOKUP_FILE);
    CHECK(next_cluster(c2) >= 0x0FFFFFF8u);                 /* no growth */
    CHECK(kind("/B/MISSING.TXT") == FL_LOOKUP_NONE);        /* scans the full chain, no marker */
    (void)w;
    fl_shutdown();

    /* FAT16 fixed root: a sector boundary inside the root region */
    load("f16");
    attach();
    m = first_blank(geo.root_lba);
    CHECK(m >= 0);
    /* fill slots up to 13 of the first root sector, leave 14-15 for the run */
    for (k = m; k < 14; ++k) { raw_sfn(slot_at(geo.root_lba, k), "PAD     TXT"); slot_at(geo.root_lba, k)[3] = (unsigned char)('A' + k); }
    raw_sfn(slot_at(geo.root_lba + 1, 0), "STALE   TXT");    /* successor in root sector 2 */
    attach();
    w = writes;
    h = fl_fcreate("/N.TXT");
#if FATFS_DIR_EOD
    CHECK(h == NULL && fl_last_error() == FL_ERR_CHAIN && writes == w);
    memset(slot_at(geo.root_lba + 1, 0), 0, 32);            /* now blank: accepted */
    attach();
    make("/N.TXT");
    attach();
    CHECK(kind("/N.TXT") == FL_LOOKUP_FILE && slot_at(geo.root_lba + 1, 0)[0] == 0x00);
#else
    CHECK(h != NULL && fl_fclose(h) == 0);
#endif
    fl_shutdown();
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(fixture_dir, sizeof(fixture_dir), "%s", argv[1]);
    printf("test_dir_eod: FATFS_DIR_EOD=%d\n", FATFS_DIR_EOD);
    case_basic();           printf("PASS basic (empty, partial, deleted before live, reuse, EXISTS)\n");
    case_lfn();             printf("PASS lfn (runs across sector/cluster boundaries, collisions, tails)\n");
    case_full_and_growth(); printf("PASS full chain without marker, growth, trailing run + growth\n");
    case_stale();           printf("PASS stale entries beyond the marker, successor rule\n");
    case_reads();           printf("PASS early termination reads (multi-cluster directory)\n");
    case_fat16();           printf("PASS FAT16 fixed root, full roots\n");
    case_specials();        printf("PASS special entries fixture\n");
    case_boundary();        printf("PASS marker relocation at sector/cluster boundaries and chain end\n");
    printf("test_dir_eod: ALL PASS (%u checks)\n", checks);
    free(img);
    return 0;
}
