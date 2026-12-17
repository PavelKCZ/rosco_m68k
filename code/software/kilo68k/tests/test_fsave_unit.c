/* FIO-SAVE I2 unit tests of the pure fsave.c helpers: path rules N1-N7,
 * raw medium validation order and arithmetic (R0-R10), snapshot checks (R11),
 * fence construction (G19) and fence boundaries (H-FEN). Synthetic inputs;
 * the FAT library is not involved. BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sdfat.h>
#include "fsave.h"
#include <fat_table.h>

int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }
/* fileio.c / fsave.c link dependencies that these tests never reach */
bool SD_check_support(void) { return false; }
SDInitStatus SD_initialize(SDCard *sd) { (void)sd; return SD_INIT_IDLE_FAILED; }
bool SD_read_block(SDCard *sd, uint32_t b, void *buf) { (void)sd; (void)b; (void)buf; return false; }
bool SD_write_block(SDCard *sd, uint32_t b, void *buf) { (void)sd; (void)b; (void)buf; return false; }
uint32_t SD_get_size(SDCard *sd) { (void)sd; return 0; }
int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) { (void)rd; (void)wr; return -1; }
void fl_shutdown(void) {}
int fl_last_error(void) { return 0; }
int fl_last_rollback_error(void) { return 0; }
int fl_get_geometry(struct fl_geometry *g) { (void)g; return -1; }
/* Stage 3D: replacement entry points (not reached by the unit cases) */
int fl_exchange(const char *a, const char *b, int *o) { (void)a; (void)b; *o = 0; return -1; }
int fl_exchange_check(const char *a, const char *b) { (void)a; (void)b; return -1; }
int fl_free_clusters_at_least(uint32 need) { (void)need; return -1; }
int fl_remove(const char *p) { (void)p; return -1; }
int fl_lookup(const char *p, int pol, struct fl_lookup_result *o) { (void)p; (void)pol; (void)o; return -1; }
void *fl_fopen(const char *p, const char *m) { (void)p; (void)m; return NULL; }
void *fl_fcreate(const char *p) { (void)p; return NULL; }
int fl_fclose(void *f) { (void)f; return -1; }
int fl_fseek(void *f, long o, int w) { (void)f; (void)o; (void)w; return -1; }
long fl_ftell(void *f) { (void)f; return -1; }
int fl_fread(void *b, int s, int c, void *f) { (void)b; (void)s; (void)c; (void)f; return -1; }
int fl_fwrite(const void *b, int s, int c, void *f) { (void)b; (void)s; (void)c; (void)f; return -1; }

static unsigned int checks;
#define CHECK(c) do { assert(c); ++checks; } while (0)

/* ---- synthetic medium: sector 0 and one BPB sector ---- */
static uint8_t s0[512], bpb[512];
static uint32_t reads, read_log[8], bpb_lba;
static int superfloppy;

