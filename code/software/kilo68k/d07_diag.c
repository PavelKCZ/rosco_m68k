/* Temporary bounded D07 diagnostic variant; BSD-2-Clause, see LICENSE. */
#include "d07_diag.h"
#ifdef KILO_D07_ENABLED
#include "terminal.h"
#include <string.h>
#ifdef KILO_D07_TRACE_TIMING
#include "machine.h"
#endif

#define FLAG_TIMING 1U
#define FLAG_BAD_ORDINAL 2U
#define FLAG_COUNTER_SAT 4U
#define GAP_AFTER_PENDING 1U
static struct d07_record records[D07_CAPACITY];
static uint32_t words[64];
struct gap_record {
    uint32_t delta, before_rx, after_rx;
    uint16_t fifo;
    uint8_t context, flags;
};
_Static_assert(sizeof(struct gap_record) == 16, "D07 gap layout");
#ifdef KILO_D07_TRACE_TIMING
static struct gap_record gaps[8];
#endif
/* Generation and request state are live, never serialized as mutable payload.
 * All report fields come from frozen words/records (or immutable ARM values). */
static struct {
    uint32_t generation, request_generation;
#ifdef KILO_D07_TRACE_TIMING
    uint32_t read_start, last_return, operation_start[D07_OP_COUNT];
    uint8_t return_valid, gap_context, active_operations;
#endif
    uint16_t request_page;
    uint8_t request_at, request_active, ack;
} live;
static char line[128];
static unsigned int line_length, line_prefix;
static int line_failed;
/* Mutable diagnostic storage only; target text/rodata sizes remain a D07-D
 * measurement. No duplicate frozen image and no full-screen report buffer. */
#ifdef KILO_D07_TRACE_TIMING
_Static_assert(sizeof(records)+sizeof(words)+sizeof(gaps)+sizeof(live)+
               sizeof(line)+sizeof(line_length)+sizeof(line_prefix)+sizeof(line_failed) < 3072, "D07 static budget");
#else
_Static_assert(sizeof(records)+sizeof(words)+sizeof(live)+sizeof(line)+
               sizeof(line_length)+sizeof(line_prefix)+sizeof(line_failed) < 3072, "D07 static budget");
#endif

