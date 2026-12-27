/* Kilo68k Stage 6A.1-B performance instrumentation (diagnostic build only;
 * compiled only with -DKILO_PERF, see Makefile). BSD-2-Clause; see LICENSE.
 *
 * Operation model: perf_op_begin() resets all counters (application and
 * library) and starts phase PRE; PERF_PHASE() switches the current phase,
 * attributing the elapsed ticks and a few counter deltas to the phase just
 * left (phases are exclusive and contiguous, so they add up to the total);
 * perf_op_end() closes the last phase and marks a report pending. main.c
 * shows the pending report after the command has finished, so the report
 * display is never part of a measured operation. Prompt and confirmation
 * time lies before perf_op_begin() and is never measured.
 *
 * The instrumentation performs no card access of its own, except in the
 * explicit read-only microbenchmarks (Ctrl-Y; Ctrl-B before Stage 4C).
 */
#include <stddef.h>
#include <string.h>
#include <sdfat.h>
#include "fat_perf.h"
#include "perf.h"
#include "fileio.h"
#include "prompt.h"
#include "terminal.h"

#ifdef KILO_PERF_HOST
#include <stdio.h>
#include <stdlib.h>
/* Host tests: a deterministic tick that advances by one on every read. */
static uint32_t host_ticks;
uint32_t perf_now(void) { return ++host_ticks; }
#else
#include "machine.h"
uint32_t perf_now(void) { return _TIMER_100HZ; }
#endif

struct perf_counters perf;

#define PERF_PATH_MAX 60U
#define PERF_MSG_MAX 72U
#define PERF_ROWS 23U
#define PERF_COLS 79U

static const char *const phase_name[PP_COUNT] = {
    "PRE",
    "O.MNT", "O.LKP", "O.OPN", "O.READ", "O.CLS", "O.LOAD",
    "S.RO", "S.RW", "S.CRE", "S.WR", "S.CLS", "S.VFY",
    "R0", "R1", "R2", "R2.RO", "R2.RW", "R2.CRE", "R2.WR", "R2.CLS", "R2.VFY",
    "R3", "R4", "R5", "R6"
};

static const char *const op_name[] = {
    "NONE", "OPEN", "SAVE-AS(Ctrl-W)", "SAVE-AS(Ctrl-S-unnamed)", "REPLACE(Ctrl-S)",
    "SAVE-CLEAN(Ctrl-S)", "SAVE-REFUSED", "BENCH"
};

struct phase_stat {
    uint32_t ticks, rd, wr, dir, init;
    uint8_t used;
};

static struct {
    int op;                     /* PO_NONE: no operation recorded yet */
    int active, pending, unnamed;
    uint32_t number;
    char path[PERF_PATH_MAX + 1U];
    unsigned int depth;
    uint32_t size;
    int status, reason;
    uint32_t t_begin, t_total;
    int phase;
    uint32_t t_phase, s_rd, s_wr, s_dir, s_init;
    struct phase_stat ph[PP_COUNT];
    struct perf_counters c;     /* copy taken at the end of the operation */
    struct fatfs_perf lib;
    char message[PERF_MSG_MAX + 1U];
} op;

/* ------------------------------------------------------------ phases --- */

static void phase_close(uint32_t now) {
    struct phase_stat *p = &op.ph[op.phase];
    uint32_t dir = fatfs_perf.rd_class[FATFS_PERF_DIR];
    p->ticks += now - op.t_phase;
    p->rd += perf.sd_rd - op.s_rd;
    p->wr += perf.sd_wr - op.s_wr;
    p->dir += dir - op.s_dir;
    p->init += perf.sd_init - op.s_init;
    p->used = 1;
    op.t_phase = now;
    op.s_rd = perf.sd_rd;
    op.s_wr = perf.sd_wr;
    op.s_dir = dir;
    op.s_init = perf.sd_init;
}

void perf_phase(int phase) {
    if (!op.active || phase < 0 || phase >= PP_COUNT) return;
    /* Save As phases inside a replacement belong to R2 */
    if (op.op == PO_REPLACE && phase >= PP_SA_RO && phase <= PP_SA_VERIFY)
        phase += PP_R2_RO - PP_SA_RO;
    phase_close(perf_now());
    op.phase = phase;
}

/* -------------------------------------------------------- operations --- */