static int reader(void *ctx, uint32_t lba, uint8_t *buf) {
    (void)ctx;
    if (reads < 8) read_log[reads] = lba;
    ++reads;
    if (lba == 0) memcpy(buf, superfloppy ? bpb : s0, 512);
    else if (lba == bpb_lba) memcpy(buf, bpb, 512);
    else memset(buf, 0, 512);
    return 1;
}
static void p16(uint8_t *b, unsigned o, unsigned v) { b[o] = (uint8_t)v; b[o + 1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *b, unsigned o, uint32_t v) { unsigned k; for (k = 0; k < 4; ++k) b[o + k] = (uint8_t)(v >> (8 * k)); }

/* FAT32: vol 2048, 69632 sectors, spc 1, rsvd 32, 2 FATs of 536 */
static void fat32(void) {
    memset(s0, 0, 512); memset(bpb, 0, 512);
    superfloppy = 0;
    bpb_lba = 2048;
    s0[450] = 0x0C; p32(s0, 454, 2048); p32(s0, 458, 69632); s0[510] = 0x55; s0[511] = 0xAA;
    bpb[0] = 0xEB; p16(bpb, 11, 512); bpb[13] = 1; p16(bpb, 14, 32); bpb[16] = 2;
    p32(bpb, 32, 69632); p32(bpb, 36, 536); p32(bpb, 44, 2); p16(bpb, 48, 1); p16(bpb, 50, 6);
    bpb[510] = 0x55; bpb[511] = 0xAA;
    reads = 0;
}
/* FAT16 superfloppy: 16384 sectors, spc 1, rsvd 4, 2 FATs of 64, 512 root entries */
static void fat16sf(void) {
    memset(s0, 0, 512); memset(bpb, 0, 512);
    superfloppy = 1;
    bpb_lba = 0;
    bpb[0] = 0xEB; p16(bpb, 11, 512); bpb[13] = 1; p16(bpb, 14, 4); bpb[16] = 2; p16(bpb, 17, 512);
    p16(bpb, 19, 16384); p16(bpb, 22, 64); bpb[510] = 0x55; bpb[511] = 0xAA;
    reads = 0;
}

static unsigned int probe(uint32_t card, struct fsave_raw *a) {
    return fsave_probe_raw(1, card, reader, NULL, (uint8_t[512]){0}, a);
}

/* A library snapshot that matches a probed raw layout. */
static void snapshot_of(const struct fsave_raw *a, struct fl_geometry *g, uint32_t gen) {
    memset(g, 0, sizeof(*g));
    g->generation = gen;
    g->writable = 1;
    g->fat_type = a->type;
    g->mbr_layout = a->layout == 1;
    g->part_type = a->e1_type; g->part_lba = a->e1_lba; g->part_count = a->e1_count;
    g->lba_begin = a->vol; g->total_sectors = a->tot; g->bytes_per_sector = 512;
    g->sectors_per_cluster = a->spc; g->reserved_sectors = a->rsvd; g->num_fats_bpb = a->nfats;
    g->fat_sectors = a->fatsz; g->raw_fatsz16 = a->fatsz16; g->raw_rootentcnt = a->rootent;
    g->raw_totsec16 = a->totsec16; g->count_of_clusters = a->clusters; g->fat_region_lba = a->fat_region;
    g->data_lba = a->data_lba;
    g->max_cluster = a->clusters + 1;
    if (a->type == 16) {
        g->mirrored = 1; g->fat_copies_maintained = a->nfats; g->fat_active_lba = a->fat_region;
        g->root_lba = a->root_lba; g->root_sectors = a->rootsec; g->root_entry_count = a->rootent;
        g->fsinfo_state = FATFS_FSINFO_NOT_APPLICABLE;
    } else {
        g->ext_flags = a->ext; g->mirrored = !(a->ext & 0x80);
        g->active_fat = g->mirrored ? 0 : (a->ext & 0x0F);
        g->fat_copies_maintained = g->mirrored ? a->nfats : 1;
        g->fat_active_lba = a->fat_region + g->active_fat * a->fatsz;
        g->root_cluster = a->rootclus; g->fsinfo_sector = a->fsinfo; g->backup_boot_sector = a->bkboot;
        g->fsinfo_state = FATFS_FSINFO_VALID;
    }
}

static void test_paths(void) {
    static const struct { const char *p; enum fsave_reason r; } t[] = {
        {"/a.txt", FR_NONE}, {"/my notes.txt", FR_NONE}, {"/ x", FR_NONE}, {"/.profile", FR_NONE},
        {"/...txt", FR_NONE}, {"/a .txt", FR_NONE}, {"/a+b.c", FR_NONE}, {"/d/e/f.g", FR_NONE},
        {"/CONSOLE.txt", FR_NONE}, {"/COM0", FR_NONE}, {"/COM10", FR_NONE}, {"/con2.txt", FR_NONE},
        {"", FR_BADPATH}, {"/", FR_BADPATH}, {"a", FR_BADPATH}, {"//a", FR_BADPATH}, {"/a//b", FR_BADPATH},
        {"/a/", FR_BADPATH}, {"/a\tb", FR_BADPATH}, {"/a\x7f", FR_BADPATH},
        {"/a?", FR_BADNAME}, {"/a|b", FR_BADNAME}, {"/a\"b", FR_BADNAME}, {"/a<b", FR_BADNAME},
        {"/a>b", FR_BADNAME}, {"/x.", FR_BADNAME}, {"/x ", FR_BADNAME}, {"/./x", FR_BADNAME},
        {"/../x", FR_BADNAME}, {"/d /x", FR_BADNAME},
        {"/   .txt", FR_NAMEUNSUP}, {"/. .c", FR_NAMEUNSUP}, {"/ .x", FR_NAMEUNSUP},
        {"/CON", FR_RESERVED}, {"/con.txt", FR_RESERVED}, {"/aux.a.b", FR_RESERVED}, {"/Lpt1", FR_RESERVED},
        {"/COM9.c", FR_RESERVED}, {"/d/nul", FR_RESERVED},
    };
    static char p[300];
    unsigned int i;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); ++i) {
        enum fsave_reason r = fsave_check_path(t[i].p);
        if (r != t[i].r) { fprintf(stderr, "path '%s': %d expected %d\n", t[i].p, r, t[i].r); assert(0); }
        ++checks;
    }
    memset(p, 'a', 299); p[0] = '/'; p[299] = 0;
    p[255] = 0; CHECK(fsave_check_path(p) == FR_NONE);
    p[255] = 'a'; p[256] = 0; CHECK(fsave_check_path(p) == FR_TOOLONG);
    CHECK(fsave_check_path(NULL) == FR_BADPATH);
}

