/* FAT-EXCHANGE (Stage 3B) host tests of fl_exchange against the REAL
 * integrated fat_io_lib over disposable copies of the mkfat FAT16/FAT32
 * fixture images, with an in-memory medium and deterministic write/read
 * faults. Test-only. BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fat_filelib.h>
#include <fat_access.h>

/* ---------------- medium ---------------- */
/* F_TORN_OK: the sector is stored with a corrupted byte but reported written */
enum fault { F_NONE, F_FAIL_BEFORE, F_FAIL_AFTER, F_PARTIAL, F_TORN_OK, F_RB_FAIL, F_RB_CORRUPT };
static unsigned char *img, *ref;
static uint32_t sectors;
static uint32_t writes, reads, write_lba[8], reads_at_write[8], lba_before_write[8], last_read_lba;
static enum fault fault;
static uint32_t fault_write;            /* 1-based write number of the fault */
static uint32_t fail_read_no;           /* 1-based read number that fails (0 = off) */
static int rb_armed;                    /* next read of rb_lba fails / is corrupted */
static uint32_t rb_lba;

static int m_read(uint32 lba, uint8 *buf, uint32 count) {
    uint32_t i;
    for (i = 0; i < count; ++i) {
        ++reads;
        last_read_lba = lba + i;
        if (lba + i >= sectors || (fail_read_no && reads == fail_read_no)) return 0;
        memcpy(buf + i * 512U, img + (size_t)(lba + i) * 512U, 512);
        if (rb_armed && lba + i == rb_lba) {
            rb_armed = 0;
            if (fault == F_RB_FAIL) return 0;
            buf[i * 512U + 7] ^= 0x5A;
        }
    }
    return 1;
}

static int m_write(uint32 lba, uint8 *buf, uint32 count) {
    uint32_t i;
    for (i = 0; i < count; ++i) {
        uint32_t n = ++writes;
        if (n <= 8) { write_lba[n - 1] = lba + i; reads_at_write[n - 1] = reads; lba_before_write[n - 1] = last_read_lba; }
        assert(lba + i < sectors);
        if (fault != F_NONE && n == fault_write) {
            switch (fault) {
            case F_FAIL_BEFORE: return 0;
            case F_FAIL_AFTER: memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 512); return 0;
            case F_PARTIAL: memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 256); return 0;
            case F_TORN_OK:         /* stored corrupted, reported as written */
                memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 512);
                img[(size_t)(lba + i) * 512U + 511] ^= 0xFF;
                return 1;
            case F_RB_FAIL: case F_RB_CORRUPT:
                memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 512);
                rb_armed = 1; rb_lba = lba + i;
                return 1;
            default: break;
            }
        }
        memcpy(img + (size_t)(lba + i) * 512U, buf + i * 512U, 512);
    }
    return 1;
}

