/* Kilo68k Stage 6A.1-B performance instrumentation (diagnostic build only).
 * BSD-2-Clause; see LICENSE.
 *
 * Built only with -DKILO_PERF (perf.c is compiled only then). In the normal
 * build every macro below expands to nothing or to its plain argument, so the
 * production code is unchanged. The instrumentation never accesses the card,
 * never changes control flow and only reads the 100 Hz system tick.
 *
 * Semantics (see the Stage 6A.1-B report):
 * - perf.sd_*: PHYSICAL firmware calls (SD_initialize, SD_get_size,
 *   SD_read_block, SD_write_block) counted as ATTEMPTED calls; *_fail counts
 *   the failed ones; *_ticks is the sum of the per-call tick differences.
 * - Physical block reads by purpose (mutually exclusive, sum = sd_rd):
 *   rd_lib (library media callback), rd_probe (raw probe), rd_l3 (L3
 *   read-back after a write), rd_bench (microbenchmarks only).
 * - Phases are exclusive and contiguous: their ticks add up to the total.
 */
#ifndef KILO68K_PERF_H
#define KILO68K_PERF_H

#include <stdint.h>

#ifdef KILO_PERF

#define PERF_VERSION "K6A1B-PERF r1"

enum perf_op {
    PO_NONE = 0, PO_OPEN, PO_SAVE_AS, PO_SAVE_UNNAMED, PO_REPLACE, PO_SAVE_CLEAN,
    PO_SAVE_REFUSED, PO_BENCH
};

/* Phases. SA_* inside a replacement are recorded as R2.* (perf.c). */
enum perf_phase {
    PP_PRE = 0,
    PP_O_MOUNT, PP_O_LOOKUP, PP_O_FOPEN, PP_O_READ, PP_O_CLOSE, PP_O_LOAD,
    PP_SA_RO, PP_SA_RW, PP_SA_CREATE, PP_SA_WRITE, PP_SA_CLOSE, PP_SA_VERIFY,
    PP_R0, PP_R1, PP_R2, PP_R2_RO, PP_R2_RW, PP_R2_CREATE, PP_R2_WRITE, PP_R2_CLOSE,
    PP_R2_VERIFY, PP_R3, PP_R4, PP_R5, PP_R6,
    PP_COUNT
};

struct perf_counters {
    uint32_t sd_init, sd_init_fail, sd_init_ticks;
    uint32_t sd_csd, sd_csd_fail, sd_csd_ticks;
    uint32_t sd_rd, sd_rd_fail, sd_rd_ticks;
    uint32_t sd_wr, sd_wr_fail, sd_wr_ticks;
    uint32_t rd_lib, rd_probe, rd_l3, rd_bench;
    uint32_t wr_rejected;                 /* write callbacks refused by the gate/fence */
    uint32_t attach, attach_fail, attach_ticks;
    uint32_t crc_bytes;                   /* bytes passed to fio_crc32 */
    uint32_t open_bytes;                  /* raw bytes read by Open */
    uint32_t write_bytes;                 /* bytes accepted by fl_fwrite (Save As) */
    uint32_t verify_bytes;                /* bytes read by verify() */
    uint32_t rawcrc_bytes;                /* bytes read by the R1 raw CRC */
    uint32_t svc, svc_ticks;              /* service callback (RX discard) */
    uint32_t ui, ui_ticks;                /* progress row renders inside storage */
};

extern struct perf_counters perf;

uint32_t perf_now(void);
void perf_phase(int phase);
void perf_op_begin(int op, const char *path, uint32_t size);
void perf_op_end(int status, int reason, uint32_t size);
void perf_op_noio(int op, const char *path, uint32_t size, int status);
void perf_set_unnamed(int on);
int perf_unnamed(void);
int perf_report_pending(void);
int perf_show_report(const char *message);
int perf_show_last(void);
int perf_microbench(void);

#define PERF_INC(f)         (perf.f++)
#define PERF_ADD(f, n)      (perf.f += (uint32_t)(n))
#define PERF_PHASE(p)       perf_phase(p)
/* A timed physical call: counts the attempt, a failure (result false) and the
 * elapsed ticks; evaluates to the call's own result. */
#define PERF_CALL(cnt, fails, ticks, expr) __extension__ ({                    \
        uint32_t perf_t0_ = perf_now();                                         \
        __typeof__(expr) perf_r_ = (expr);                                      \
        perf.ticks += perf_now() - perf_t0_;                                    \
        perf.cnt++;                                                             \
        if (!perf_r_) perf.fails++;                                             \
        perf_r_; })
#define PERF_SD_READ(expr)  PERF_CALL(sd_rd, sd_rd_fail, sd_rd_ticks, expr)
#define PERF_SD_WRITE(expr) PERF_CALL(sd_wr, sd_wr_fail, sd_wr_ticks, expr)
#define PERF_SD_CSD(expr)   PERF_CALL(sd_csd, sd_csd_fail, sd_csd_ticks, expr)
/* SD_initialize and fl_attach_media return 0 (SD_INIT_OK / FAT_INIT_OK) on
 * success: the failure test is inverted. */
#define PERF_RC_CALL(cnt, fails, ticks, expr) __extension__ ({                 \
        uint32_t perf_t0_ = perf_now();                                         \
        int perf_r_ = (int)(expr);                                              \
        perf.ticks += perf_now() - perf_t0_;                                    \
        perf.cnt++;                                                             \
        if (perf_r_ != 0) perf.fails++;                                         \
        perf_r_; })
#define PERF_SD_INIT(expr)  PERF_RC_CALL(sd_init, sd_init_fail, sd_init_ticks, expr)
#define PERF_ATTACH(expr)   PERF_RC_CALL(attach, attach_fail, attach_ticks, expr)
#define PERF_TIMED_VOID(cnt, ticks, stmt) do {                                  \
        uint32_t perf_t0_ = perf_now();                                         \
        stmt;                                                                   \
        perf.ticks += perf_now() - perf_t0_;                                    \
        perf.cnt++; } while (0)
#define PERF_SVC(expr) __extension__ ({                                         \
        uint32_t perf_t0_ = perf_now();                                         \
        int perf_r_ = (expr);                                                   \
        perf.svc_ticks += perf_now() - perf_t0_;                                \
        perf.svc++;                                                             \
        perf_r_; })

#else

#define PERF_INC(f)         ((void)0)
#define PERF_ADD(f, n)      ((void)0)
#define PERF_PHASE(p)       ((void)0)
#define PERF_SD_READ(expr)  (expr)
#define PERF_SD_WRITE(expr) (expr)
#define PERF_SD_CSD(expr)   (expr)
#define PERF_SD_INIT(expr)  (expr)
#define PERF_ATTACH(expr)   (expr)
#define PERF_TIMED_VOID(cnt, ticks, stmt) stmt
#define PERF_SVC(expr)      (expr)

#endif

#endif