static int capturing(void) {
    return words[D07_STATE] == D07_ARMED || words[D07_STATE] == D07_FULL;
}
static void add(uint32_t *n, uint32_t amount) {
    if (UINT32_MAX - *n < amount) {
        *n = UINT32_MAX;
        words[D07_SATURATED] = 1;
        words[D07_FLAGS] |= FLAG_COUNTER_SAT;
    } else *n += amount;
}
#ifdef KILO_D07_TRACE_TIMING
static uint32_t tick(void) { return _TIMER_100HZ; }
#endif
void d07_reset(void) {
    memset(words, 0, sizeof(words));
    live.request_active = live.request_at = live.ack = 0;
#ifdef KILO_D07_TRACE_TIMING
    live.return_valid = live.gap_context = live.active_operations = 0;
#endif
}
void d07_error(void) {
    if (capturing()) {
#ifdef KILO_D07_TRACE_TIMING
        for (unsigned int op = 0; op < D07_OP_COUNT; ++op)
            d07_operation_end((enum d07_operation)op, D07_FAILED);
#endif
        words[D07_FREEZE_REASON] = 2; /* transport failure, no synthetic Ctrl-T */
#ifdef KILO_D07_TRACE_TIMING
        words[D07_FREEZE_TICK] = tick();
#endif
        words[D07_STATE] = D07_ERROR;
    }
    d07_request_cancel();
}
void d07_rx(uint8_t byte, uint8_t source, uint16_t fifo) {
    uint32_t index;
    if (!capturing()) return;
    add(&words[D07_RX_SEEN], 1);
    if (fifo > words[D07_FIFO_PEAK]) words[D07_FIFO_PEAK] = fifo;
    index = words[D07_COUNT];
    if (live.ack) {
        source |= D07_ACK_FLAG;
        add(&words[D07_ACK_EARLY], 1);
    }
#ifdef KILO_D07_TRACE_TIMING
    /* Resolve pending next-success ordinals in bounded history. */
    for (unsigned int i = 0; i < 8; ++i)
        if (gaps[i].flags & GAP_AFTER_PENDING) {
            gaps[i].after_rx = words[D07_RX_SEEN];
            gaps[i].flags &= (uint8_t)~GAP_AFTER_PENDING;
        }
#endif
    if (index == D07_CAPACITY) { add(&words[D07_OMITTED], 1); return; }
#ifdef KILO_D07_TRACE_TIMING
    records[index].tick = tick() - words[D07_ARM_TICK];
#else
    records[index].tick = 0; /* invalid; see MODE/TIMING_VALID */
#endif
    records[index].fifo = fifo;
    records[index].byte = byte;
    records[index].source_flags = source;
    words[D07_COUNT] = index + 1;
    if (index + 1 == D07_CAPACITY) words[D07_STATE] = D07_FULL;
}
void d07_consumed(void) {
    if (!capturing()) return;
    add(&words[D07_CONSUMED], 1);
    if (words[D07_CONSUMED] > words[D07_RX_SEEN])
        words[D07_FLAGS] |= FLAG_BAD_ORDINAL;
}
void d07_freeze(uint32_t direct, uint32_t pump, uint16_t fifo) {
    if (!capturing()) return; /* repeated Ctrl-T cannot overwrite */
    words[D07_FREEZE_ORDINAL] = words[D07_CONSUMED];
    if (words[D07_RX_SEEN] == UINT32_MAX || words[D07_CONSUMED] == UINT32_MAX)
        words[D07_FLAGS] |= FLAG_BAD_ORDINAL;
    words[D07_FREEZE_DIRECT] = direct;
    words[D07_FREEZE_PUMP] = pump;
    words[D07_FREEZE_FIFO] = fifo;
    words[D07_FREEZE_REASON] = 1;
    /* Valid healthy FIFO stream: consumed prefix + queued tail = RX returns. */
    if (words[D07_RX_SEEN] - words[D07_CONSUMED] != fifo)
        words[D07_FLAGS] |= FLAG_BAD_ORDINAL;
#ifdef KILO_D07_TRACE_TIMING
    words[D07_FREEZE_TICK] = tick();
#endif
    words[D07_STATE] = D07_FROZEN;
    d07_request_cancel();
}
int d07_is_frozen(void) { return words[D07_STATE] == D07_FROZEN; }
void d07_request_cancel(void) { live.request_active = live.request_at = 0; }
void d07_request_timeout(void) { d07_request_cancel(); }

/* Wire format v1 (CRC input, not ANSI):
 * 'D','0','7',1,kind,mode (six bytes), generation:u32, page:u16,
 * pages:u16,length:u16, then payload. Integers are big-endian.
 * kind=0 ARM: four u32 words(capacity,arm_direct,arm_pump,tick_hz).
 * kind=1 PAGE: page0=256 metadata bytes+128 gap bytes; pages1..N=records.
 * kind=2 ERROR: one u32 error code (1 generation,2 page,3 grammar).
 * CRC32/IEEE reflected, init/xorout FFFFFFFF, polynomial EDB88320.
 * Each payload row begins "D " followed by uppercase hex. Page0 rows hold
 * 24 bytes each, data rows one 8-byte record. END repeats kind/gen/page/CRC.
 * No sizeof(struct) bytes are serialized. No output is made by RX hooks.
 */