static char fixture_dir[512];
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
    free(img); free(ref);
    img = malloc((size_t)n); ref = malloc((size_t)n);
    assert(img && ref && fread(img, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    sectors = (uint32_t)(n / 512);
}

static void attach(int writable) {
    fl_shutdown();
    assert(fl_attach_media(m_read, writable ? m_write : NULL) == FAT_INIT_OK);
}

static void save(const char *outdir, const char *name) {
    char path[600];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s.img", outdir, name);
    f = fopen(path, "wb");
    assert(f && fwrite(img, 512, sectors, f) == sectors);
    fclose(f);
}

/* ---------------- helpers ---------------- */
static struct fl_geometry geo;
static uint32_t cluster_bytes;
static unsigned int checks;

static void pattern(unsigned char *d, uint32_t n, unsigned seed) {
    uint32_t i;
    for (i = 0; i < n; ++i) d[i] = (unsigned char)('a' + (i * 7U + seed) % 26U);
}

static void make(const char *path, uint32_t n, unsigned seed) {
    static unsigned char buf[1U << 20];
    void *h = fl_fcreate(path);
    if (!h) { fprintf(stderr, "fl_fcreate(%s): error %d\n", path, fl_last_error()); abort(); }
    if (n > sizeof(buf)) { fprintf(stderr, "make(%s): size %u, cluster %u\n", path, (unsigned)n, (unsigned)cluster_bytes); abort(); }
    pattern(buf, n, seed);
    if (n) assert(fl_fwrite(buf, 1, (int)n, h) == (int)n);
    assert(fl_fclose(h) == 0);
}

/* Two files written cluster by cluster in turn: interleaved (fragmented) chains. */
static void make_fragmented(const char *a, uint32_t na, const char *b, uint32_t nb) {
    static unsigned char ba[1U << 20], bb[1U << 20];
    void *ha = fl_fcreate(a), *hb;
    uint32_t oa = 0, ob = 0;
    assert(ha);
    hb = fl_fcreate(b);
    assert(hb);
    pattern(ba, na, 1); pattern(bb, nb, 2);
    while (oa < na || ob < nb) {
        uint32_t k;
        if (oa < na) { k = na - oa < cluster_bytes ? na - oa : cluster_bytes;
            assert(fl_fwrite(ba + oa, 1, (int)k, ha) == (int)k); oa += k; }
        if (ob < nb) { k = nb - ob < cluster_bytes ? nb - ob : cluster_bytes;
            assert(fl_fwrite(bb + ob, 1, (int)k, hb) == (int)k); ob += k; }
    }
    assert(fl_fclose(ha) == 0 && fl_fclose(hb) == 0);
}

static void expect_content(const char *path, uint32_t n, unsigned seed) {
    static unsigned char want[1U << 20], got[1U << 20];
    void *h = fl_fopen(path, "r");
    int k;
    assert(h);
    pattern(want, n, seed);
    k = n ? fl_fread(got, 1, (int)n + 1, h) : fl_fread(got, 1, 1, h);
    assert(fl_fclose(h) == 0);
    if (n == 0) assert(k <= 0);
    else assert(k == (int)n && memcmp(got, want, n) == 0);
    ++checks;
}

static void lookup(const char *path, struct fl_lookup_result *r) {
    assert(fl_lookup(path, FL_LOOKUP_STRICT, r) == 0 && r->kind == FL_LOOKUP_FILE);
}

/* Byte offset of the live short entry with this 11-byte name in the image. */
static size_t find_sfn(const unsigned char *image, const uint8_t *sfn) {
    size_t off, found = 0;
    int n = 0;
    for (off = (size_t)geo.lba_begin * 512U; off + 32 <= (size_t)sectors * 512U; off += 32)
        if (memcmp(image + off, sfn, 11) == 0 && image[off + 11] != 0x0F && image[off] != 0xE5) {
            found = off;
            ++n;
        }
    assert(n == 1);
    return found;
}

static uint32_t entry_start(const unsigned char *e) {
    return (uint32_t)(e[20] | e[21] << 8) << 16 | (uint32_t)(e[26] | e[27] << 8);
}
static uint32_t entry_size(const unsigned char *e) {
    return (uint32_t)e[28] | (uint32_t)e[29] << 8 | (uint32_t)e[30] << 16 | (uint32_t)e[31] << 24;
}
static void set_entry(unsigned char *e, uint32_t start, uint32_t size) {
    e[20] = (unsigned char)(start >> 16); e[21] = (unsigned char)(start >> 24);
    e[26] = (unsigned char)start; e[27] = (unsigned char)(start >> 8);
    e[28] = (unsigned char)size; e[29] = (unsigned char)(size >> 8);
    e[30] = (unsigned char)(size >> 16); e[31] = (unsigned char)(size >> 24);
}

/* FAT entry value (copy 0) and setter for every copy. */
static uint32_t fat_get(uint32_t c) {
    const unsigned char *f = img + (size_t)geo.fat_region_lba * 512U;
    if (geo.fat_type == 16) return (uint32_t)(f[c * 2] | f[c * 2 + 1] << 8);
    return ((uint32_t)f[c * 4] | (uint32_t)f[c * 4 + 1] << 8 | (uint32_t)f[c * 4 + 2] << 16 |
            (uint32_t)f[c * 4 + 3] << 24) & 0x0FFFFFFFUL;
}
static void fat_set(uint32_t c, uint32_t v) {
    unsigned k;
    for (k = 0; k < geo.num_fats_bpb; ++k) {
        unsigned char *f = img + ((size_t)geo.fat_region_lba + (size_t)k * geo.fat_sectors) * 512U;
        if (geo.fat_type == 16) { f[c * 2] = (unsigned char)v; f[c * 2 + 1] = (unsigned char)(v >> 8); }
        else { f[c * 4] = (unsigned char)v; f[c * 4 + 1] = (unsigned char)(v >> 8);
               f[c * 4 + 2] = (unsigned char)(v >> 16);
               f[c * 4 + 3] = (unsigned char)((f[c * 4 + 3] & 0xF0) | ((v >> 24) & 0x0F)); }
    }
}
static uint32_t eoc(void) { return geo.fat_type == 16 ? 0xFFFFU : 0x0FFFFFFFUL; }

/* ---------------- exchange runner ---------------- */
struct snap { uint8_t osfn[11], rsfn[11]; size_t ooff, roff; uint32_t os, oz, rs, rz; };

static void take(struct snap *s, const char *o, const char *r) {
    struct fl_lookup_result a, b;
    lookup(o, &a); lookup(r, &b);
    memcpy(s->osfn, a.sfn, 11); memcpy(s->rsfn, b.sfn, 11);
    s->ooff = find_sfn(img, a.sfn); s->roff = find_sfn(img, b.sfn);
    s->os = a.start_cluster; s->oz = a.size; s->rs = b.start_cluster; s->rz = b.size;
}

/* Every byte that differs from ref must be one of the 8 cluster/size bytes of
 * the two entries; returns the number of differing sectors. */
static unsigned diff_footprint(const struct snap *s) {
    size_t i;
    unsigned sect = 0;
    uint32_t last = 0xFFFFFFFFUL;
    for (i = 0; i < (size_t)sectors * 512U; ++i) {
        if (img[i] == ref[i]) continue;
        {
            size_t ro = i - s->roff, oo = i - s->ooff;
            int ok = (i >= s->roff && ro < 32 && (ro == 20 || ro == 21 || (ro >= 26 && ro < 32))) ||
                     (i >= s->ooff && oo < 32 && (oo == 20 || oo == 21 || (oo >= 26 && oo < 32)));
            if (!ok) { fprintf(stderr, "unexpected change at byte %zu (sector %zu)\n", i, i / 512U); abort(); }
        }
        if (i / 512U != last) { ++sect; last = (uint32_t)(i / 512U); }
    }
    return sect;
}

static int run_x(const char *o, const char *r, int *outcome) {
    writes = reads = 0;
    return fl_exchange(o, r, outcome);
}

/* Successful exchange with full checks; contents given by (size, seed). */
static unsigned same_count, diff_count;
static void success(const char *o, uint32_t oz, unsigned oseed, const char *r, uint32_t rz, unsigned rseed,
                    int want_same) {
    struct snap s;
    struct fl_lookup_result a, b;
    int outcome, same_sector;
    take(&s, o, r);
    same_sector = s.ooff / 512U == s.roff / 512U;
    if (want_same == 0) assert(!same_sector);
    if (same_sector) ++same_count; else ++diff_count;
    memcpy(ref, img, (size_t)sectors * 512U);
    assert(run_x(o, r, &outcome) == 0 && outcome == FL_XCHG_EXCHANGED);
    assert(writes == 2);
    assert(write_lba[0] == s.roff / 512U && write_lba[1] == s.ooff / 512U);   /* W1 = replacement */
    assert(diff_footprint(&s) == (unsigned)(same_sector ? 1 : 2) ||
           (oz == rz && s.os == 0 && s.rs == 0 && diff_footprint(&s) == 0));
    lookup(o, &a); lookup(r, &b);
    assert(memcmp(a.sfn, s.osfn, 11) == 0 && memcmp(b.sfn, s.rsfn, 11) == 0);
    assert(a.start_cluster == s.rs && a.size == s.rz && b.start_cluster == s.os && b.size == s.oz);
    expect_content(o, rz, rseed);
    expect_content(r, oz, oseed);
    ++checks;
}

static void expect_refused(const char *o, const char *r, int err) {
    int outcome = -1;
    memcpy(ref, img, (size_t)sectors * 512U);
    assert(run_x(o, r, &outcome) == -1 && outcome == FL_XCHG_REJECTED);
    if (fl_last_error() != err) { fprintf(stderr, "%s/%s: error %d, want %d\n", o, r, fl_last_error(), err); abort(); }
    assert(writes == 0 && memcmp(ref, img, (size_t)sectors * 512U) == 0);
    ++checks;
}

/* ---------------- tests ---------------- */
static void setup(const char *fixture) {
    load(fixture);
    attach(1);
    assert(fl_get_geometry(&geo) == 0);
    cluster_bytes = (uint32_t)geo.sectors_per_cluster * 512U;
    assert(cluster_bytes >= 512U && cluster_bytes <= 65536U);
}

static void test_success(const char *fixture, const char *outdir) {
    uint32_t c;
    char name[40];
    unsigned i;
    setup(fixture);
    c = cluster_bytes;
    /* short names, same sector, different lengths, single/multi cluster */
    make("/ORIG.TXT", 100, 1); make("/NEW.TXT", 3 * c + 17, 2);
    success("/ORIG.TXT", 100, 1, "/NEW.TXT", 3 * c + 17, 2, 1);
    /* repeated: exchange back and forth */
    success("/ORIG.TXT", 3 * c + 17, 2, "/NEW.TXT", 100, 1, 1);
    success("/ORIG.TXT", 100, 1, "/NEW.TXT", 3 * c + 17, 2, 1);
    /* equal lengths, exactly one cluster */
    make("/EQ1.TXT", c, 3); make("/EQ2.TXT", c, 4);
    success("/EQ1.TXT", c, 3, "/EQ2.TXT", c, 4, 1);
    /* long names in a subdirectory, entries in different sectors */
    assert(fl_createdirectory("/Sub dir") == 1);
    make("/Sub dir/A long original name.txt", 2 * c + 1, 5);
    for (i = 0; i < 20; ++i) { snprintf(name, sizeof(name), "/Sub dir/F%02u.TXT", i); make(name, 0, 0); }
    make("/Sub dir/A long replacement name.txt", 5 * c - 3, 6);
    success("/Sub dir/A long original name.txt", 2 * c + 1, 5, "/Sub dir/A long replacement name.txt", 5 * c - 3, 6, 0);
    /* addressed through the short alias of one operand */
    {
        struct fl_lookup_result a;
        char alias[64], disp[13];
        unsigned k, n = 0;
        lookup("/Sub dir/A long original name.txt", &a);
        for (k = 0; k < 8 && a.sfn[k] != ' '; ++k) disp[n++] = (char)a.sfn[k];
        disp[n++] = '.';
        for (k = 8; k < 11 && a.sfn[k] != ' '; ++k) disp[n++] = (char)a.sfn[k];
        disp[n] = '\0';
        snprintf(alias, sizeof(alias), "/Sub dir/%s", disp);
        success(alias, 5 * c - 3, 6, "/Sub dir/A long replacement name.txt", 2 * c + 1, 5, 0);
    }
    /* fragmented chains */
    make_fragmented("/FRAGA.TXT", 4 * c + 9, "/FRAGB.TXT", 6 * c);
    success("/FRAGA.TXT", 4 * c + 9, 1, "/FRAGB.TXT", 6 * c, 2, 1);
    /* empty original, non-empty replacement; then the reverse; two empty files */
    make("/E1.TXT", 0, 0); make("/N1.TXT", 2 * c, 7);
    success("/E1.TXT", 0, 0, "/N1.TXT", 2 * c, 7, 1);
    success("/E1.TXT", 2 * c, 7, "/N1.TXT", 0, 0, 1);
    make("/E2.TXT", 0, 0); make("/E3.TXT", 0, 0);
    success("/E2.TXT", 0, 0, "/E3.TXT", 0, 0, 1);
    save(outdir, fixture);
    fl_shutdown();
}

static void test_refusals(const char *fixture) {
    uint32_t c;
    struct fl_lookup_result a, b;
    size_t off;
    void *h;
    int outcome;
    setup(fixture);
    c = cluster_bytes;
    make("/A.TXT", 2 * c + 5, 1); make("/B.TXT", 3 * c, 2);
    make("/C.TXT", 2 * c, 3); make("/RO.TXT", 10, 4);
    make("/Long name for alias test.txt", 40, 5);
    assert(fl_createdirectory("/D") == 1);
    make("/D/X.TXT", 10, 6);

    expect_refused("/A.TXT", "/MISSING.TXT", FL_ERR_NOT_FOUND);
    expect_refused("/MISSING.TXT", "/A.TXT", FL_ERR_NOT_FOUND);
    expect_refused("/A.TXT", "/A.TXT", FL_ERR_ARG);
    expect_refused("/a.txt", "/A.TXT", FL_ERR_ARG);                    /* case alias */
    lookup("/Long name for alias test.txt", &a);
    {
        char alias[40], disp[13];
        unsigned k, n = 0;
        for (k = 0; k < 8 && a.sfn[k] != ' '; ++k) disp[n++] = (char)a.sfn[k];
        disp[n++] = '.';
        for (k = 8; k < 11 && a.sfn[k] != ' '; ++k) disp[n++] = (char)a.sfn[k];
        disp[n] = '\0';
        snprintf(alias, sizeof(alias), "/%s", disp);
        expect_refused("/Long name for alias test.txt", alias, FL_ERR_ARG);  /* SFN alias */
    }
    expect_refused("/A.TXT", "/D/X.TXT", FL_ERR_ARG);                  /* different directories */
    expect_refused("/A.TXT", "/D", FL_ERR_NOT_FILE);                   /* directory */
    expect_refused("/A.TXT", "/NODIR/X.TXT", FL_ERR_NOT_FOUND);
    expect_refused("/A.TXT", "bad*name", FL_ERR_ARG);
    {   /* open handle, also through a case alias */
        h = fl_fopen("/b.txt", "r");
        assert(h);
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_BUSY);
        assert(fl_fclose(h) == 0);
    }
    {   /* read-only attach */
        attach(0);
        writes = 0;
        assert(fl_exchange("/A.TXT", "/B.TXT", &outcome) == -1 && outcome == FL_XCHG_REJECTED &&
               fl_last_error() == FL_ERR_ACCESS && writes == 0);
        attach(1);
    }
    /* attributes: READ_ONLY, HIDDEN, SYSTEM */
    {
        static const unsigned char attrs[3] = { 0x21, 0x22, 0x24 };
        unsigned k;
        lookup("/RO.TXT", &a);
        off = find_sfn(img, a.sfn);
        for (k = 0; k < 3; ++k) {
            img[off + 11] = attrs[k];
            attach(1);
            expect_refused("/A.TXT", "/RO.TXT", FL_ERR_ACCESS);
        }
        img[off + 11] = 0x20;
        attach(1);
    }
    /* invalid size / start combinations, corrupt chains, shared chains */
    lookup("/A.TXT", &a); lookup("/B.TXT", &b);
    off = find_sfn(img, b.sfn);
    {
        unsigned char save_e[32];
        uint32_t b2, a2;
        memcpy(save_e, img + off, 32);
        set_entry(img + off, b.start_cluster, 0); attach(1);              /* empty with a cluster */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        set_entry(img + off, 0, 5); attach(1);                            /* data without a cluster */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        set_entry(img + off, b.start_cluster, 4 * c); attach(1);          /* chain too short */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        set_entry(img + off, b.start_cluster, 2 * c); attach(1);          /* chain too long */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        set_entry(img + off, geo.max_cluster + 1U, 10); attach(1);        /* start out of range */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        set_entry(img + off, a.start_cluster, a.size); attach(1);         /* identical start */
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        /* different start, shared tail: B's first cluster links into A's second */
        a2 = fat_get(a.start_cluster);
        b2 = fat_get(b.start_cluster);
        set_entry(img + off, b.start_cluster, 2 * c + 5);
        fat_set(b.start_cluster, a2); attach(1);
        expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
        fat_set(b.start_cluster, b2);
        memcpy(img + off, save_e, 32);
        /* cycle: B's last cluster points back to its first */
        {
            uint32_t x = b.start_cluster, last = x;
            while (fat_get(x) < 0x0FFFFFF8UL && (geo.fat_type == 32 || fat_get(x) < 0xFFF8U)) { last = x; x = fat_get(x); }
            last = x;
            fat_set(last, b.start_cluster); attach(1);
            expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
            fat_set(last, geo.fat_type == 16 ? 0xFFF7U : 0x0FFFFFF7UL); attach(1);   /* bad mark */
            expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
            fat_set(last, 0); attach(1);                                  /* free link */
            expect_refused("/A.TXT", "/B.TXT", FL_ERR_CHAIN);
            fat_set(last, eoc()); attach(1);
        }
        /* duplicate short name in the directory: ambiguous */
        {
            size_t coff;
            struct fl_lookup_result cc;
            unsigned char save_c[11];
            lookup("/C.TXT", &cc);
            coff = find_sfn(img, cc.sfn);
            memcpy(save_c, img + coff, 11);
            memcpy(img + coff, b.sfn, 11); attach(1);
            expect_refused("/A.TXT", "/B.TXT", FL_ERR_AMBIGUOUS);
            memcpy(img + coff, save_c, 11); attach(1);
        }
    }
    /* unwritten FAT changes of an open write handle */
    {
        static unsigned char data[70000];
        struct fl_lookup_result t;
        h = fl_fcreate("/PEND.TXT");
        assert(h);
        memset(data, 'p', sizeof(data));
        assert(fl_fwrite(data, 1, (int)(3 * c), h) == (int)(3 * c));
        if (fl_lookup("/A.TXT", FL_LOOKUP_STRICT, &t) == -1 && fl_last_error() == FL_ERR_BUSY)
            expect_refused("/A.TXT", "/B.TXT", FL_ERR_BUSY);
        else
            fprintf(stderr, "note: %s: no unwritten FAT change pending after the write\n", fixture);
        assert(fl_fclose(h) == 0);
    }
    /* sanity: the untouched pair still exchanges */
    success("/A.TXT", 2 * c + 5, 1, "/B.TXT", 3 * c, 2, 1);
    fl_shutdown();
}