static void copy_path(const char *path) {
    unsigned int n = 0, slashes = 0;
    if (path)
        for (; path[n]; ++n) {
            if (path[n] == '/') ++slashes;
            if (n < PERF_PATH_MAX) op.path[n] = path[n];
        }
    op.path[n < PERF_PATH_MAX ? n : PERF_PATH_MAX] = '\0';
    op.depth = slashes ? slashes - 1U : 0U;
}

void perf_op_begin(int kind, const char *path, uint32_t size) {
    memset(&perf, 0, sizeof(perf));
    memset(&fatfs_perf, 0, sizeof(fatfs_perf));
    memset(op.ph, 0, sizeof(op.ph));
    op.op = kind;
    op.number++;
    copy_path(path);
    op.size = size;
    op.status = op.reason = 0;
    op.message[0] = '\0';
    op.pending = 0;
    op.active = 1;
    op.phase = PP_PRE;
    op.s_rd = op.s_wr = op.s_dir = op.s_init = 0;
    op.t_begin = op.t_phase = perf_now();
}

void perf_op_end(int status, int reason, uint32_t size) {
    uint32_t now;
    if (!op.active) return;
    now = perf_now();
    phase_close(now);
    op.t_total = now - op.t_begin;
    op.status = status;
    op.reason = reason;
    if (size) op.size = size;
    op.c = perf;
    op.lib = fatfs_perf;
    op.active = 0;
    op.pending = 1;
}

void perf_op_noio(int kind, const char *path, uint32_t size, int status) {
    perf_op_begin(kind, path, size);
    perf_op_end(status, 0, 0);
}

void perf_set_unnamed(int on) { op.unnamed = on; }
int perf_unnamed(void) { return op.unnamed; }
int perf_report_pending(void) { return op.pending; }

/* ---------------------------------------------------------- rendering --- */

static char rows[PERF_ROWS][PERF_COLS + 1U];
static unsigned int nrows, col;

static void row_begin(void) {
    if (nrows < PERF_ROWS) rows[nrows][0] = '\0';
    col = 0;
}

static void put(const char *s) {
    if (nrows >= PERF_ROWS) return;
    while (*s && col < PERF_COLS) rows[nrows][col++] = *s++;
    rows[nrows][col] = '\0';
}

static void row_end(void) {
    if (nrows < PERF_ROWS) ++nrows;
}

