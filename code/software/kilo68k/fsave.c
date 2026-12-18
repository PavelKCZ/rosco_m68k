/* Kilo68k Save As storage core (FIO-SAVE I2). BSD-2-Clause; see LICENSE.
 * Specification: FIO-SAVE-S1-R2 §5-§10, S1-R2-R1 (A3-A8) and the final
 * reviewer clarifications RV-S1R2-R1-01..04 (recorded in the I1-I4 report).
 *
 * Library facts relied on (L1 at d13c7987, see S1-R2 §3):
 * - fl_fcreate never opens an existing entry; its preflight is write-free,
 *   later failures may leave metadata changes (not transactional).
 * - fl_lookup never writes; it refuses with FL_ERR_BUSY while FAT windows
 *   are dirty. fl_fopen("r") may write dirty FAT windows back, so it is used
 *   only on read-only attaches here.
 * - fl_fclose always releases the handle; fl_shutdown abandons unwritable
 *   FAT windows when no file is open, so a later read-only attach is allowed.
 * - The target library is built with fat_custom.h (FAT_BUFFER_SECTORS 8):
 *   one FAT window write-back hands up to 8 sectors to the write callback.
 *   This application is compiled without that file, so FL_FILE fields after
 *   shortfilename have a different layout here and are never read.
 */
#include <stddef.h>
#include <string.h>
#include "fsave.h"
#include "perf.h"
#include <fat_table.h>   /* FATFS_FSINFO_* (after fsave.h: needs struct fatfs) */

#define SECTOR 512U
/* Largest FAT write-back request (fat_custom.h FAT_BUFFER_SECTORS). */
#define FSAVE_FAT_WINDOW_MAX 8U

enum phase { PH_IDLE = 0, PH_RO, PH_RW_ATTACH, PH_RW_CHECK, PH_RW_WRITE, PH_RW_CLEANUP,
             PH_DETACHED, PH_VERIFY };

static unsigned char wbuf[SECTOR] __attribute__((aligned(4)));
static unsigned char vbuf[SECTOR] __attribute__((aligned(4)));
static unsigned char l3_buf[SECTOR] __attribute__((aligned(4)));
static unsigned char probe_buf[SECTOR] __attribute__((aligned(4)));

static int writes_blocked;
static int gate_open;
static uint8_t gate_cause;
static enum phase phase;
static struct fsave_fence fence;
static struct fsave_report *rep;     /* report of the running operation */
static struct fsave_raw raw_ro, raw_rw, raw_v;
static struct fl_geometry geo_ro, geo_rw, geo_v;
static char parent_path[FIO_PATH_MAX + 1U];

int fsave_writes_blocked(void) { return writes_blocked; }

#ifdef KILO_FSAVE_TEST_HOOKS
void fsave_test_reset(void) {
    writes_blocked = 0;
    gate_open = 0;
    gate_cause = GC_NONE;
    phase = PH_IDLE;
}
#endif

/* ---------------------------------------------------------------- gate --- */

/* Record the first cause, close the gate, set the session latch. */
static void lock_cause(uint8_t cause, uint32_t lba) {
    gate_open = 0;
    if (gate_cause == GC_NONE) {
        gate_cause = cause;
        if (rep) { rep->gate_cause = cause; rep->fail_lba = lba; }
    }
    writes_blocked = 1;
}

/* Normal end of the writable phase: closed, no cause, latch unchanged. */
static void lock_end_of_rw(void) {
    gate_open = 0;
    phase = PH_DETACHED;
}

/* The target cstdlib has no memcmp: a local byte comparison. */
static int bytes_equal(const void *a, const void *b, uint32_t n) {
    const unsigned char *x = a, *y = b;
    while (n--) if (*x++ != *y++) return 0;
    return 1;
}

static int physical_cause(void) {
    return gate_cause != GC_NONE && gate_cause != GC_LIB;
}

static int fsave_media_write(uint32 sector, uint8 *buffer, uint32 count) {
    uint32 i;
    struct fsave_counters *w = &rep->w;
    ++w->callbacks;
    if (!gate_open || (phase != PH_RW_WRITE && phase != PH_RW_CLEANUP)) {
        ++w->rejected; PERF_INC(wr_rejected);
        /* RV-S1R2-R1-02: a write request while the gate is closed without a
         * recorded cause is a contract violation; it is never passed on. */
        if (gate_cause == GC_NONE) {
            ++w->unexpected;
            lock_cause(GC_INTERNAL, sector);
        }
        return 0;
    }
    if (count == 0 || count > fence.max_count) {
        ++w->rejected; PERF_INC(wr_rejected); ++w->fence_violations;
        lock_cause(GC_BOUNDS, sector);
        return 0;
    }
    if (!fsave_fence_allows(&fence, sector, count)) {
        ++w->rejected; PERF_INC(wr_rejected); ++w->fence_violations;
        lock_cause(GC_FENCE, sector);
        return 0;
    }
    for (i = 0; i < count; ++i) {
        uint8 *src = buffer + i * SECTOR;
        ++w->attempted;
        if (!PERF_SD_WRITE(SD_write_block(fio_card(), sector + i, src))) { lock_cause(GC_FW, sector + i); return 0; }
        ++w->fw_ok;
        PERF_INC(rd_l3);
        if (!PERF_SD_READ(SD_read_block(fio_card(), sector + i, l3_buf))) {
            ++w->l3_read_fail;
            lock_cause(GC_L3_READ, sector + i);
            return 0;
        }
        if (!bytes_equal(l3_buf, src, SECTOR)) {
            ++w->l3_mismatch;
            lock_cause(GC_L3_DIFF, sector + i);
            return 0;
        }
        ++w->l3_ok;
    }
    return 1;
}

/* --------------------------------------------------------------- fence --- */

static int within(uint32_t s, uint32_t c, uint32_t lo, uint32_t hi) {
    return lo < hi && lo <= s && s < hi && c <= hi - s;
}

int fsave_fence_allows(const struct fsave_fence *f, uint32_t sector, uint32_t count) {
    if (count == 0 || sector > 0xFFFFFFFFUL - count) return 0;
    if (sector + count > f->vol_end || sector + count > f->card) return 0;
    if (count == 1 && f->fsinfo_lba && sector == f->fsinfo_lba) return 1;
    return within(sector, count, f->fat_lo, f->fat_hi) ||
           within(sector, count, f->root_lo, f->root_hi) ||
           within(sector, count, f->data_lo, f->data_hi);
}

/* ---------------------------------------------------------- arithmetic --- */

static int add_ok(uint32_t a, uint32_t b, uint32_t *r) {
    if (a > 0xFFFFFFFFUL - b) return 0;
    *r = a + b;
    return 1;
}