/* Faults at W1/W2: build the same image, measure reads up to each write in a
 * clean run, then inject. */
struct fcase { const char *name; enum fault f; uint32_t at; int same_sector; int expect; int w1_on_disk; int w2_state; };
/* w2_state: 0 = original untouched, 1 = written, 2 = partial */

static void prepare_pair(const char *fixture, int same_sector) {
    char name[24];
    unsigned i;
    setup(fixture);
    if (same_sector) {      /* ORIG and TMP must not straddle a sector boundary */
        struct fl_lookup_result p;
        make("/PROBE.TXT", 0, 0);
        lookup("/PROBE.TXT", &p);
        if ((find_sfn(img, p.sfn) % 512U) / 32U == 14U) make("/PROBE2.TXT", 0, 0);
    }
    make("/ORIG.TXT", 2 * cluster_bytes + 3, 1);
    if (!same_sector)
        for (i = 0; i < 20; ++i) { snprintf(name, sizeof(name), "/PAD%02u.TXT", i); make(name, 0, 0); }
    make("/TMP.TXT", 3 * cluster_bytes + 1, 2);
    attach(1);                                  /* fresh library state for every run */
}

static void test_faults(const char *fixture, const char *outdir) {
    static const struct fcase cases[] = {
        { "w1_fail_before", F_FAIL_BEFORE, 1, 1, FL_XCHG_UNCERTAIN_W1, 0, 0 },
        { "w1_fail_after", F_FAIL_AFTER, 1, 1, FL_XCHG_UNCERTAIN_W1, 1, 0 },
        { "w1_partial", F_PARTIAL, 1, 0, FL_XCHG_UNCERTAIN_W1, 2, 0 },
        { "w1_corrupt_ok", F_TORN_OK, 1, 0, FL_XCHG_UNCERTAIN_W1, 2, 0 },
        { "w1_rb_fail", F_RB_FAIL, 1, 1, FL_XCHG_UNCERTAIN_W1, 1, 0 },
        { "w1_rb_corrupt", F_RB_CORRUPT, 1, 0, FL_XCHG_UNCERTAIN_W1, 1, 0 },
        { "w2_fail_before_same", F_FAIL_BEFORE, 2, 1, FL_XCHG_UNCERTAIN_W2, 1, 0 },
        { "w2_fail_before_diff", F_FAIL_BEFORE, 2, 0, FL_XCHG_UNCERTAIN_W2, 1, 0 },
        { "w2_fail_after_same", F_FAIL_AFTER, 2, 1, FL_XCHG_UNCERTAIN_W2, 1, 1 },
        { "w2_fail_after_diff", F_FAIL_AFTER, 2, 0, FL_XCHG_UNCERTAIN_W2, 1, 1 },
        { "w2_partial_same", F_PARTIAL, 2, 1, FL_XCHG_UNCERTAIN_W2, 1, 2 },
        { "w2_partial_diff", F_PARTIAL, 2, 0, FL_XCHG_UNCERTAIN_W2, 1, 2 },
        { "w2_corrupt_ok_diff", F_TORN_OK, 2, 0, FL_XCHG_UNCERTAIN_W2, 1, 2 },
        { "w2_rb_fail_same", F_RB_FAIL, 2, 1, FL_XCHG_UNCERTAIN_W2, 1, 1 },
        { "w2_rb_corrupt_diff", F_RB_CORRUPT, 2, 0, FL_XCHG_UNCERTAIN_W2, 1, 1 },
    };
    unsigned i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct fcase *k = &cases[i];
        struct snap s;
        int outcome;
        unsigned char *ro, *rr;
        char nm[80];
        prepare_pair(fixture, k->same_sector);
        take(&s, "/ORIG.TXT", "/TMP.TXT");
        assert((s.ooff / 512U == s.roff / 512U) == k->same_sector);
        memcpy(ref, img, (size_t)sectors * 512U);
        fault = k->f; fault_write = k->at;
        assert(run_x("/ORIG.TXT", "/TMP.TXT", &outcome) == -1);
        fault = F_NONE; rb_armed = 0;
        if (outcome != k->expect) { fprintf(stderr, "%s %s: outcome %d\n", fixture, k->name, outcome); abort(); }
        assert(writes == k->at);                               /* no follow-up write */
        ro = img + s.ooff; rr = img + s.roff;
        /* the replacement entry (W1) */
        if (k->w1_on_disk == 0) assert(memcmp(rr, ref + s.roff, 32) == 0);
        else if (k->w1_on_disk == 1) assert(entry_start(rr) == s.os && entry_size(rr) == s.oz);
        /* the original entry (W2) */
        if (k->at == 1 || k->w2_state == 0) {
            if (!(k->at == 1 && k->same_sector && k->w1_on_disk == 2)) assert(memcmp(ro, ref + s.ooff, 32) == 0);
        } else if (k->w2_state == 1) assert(entry_start(ro) == s.rs && entry_size(ro) == s.rz);
        /* nothing outside the directory sector(s) changed: no FAT, FSInfo, data */
        if (k->w1_on_disk != 2 && k->w2_state != 2) (void)diff_footprint(&s);
        else {
            size_t j;
            for (j = 0; j < (size_t)sectors * 512U; ++j)
                if (img[j] != ref[j]) assert(j / 512U == s.roff / 512U || j / 512U == s.ooff / 512U);
        }
        snprintf(nm, sizeof(nm), "%s_%s", fixture, k->name);
        save(outdir, nm);
        ++checks;
    }
    /* UNCHANGED / INCOMPLETE: the sector re-read before W1 / W2 fails. A
     * clean run of the identical state gives the number of the read made
     * right before each write (it must be that entry's directory sector). */
    {
        uint32_t at[2], w;
        int outcome, same;
        for (same = 1; same >= 0; --same) {
            struct snap s;
            char nm[80];
            prepare_pair(fixture, same);
            take(&s, "/ORIG.TXT", "/TMP.TXT");
            assert(run_x("/ORIG.TXT", "/TMP.TXT", &outcome) == 0 && writes == 2);
            at[0] = reads_at_write[0]; at[1] = reads_at_write[1];
            assert(lba_before_write[0] == s.roff / 512U && lba_before_write[1] == s.ooff / 512U);
            for (w = 0; w < 2; ++w) {
                prepare_pair(fixture, same);
                take(&s, "/ORIG.TXT", "/TMP.TXT");
                memcpy(ref, img, (size_t)sectors * 512U);
                fail_read_no = at[w];
                assert(run_x("/ORIG.TXT", "/TMP.TXT", &outcome) == -1);
                fail_read_no = 0;
                if (w == 0) {
                    assert(outcome == FL_XCHG_UNCHANGED && writes == 0 && memcmp(ref, img, (size_t)sectors * 512U) == 0);
                } else {
                    assert(outcome == FL_XCHG_INCOMPLETE && writes == 1);
                    assert(entry_start(img + s.roff) == s.os && entry_size(img + s.roff) == s.oz);
                    assert(memcmp(img + s.ooff, ref + s.ooff, 32) == 0);
                    (void)diff_footprint(&s);
                    snprintf(nm, sizeof(nm), "%s_incomplete_%s", fixture, same ? "same" : "diff");
                    save(outdir, nm);
                }
                ++checks;
            }
        }
    }
    fl_shutdown();
}

int main(int argc, char **argv) {
    const char *outdir = argc > 2 ? argv[2] : "build/xchg_out";
    assert(argc > 1);
    snprintf(fixture_dir, sizeof(fixture_dir), "%s", argv[1]);
    test_success("f16", outdir);
    test_success("f32", outdir);
    test_refusals("f16");
    test_refusals("f32");
    test_faults("f16", outdir);
    test_faults("f32", outdir);
    assert(same_count > 0 && diff_count > 0);
    printf("successful exchanges: %u same-sector, %u different-sector\n", same_count, diff_count);
    free(img); free(ref);
    printf("fat exchange tests passed: %u checks\n", checks);
    return 0;
}