static uint8_t mode(void) {
#ifdef KILO_D07_TRACE_TIMING
    return 2;
#else
    return 1;
#endif
}
static unsigned int pages(void) { return 1U + (words[D07_COUNT] + 15U) / 16U; }
static uint8_t byte32(uint32_t value, unsigned int at) {
    return (uint8_t)(value >> (24U - 8U * at));
}
static uint8_t gap_byte(unsigned int offset) {
#ifdef KILO_D07_TRACE_TIMING
    unsigned int index = offset / 16U, at = offset % 16U;
    const struct gap_record *g;
    if (index >= words[D07_GAP_COUNT]) return 0;
    if (words[D07_GAP_COUNT] == 8) index = (index + words[D07_GAP_HEAD]) % 8;
    g = &gaps[index];
    if (at < 4) return byte32(g->delta, at);
    if (at < 8) return byte32(g->before_rx, at - 4);
    if (at < 12) return byte32(g->after_rx, at - 8);
    if (at == 12) return (uint8_t)(g->fifo >> 8);
    if (at == 13) return (uint8_t)g->fifo;
    return at == 14 ? g->context : g->flags;
#else
    (void)offset;
    return 0;
#endif
}
static uint8_t payload_byte(unsigned int kind, unsigned int page,
                            unsigned int offset, unsigned int error) {
    if (kind == 0) {
        unsigned int field = offset / 4U;
        uint32_t value = field == 0 ? D07_CAPACITY : field == 1 ? words[D07_ARM_DIRECT]
            : field == 2 ? words[D07_ARM_PUMP] : words[D07_TICK_HZ];
        return byte32(value, offset % 4U);
    }
    if (kind == 2) return byte32(error, offset);
    if (page == 0) {
        if (offset < 256) return byte32(words[offset / 4U], offset % 4U);
        return gap_byte(offset - 256);
    }
    {
        const struct d07_record *r = &records[(page - 1U) * 16U + offset / 8U];
        unsigned int at = offset % 8U;
        if (at < 4) return byte32(r->tick, at);
        if (at == 4) return (uint8_t)(r->fifo >> 8);
        if (at == 5) return (uint8_t)r->fifo;
        return at == 6 ? r->byte : r->source_flags;
    }
}
static uint32_t crc_byte(uint32_t crc, uint8_t byte) {
    crc ^= byte;
    for (unsigned int bit = 0; bit < 8; ++bit)
        crc = (crc >> 1) ^ ((crc & 1U) ? 0xEDB88320UL : 0U);
    return crc;
}
static uint32_t report_crc(unsigned int kind, unsigned int page,
                           unsigned int page_count, unsigned int length,
                           unsigned int error) {
    uint32_t crc = UINT32_MAX;
    crc = crc_byte(crc, 'D'); crc = crc_byte(crc, '0'); crc = crc_byte(crc, '7');
    crc = crc_byte(crc, 1); crc = crc_byte(crc, (uint8_t)kind); crc = crc_byte(crc, mode());
    for (unsigned int i = 0; i < 4; ++i)
        crc = crc_byte(crc, byte32(words[D07_GENERATION], i));
    crc = crc_byte(crc, (uint8_t)(page >> 8)); crc = crc_byte(crc, (uint8_t)page);
    crc = crc_byte(crc, (uint8_t)(page_count >> 8)); crc = crc_byte(crc, (uint8_t)page_count);
    crc = crc_byte(crc, (uint8_t)(length >> 8)); crc = crc_byte(crc, (uint8_t)length);
    for (unsigned int i = 0; i < length; ++i)
        crc = crc_byte(crc, payload_byte(kind, page, i, error));
    return crc ^ UINT32_MAX;
}
static void put(char c) {
    if (line_length == sizeof(line)) line_failed = 1;
    else line[line_length++] = c;
}
static void text(const char *s) { while (*s) put(*s++); }
static void hex(uint32_t value, unsigned int digits) {
    static const char alphabet[] = "0123456789ABCDEF";
    for (unsigned int i = digits; i; --i) put(alphabet[(value >> (4U * (i - 1U))) & 15U]);
}
static void row_begin(unsigned int row) {
    line_length = 0; line_failed = 0;
    text("\033[");
    if (row >= 10) put((char)('0' + row / 10));
    put((char)('0' + row % 10)); text(";1H\033[2K");
    line_prefix = line_length;
}
static int row_send(void) {
    if (line_failed || line_length - line_prefix > 79U) return -1;
    return terminal_write(line, line_length);
}
static int report(unsigned int kind, unsigned int page, unsigned int error) {
    unsigned int length, count, width;
    uint32_t crc;
    if (kind == 0) { length = 16; count = 1; width = 24; }
    else if (kind == 2) { length = 4; count = 1; width = 24; }
    else {
        count = pages();
        if (page >= count) return -1;
        length = page == 0 ? 384U : (words[D07_COUNT] - (page - 1U) * 16U) * 8U;
        if (page && length > 128U) length = 128U;
        width = page == 0 ? 24U : 8U;
    }
    crc = report_crc(kind, page, count, length, error);
    if (terminal_write("\033[0m\033[?25l", 10) < 0) return -1;
    for (unsigned int row = 1; row <= 25; ++row) {
        row_begin(row);
        if (row == 1) {
            text(kind == 0 ? "D07 ARM" : kind == 1 ? "D07 PAGE" : "D07 ERROR");
            text(" V=01 MODE="); put(mode() == 1 ? 'O' : 'T');
            text(" GEN="); hex(words[D07_GENERATION], 8);
        } else if (row == 2) {
            text("PAGE="); hex(page, 2); text(" PAGES="); hex(count, 2);
            text(" LEN="); hex(length, 4); text(" CAP=0100");
        } else if (row >= 3 && row <= 18) {
            unsigned int start = (row - 3U) * width;
            if (start < length) {
                text("D ");
                for (unsigned int i = start; i < length && i < start + width; ++i)
                    hex(payload_byte(kind, page, i, error), 2);
            }
        } else if (row == 24) {
            text("D07 END KIND="); hex(kind, 2);
            text(" GEN="); hex(words[D07_GENERATION], 8);
            text(" PAGE="); hex(page, 2); text(" CRC="); hex(crc, 8);
            if (page + 1U == count) text(" LAST");
        } else if (row == 25) text("RAM ONLY - frozen diagnostics; Ctrl-Q discards text and exits.");
        if (row_send() < 0) return -1;
    }
    return terminal_write("\033[1;1H\033[?25h", 12);
}
int d07_arm(uint32_t direct, uint32_t pump) {
    if (words[D07_STATE] != D07_DISABLED || live.generation == UINT32_MAX) return 0;
    d07_reset();
    words[D07_GENERATION] = ++live.generation;
    words[D07_MODE] = mode();
    words[D07_LIMIT] = D07_CAPACITY;
    words[D07_ARM_DIRECT] = direct;
    words[D07_ARM_PUMP] = pump;
#ifdef KILO_D07_TRACE_TIMING
    memset(gaps, 0, sizeof(gaps));
    words[D07_FLAGS] = FLAG_TIMING;
    words[D07_TIMING_VALID] = 1;
    words[D07_TICK_HZ] = 100;
    words[D07_ARM_TICK] = tick();
#endif
    words[D07_STATE] = D07_ARMED;
    live.ack = 1;
    if (report(0, 0, 0) < 0) { live.ack = 0; d07_error(); return -1; }
    live.ack = 0;
    words[D07_ACK_RX_END] = words[D07_RX_SEEN];
    return 1;
}
static int hex_digit(int key) {
    if (key >= '0' && key <= '9') return key - '0';
    if (key >= 'A' && key <= 'F') return key - 'A' + 10;
    if (key >= 'a' && key <= 'f') return key - 'a' + 10;
    return -1;
}
int d07_request_key(int key) {
    int digit;
    if (!d07_is_frozen()) return 0; /* No output in ARMED/FULL. */
    if (key == 7) {
        live.request_active = 1; live.request_at = 0;
        live.request_generation = 0; live.request_page = 0;
        return 1;
    }
    if (!live.request_active) return 0;
    if (key == KEY_ENTER && live.request_at == 11) {
        unsigned int error = live.request_generation != words[D07_GENERATION] ? 1U
            : live.request_page >= pages() ? 2U : 0U;
        unsigned int page = live.request_page;
        d07_request_cancel();
        return report(error ? 2U : 1U, error ? 0U : page, error) < 0 ? -1 : 1;
    }
    digit = hex_digit(key);
    if (live.request_at < 8 && digit >= 0)
        live.request_generation = (live.request_generation << 4) | (uint32_t)digit;
    else if (live.request_at == 8 && key == ':') { /* separator */ }
    else if ((live.request_at == 9 || live.request_at == 10) && digit >= 0)
        live.request_page = (uint16_t)((live.request_page << 4) | (unsigned int)digit);
    else {
        d07_request_cancel();
        return report(2, 0, 3) < 0 ? -1 : 1;
    }
    ++live.request_at;
    return 1;
}

