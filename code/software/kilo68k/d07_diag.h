/* Temporary D07 diagnostics; BSD-2-Clause, see LICENSE. Source-only stage B. */
#ifndef KILO68K_D07_DIAG_H
#define KILO68K_D07_DIAG_H

#if defined(KILO_D07_TRACE_ONLY) && defined(KILO_D07_TRACE_TIMING)
#error "Select exactly one D07 variant"
#endif
#if defined(KILO_D07_TRACE_ONLY) || defined(KILO_D07_TRACE_TIMING)
#ifndef KILO_RX_DIAGNOSTICS
#error "D07 requires KILO_RX_DIAGNOSTICS"
#endif
#define KILO_D07_ENABLED 1
#include <stddef.h>
#include <stdint.h>

#define D07_CAPACITY 256U
#define D07_ACK_FLAG 0x80U
/* RX origin low bits; bit 7 denotes RX during ARM acknowledgement. */
enum d07_source { D07_PUMP, D07_DIRECT_POLL, D07_DIRECT_TIMED };
enum d07_state { D07_DISABLED, D07_ARMED, D07_FULL, D07_FROZEN, D07_ERROR };
enum d07_operation { D07_JOIN, D07_SPLIT, D07_RENDER, D07_BUILD, D07_TX, D07_OP_COUNT };
enum d07_outcome { D07_SUCCESS, D07_REJECTED, D07_FAILED };
struct d07_record {
    uint32_t tick;
    uint16_t fifo;
    uint8_t byte, source_flags;
};
/* Page 0 metadata: 64 big-endian u32 words, followed by 8 chronological
 * 16-byte gap records. Absent timing/gaps serialize as zeros, validity=0.
 * Gap record: delta,before_rx,after_rx (u32),fifo(u16),context,flags(u8).
 * Ordinals are relative to ARM, one-based. Trace slot i is ordinal i+1.
 * freeze ordinal, not raw byte value, distinguishes Ctrl-T and pre-read tail.
 */
enum d07_word {
    D07_GENERATION, D07_MODE, D07_STATE, D07_FLAGS, D07_COUNT,
    D07_RX_SEEN, D07_CONSUMED, D07_OMITTED, D07_FREEZE_ORDINAL,
    D07_FREEZE_REASON, D07_ARM_DIRECT, D07_ARM_PUMP,
    D07_FREEZE_DIRECT, D07_FREEZE_PUMP, D07_ACK_RX_END, D07_FREEZE_FIFO,
    D07_LIMIT, D07_TICK_HZ, D07_TIMING_VALID, D07_SATURATED,
    D07_READ_ATTEMPTS, D07_MAX_GAP, D07_MAX_POLL_READ, D07_MAX_TIMED_READ,
    D07_GAPS_GE1, D07_GAPS_GE2, D07_GAPS_GE5, D07_FIFO_PEAK,
    D07_ARM_TICK, D07_FREEZE_TICK,
    /* Each of JOIN,SPLIT,RENDER,BUILD,TX owns six words:
     * attempts,success,rejected,failed,max_ticks,total_ticks. */
    D07_OPERATIONS, /* words 30..59 */
    D07_GAP_COUNT = 60, D07_GAP_OVERWRITTEN, D07_GAP_HEAD, D07_ACK_EARLY
};
_Static_assert(sizeof(struct d07_record) == 8, "D07 record must be 8 bytes");
_Static_assert(offsetof(struct d07_record, fifo) == 4 &&
               offsetof(struct d07_record, byte) == 6, "D07 record layout");

/* All state belongs to the terminal diagnostic subsystem. No API polls RX. */
void d07_reset(void); /* preserves generation within this process */
void d07_error(void); /* freezes partial capture; never replaces transport error */
void d07_rx(uint8_t byte, uint8_t source, uint16_t fifo);
void d07_consumed(void);
int d07_arm(uint32_t direct, uint32_t pump);
void d07_freeze(uint32_t direct, uint32_t pump, uint16_t fifo);
int d07_is_frozen(void);
void d07_request_cancel(void);
void d07_request_timeout(void); /* genuine timed idle, not empty polling */
/* Called only for decoded INPUT events (Q/R/T handled first by main).
 * 1=request/control consumed, 0=ordinary event, -1=report TX failure.
 * Ctrl-G starts/restarts an addressed request only in FROZEN. */
int d07_request_key(int key);
#ifdef KILO_D07_TRACE_TIMING
void d07_read_begin(uint16_t fifo);
void d07_read_end(int result, int timed, uint16_t fifo);
void d07_operation_begin(enum d07_operation operation);
void d07_operation_end(enum d07_operation operation, enum d07_outcome outcome);
#define D07_BEGIN(op) d07_operation_begin(op)
#define D07_END(op, result) d07_operation_end(op, result)
#else
#define D07_BEGIN(op) ((void)0)
#define D07_END(op, result) ((void)0)
#endif
#else
/* No hook arguments are evaluated and no symbols/buffers emitted normally. */
#define D07_BEGIN(op) ((void)0)
#define D07_END(op, result) ((void)0)
#endif
#endif