static void dec(uint32_t v) {
    char d[11];
    unsigned int n = 0;
    do { d[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n) { char c[2] = { d[--n], '\0' }; put(c); }
}

static void dec_w(uint32_t v, unsigned int width) {
    uint32_t t = v;
    unsigned int n = 1;
    while (t >= 10U) { t /= 10U; ++n; }
    while (n++ < width) put(" ");
    dec(v);
}

/* ticks (10 ms) as seconds with two decimals */
static void secs(uint32_t ticks) {
    dec(ticks / 100U);
    put(".");
    if (ticks % 100U < 10U) put("0");
    dec(ticks % 100U);
}

static void text(const char *s, unsigned int max) {
    char c[2] = { 0, 0 };
    unsigned int n;
    for (n = 0; s[n] && n < max; ++n) {
        c[0] = (s[n] >= 32 && s[n] <= 126) ? s[n] : '?';
        put(c);
    }
}

static int emit(void) {
    unsigned int i;
    /* one frame like the help screen (cursor hidden while drawing); plain
     * CR LF separated lines keep a Tera Term log readable */
    static const char head[] = "\033[0m\033[?25l\033[2J\033[H";
    static const char tail[] = "\033[?25h";
    if (terminal_write(head, sizeof(head) - 1U) < 0) return -1;
    for (i = 0; i < nrows; ++i) {
        unsigned int n = 0;
        while (rows[i][n]) ++n;
        if (n && terminal_write(rows[i], n) < 0) return -1;
        if (i + 1U < nrows && terminal_write("\r\n", 2) < 0) return -1;
    }
    if (terminal_write(tail, sizeof(tail) - 1U) < 0) return -1;
#ifdef KILO_PERF_HOST
    if (getenv("KILO_PERF_HOST_DUMP")) {
        for (i = 0; i < nrows; ++i) fprintf(stderr, "%s\n", rows[i]);
    }
#endif
    return 0;
}

static int modal(void) {
#ifdef KILO_PERF_NOSHOW
    /* host equivalence runs: rendered (and optionally dumped), not shown */
    unsigned int i;
#ifdef KILO_PERF_HOST
    if (getenv("KILO_PERF_HOST_DUMP"))
        for (i = 0; i < nrows; ++i) fprintf(stderr, "%s\n", rows[i]);
#else
    (void)i;
#endif
    return 0;
#else
    /* the help screen's input boundaries: nothing typed reaches the document */
    if (terminal_discard_input() < 0 || emit() < 0) return -1;
    if (prompt_wait_dismiss() < 0) return -1;
    return terminal_discard_input();
#endif
}

static void phase_cell(int p) {
    const struct phase_stat *s = &op.ph[p];
    unsigned int n = 0;
    while (phase_name[p][n]) ++n;
    put(phase_name[p]);
    while (n++ < 7U) put(" ");
    dec_w(s->ticks, 6);
    dec_w(s->rd, 6);
    dec_w(s->wr, 4);
    dec_w(s->dir, 6);
    dec_w(s->init, 3);
}

static void build_report(void) {
    const struct perf_counters *c = &op.c;
    const struct fatfs_perf *l = &op.lib;
    int list[PP_COUNT], used = 0, i, half;
    uint32_t sum = 0;
    int ok_ph, ok_rd, ok_lib, ok_lw;
    nrows = 0;

    row_begin(); put("=== " PERF_VERSION " #"); dec(op.number); put(" ");
    put(op.op >= 0 && op.op <= PO_BENCH ? op_name[op.op] : "?");
    put(" status="); if (op.status < 0) { put("-"); dec((uint32_t)-op.status); } else dec((uint32_t)op.status);
    put(" reason="); dec((uint32_t)op.reason); row_end();

    row_begin(); put("PATH "); text(op.path[0] ? op.path : "-", PERF_PATH_MAX);
    put(" depth="); dec(op.depth); put(" size="); dec(op.size); row_end();

    row_begin(); put("MSG "); text(op.message[0] ? op.message : "-", PERF_MSG_MAX); row_end();

    row_begin(); put("TOTAL "); dec(op.t_total); put(" ticks = "); secs(op.t_total);
    put(" s | UI "); secs(c->ui_ticks); put(" s ("); dec(c->ui); put(") | SVC ");
    secs(c->svc_ticks); put(" s ("); dec(c->svc); put(")"); row_end();

    for (i = 0; i < PP_COUNT; ++i)
        if (op.ph[i].used && (op.ph[i].ticks || op.ph[i].rd || op.ph[i].wr || i != PP_PRE)) {
            list[used++] = i;
            sum += op.ph[i].ticks;
        }
    row_begin();
    put("PHASE   ticks  sdrd sdwr dirsec in | PHASE   ticks  sdrd sdwr dirsec in");
    row_end();
    half = (used + 1) / 2;
    for (i = 0; i < half; ++i) {
        row_begin();
        phase_cell(list[i]);
        if (i + half < used) { put(" | "); phase_cell(list[i + half]); }
        row_end();
    }

    row_begin(); put("SD init "); dec(c->sd_init); put("/f"); dec(c->sd_init_fail); put(" ");
    secs(c->sd_init_ticks); put("s csd "); dec(c->sd_csd); put("/f"); dec(c->sd_csd_fail);
    put(" rd "); dec(c->sd_rd); put("/f"); dec(c->sd_rd_fail); put(" "); secs(c->sd_rd_ticks);
    put("s wr "); dec(c->sd_wr); put("/f"); dec(c->sd_wr_fail); put(" "); secs(c->sd_wr_ticks);
    put("s"); row_end();

    row_begin(); put("SD rd by purpose: lib "); dec(c->rd_lib); put(" probe "); dec(c->rd_probe);
    put(" l3 "); dec(c->rd_l3); put(" bench "); dec(c->rd_bench); put(" | wr gate-rejected ");
    dec(c->wr_rejected); row_end();

    row_begin(); put("LIB rd req "); dec(l->rd_calls); put("c "); dec(l->rd_sectors); put("s f");
    dec(l->rd_fail); put(": att "); dec(l->rd_class[FATFS_PERF_ATTACH]); put(" rsv ");
    dec(l->rd_class[FATFS_PERF_RSVD]); put(" fat "); dec(l->rd_class[FATFS_PERF_FAT]);
    put(" dir "); dec(l->rd_class[FATFS_PERF_DIR]); put(" data "); dec(l->rd_class[FATFS_PERF_DATA]);
    row_end();

    row_begin(); put("LIB wr req "); dec(l->wr_calls); put("c "); dec(l->wr_sectors); put("s f");
    dec(l->wr_fail); put(": att "); dec(l->wr_class[FATFS_PERF_ATTACH]); put(" rsv ");
    dec(l->wr_class[FATFS_PERF_RSVD]); put(" fat "); dec(l->wr_class[FATFS_PERF_FAT]);
    put(" dir "); dec(l->wr_class[FATFS_PERF_DIR]); put(" data "); dec(l->wr_class[FATFS_PERF_DATA]);
    row_end();

    row_begin(); put("DIR sec rd "); dec(l->dir_reads); put(" reuse "); dec(l->dir_hits);
    put(" | lookups "); dec(l->lookups); put(" passes "); dec(l->lookup_passes);
    put(" parentres "); dec(l->path_res); row_end();

    row_begin(); put("FAT hit "); dec(l->fat_hits); put(" load "); dec(l->fat_loads); put("/");
    dec(l->fat_load_sectors); put("s wb "); dec(l->fat_wb); put("/"); dec(l->fat_wb_sectors);
    put("s alloc "); dec(l->alloc_entries); put(" freecnt "); dec(l->freecnt_entries);
    put(" next "); dec(l->next_cluster); put(" raw "); dec(l->fat_raw); row_end();

    row_begin(); put("ATTACH "); dec(c->attach); put("/f"); dec(c->attach_fail); put(" ");
    secs(c->attach_ticks); put("s (lib "); dec(l->attach); put(") XCHG "); dec(l->xchg);
    put(" CHK "); dec(l->xchg_check); put(" RM "); dec(l->remove); row_end();

    row_begin(); put("BYTES crc "); dec(c->crc_bytes); put(" open "); dec(c->open_bytes);
    put(" write "); dec(c->write_bytes); put(" verify "); dec(c->verify_bytes); put(" rawcrc ");
    dec(c->rawcrc_bytes); row_end();

    ok_ph = sum == op.t_total;
    ok_rd = c->sd_rd == c->rd_lib + c->rd_probe + c->rd_l3 + c->rd_bench;
    ok_lib = l->rd_sectors == l->rd_class[0] + l->rd_class[1] + l->rd_class[2] +
             l->rd_class[3] + l->rd_class[4];
    ok_lw = l->wr_sectors == l->wr_class[0] + l->wr_class[1] + l->wr_class[2] +
            l->wr_class[3] + l->wr_class[4];
    /* the library counts requested sectors; after a failed physical read the
     * callback stops, so the two may differ only when sd rd fail > 0 */
    row_begin(); put("CHECK phases=total "); put(ok_ph ? "OK" : "DIFF");
    put(" | rd purposes "); put(ok_rd ? "OK" : "DIFF");
    put(" | lib classes "); put(ok_lib && ok_lw ? "OK" : "DIFF");
    put(" | lib rd "); dec(l->rd_sectors); put(l->rd_sectors == c->rd_lib ? "=" : "<>");
    put("sd "); dec(c->rd_lib); row_end();

    row_begin(); put("=== END #"); dec(op.number); put(" (Esc returns to the editor)"); row_end();
}

int perf_show_report(const char *message) {
    unsigned int n = 0;
    if (!op.pending) return 0;
    op.pending = 0;
    if (message)
        for (; message[n] && n < PERF_MSG_MAX; ++n) op.message[n] = message[n];
    op.message[n] = '\0';
    build_report();
    return modal();
}

int perf_show_last(void) {
    if (op.op == PO_NONE) {
        nrows = 0;
        row_begin(); put("=== " PERF_VERSION ": no operation recorded yet"); row_end();
        row_begin(); put("=== END (Esc returns to the editor)"); row_end();
        return modal();
    }
    if (op.op == PO_BENCH) return modal();  /* the benchmark screen is still in rows[] */
    build_report();
    return modal();
}

/* ---------------------------------------------------- microbenchmarks --- */

static unsigned char bench_buf[4096] __attribute__((aligned(4)));
static unsigned char bench_a[512] __attribute__((aligned(4)));
static unsigned char bench_b[512] __attribute__((aligned(4)));
static volatile uint32_t bench_sink;
static uint32_t bench_counter;

/* the fsave.c bytes_equal algorithm (static there) */
static int bench_equal(const void *a, const void *b, uint32_t n) {
    const unsigned char *x = a, *y = b;
    while (n--) if (*x++ != *y++) return 0;
    return 1;
}

static int __attribute__((noinline)) bench_trivial(void) { return (int)(bench_sink & 0U); }

static void per_op(uint32_t ticks, uint32_t n, const char *unit) {
    /* microseconds per operation: ticks * 10000 / n (ticks are small here) */
    put(" = "); dec(n ? ticks * 10000U / n : 0); put(unit);
}

static void bench_service(void) { (void)terminal_service_discard(NULL); }

int perf_microbench(void) {
    struct fl_geometry g;
    uint32_t t, t_a, t_b, i, lba, n2, fails;
    volatile uint32_t k;
    int mounted_before = fio_mounted(), mount_rc = 0;
    static const char wait_screen[] =
        "\033[0m\033[2J\033[H=== " PERF_VERSION " MICROBENCHMARKS RUNNING (READ-ONLY, ABOUT 1 MIN)";

    if (terminal_discard_input() < 0) return -1;
    if (terminal_write(wait_screen, sizeof(wait_screen) - 1U) < 0) return -1;
    perf_op_begin(PO_BENCH, "", 0);
    nrows = 0;
    row_begin(); put("=== " PERF_VERSION " BENCH #"); dec(op.number); put(" (read-only)"); row_end();

    /* Stage 5C: RX service cost without SD access: the operation-mode pump
     * (one firmware poll) against the full service (mode switches + poll),
     * 2000 calls each, normally with an idle line. */
    if (terminal_op_begin(TERMINAL_OP_DISCARD, perf_now) < 0) return -1;
    t_a = perf_now();
    for (i = 0; i < 2000U; ++i)
        if (terminal_op_service() < 0) { (void)terminal_op_end(); return -1; }
    t_a = perf_now() - t_a;
    if (terminal_op_end() < 0) return -1;
    t_b = perf_now();
    for (i = 0; i < 2000U; ++i)
        if (terminal_service_rx() < 0) return -1;
    t_b = perf_now() - t_b;
    row_begin(); put("P5 RX service 2000x: op-mode pump "); dec(t_a); put(" t, full service ");
    dec(t_b); put(" t"); row_end();

    t = perf_now();
    if (!mounted_before) mount_rc = (int)fio_mount();
    t = perf_now() - t;
    row_begin(); put("MOUNT ");
    if (mounted_before) put("already mounted (no SD access)");
    else if (mount_rc != 0) { put("FAILED rc="); dec((uint32_t)mount_rc); }
    else { put("fio_mount (init+attach) "); dec(t); put(" t"); }
    row_end();
    if (mount_rc != 0 || fl_get_geometry(&g) != 0) {
        row_begin(); put("NO VALID VOLUME: SD benchmarks skipped"); row_end();
        g.lba_begin = 0;
        g.fat_sectors = 0;
    } else {
        row_begin(); put("GEOM FAT"); dec(g.fat_type); put(" spc "); dec(g.sectors_per_cluster);
        put(" vol LBA "); dec(g.lba_begin); put(" FAT LBA "); dec(g.fat_active_lba);
        put(" fatsec "); dec(g.fat_sectors); row_end();

        /* M1: one sector (the volume boot sector) read repeatedly */
        fails = 0;
        t = perf_now();
        for (i = 0; i < 200U; ++i) {
            PERF_INC(rd_bench);
            if (!PERF_SD_READ(SD_read_block(fio_card(), g.lba_begin, bench_buf))) ++fails;
        }
        t = perf_now() - t;
        bench_service();
        row_begin(); put("M1 read same sector 200x LBA "); dec(g.lba_begin); put(": "); dec(t);
        put(" t"); per_op(t, 200U, " us/read"); put(" fail "); dec(fails); row_end();

        /* M2: consecutive sectors of the active FAT (always inside the volume) */
        n2 = g.fat_sectors < 200U ? g.fat_sectors : 200U;
        lba = g.fat_active_lba;
        fails = 0;
        t = perf_now();
        for (i = 0; i < n2; ++i) {
            PERF_INC(rd_bench);
            if (!PERF_SD_READ(SD_read_block(fio_card(), lba + i, bench_buf))) ++fails;
        }
        t = perf_now() - t;
        bench_service();
        row_begin(); put("M2 read sequential "); dec(n2); put("x from LBA "); dec(lba); put(": ");
        dec(t); put(" t"); per_op(t, n2, " us/read"); put(" fail "); dec(fails); row_end();
    }

    /* M3: CRC-32 over 256 KiB of RAM */
    for (i = 0; i < sizeof(bench_buf); ++i) bench_buf[i] = (unsigned char)(i * 7U);
    t = perf_now();
    for (i = 0; i < 64U; ++i) bench_sink += fio_crc32(0, bench_buf, sizeof(bench_buf));
    t = perf_now() - t;
    bench_service();
    row_begin(); put("M3 CRC-32 256 KiB: "); dec(t); put(" t"); per_op(t, 256U, " us/KiB"); row_end();

    /* M4: 512-byte compare (equal buffers: the full length is compared) */
    memset(bench_a, 0x5A, sizeof(bench_a));
    memset(bench_b, 0x5A, sizeof(bench_b));
    t = perf_now();
    for (i = 0; i < 1000U; ++i) bench_sink += (uint32_t)bench_equal(bench_a, bench_b, 512U);
    t = perf_now() - t;
    bench_service();
    row_begin(); put("M4 compare 512 B 1000x: "); dec(t); put(" t"); per_op(t, 1000U, " us/op"); row_end();

    /* M5: counter increment cost (volatile loop index, global counter) */
    t_a = perf_now();
    for (k = 0; k < 100000U; ++k) {}
    t_a = perf_now() - t_a;
    t_b = perf_now();
    for (k = 0; k < 100000U; ++k) { bench_counter++; __asm__ volatile ("" ::: "memory"); }
    t_b = perf_now() - t_b;
    bench_sink += bench_counter;
    bench_service();
    row_begin(); put("M5 loop 100000x: empty "); dec(t_a); put(" t, +counter "); dec(t_b);
    put(" t => "); dec(t_b > t_a ? (t_b - t_a) * 100U : 0); put(" ns/increment"); row_end();

    /* M6: tick read cost */
    t_a = perf_now();
    for (k = 0; k < 20000U; ++k) bench_sink += perf_now();
    t_a = perf_now() - t_a;
    bench_service();
    row_begin(); put("M6 tick read 20000x: "); dec(t_a); put(" t => "); dec(t_a * 500U);
    put(" ns/read (incl. loop)"); row_end();

    /* M7: timed-call wrapper cost (PERF_RC_CALL around a trivial call) */
    t_a = perf_now();
    for (k = 0; k < 20000U; ++k) bench_sink += (uint32_t)bench_trivial();
    t_a = perf_now() - t_a;
    t_b = perf_now();
    for (k = 0; k < 20000U; ++k)
        bench_sink += (uint32_t)PERF_RC_CALL(attach, attach_fail, attach_ticks, bench_trivial());
    t_b = perf_now() - t_b;
    bench_service();
    row_begin(); put("M7 timed wrapper 20000x: plain "); dec(t_a); put(" t, wrapped "); dec(t_b);
    put(" t => "); dec(t_b > t_a ? (t_b - t_a) * 500U : 0); put(" ns/call"); row_end();

    /* M8: repeated SD initialisation; the cached read-only mount is dropped
     * afterwards (the next Open initialises and mounts again). Between
     * operations the application never holds a writable session or
     * unwritten FAT changes (every save ends with fl_shutdown). */
    if (mount_rc == 0) {
        fails = 0;
        t = perf_now();
        for (i = 0; i < 20U; ++i)
            if (PERF_SD_INIT(SD_initialize(fio_card())) != SD_INIT_OK) ++fails;
        t = perf_now() - t;
        fio_unmount();
        bench_service();
        row_begin(); put("M8 SD_initialize 20x: "); dec(t); put(" t"); per_op(t, 20U, " us/init");
        put(" fail "); dec(fails); row_end();
        row_begin(); put("   mount dropped: the next Open initialises and mounts again"); row_end();
    }

    row_begin(); put("SD totals: rd "); dec(perf.sd_rd); put(" (fail "); dec(perf.sd_rd_fail);
    put(") init "); dec(perf.sd_init); put(" (fail "); dec(perf.sd_init_fail); put("), no writes");
    row_end();
    row_begin(); put("=== END BENCH #"); dec(op.number); put(" (Esc returns to the editor)"); row_end();
    op.active = 0;
    op.pending = 0;
    return modal();
}