#ifdef KILO_D07_TRACE_TIMING
void d07_read_begin(uint16_t fifo) {
    uint32_t now, delta;
    unsigned int index;
    if (!capturing()) return;
    now = tick();
    live.read_start = now;
    add(&words[D07_READ_ATTEMPTS], 1);
    if (!live.return_valid) return; /* no fabricated first gap */
    delta = now - live.last_return;
    if (delta > words[D07_MAX_GAP]) words[D07_MAX_GAP] = delta;
    if (delta >= 1) add(&words[D07_GAPS_GE1], 1);
    if (delta >= 2) add(&words[D07_GAPS_GE2], 1);
    if (delta >= 5) add(&words[D07_GAPS_GE5], 1);
    if (!delta) return;
    index = words[D07_GAP_HEAD];
    gaps[index].delta = delta;
    gaps[index].before_rx = words[D07_RX_SEEN];
    gaps[index].after_rx = UINT32_MAX;
    gaps[index].fifo = fifo;
    gaps[index].context = live.gap_context | live.active_operations;
    gaps[index].flags = GAP_AFTER_PENDING;
    words[D07_GAP_HEAD] = (index + 1U) % 8U;
    if (words[D07_GAP_COUNT] < 8) ++words[D07_GAP_COUNT];
    else add(&words[D07_GAP_OVERWRITTEN], 1);
}
void d07_read_end(int result, int timed, uint16_t fifo) {
    uint32_t now, duration;
    unsigned int field = timed ? D07_MAX_TIMED_READ : D07_MAX_POLL_READ;
    (void)result; /* successful bytes are counted exactly once in d07_rx */
    (void)fifo;
    if (!capturing()) return;
    now = tick();
    duration = now - live.read_start;
    if (duration > words[field]) words[field] = duration;
    if (now != words[D07_ARM_TICK]) words[D07_TIMING_VALID] |= 2U;
    live.last_return = now;
    live.return_valid = 1;
    live.gap_context = live.active_operations;
    /* Timed-read internal polling is deliberately excluded from MAX_GAP. */
}
void d07_operation_begin(enum d07_operation operation) {
    unsigned int base;
    if (!capturing() || (unsigned int)operation >= D07_OP_COUNT) return;
    base = D07_OPERATIONS + (unsigned int)operation * 6U;
    live.operation_start[operation] = tick();
    live.active_operations |= (uint8_t)(1U << operation);
    live.gap_context |= (uint8_t)(1U << operation);
    add(&words[base], 1);
}
void d07_operation_end(enum d07_operation operation, enum d07_outcome outcome) {
    uint32_t delta;
    unsigned int base;
    if (!capturing() || (unsigned int)operation >= D07_OP_COUNT ||
        !(live.active_operations & (1U << operation))) return;
    base = D07_OPERATIONS + (unsigned int)operation * 6U;
    delta = tick() - live.operation_start[operation];
    if (delta > words[base + 4]) words[base + 4] = delta;
    add(&words[base + 5], delta);
    add(&words[base + (outcome == D07_SUCCESS ? 1U : outcome == D07_REJECTED ? 2U : 3U)], 1);
    live.active_operations &= (uint8_t)~(1U << operation);
}
#endif
#else
/* The software.mk wildcard may be used by external consumers; keep an empty
 * diagnostic object free of code/data while avoiding an empty C unit. */
typedef int kilo_d07_disabled_translation_unit;
#endif