static void test_probe(void) {
    struct fsave_raw a;
    struct fl_geometry g;
    struct fsave_fence f;
    uint8_t field;
    /* R0: status and value separate; no read before the capacity */
    fat32(); CHECK(fsave_probe_raw(0, 71680, reader, NULL, (uint8_t[512]){0}, &a) == 1 && reads == 0);
    fat32(); CHECK(probe(0, &a) == 1 && reads == 0);
    /* valid layouts */
    fat32(); CHECK(probe(71680, &a) == 0 && a.type == 32 && a.layout == 1 && reads == 2);
    CHECK(read_log[0] == 0 && read_log[1] == 2048);
    snapshot_of(&a, &g, 5);
    CHECK(fsave_check_snapshot(&a, &g, 1, 4, &field) == 0);
    CHECK(fsave_build_fence(&a, &g, &f) == 0);
    CHECK(f.fsinfo_lba == 2049 && f.fat_lo == 2080 && f.fat_hi == 2080 + 1072 && f.data_lo == 2080 + 1072);
    CHECK(f.root_lo == 0 && f.root_hi == 0 && f.max_count == 8 && f.vol_end == 71680);
    fat16sf(); CHECK(probe(16384, &a) == 0 && a.type == 16 && a.layout == 2 && reads == 1);
    snapshot_of(&a, &g, 1);
    CHECK(fsave_check_snapshot(&a, &g, 1, 0, &field) == 0 && fsave_build_fence(&a, &g, &f) == 0);
    CHECK(f.fsinfo_lba == 0 && f.fat_lo == 4 && f.fat_hi == 132 && f.root_lo == 132 && f.root_hi == 164 &&
          f.data_lo == 164);
    /* no BPB read outside the card, incl. overflow */
    fat32(); p32(s0, 454, 71680); CHECK(probe(71680, &a) == 4 && reads == 1);
    fat32(); p32(s0, 454, 0xFFFFFFF0UL); p32(s0, 458, 0x20); CHECK(probe(71680, &a) == 4 && reads == 1);
    /* zero divisors and invalid fields: G05, no division by zero (UBSan) */
    fat32(); bpb[13] = 0; CHECK(probe(71680, &a) == 5);
    fat32(); bpb[13] = 6; CHECK(probe(71680, &a) == 5);
    fat32(); bpb[16] = 0; CHECK(probe(71680, &a) == 5);
    fat32(); p16(bpb, 11, 0); CHECK(probe(71680, &a) == 5);
    fat32(); p32(bpb, 36, 0); CHECK(probe(71680, &a) == 5);
    fat32(); p32(bpb, 32, 0); CHECK(probe(71680, &a) == 5);
    fat32(); p32(bpb, 36, 0xFFFFFFFFUL); CHECK(probe(71680, &a) == 5);          /* mul overflow */
    fat32(); p16(bpb, 14, 0xFFFF); p32(bpb, 36, 0x7FFFFFFFUL); bpb[16] = 1;
    CHECK(probe(71680, &a) == 5);                                              /* add overflow */
    fat16sf(); p16(bpb, 17, 0xFFFF); CHECK(probe(16384, &a) == 5);             /* rootent*32 % 512 */
    fat16sf(); p16(bpb, 17, 0); CHECK(probe(16384, &a) == 5);
    /* overlapping and malformed partition entries */
    fat32(); s0[462 + 4] = 0x0B; p32(s0, 462 + 8, 2047); p32(s0, 462 + 12, 2); CHECK(probe(71680, &a) == 4);
    fat32(); s0[462 + 4] = 0x0B; p32(s0, 462 + 8, 1); p32(s0, 462 + 12, 0); CHECK(probe(71680, &a) == 4);
    fat32(); s0[462 + 4] = 0x0B; p32(s0, 462 + 8, 0); p32(s0, 462 + 12, 5); CHECK(probe(71680, &a) == 4);
    fat32(); s0[462 + 4] = 0x0B; p32(s0, 462 + 8, 0xFFFFFFFFUL); p32(s0, 462 + 12, 5); CHECK(probe(71680, &a) == 4);
    fat32(); s0[462 + 4] = 0x0B; p32(s0, 462 + 8, 1); p32(s0, 462 + 12, 2047); CHECK(probe(71680, &a) == 0);
    fat32(); s0[462] = 0x7F; CHECK(probe(71680, &a) == 4);
    /* FSInfo / backup boot (relative numbers) */
    fat32(); p16(bpb, 50, 0); CHECK(probe(71680, &a) == 0);
    fat32(); p16(bpb, 50, 0xFFFF); CHECK(probe(71680, &a) == 0);
    fat32(); p16(bpb, 50, 29); CHECK(probe(71680, &a) == 0);                    /* 29..31 inside 32 */
    fat32(); p16(bpb, 50, 30); CHECK(probe(71680, &a) == 16);
    fat32(); p16(bpb, 48, 7); CHECK(probe(71680, &a) == 16);
    fat32(); p16(bpb, 48, 9); CHECK(probe(71680, &a) == 0);
    /* snapshot checks: each perturbation refused */
    fat32(); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 9);
    { struct fl_geometry h = g; h.max_cluster = a.clusters + 2; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 25); }
    { struct fl_geometry h = g; h.fsinfo_state = FATFS_FSINFO_INVALID; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 16); }
    { struct fl_geometry h = g; h.fsinfo_state = FATFS_FSINFO_UNAVAILABLE; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 16); }
    { struct fl_geometry h = g; h.fsinfo_state = FATFS_FSINFO_UNCLASSIFIED; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 16); }
    { struct fl_geometry h = g; CHECK(fsave_check_snapshot(&a, &h, 0, 8, &field) == 17); }        /* not writable */
    { struct fl_geometry h = g; h.shutdown_since_attach = 1; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 17); }
    { struct fl_geometry h = g; CHECK(fsave_check_snapshot(&a, &h, 1, 9, &field) == 17); }        /* stale generation */
    { struct fl_geometry h = g; h.generation = 0; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 17); }
    { struct fl_geometry h = g; h.part_lba = 2047; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 4); }
    { struct fl_geometry h = g; h.part_count = 1; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 5); }
    { struct fl_geometry h = g; h.ext_flags = 0x81; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 19); }
    { struct fl_geometry h = g; h.root_cluster = 3; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 22); }
    { struct fl_geometry h = g; h.fsinfo_sector = 2; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 23); }
    { struct fl_geometry h = g; h.backup_boot_sector = 7; CHECK(fsave_check_snapshot(&a, &h, 1, 8, &field) == 6 && field == 23); }
    /* FAT capacity too small for the cluster count (G10) */
    fat32(); p32(bpb, 36, 500); p32(bpb, 32, 67032); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 2);
    CHECK(fsave_check_snapshot(&a, &g, 1, 1, &field) == 10);
    /* geometry equality ignores only generation/writable/shutdown */
    fat32(); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 2);
    { struct fl_geometry h = g; h.generation = 7; h.writable = 1; h.shutdown_since_attach = 1; CHECK(fsave_geometry_equal(&g, &h)); }
    { struct fl_geometry h = g; h.data_lba++; CHECK(!fsave_geometry_equal(&g, &h)); }
}