static int mul_ok(uint32_t a, uint32_t b, uint32_t *r) {
    if (b != 0 && a > 0xFFFFFFFFUL / b) return 0;
    *r = a * b;
    return 1;
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ------------------------------------------------- R0-R10 raw validation --- */

unsigned int fsave_probe_raw(int card_ok, uint32_t card, fsave_read_fn read, void *context,
                             uint8_t *buf, struct fsave_raw *a) {
    uint32_t t1, dsz;
    unsigned int k;
    memset(a, 0, sizeof(*a));
    /* R0: separate status and value; no read before the capacity is known */
    if (!card_ok || card == 0) return 1;                          /* G01 */
    a->card = card;
    /* R1-R2: sector 0 (LBA 0 < card) */
    if (!read(context, 0, buf)) return 2;                         /* G02 */
    if (buf[510] != 0x55 || buf[511] != 0xAA) return 2;
    a->s0_crc = fio_crc32(0, buf, SECTOR);
    a->e1_type = buf[450];
    a->e1_lba = le32(buf + 454);
    a->e1_count = le32(buf + 458);
    /* R3: layout (A5.2) */
    if (a->e1_type == 0x06 || a->e1_type == 0x0E || a->e1_type == 0x0B || a->e1_type == 0x0C)
        a->layout = 1;
    else if (a->e1_type == 0x00 && (buf[0] == 0xEB || buf[0] == 0xE9) && le16(buf + 11) == SECTOR)
        a->layout = 2;
    else return 3;                                                /* G03 */
    /* R4: partition table (A5.3, MBR only) */
    if (a->layout == 1) {
        /* R1 (RV-I1I4-04): every non-empty entry is validated first, then
         * all pairs are checked for overlap (half-open [lba, end)). */
        uint32_t lo[4], hi[4];
        unsigned int used[4], j;
        for (k = 0; k < 4; ++k) {
            const uint8_t *en = buf + 446 + 16 * k;
            uint8_t type = en[4];
            uint32_t lba = le32(en + 8), count = le32(en + 12), end;
            used[k] = 0;
            if (en[0] != 0x00 && en[0] != 0x80) return 4;         /* M1 */
            if (k != 0 && type == 0) continue;                    /* M4 */
            if (k != 0 && type == 0xEE) return 4;                 /* M3: hybrid GPT */
            if (lba < 1 || count < 1 || !add_ok(lba, count, &end) || end > card) return 4; /* M2/M3 */
            lo[k] = lba;
            hi[k] = end;
            used[k] = 1;
            if (k == 0) a->p_end = end;
        }
        for (k = 0; k < 4; ++k)
            for (j = k + 1U; j < 4; ++j)
                if (used[k] && used[j] && lo[k] < hi[j] && lo[j] < hi[k]) return 4;  /* overlap */
        a->vol = a->e1_lba;
    } else a->vol = 0;
    /* R5-R6: the BPB sector, only after its LBA is known to be inside the card */
    if (a->vol >= card) return 4;
    if (a->layout == 1 && !read(context, a->vol, buf)) return 2;
    a->bpb_crc = a->layout == 1 ? fio_crc32(0, buf, SECTOR) : a->s0_crc;
    /* R7: field validation before any derived arithmetic (A5.4) */
    a->byts = le16(buf + 11);
    a->spc = buf[13];
    a->rsvd = le16(buf + 14);
    a->nfats = buf[16];
    a->rootent = le16(buf + 17);
    a->totsec16 = le16(buf + 19);
    a->fatsz16 = le16(buf + 22);
    a->totsec32 = le32(buf + 32);
    a->fatsz32 = le32(buf + 36);
    a->ext = le16(buf + 40);
    a->rootclus = le32(buf + 44);
    a->fsinfo = le16(buf + 48);
    a->bkboot = le16(buf + 50);
    if (a->byts != SECTOR || le16(buf + 510) != 0xAA55) return 5;
    if (a->spc == 0 || (a->spc & (a->spc - 1U)) != 0) return 5;   /* nonzero power of two <= 128 */
    if (a->rsvd < 1 || (a->nfats != 1 && a->nfats != 2)) return 5;
    if (((uint32_t)a->rootent * 32U) % SECTOR != 0) return 5;
    a->fatsz = a->fatsz16 ? a->fatsz16 : a->fatsz32;
    a->tot = a->totsec16 ? a->totsec16 : a->totsec32;
    if (a->fatsz < 1 || a->tot < 1) return 5;
    /* R8: derived layout (A5.5); every step checked */
    a->rootsec = ((uint32_t)a->rootent * 32U) / SECTOR;
    if (!mul_ok(a->nfats, a->fatsz, &a->fats)) return 5;
    if (!add_ok(a->rsvd, a->fats, &t1) || !add_ok(t1, a->rootsec, &a->overhead)) return 5;
    if (a->tot <= a->overhead) return 5;
    a->clusters = (a->tot - a->overhead) / a->spc;
    if (a->clusters < 4085) return 5;                             /* FAT12 */
    a->type = a->clusters < 65525 ? 16 : 32;
    /* type-specific rules */
    if (a->type == 16) {
        if (a->rootent < 1 || a->fatsz16 == 0) return 5;
    } else {
        if (a->rsvd < 2 || a->fatsz16 != 0 || a->rootent != 0 || a->totsec16 != 0 ||
            a->fatsz32 == 0) return 5;
    }
    if (a->layout == 1) {                                         /* M5 */
        int t16 = a->e1_type == 0x06 || a->e1_type == 0x0E;
        if ((a->type == 16) != t16) return 4;
    }
    /* R9: absolute layout and bounds (A5.6) */
    if (!add_ok(a->vol, a->tot, &a->vol_end) || a->vol_end > card) return 7;
    if (a->layout == 1 && a->tot > a->e1_count) return 7;
    a->fat_region = a->vol + a->rsvd;
    a->fat_end = a->fat_region + a->fats;
    a->root_lba = a->type == 16 ? a->fat_end : 0;
    a->data_lba = a->fat_end + (a->type == 16 ? a->rootsec : 0);
    if (!mul_ok(a->clusters, a->spc, &dsz) || !add_ok(a->data_lba, dsz, &a->data_full_end) ||
        a->data_full_end > a->vol_end) return 7;
    /* R10: raw FSInfo and backup boot area (A5.7, FAT32) */
    if (a->type == 32) {
        uint32_t bk_end;
        if (a->fsinfo < 1 || a->fsinfo >= a->rsvd || a->fsinfo == 0xFFFF) return 16;     /* F1 */
        if (a->bkboot != 0 && a->bkboot != 0xFFFF) {                                      /* F2 */
            if (!add_ok(a->bkboot, 3, &bk_end) || bk_end > a->rsvd) return 16;
            if (!(a->fsinfo < a->bkboot || a->fsinfo >= bk_end)) return 16;
        }
    }
    return FSAVE_G_OK;
}

/* ------------------------------------------------ R11 snapshot checks --- */

unsigned int fsave_check_snapshot(const struct fsave_raw *a, const struct fl_geometry *g,
                                  int writable, uint32_t previous_generation, uint8_t *field) {
    uint32_t per, cap, max, reserved_first, active_lba;
    uint8_t mirrored, active;
#define FIELD(n, cond) do { if (!(cond)) { *field = (n); return 6; } } while (0)
    *field = 0;
    FIELD(1, g->fat_type == a->type);
    FIELD(2, g->mbr_layout == (a->layout == 1 ? 1 : 0));
    FIELD(3, g->part_type == a->e1_type);
    FIELD(4, g->part_lba == a->e1_lba);
    FIELD(5, g->part_count == a->e1_count);
    FIELD(6, g->lba_begin == a->vol);
    FIELD(7, g->total_sectors == a->tot);
    FIELD(8, g->bytes_per_sector == SECTOR);
    FIELD(9, g->sectors_per_cluster == a->spc);
    FIELD(10, g->reserved_sectors == a->rsvd);
    FIELD(11, g->num_fats_bpb == a->nfats);
    FIELD(12, g->fat_sectors == a->fatsz);
    FIELD(13, g->raw_fatsz16 == a->fatsz16 && g->raw_rootentcnt == a->rootent &&
              g->raw_totsec16 == a->totsec16);
    FIELD(14, g->count_of_clusters == a->clusters);
    FIELD(15, g->fat_region_lba == a->fat_region);
    if (a->type == 16) {
        FIELD(16, g->ext_flags == 0 && g->active_fat == 0 && g->mirrored == 1 &&
                  g->fat_copies_maintained == a->nfats && g->fat_active_lba == a->fat_region);
        FIELD(17, g->root_lba == a->root_lba && g->root_sectors == a->rootsec &&
                  g->root_entry_count == a->rootent && g->root_cluster == 0);
        FIELD(18, g->fsinfo_sector == 0 && g->backup_boot_sector == 0);
    } else {
        mirrored = (a->ext & 0x80) ? 0 : 1;
        active = mirrored ? 0 : (uint8_t)(a->ext & 0x0F);
        FIELD(19, g->ext_flags == a->ext);
        FIELD(20, g->mirrored == mirrored && g->active_fat == active && active < a->nfats);
        if (!mul_ok(active, a->fatsz, &active_lba) || !add_ok(active_lba, a->fat_region, &active_lba))
            return 6;
        FIELD(21, g->fat_copies_maintained == (mirrored ? a->nfats : 1) &&
                  g->fat_active_lba == active_lba);
        FIELD(22, g->root_lba == 0 && g->root_sectors == 0 && g->root_entry_count == 0 &&
                  g->root_cluster == a->rootclus);
        FIELD(23, g->fsinfo_sector == a->fsinfo && g->backup_boot_sector == a->bkboot);
    }
    FIELD(24, g->data_lba == a->data_lba);
    /* FAT capacity (G10) and the clamped maximum cluster (A5.8) */
    per = a->type == 16 ? 256U : 128U;
    if (!mul_ok(a->fatsz, per, &cap) || cap < a->clusters + 2U) return 10;
    reserved_first = a->type == 16 ? 0xFFF0UL : 0x0FFFFFF0UL;
    max = a->clusters + 1U;
    if (max > reserved_first - 1U) max = reserved_first - 1U;
    FIELD(25, g->max_cluster == max && max >= 2);
    if (a->type == 32) FIELD(26, g->root_cluster >= 2 && g->root_cluster <= g->max_cluster);
    /* FSInfo state (G15/G16): NOT_APPLICABLE for FAT16, VALID for FAT32 */
    if (a->type == 16 && g->fsinfo_state != FATFS_FSINFO_NOT_APPLICABLE) return 15;
    if (a->type == 32 && g->fsinfo_state != FATFS_FSINFO_VALID) return 16;
    /* G17: this attach event */
    if (g->writable != (writable ? 1 : 0) || g->shutdown_since_attach != 0 ||
        g->generation == 0 || g->generation == previous_generation) return 17;
#undef FIELD
    return FSAVE_G_OK;
}

/* ---------------------------------------------------- R12 the fence --- */

unsigned int fsave_build_fence(const struct fsave_raw *a, const struct fl_geometry *g,
                               struct fsave_fence *f) {
    uint32_t dlen, flen;
    memset(f, 0, sizeof(*f));
    if (g->max_cluster < 2 || !mul_ok(g->max_cluster - 1U, a->spc, &dlen)) return 19;
    f->data_lo = a->data_lba;
    if (!add_ok(f->data_lo, dlen, &f->data_hi)) return 19;
    f->fat_lo = g->mirrored ? a->fat_region : g->fat_active_lba;
    if (!mul_ok(g->mirrored ? a->nfats : 1U, a->fatsz, &flen) || !add_ok(f->fat_lo, flen, &f->fat_hi))
        return 19;
    if (a->type == 16) { f->root_lo = a->root_lba; f->root_hi = a->root_lba + a->rootsec; }
    f->fsinfo_lba = a->type == 32 ? a->vol + a->fsinfo : 0;
    f->max_count = a->spc > FSAVE_FAT_WINDOW_MAX ? a->spc : FSAVE_FAT_WINDOW_MAX;
    f->vol_end = a->vol_end;
    f->card = a->card;
    /* self-check (A5.9) */
    if (!(f->fat_lo < f->fat_hi && a->fat_region <= f->fat_lo && f->fat_hi <= a->fat_end)) return 19;
    if (a->type == 16) {
        if (!(f->root_lo < f->root_hi && f->root_lo == a->fat_end && f->root_hi == f->data_lo)) return 19;
    } else {
        if (f->data_lo != a->fat_end) return 19;
        if (!(a->vol < f->fsinfo_lba && f->fsinfo_lba < a->fat_region)) return 19;
    }
    if (!(f->data_lo < f->data_hi && f->data_hi <= a->data_full_end && a->data_full_end <= a->vol_end &&
          a->vol_end <= a->card)) return 19;
    if (a->layout == 1 && a->vol_end > a->p_end) return 19;
    return FSAVE_G_OK;
}

int fsave_geometry_equal(const struct fl_geometry *x, const struct fl_geometry *y) {
    struct fl_geometry a = *x, b = *y;
    a.generation = b.generation = 0;
    a.writable = b.writable = 0;
    a.shutdown_since_attach = b.shutdown_since_attach = 0;
    return bytes_equal(&a, &b, sizeof(a));
}

/* ------------------------------------------------------- path rules --- */

static int reserved_device(const char *name, uint32_t n) {
    static const char *const names[] = { "CON", "PRN", "AUX", "NUL" };
    char up[5];
    uint32_t i, base = 0;
    while (base < n && name[base] != '.') ++base;
    if (base < 3 || base > 4) return 0;
    for (i = 0; i < base; ++i) {
        char c = name[i];
        up[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    up[base] = '\0';
    if (base == 3) {
        for (i = 0; i < 4; ++i) if (strcmp(up, names[i]) == 0) return 1;
        return 0;
    }
    return (strncmp(up, "COM", 3) == 0 || strncmp(up, "LPT", 3) == 0) && up[3] >= '1' && up[3] <= '9';
}

/* SFN basis exists: the algorithm of fatfs_lfn_create_sfn_ex (fat_misc.c). */
static int has_sfn_basis(const char *name, uint32_t n) {
    uint32_t lead = 0, i, end;
    int dot = -1;
    while (lead < n && name[lead] == '.') ++lead;
    for (i = lead; i < n; ++i) if (name[i] == '.') dot = (int)i;
    end = dot >= 0 ? (uint32_t)dot : n;
    for (i = lead; i < end; ++i) if (name[i] != ' ' && name[i] != '.') return 1;
    return 0;
}

enum fsave_reason fsave_check_path(const char *p) {
    uint32_t n = 0, start, i;
    if (!p) return FR_BADPATH;
    while (p[n]) {
        unsigned char c = (unsigned char)p[n];
        if (c < 0x20 || c > 0x7E) return FR_BADPATH;                 /* N2 */
        if (++n > FIO_PATH_MAX) return FR_TOOLONG;                    /* N1 */
    }
    if (n == 0 || p[0] != '/' || p[n - 1] == '/' || n == 1) return FR_BADPATH;  /* N1, N3, N4 */
    start = 1;
    for (i = 1; i <= n; ++i) {
        if (i == n || p[i] == '/') {
            uint32_t len = i - start, k;
            const char *c = p + start;
            if (len == 0) return FR_BADPATH;                          /* "//" */
            for (k = 0; k < len; ++k) {                               /* N5 */
                char ch = c[k];
                if (ch == '"' || ch == '*' || ch == ':' || ch == '<' || ch == '>' ||
                    ch == '?' || ch == '\\' || ch == '|') return FR_BADNAME;
            }
            if (c[len - 1] == ' ' || c[len - 1] == '.') return FR_BADNAME;
            if (i == n) {                                             /* final component */
                if (!has_sfn_basis(c, len)) return FR_NAMEUNSUP;      /* N6 */
                if (reserved_device(c, len)) return FR_RESERVED;      /* N7 */
            }
            start = i + 1U;
        }
    }
    return FR_NONE;
}

/* ------------------------------------------------------ the operation --- */

static fio_service_fn svc;
static void *svc_ctx;

/* A8.3: after a transport failure no further service calls are made; the
 * storage sequence itself continues to its defined end. */
static void service(void) {
    if (!svc || rep->service_failed) return;
    if (PERF_SVC(svc(svc_ctx)) < 0) rep->service_failed = 1;
}

static int sd_read_ctx(void *context, uint32_t lba, uint8_t *buf) {
    (void)context;
    PERF_INC(rd_probe);
    return PERF_SD_READ(SD_read_block(fio_card(), lba, buf)) ? 1 : 0;
}

static void fail(enum fsave_stage stage, enum fsave_reason reason) {
    if (rep->stage == FS_NONE) {
        rep->stage = stage;
        rep->reason = reason;
    }
}

/* Fresh SD initialisation and raw validation; 0 on success. */
static int sd_probe(struct fsave_raw *a, enum fsave_stage stage) {
    uint32_t card;
    int card_ok;
    unsigned int g;
    if (!SD_check_support()) { fail(stage, FR_NOSD); return -1; }
    if (PERF_SD_INIT(SD_initialize(fio_card())) != SD_INIT_OK) { fail(stage, FR_SDINIT); return -1; }
    card = PERF_SD_CSD(SD_get_size(fio_card()));
    card_ok = card != 0;      /* SD_get_size reports failure as 0 (sdcard.c) */
    g = fsave_probe_raw(card_ok, card, sd_read_ctx, NULL, probe_buf, a);
    if (g != FSAVE_G_OK) {
        rep->geom_code = (uint8_t)g;
        fail(stage, g == 2 ? FR_PROBE : FR_GEOM);
        return -1;
    }
    return 0;
}

static enum fsave_reason lookup_reason(int code) {
    switch (code) {
    case FL_ERR_NOT_FOUND: return FR_NOPARENT;
    case FL_ERR_NOT_DIR: return FR_NOTDIR;
    case FL_ERR_AMBIGUOUS: return FR_AMBIG;
    case FL_ERR_READ: case FL_ERR_CHAIN: return FR_PROBE;
    case FL_ERR_ARG: return FR_BADNAME;
    default: return FR_INTERNAL;
    }
}

/* Parent DIR (start cluster, 0 for the root) and destination NONE. */
static int lookup_target(const char *path, enum fsave_stage stage, uint32_t *parent_cluster) {
    struct fl_lookup_result lk;
    uint32_t n = (uint32_t)strlen(path), slash = n;
    while (slash > 0 && path[slash - 1] != '/') --slash;
    *parent_cluster = 0;
    if (slash > 1) {
        memcpy(parent_path, path, slash - 1U);
        parent_path[slash - 1U] = '\0';
        if (fl_lookup(parent_path, FL_LOOKUP_STRICT, &lk) != 0) {
            rep->primary = fl_last_error();
            fail(stage, lookup_reason(rep->primary));
            return -1;
        }
        if (lk.kind == FL_LOOKUP_NONE) { fail(stage, FR_NOPARENT); return -1; }
        if (lk.kind != FL_LOOKUP_DIR) { fail(stage, FR_NOTDIR); return -1; }
        *parent_cluster = lk.start_cluster;
    }
    if (fl_lookup(path, FL_LOOKUP_STRICT, &lk) != 0) {
        rep->primary = fl_last_error();
        fail(stage, lookup_reason(rep->primary));
        return -1;
    }
    if (lk.kind == FL_LOOKUP_FILE) { fail(stage, FR_EXISTS); return -1; }
    if (lk.kind == FL_LOOKUP_DIR) { fail(stage, FR_ISDIR); return -1; }
    return 0;
}

static enum fsave_reason create_reason(int code) {
    switch (code) {
    case FL_ERR_EXISTS: return FR_EXISTS;
    case FL_ERR_NOT_FILE: return FR_ISDIR;
    case FL_ERR_NOT_FOUND: return FR_NOPARENT;
    case FL_ERR_NOT_DIR: return FR_NOTDIR;
    case FL_ERR_AMBIGUOUS: return FR_AMBIG;
    case FL_ERR_NAME: return FR_NAMEUNSUP;
    case FL_ERR_ARG: return FR_BADNAME;
    case FL_ERR_DIR_FULL: return FR_DIRFULL;
    case FL_ERR_NO_SPACE: return FR_NOSPACE;
    case FL_ERR_READ: case FL_ERR_CHAIN: return FR_PROBE;
    default: return FR_INTERNAL;
    }
}

static int counters_clean(void) {
    const struct fsave_counters *w = &rep->w;
    return w->rejected == 0 && w->attempted == w->fw_ok && w->fw_ok == w->l3_ok &&
           w->l3_read_fail == 0 && w->l3_mismatch == 0 && w->fence_violations == 0 &&
           w->unexpected == 0;
}

/* Independent verification (S1-R2-R1 A6/A7): handle closed exactly once,
 * a successful attach shut down exactly once, first failure preserved,
 * cleanup errors recorded separately and fatal to success. */
void fsave_disk_identity(const struct fsave_report *r, struct doc_disk *d) {
    unsigned int i;
    d->valid = (uint8_t)(r && r->status == FSAVE_OK && r->v_mode == VM_FULL && r->v_fail == V_NONE &&
                         r->verified == r->expected && r->published_known &&
                         r->published_len == r->expected);
    d->attr = d->valid ? r->v_attr : 0;
    d->legacy = 0;
    for (i = 0; i < 11U; ++i) d->sfn[i] = d->valid ? r->sfn[i] : 0;
    d->size = d->valid ? r->expected : 0;
    d->crc32 = d->valid ? r->crc32 : 0;
    d->start_cluster = d->valid ? r->v_start_cluster : 0;
}

/* Stage 3D: an optional second entry checked in the same read-only session
 * (kind NONE = must be absent; FILE = start cluster and size as given). */
static struct {
    const char *path;
    int kind;
    uint32_t start, size;
} verify_other;

static int verify(enum fsave_vmode mode, const struct editor *e, const char *path,
                  enum doc_eol eol_used, uint32_t len, fsave_progress_fn progress, void *pctx) {
    struct fl_lookup_result lk;
    struct docser ser;
    void *f = NULL;
    int attached = 0;
    uint8_t vf = V_NONE;
    uint8_t field = FSAVE_FIELD_NONE;
    uint32_t pos = 0, crc = 0;
    rep->v_mode = (uint8_t)mode;
    rep->v_close_rc = 0;
    rep->v_close_err = rep->v_shut_err = FL_OK;
    phase = PH_VERIFY;
    if (sd_probe(&raw_v, FS_VERIFY) != 0) {
        /* a failed raw check after writes is a media check error (RV-S1R2-R1-03) */
        vf = rep->geom_code ? V_MEDIA : V_MOUNT;
        goto cleanup;
    }
    if (!bytes_equal(&raw_v, &raw_rw, sizeof(raw_v))) { vf = V_MEDIA; goto cleanup; }   /* G18 */
    if (PERF_ATTACH(fl_attach_media(fio_media_read, NULL)) != FAT_INIT_OK) {
        rep->v_err = fl_last_error();
        vf = V_MOUNT;
        goto cleanup;
    }
    attached = 1;
    service();
    field = FSAVE_FIELD_NONE;
    if (fl_get_geometry(&geo_v) != 0) {
        rep->v_err = fl_last_error();
        rep->geom_code = 6;
        rep->geom_field = FSAVE_FIELD_UNAVAILABLE;
        vf = V_MEDIA;
        goto cleanup;
    }
    if (fsave_check_snapshot(&raw_v, &geo_v, 0, geo_rw.generation, &field) != FSAVE_G_OK ||
        !fsave_geometry_equal(&geo_v, &geo_rw)) {
        rep->geom_field = field;
        vf = V_MEDIA;
        goto cleanup;
    }
    if (fl_lookup(path, FL_LOOKUP_STRICT, &lk) != 0) {
        rep->v_err = fl_last_error();
        vf = V_LOOKUP;
        goto cleanup;
    }
    if (lk.kind != FL_LOOKUP_FILE || !bytes_equal(lk.sfn, rep->sfn, 11) || lk.legacy_match ||
        lk.legacy_parent ||
        (lk.attr & (FILE_ATTR_READ_ONLY | FILE_ATTR_HIDDEN | FILE_ATTR_SYSTEM |
                    FILE_ATTR_VOLUME_ID | FILE_ATTR_DIRECTORY)) != 0) { vf = V_ID; goto cleanup; }
    rep->published_len = lk.size;
    rep->published_known = 1;
    rep->v_start_cluster = lk.start_cluster;
    rep->v_attr = lk.attr;
    if (lk.size != len) { vf = V_SIZE; goto cleanup; }
    if ((len == 0) != (lk.start_cluster == 0) ||
        (len != 0 && (lk.start_cluster < 2 || lk.start_cluster > geo_v.max_cluster))) {
        vf = V_ID;
        goto cleanup;
    }
    if (verify_other.path) {
        struct fl_lookup_result ok2;
        if (fl_lookup(verify_other.path, FL_LOOKUP_STRICT, &ok2) != 0) {
            rep->v_err = fl_last_error();
            vf = V_LOOKUP;
            goto cleanup;
        }
        if (verify_other.kind == FL_LOOKUP_NONE ? ok2.kind != FL_LOOKUP_NONE :
            (ok2.kind != FL_LOOKUP_FILE || ok2.start_cluster != verify_other.start ||
             ok2.size != verify_other.size)) {
            vf = V_OTHER;
            goto cleanup;
        }
    }
    f = fl_fopen(path, "r");
    if (!f) { rep->v_err = fl_last_error(); vf = V_OPEN; goto cleanup; }
    docser_init(&ser, e, eol_used);
    while (pos < len) {
        uint32_t want = len - pos < SECTOR ? len - pos : SECTOR, i;
        int n = fl_fread(vbuf, 1, (int)want, f);
        int err = fl_last_error();                 /* captured at once (R1 RV-I1I4-05) */
        if (n != (int)want || err != FL_OK) {
            /* a full count with a non-OK error state is inconsistent: failure */
            rep->v_err = err;
            rep->verify_offset = pos + (n > 0 ? (uint32_t)n : 0U);
            vf = n < 0 ? V_EOF_EARLY : V_READ;
            goto cleanup;
        }
        if (docser_next(&ser, wbuf, want) != want) { vf = V_INTERNAL; goto cleanup; }
        for (i = 0; i < want; ++i)
            if (vbuf[i] != wbuf[i]) {
                rep->verify_offset = pos + i;
                rep->verify_expected = wbuf[i];
                rep->verify_actual = vbuf[i];
                vf = V_DATA;
                goto cleanup;
            }
        crc = fio_crc32(crc, vbuf, want);
        pos += want;
        PERF_ADD(verify_bytes, want);
        rep->verified = pos;
        service();
        if (progress && (pos % 16384U == 0 || pos == len)) PERF_TIMED_VOID(ui, ui_ticks, progress(pctx, 1, pos, len));
    }
    {
        int n = fl_fread(vbuf, 1, 1, f);
        int code = fl_last_error();
        if (!(n == -1 && code == FL_OK && fl_ftell(f) == (long)len)) {
            rep->v_err = code;
            vf = V_EOF;
            goto cleanup;
        }
    }
    /* FULL only: the serializer must be exhausted (A6) */
    if (mode == VM_FULL && docser_next(&ser, wbuf, 1) != 0) { vf = V_INTERNAL; goto cleanup; }
    rep->crc32 = crc;
cleanup:
    if (f) {
        rep->v_close_rc = fl_fclose(f);
        rep->v_close_err = fl_last_error();
        f = NULL;
    }
    if (attached) {
        fl_shutdown();
        rep->v_shut_err = fl_last_error();
        attached = 0;
    }
    /* RV-S1R2-R1-04: a consistent successful close needs rc 0 AND FL_OK */
    if (vf == V_NONE && (rep->v_close_rc != 0 || rep->v_close_err != FL_OK)) vf = V_CLOSE;
    if (vf == V_NONE && rep->v_shut_err != FL_OK) vf = V_SHUTDOWN;
    rep->v_fail = vf;
    phase = PH_IDLE;
    return vf == V_NONE ? 0 : -1;
}

static enum fsave_status finish(enum fsave_status s) {
    rep->status = s;
    if (s == FSAVE_FAILED_UNCERTAIN || s == FSAVE_FAILED_GATE || s == FSAVE_FAILED_VERIFY ||
        s == FSAVE_FAILED_CLEANUP)
        writes_blocked = 1;
    gate_open = 0;
    phase = PH_IDLE;
    rep->gate_cause = gate_cause;
    return s;
}

/* Classification of everything that did not reach verification.
 * Precedence: GATE > UNCERTAIN (writes or a cause) > CLEANUP > REFUSED.
 * R1 (RV-I1I4-03): zero write callbacks alone are not a clean refusal when a
 * cleanup step failed. */
static enum fsave_status classify(void) {
    if (physical_cause()) return finish(FSAVE_FAILED_GATE);
    if (rep->w.callbacks != 0 || gate_cause != GC_NONE) return finish(FSAVE_FAILED_UNCERTAIN);
    if (rep->cleanup_failed) return finish(FSAVE_FAILED_CLEANUP);
    return finish(FSAVE_REFUSED);
}

/* R1 (RV-I1I4-03): record a cleanup error without touching the primary */
static void note_cleanup(int code, enum fsave_stage stage) {
    if (code == FL_OK) return;
    rep->cleanup_failed = 1;
    if (rep->stage == FS_NONE) fail(stage, FR_CLEANUP);
}

enum fsave_status fsave_save_as(const struct editor *e, const char *path, enum doc_eol eol_used,
                                fio_service_fn service_fn, void *service_context,
                                fsave_progress_fn progress, void *pctx,
                                struct fsave_report *report) {
    uint32_t parent_ro, parent_rw;
    uint8_t field = FSAVE_FIELD_NONE;
    unsigned int g;
    void *h;
    struct docser ser;
    int nospace_candidate = 0;
    enum fsave_reason pr;

    memset(report, 0, sizeof(*report));
    rep = report;
    svc = service_fn;
    svc_ctx = service_context;
    gate_open = 0;
    if (!writes_blocked) gate_cause = GC_NONE;
    phase = PH_IDLE;
    rep->expected = docser_length(e, eol_used);
    if (writes_blocked) { fail(FS_VALIDATE, FR_BLOCKED); return finish(FSAVE_REFUSED); }
    if (eol_used != DOC_EOL_LF && eol_used != DOC_EOL_CRLF && eol_used != DOC_EOL_CR) {
        fail(FS_VALIDATE, FR_INTERNAL);
        return finish(FSAVE_REFUSED);
    }
    pr = fsave_check_path(path);
    if (pr != FR_NONE) { fail(FS_VALIDATE, pr); return finish(FSAVE_REFUSED); }

    PERF_PHASE(PP_SA_RO);
    /* S6: read-only preflight (no write callback exists) */
    if (fio_mounted()) {
        fl_shutdown();
        rep->pre_shut_err = fl_last_error();
        fio_unmount();
        note_cleanup(rep->pre_shut_err, FS_RO_SHUTDOWN);
        if (rep->cleanup_failed) return classify();
    }
    phase = PH_RO;
    if (sd_probe(&raw_ro, FS_RO_PROBE) != 0) return finish(FSAVE_REFUSED);
    service();
    if (PERF_ATTACH(fl_attach_media(fio_media_read, NULL)) != FAT_INIT_OK) {
        rep->primary = fl_last_error();
        fail(FS_RO_ATTACH, FR_MOUNT);
        return finish(FSAVE_REFUSED);
    }
    /* R1 (RV-I1I4-02): the field is set for this acquisition only */
    field = FSAVE_FIELD_NONE;
    if (fl_get_geometry(&geo_ro) != 0) { g = 6U; field = FSAVE_FIELD_UNAVAILABLE; }
    else g = fsave_check_snapshot(&raw_ro, &geo_ro, 0, 0, &field);
    if (g != FSAVE_G_OK) {
        rep->geom_code = (uint8_t)g;
        rep->geom_field = field;
        fail(FS_RO_GEOMETRY, FR_GEOM);
    } else if (lookup_target(path, FS_RO_LOOKUP, &parent_ro) != 0) {
        /* stage and reason set */
    }
    service();
    /* S7: read-only shutdown (exactly once per successful attach) */
    fl_shutdown();
    rep->ro_shut_err = fl_last_error();          /* always recorded (R1 RV-I1I4-03) */
    note_cleanup(rep->ro_shut_err, FS_RO_SHUTDOWN);
    /* A8.3: a transport failure before the gate opens ends the operation */
    if (rep->service_failed) fail(FS_RO_SHUTDOWN, FR_SERVICE);
    if (rep->stage != FS_NONE) return classify();

    PERF_PHASE(PP_SA_RW);
    /* S8: fresh writable attach; the gate stays closed */
    phase = PH_RW_ATTACH;
    if (sd_probe(&raw_rw, FS_RW_PROBE) != 0) {
        /* the medium passed the RO probe: a raw failure now is a continuity
         * failure before any mutation (RV-S1R2-R1-03) */
        if (rep->geom_code) rep->reason = FR_CHANGED;
        return finish(FSAVE_REFUSED);
    }
    if (!bytes_equal(&raw_rw, &raw_ro, sizeof(raw_rw))) {           /* G18 before mutation */
        rep->geom_code = 18;
        fail(FS_RW_PROBE, FR_CHANGED);
        return finish(FSAVE_REFUSED);
    }
    service();
    if (rep->service_failed) { fail(FS_RW_PROBE, FR_SERVICE); return finish(FSAVE_REFUSED); }
    if (PERF_ATTACH(fl_attach_media(fio_media_read, fsave_media_write)) != FAT_INIT_OK) {
        rep->primary = fl_last_error();
        fail(FS_RW_ATTACH, FR_MOUNT);
        return classify();
    }
    /* S9: revalidation, fence, lookups (reads only; gate closed) */
    phase = PH_RW_CHECK;
    field = FSAVE_FIELD_NONE;
    if (fl_get_geometry(&geo_rw) != 0) { g = 6U; field = FSAVE_FIELD_UNAVAILABLE; }
    else g = fsave_check_snapshot(&raw_rw, &geo_rw, 1, geo_ro.generation, &field);
    if (g == FSAVE_G_OK && !fsave_geometry_equal(&geo_rw, &geo_ro)) g = 18;
    if (g == FSAVE_G_OK) g = fsave_build_fence(&raw_rw, &geo_rw, &fence);
    if (g != FSAVE_G_OK) {
        rep->geom_code = (uint8_t)g;
        rep->geom_field = field;
        fail(FS_RW_GEOMETRY, g == 18 ? FR_CHANGED : FR_GEOM);
    } else if (lookup_target(path, FS_RW_LOOKUP, &parent_rw) == 0 && parent_rw != parent_ro) {
        rep->geom_code = 18;
        fail(FS_RW_LOOKUP, FR_CHANGED);
    }
    service();
    if (rep->service_failed && rep->stage == FS_NONE) fail(FS_RW_LOOKUP, FR_SERVICE);   /* A8.3 */
    if (rep->stage != FS_NONE || rep->w.callbacks != 0) {
        lock_end_of_rw();                    /* closed before the shutdown */
        fl_shutdown();
        rep->shut_err = fl_last_error();
        note_cleanup(rep->shut_err, FS_RW_SHUTDOWN);
        return classify();
    }

    PERF_PHASE(PP_SA_CREATE);
    /* S10: exclusive create; the gate opens only now */
    if (writes_blocked || gate_cause != GC_NONE) {
        lock_end_of_rw();
        fl_shutdown();
        rep->shut_err = fl_last_error();
        fail(FS_CREATE, FR_INTERNAL);
        note_cleanup(rep->shut_err, FS_RW_SHUTDOWN);
        return classify();
    }
    gate_open = 1;
    phase = PH_RW_WRITE;
    h = fl_fcreate(path);
    if (!h) {
        rep->primary = fl_last_error();
        rep->primary_rb = fl_last_rollback_error();
        fail(FS_CREATE, create_reason(rep->primary));
        if (rep->w.callbacks != 0) lock_cause(GC_LIB, 0);
        else lock_end_of_rw();               /* RV-S1R2-R1-02: closed before shutdown */
        phase = PH_RW_CLEANUP;
        fl_shutdown();
        rep->shut_err = fl_last_error();
        lock_end_of_rw();
        note_cleanup(rep->shut_err, FS_RW_SHUTDOWN);
        return classify();
    }
    /* handle sanity: only fields before the configuration-dependent part */
    {
        const FL_FILE *hf = (const FL_FILE *)h;
        unsigned int i;
        int ok = hf->startcluster == 0 && hf->filelength == 0 && hf->bytenum == 0 &&
                 hf->shortfilename[0] != 0x20 && hf->shortfilename[0] != 0x2E &&
                 hf->shortfilename[0] != 0xE5 && hf->shortfilename[0] != 0x05;
        for (i = 0; i < 11; ++i) {
            rep->sfn[i] = hf->shortfilename[i];
            if (hf->shortfilename[i] < 0x20 || hf->shortfilename[i] > 0x7E) ok = 0;
        }
        if (!ok) lock_cause(GC_INTERNAL, 0);
    }
    service();

    PERF_PHASE(PP_SA_WRITE);
    /* S11: serialize and write in 512-byte chunks */
    if (gate_cause == GC_NONE) {
        docser_init(&ser, e, eol_used);
        while (rep->accepted < rep->expected) {
            uint32_t n = docser_next(&ser, wbuf, SECTOR);
            int k;
            if (n == 0) { lock_cause(GC_INTERNAL, 0); break; }
            k = fl_fwrite(wbuf, 1, (int)n, h);
            {
                /* R1 (RV-I1I4-05): count, error and rollback captured at once;
                 * a full count with a non-OK state is not a success */
                int werr = fl_last_error(), wrb = fl_last_rollback_error();
                if (k == (int)n && (werr != FL_OK || wrb != FL_OK)) {
                    rep->primary = werr;             /* the real states, never synthesised */
                    rep->primary_rb = wrb;
                    rep->accepted += n;              /* what the library reported accepted */
                    fail(FS_WRITE, FR_LIB);
                    lock_cause(GC_LIB, 0);
                    break;
                }
                if (k != (int)n) { rep->primary = werr; rep->primary_rb = wrb; }
            }
            if (k != (int)n) {
                if (k > 0) rep->accepted += (uint32_t)k;
                fail(FS_WRITE, rep->primary == FL_ERR_NO_SPACE ? FR_NOSPACE : FR_LIB);
                nospace_candidate = rep->primary == FL_ERR_NO_SPACE && rep->primary_rb == FL_OK &&
                                    n == SECTOR && k == 0 && rep->accepted % SECTOR == 0 &&
                                    gate_cause == GC_NONE;
                if (!nospace_candidate) lock_cause(GC_LIB, 0);
                break;
            }
            rep->accepted += n;
            PERF_ADD(write_bytes, n);
            if (gate_cause != GC_NONE) { fail(FS_WRITE, FR_LIB); break; }
            service();
            if (progress && (rep->accepted % 16384U == 0 || rep->accepted == rep->expected))
                PERF_TIMED_VOID(ui, ui_ticks, progress(pctx, 0, rep->accepted, rep->expected));
        }
    }

    PERF_PHASE(PP_SA_CLOSE);
    /* S12: close; CLOSE-GATE before any further library call (A4) */
    phase = PH_RW_CLEANUP;
    rep->close_rc = fl_fclose(h);
    rep->close_err = fl_last_error();
    rep->close_rb = fl_last_rollback_error();
    h = NULL;
    /* R1 (RV-I1I4-01): rc 0 with a non-OK error state is an unsuccessful,
     * inconsistent close as well */
    if (rep->close_rc != 0 || rep->close_err != FL_OK || rep->close_rb != FL_OK ||
        (rep->primary != FL_OK && !nospace_candidate)) {
        fail(FS_CLOSE, FR_LIB);
        lock_cause(GC_LIB, 0);
    }
    /* S13: writable shutdown, then the normal end-of-RW lock */
    fl_shutdown();
    rep->shut_err = fl_last_error();
    lock_end_of_rw();
    if (rep->shut_err != FL_OK) {
        rep->cleanup_failed = 1;
        fail(FS_RW_SHUTDOWN, FR_LIB);
        lock_cause(GC_LIB, 0);
    }
    service();

    /* clean writable phase -> FULL verification */
    if (gate_cause == GC_NONE && rep->primary == FL_OK && rep->accepted == rep->expected &&
        rep->close_rc == 0 && rep->close_err == FL_OK && rep->close_rb == FL_OK &&
        rep->shut_err == FL_OK && counters_clean()) {
        PERF_PHASE(PP_SA_VERIFY);
        if (verify(VM_FULL, e, path, eol_used, rep->expected, progress, pctx) == 0)
            return finish(FSAVE_OK);
        fail(FS_VERIFY, FR_VERIFY);
        return finish(FSAVE_FAILED_VERIFY);
    }
    /* clean NO_SPACE candidate (A6 C1-C6) -> PREFIX verification; the
     * normal end-of-RW lock has no cause and does not disqualify (RV-04) */
    if (nospace_candidate && gate_cause == GC_NONE && rep->close_rc == 0 &&
        rep->close_err == FL_OK && rep->close_rb == FL_OK && rep->shut_err == FL_OK &&
        counters_clean()) {
        PERF_PHASE(PP_SA_VERIFY);
        if (verify(VM_PREFIX, e, path, eol_used, rep->accepted, progress, pctx) == 0)
            return finish(FSAVE_FAILED_CLEAN_PARTIAL);
        return finish(FSAVE_FAILED_UNCERTAIN);
    }
    return classify();
}

/* ======================= Stage 3D: verified replacement (E2) ======================= */

static struct fsave_raw raw_pre;
static struct fl_geometry geo_pre;
static char tmp_path[FIO_PATH_MAX + 1U];

static int upper_equal(const char *a, const char *b) {
    while (*a && *b) {
        char x = *a++, y = *b++;
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return *a == *b;
}

/* "<directory of path>/KILOSAVE.TMP"; 0 when it does not fit. */
static int build_tmp_path(const char *path) {
    static const char name[] = FSAVE_TMP_NAME;
    uint32_t n = (uint32_t)strlen(path), slash = n, i;
    while (slash > 0 && path[slash - 1U] != '/') --slash;
    if (slash == 0 || slash + (uint32_t)(sizeof(name) - 1U) > FIO_PATH_MAX) return 0;
    memcpy(tmp_path, path, slash);
    for (i = 0; name[i]; ++i) tmp_path[slash + i] = name[i];
    tmp_path[slash + i] = '\0';
    return 1;
}

/* The directory entry of path as a metadata-only identity (no CRC). */
static int lookup_identity(const char *path, struct doc_disk *now, uint8_t *kind) {
    struct fl_lookup_result lk;
    if (fl_lookup(path, FL_LOOKUP_STRICT, &lk) != 0) {
        rep->primary = fl_last_error();
        return -1;
    }
    memset(now, 0, sizeof(*now));
    *kind = (uint8_t)lk.kind;
    if (lk.kind != FL_LOOKUP_FILE) return 0;
    now->valid = 1;
    now->attr = lk.attr;
    now->legacy = (uint8_t)(lk.legacy_match || lk.legacy_parent);
    memcpy(now->sfn, lk.sfn, 11);
    now->size = lk.size;
    now->start_cluster = lk.start_cluster;
    return 0;
}

/* Raw CRC of exactly 'size' bytes of path, then EOF (read-only attach only;
 * reuses the 512-byte verification buffer, no document-sized buffer). */
static int raw_crc(const char *path, uint32_t size, uint32_t *crc) {
    void *f = fl_fopen(path, "r");
    uint32_t pos = 0;
    int ok = 1, n, err;
    *crc = 0;
    if (!f) { rep->primary = fl_last_error(); return -1; }
    while (pos < size) {
        uint32_t want = size - pos < SECTOR ? size - pos : SECTOR;
        n = fl_fread(vbuf, 1, (int)want, f);
        err = fl_last_error();
        if (n != (int)want || err != FL_OK) { rep->primary = err; ok = 0; break; }
        *crc = fio_crc32(*crc, vbuf, want);
        pos += want;
        PERF_ADD(rawcrc_bytes, want);
        service();
    }
    if (ok) {
        n = fl_fread(vbuf, 1, 1, f);
        err = fl_last_error();
        if (!(n == -1 && err == FL_OK)) ok = 0;      /* longer than its size */
    }
    if (fl_fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

static enum fsave_rstatus rfinish(struct fsave_replace_report *rr, enum fsave_rstatus s) {
    rr->status = s;
    if (s == FREP_OK_CLEANUP || s == FREP_INCOMPLETE || s == FREP_UNCERTAIN_W1 ||
        s == FREP_UNCERTAIN_W2 || s == FREP_VERIFY_FAILED || s == FREP_FINAL_UNCERTAIN)
        writes_blocked = 1;
    if (rr->pre.service_failed || rr->tmp.service_failed || rr->x.service_failed ||
        rr->c.service_failed || rr->v.service_failed || rr->v2.service_failed)
        rr->service_failed = 1;
    gate_open = 0;
    phase = PH_IDLE;
    verify_other.path = NULL;
    return s;
}

static enum fsave_rstatus refuse(struct fsave_replace_report *rr, enum fsave_reason why) {
    rr->reason = why;
    return rfinish(rr, FREP_REFUSED);
}

/* Fresh probe (same medium as the preflight) and a writable attach with the
 * geometry revalidated and the fence rebuilt; the gate stays closed. */
static int rw_session(struct fsave_replace_report *rr, uint32_t previous_generation) {
    uint8_t field = FSAVE_FIELD_NONE;
    unsigned int g;
    phase = PH_RW_ATTACH;
    if (sd_probe(&raw_rw, FS_RW_PROBE) != 0) { rr->reason = FR_CHANGED; return -1; }
    if (!bytes_equal(&raw_rw, &raw_pre, sizeof(raw_rw))) { rr->reason = FR_CHANGED; return -1; }
    service();
    if (PERF_ATTACH(fl_attach_media(fio_media_read, fsave_media_write)) != FAT_INIT_OK) {
        rep->primary = fl_last_error();
        rr->reason = FR_MOUNT;
        return -1;
    }
    phase = PH_RW_CHECK;
    if (fl_get_geometry(&geo_rw) != 0) g = 6U;
    else g = fsave_check_snapshot(&raw_rw, &geo_rw, 1, previous_generation, &field);
    if (g == FSAVE_G_OK && !fsave_geometry_equal(&geo_rw, &geo_pre)) g = 18;
    if (g == FSAVE_G_OK) g = fsave_build_fence(&raw_rw, &geo_rw, &fence);
    if (g != FSAVE_G_OK) {
        rep->geom_code = (uint8_t)g;
        rr->reason = g == 18 ? FR_CHANGED : FR_GEOM;
        lock_end_of_rw();
        fl_shutdown();
        return -1;
    }
    return 0;
}

/* End of a writable session: gate closed before the shutdown. */
static void rw_end(void) {
    lock_end_of_rw();
    fl_shutdown();
    rep->shut_err = fl_last_error();
    if (rep->shut_err != FL_OK) { rep->cleanup_failed = 1; lock_cause(GC_LIB, 0); }
}

enum fsave_rstatus fsave_replace(const struct editor *e, const char *path, enum doc_eol eol_used,
                                 const struct doc_disk *base,
                                 fio_service_fn service_fn, void *service_context,
                                 fsave_progress_fn progress, void *pctx,
                                 struct fsave_replace_report *rr) {
    struct doc_disk now, tmpid;
    uint8_t kind = 0, field = FSAVE_FIELD_NONE;
    uint32_t expected, cluster_bytes, need, last_generation;
    unsigned int g;
    const char *name;
    enum fsave_status ts;
    int outcome, r;

    memset(rr, 0, sizeof(*rr));
    rr->x_outcome = -1;
    rr->rm_err = FL_OK;
    rep = &rr->pre;
    svc = service_fn;
    svc_ctx = service_context;
    verify_other.path = NULL;
    gate_open = 0;
    if (!writes_blocked) gate_cause = GC_NONE;
    phase = PH_IDLE;
    expected = docser_length(e, eol_used);

    PERF_PHASE(PP_R0);
    /* R0: deterministic checks, no card access */
    if (writes_blocked) return refuse(rr, FR_BLOCKED);
    if (eol_used != DOC_EOL_LF && eol_used != DOC_EOL_CRLF && eol_used != DOC_EOL_CR)
        return refuse(rr, FR_INTERNAL);
    if (fsave_check_path(path) != FR_NONE) return refuse(rr, fsave_check_path(path));
    if (!base || !base->valid) return refuse(rr, FR_NOBASE);
    if (base->legacy) return refuse(rr, FR_LEGACY);
    for (name = path + strlen(path); name > path && name[-1] != '/'; --name) {}
    if (upper_equal(name, FSAVE_TMP_NAME) || bytes_equal(base->sfn, "KILOSAVETMP", 11))
        return refuse(rr, FR_TMPNAME);
    if (!build_tmp_path(path)) return refuse(rr, FR_TMPPATH);

    PERF_PHASE(PP_R1);
    /* R1: read-only preflight */
    if (fio_mounted()) {
        fl_shutdown();
        rep->pre_shut_err = fl_last_error();
        fio_unmount();
        if (rep->pre_shut_err != FL_OK) { writes_blocked = 1; return refuse(rr, FR_CLEANUP); }
    }
    phase = PH_RO;
    if (sd_probe(&raw_ro, FS_RO_PROBE) != 0) return refuse(rr, rep->reason);
    service();
    if (PERF_ATTACH(fl_attach_media(fio_media_read, NULL)) != FAT_INIT_OK) {
        rep->primary = fl_last_error();
        return refuse(rr, FR_MOUNT);
    }
    if (fl_get_geometry(&geo_ro) != 0) g = 6U;
    else g = fsave_check_snapshot(&raw_ro, &geo_ro, 0, 0, &field);
    if (g != FSAVE_G_OK) { rep->geom_code = (uint8_t)g; rr->reason = FR_GEOM; }
    else if (lookup_identity(path, &now, &kind) != 0) rr->reason = lookup_reason(rep->primary);
    else if (kind == FL_LOOKUP_NONE) rr->reason = FR_MISSING;
    else if (kind != FL_LOOKUP_FILE) rr->reason = FR_ATTR;
    else if (now.attr & (FILE_ATTR_READ_ONLY | FILE_ATTR_HIDDEN | FILE_ATTR_SYSTEM)) rr->reason = FR_ATTR;
    else if (docid_disk_compare(base, &now, 0) != DOC_DISK_MATCH) rr->reason = FR_FILECHANGED;
    else if (lookup_identity(tmp_path, &tmpid, &kind) != 0) rr->reason = lookup_reason(rep->primary);
    else if (kind != FL_LOOKUP_NONE) rr->reason = FR_TMPEXISTS;
    else {
        cluster_bytes = (uint32_t)geo_ro.sectors_per_cluster * SECTOR;
        need = (expected + cluster_bytes - 1U) / cluster_bytes + 1U;   /* + directory growth */
        r = fl_free_clusters_at_least(need);
        if (r < 0) { rep->primary = fl_last_error(); rr->reason = FR_PROBE; }
        else if (r == 0) rr->reason = FR_NOSPACE;
        else if (raw_crc(path, base->size, &rr->orig_crc) != 0) rr->reason = FR_PROBE;
        else if (rr->orig_crc != base->crc32) rr->reason = FR_FILECHANGED;
    }
    fl_shutdown();
    rep->ro_shut_err = fl_last_error();
    if (rep->ro_shut_err != FL_OK && rr->reason == FR_NONE) { writes_blocked = 1; rr->reason = FR_CLEANUP; }
    if (rep->service_failed && rr->reason == FR_NONE) rr->reason = FR_SERVICE;
    if (rr->reason != FR_NONE) return rfinish(rr, FREP_REFUSED);
    raw_pre = raw_ro;
    geo_pre = geo_ro;

    PERF_PHASE(PP_R2);
    /* R2: KILOSAVE.TMP through the unchanged Save As pipeline (new file only) */
    ts = fsave_save_as(e, tmp_path, eol_used, service_fn, service_context, progress, pctx, &rr->tmp);
    rep = &rr->x;
    if (ts != FSAVE_OK) { rr->reason = rr->tmp.reason; return rfinish(rr, FREP_TMP_FAILED); }
    if (rr->tmp.service_failed) { rr->reason = FR_SERVICE; return rfinish(rr, FREP_NOT_EXCHANGED); }
    if (!bytes_equal(&raw_rw, &raw_pre, sizeof(raw_rw))) {
        rr->reason = FR_CHANGED;
        return rfinish(rr, FREP_NOT_EXCHANGED);
    }
    last_generation = geo_v.generation;

    PERF_PHASE(PP_R3);
    /* R3: fresh writable session, revalidation, exchange */
    if (rw_session(rr, last_generation) != 0) return rfinish(rr, FREP_NOT_EXCHANGED);
    if (lookup_identity(path, &now, &kind) != 0 || docid_disk_compare(base, &now, 0) != DOC_DISK_MATCH)
        rr->reason = FR_FILECHANGED;
    else if (lookup_identity(tmp_path, &tmpid, &kind) != 0 || !tmpid.valid || tmpid.size != expected ||
             tmpid.start_cluster != rr->tmp.v_start_cluster || !bytes_equal(tmpid.sfn, rr->tmp.sfn, 11))
        rr->reason = FR_CHANGED;
    else if (writes_blocked || gate_cause != GC_NONE)
        rr->reason = FR_INTERNAL;
    service();
    if (rep->service_failed && rr->reason == FR_NONE) rr->reason = FR_SERVICE;
    if (rr->reason != FR_NONE) { rw_end(); return rfinish(rr, FREP_NOT_EXCHANGED); }
    gate_open = 1;
    phase = PH_RW_WRITE;
    fl_exchange(path, tmp_path, &outcome);
    rr->x_err = fl_last_error();
    gate_open = 0;
    /* the write callback's own evidence may make an UNCERTAIN result more
     * specific (Stage 3B contract): no sector handed to the firmware for W1,
     * or exactly one (W1, confirmed) for W2 */
    if (outcome == FL_XCHG_UNCERTAIN_W1 && rep->w.attempted == 0) outcome = FL_XCHG_UNCHANGED;
    if (outcome == FL_XCHG_UNCERTAIN_W2 && rep->w.attempted == 1 && rep->w.l3_ok == 1)
        outcome = FL_XCHG_INCOMPLETE;
    rr->x_outcome = outcome;
    rw_end();
    switch (outcome) {
    case FL_XCHG_EXCHANGED:
        break;
    case FL_XCHG_REJECTED:
        rr->reason = FR_LIB;
        return rfinish(rr, FREP_NOT_EXCHANGED);
    case FL_XCHG_UNCHANGED:
        writes_blocked = 1;                       /* a failed medium access: stop writing */
        rr->reason = FR_LIB;
        return rfinish(rr, FREP_NOT_EXCHANGED);
    case FL_XCHG_INCOMPLETE:
        return rfinish(rr, FREP_INCOMPLETE);
    case FL_XCHG_UNCERTAIN_W1:
        return rfinish(rr, FREP_UNCERTAIN_W1);
    default:
        return rfinish(rr, FREP_UNCERTAIN_W2);
    }
    if (gate_cause != GC_NONE || !counters_clean() || rep->w.attempted != 2)
        return rfinish(rr, FREP_VERIFY_FAILED);

    PERF_PHASE(PP_R4);
    /* R4: full verification of the replaced file; KILOSAVE.TMP must hold the
     * original's chain and size */
    rep = &rr->v;
    rep->expected = expected;
    memcpy(rep->sfn, base->sfn, 11);
    verify_other.path = tmp_path;
    verify_other.kind = FL_LOOKUP_FILE;
    verify_other.start = base->start_cluster;
    verify_other.size = base->size;
    r = verify(VM_FULL, e, path, eol_used, expected, progress, pctx);
    verify_other.path = NULL;
    if (r != 0 || rep->v_start_cluster != rr->tmp.v_start_cluster ||
        ((rep->v_attr ^ base->attr) & DOC_DISK_ATTR_MASK) != 0)
        return rfinish(rr, FREP_VERIFY_FAILED);
    last_generation = geo_v.generation;

    PERF_PHASE(PP_R5);
    /* R5: remove KILOSAVE.TMP (the old text) after the ownership checks */
    rep = &rr->c;
    if (rw_session(rr, last_generation) != 0) {
        rr->rm_err = FL_ERR_MOUNT;
    } else {
        if (lookup_identity(tmp_path, &tmpid, &kind) != 0 || !tmpid.valid ||
            tmpid.start_cluster != base->start_cluster || tmpid.size != base->size ||
            lookup_identity(path, &now, &kind) != 0 || !now.valid ||
            now.start_cluster != rr->tmp.v_start_cluster || now.size != expected) {
            rr->rm_err = FL_ERR_NOT_FOUND;
        } else if (fl_exchange_check(path, tmp_path) != 0) {
            rr->rm_err = fl_last_error();           /* chains not valid and disjoint */
        } else if (writes_blocked || gate_cause != GC_NONE) {
            rr->rm_err = FL_ERR_ACCESS;
        } else {
            gate_open = 1;
            phase = PH_RW_CLEANUP;
            if (fl_remove(tmp_path) == 0) rr->removed = 1;
            else rr->rm_err = fl_last_error();
            gate_open = 0;
        }
        rw_end();
        if (gate_cause != GC_NONE) { rr->removed = 0; if (rr->rm_err == FL_OK) rr->rm_err = FL_ERR_WRITE; }
    }
    if (!rr->removed) writes_blocked = 1;
    last_generation = geo_rw.generation;

    PERF_PHASE(PP_R6);
    /* R6: verify the final file again (and that KILOSAVE.TMP is gone) */
    rep = &rr->v2;
    rep->expected = expected;
    memcpy(rep->sfn, base->sfn, 11);
    if (rr->removed) {
        verify_other.path = tmp_path;
        verify_other.kind = FL_LOOKUP_NONE;
    }
    /* the verification compares the medium with the last writable probe */
    r = verify(VM_FULL, e, path, eol_used, expected, progress, pctx);
    verify_other.path = NULL;
    if (r != 0 || rep->v_start_cluster != rr->tmp.v_start_cluster)
        return rfinish(rr, FREP_FINAL_UNCERTAIN);
    rr->final.valid = 1;
    rr->final.attr = rep->v_attr;
    rr->final.legacy = 0;
    memcpy(rr->final.sfn, base->sfn, 11);
    rr->final.size = expected;
    rr->final.crc32 = rep->crc32;
    rr->final.start_cluster = rep->v_start_cluster;
    (void)last_generation;
    return rfinish(rr, rr->removed ? FREP_OK : FREP_OK_CLEANUP);
}