static void test_fence(void) {
    struct fsave_raw a;
    struct fl_geometry g;
    struct fsave_fence f;
    fat32(); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 1); assert(fsave_build_fence(&a, &g, &f) == 0);
    /* boundaries (H-FEN-01..15) */
    CHECK(!fsave_fence_allows(&f, 0, 1));                 /* MBR */
    CHECK(!fsave_fence_allows(&f, 2048, 1));              /* boot sector */
    CHECK(fsave_fence_allows(&f, 2049, 1));               /* FSInfo */
    CHECK(!fsave_fence_allows(&f, 2049, 2));              /* FSInfo is single-sector */
    CHECK(!fsave_fence_allows(&f, 2048 + 6, 1) && !fsave_fence_allows(&f, 2048 + 7, 1) &&
          !fsave_fence_allows(&f, 2048 + 8, 1));          /* backup boot area */
    CHECK(!fsave_fence_allows(&f, 2079, 1));              /* last reserved */
    CHECK(fsave_fence_allows(&f, 2080, 8) && fsave_fence_allows(&f, 2080 + 1072 - 8, 8));
    CHECK(!fsave_fence_allows(&f, 2080 + 1071, 2));       /* a request may not span two intervals */
    CHECK(fsave_fence_allows(&f, f.data_hi - 1, 1) && !fsave_fence_allows(&f, f.data_hi - 1, 2));
    CHECK(!fsave_fence_allows(&f, f.data_hi, 1) && !fsave_fence_allows(&f, 71680, 1));
    CHECK(!fsave_fence_allows(&f, 0xFFFFFFFFUL, 2));      /* overflow */
    CHECK(!fsave_fence_allows(&f, f.data_lo, 0));         /* zero count */
    /* non-mirrored: only the active copy */
    fat32(); p16(bpb, 40, 0x81); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 1); assert(fsave_build_fence(&a, &g, &f) == 0);
    CHECK(f.fat_lo == 2080 + 536 && f.fat_hi == 2080 + 1072);
    CHECK(!fsave_fence_allows(&f, 2080, 1) && !fsave_fence_allows(&f, 2080 + 535, 1));
    CHECK(fsave_fence_allows(&f, 2080 + 536, 1));
    /* G19 self-check: empty or misordered intervals */
    fat32(); assert(probe(71680, &a) == 0); snapshot_of(&a, &g, 1);
    { struct fl_geometry h = g; h.max_cluster = 1; CHECK(fsave_build_fence(&a, &h, &f) == 19); }
    { struct fsave_raw b = a; b.data_lba += 1; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
    { struct fsave_raw b = a; b.fatsz = 0; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
    { struct fsave_raw b = a; b.vol_end = b.data_full_end - 1; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
    { struct fsave_raw b = a; b.card = b.vol_end - 1; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
    { struct fsave_raw b = a; b.fsinfo = 0; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
    fat16sf(); assert(probe(16384, &a) == 0); snapshot_of(&a, &g, 1);
    { struct fsave_raw b = a; b.rootsec = 0; CHECK(fsave_build_fence(&b, &g, &f) == 19); }
}

int main(void) {
    test_paths();
    test_probe();
    test_fence();
    printf("fsave unit tests passed: %u checks\n", checks);
    return 0;
}
