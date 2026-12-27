/* Terminal lifecycle adapted from Kilo68k M2.1; BSD-2-Clause, see LICENSE. */
#include <stddef.h>
#include <termios.h>
#include "terminal.h"
#include "d07_diag.h"

/* HOLD (O3.1): after a blocking operation every byte is ignored, Ctrl-Q and
 * ESC included, until a timed read times out. QUIET (unknown ESC family)
 * keeps the historical Ctrl-Q/ESC priority. */
enum parser_state { INPUT, ESCAPE, CSI, SS3, DISCARD, QUIET, HOLD };
static enum parser_state state;
static unsigned char sequence[16];
static unsigned int used;
static int bound, have_saved;
static struct termios saved, timed_raw, polling_raw;
#define RX_CAPACITY 512U
#define RX_PUMP_LIMIT 16U
static unsigned char rx_fifo[RX_CAPACITY];
static unsigned int rx_head, rx_count;
static int transport_error, ready;
/* FIO-SAVE I4: a recoverable software FIFO overflow is pending */
static int overrun_pending;

int terminal_overrun_pending(void) { return overrun_pending; }
void terminal_overrun_ack(void) { overrun_pending = 0; }

#ifdef KILO_RX_DIAGNOSTICS
static struct terminal_rx_diagnostics diag, frozen;
static int diag_active, diag_frozen;
void terminal_diag_increment(uint32_t *counter, uint8_t *saturated) {
    if (*counter == UINT32_MAX) *saturated = 1;
    else ++*counter;
}
#define DIAG_COUNT(field) do { if (diag_active) \
    terminal_diag_increment(&diag.field, &diag.saturated); } while (0)
int terminal_diag_reset(void) {
    if (!ready || transport_error || state != INPUT || rx_count) return -1;
    diag = (struct terminal_rx_diagnostics){0};
    diag_active = 1;
    diag_frozen = 0;
#ifdef KILO_D07_ENABLED
    d07_reset();
#endif
    return 0;
}
void terminal_diag_snapshot(struct terminal_rx_diagnostics *out, int triggered) {
    if (!diag_frozen) {
        frozen = diag;
        frozen.fifo_pending = (uint16_t)rx_count;
        frozen.parser_state = (uint8_t)state;
        frozen.transport_error = (uint8_t)transport_error;
        frozen.ctrl_t_included = (uint8_t)(triggered && diag_active);
        diag_frozen = 1;
        diag_active = 0;
    }
    *out = frozen;
}
void terminal_diag_delivered(void) { DIAG_COUNT(delivered); }
void terminal_diag_accepted(void) { DIAG_COUNT(accepted); }
#else
#define DIAG_COUNT(field) ((void)0)
#endif

/* This is the only unpumped output path, also used after mode restoration
 * during cleanup. Never recurse through terminal_write from cleanup. */
static int direct_write(const char *data, unsigned int count) {
    while (count) {
        int n = rosco_termios_write(0, data, count);
        if (n <= 0 || (unsigned int)n > count) return -1;
        data += n;
        count -= (unsigned int)n;
    }
    return 0;
}

#ifdef KILO_D07_ENABLED
/* No new polling: wrap only the three existing actual read call sites. */
static int diagnostic_read(unsigned char *c, uint8_t source) {
    int n;
#ifdef KILO_D07_TRACE_TIMING
    d07_read_begin((uint16_t)rx_count);
#endif
    n = rosco_termios_read(0, c, 1);
    if (n == 1) d07_rx(*c, source, (uint16_t)rx_count);
#ifdef KILO_D07_TRACE_TIMING
    d07_read_end(n, source == D07_DIRECT_TIMED, (uint16_t)rx_count);
#endif
    return n;
}
#endif

/* Poll only with VMIN=VTIME=0. A zero result is not a parser timeout.
 * The fixed budget guarantees TX progress even under continuous RX. */
static int pump_rx(void) {
    unsigned int i;
    for (i = 0; i < RX_PUMP_LIMIT; ++i) {
        unsigned char c;
        int n;
#ifdef KILO_D07_ENABLED
        n = diagnostic_read(&c, D07_PUMP);
#else
        n = rosco_termios_read(0, &c, 1);
#endif
        if (n == 0) return 0;
        if (n != 1) return -1;
        DIAG_COUNT(rx_poll);
        if (rx_count == RX_CAPACITY) {
            /* FIO-SAVE I4: recoverable overflow (S1-R2 §13). The byte in c
             * is dropped with all queued, unparsed input and any partial
             * escape sequence; the parser holds until an idle gap. An
             * overflow while already in HOLD drops only bytes HOLD would
             * ignore: it is counted but raises no new event. */
            DIAG_COUNT(overflows);
            rx_head = rx_count = 0;
            if (state != HOLD) overrun_pending = 1;
            state = HOLD;
            used = 0;
#ifdef KILO_D07_ENABLED
            d07_request_cancel();
#endif
            continue;
        }
        rx_fifo[(rx_head + rx_count) % RX_CAPACITY] = c;
        ++rx_count;
        DIAG_COUNT(enqueued);
#ifdef KILO_RX_DIAGNOSTICS
        if (diag_active && rx_count > diag.fifo_peak)
            diag.fifo_peak = (uint16_t)rx_count;
#endif
    }
    return 0;
}

/* ---- Stage 5B: operation-scoped input mode (see terminal.h) ---- */
enum op_state { OP_IDLE, OP_ESC, OP_SEQ, OP_QUIET, OP_HOLD };
static int op_active, op_mode, op_cancel;
static enum op_state op_state;
static uint32_t op_since;               /* clock of the last ESC/quiet byte */
static uint32_t (*op_clock)(void);
#ifdef KILO_PERF
uint32_t terminal_op_services, terminal_op_empty;
#endif

int terminal_op_active(void) { return op_active; }
int terminal_op_cancelled(void) { return op_active && op_cancel; }

/* The parser's rules for the bytes it would see (parse_byte): HOLD ignores
 * everything; Ctrl-Q never changes the state; ESC always (re)starts a
 * sequence; ESC [ / ESC O run to a final byte 0x40-0x7E; another ESC family
 * is quiet until an idle gap. Every byte is dropped. */
static void op_feed(unsigned char c, uint32_t now) {
    if (op_state == OP_HOLD) { op_since = now; return; }
    if (c == 17) return;
    if (c == 27) { op_state = OP_ESC; op_since = now; return; }
    if (op_state == OP_ESC) {
        if (c == '[' || c == 'O') op_state = OP_SEQ;
        else { op_state = OP_QUIET; op_since = now; }
    } else if (op_state == OP_SEQ) {
        if (c >= 0x40 && c <= 0x7e) op_state = OP_IDLE;
    } else if (op_state == OP_QUIET) op_since = now;
}

/* An idle gap of TERMINAL_OP_ESC_TICKS ends ESC (a lone Esc: cancellation
 * in scan mode), quiet and hold, as a timed-read timeout does in the parser.
 * Unsigned subtraction keeps the comparison valid across clock wraparound. */
static void op_idle(uint32_t now) {
    if (op_state != OP_ESC && op_state != OP_QUIET && op_state != OP_HOLD) return;
    if ((uint32_t)(now - op_since) < TERMINAL_OP_ESC_TICKS) return;
    if (op_state == OP_ESC && op_mode == TERMINAL_OP_SCAN) op_cancel = 1;
    op_state = OP_IDLE;
}

int terminal_op_service(void) {
    unsigned int i;
    if (!op_active || !ready || transport_error) return -1;
#ifdef KILO_PERF
    ++terminal_op_services;
#endif
    for (i = 0; i < RX_PUMP_LIMIT; ++i) {
        unsigned char c;
        int n;
#ifdef KILO_D07_ENABLED
        n = diagnostic_read(&c, D07_PUMP);
#else
        n = rosco_termios_read(0, &c, 1);
#endif
        if (n == 0) {
#ifdef KILO_PERF
            if (!i) ++terminal_op_empty;
#endif
            break;
        }
        if (n != 1) {
            transport_error = 1;
#ifdef KILO_D07_ENABLED
            d07_error();
#endif
            return -1;
        }
        DIAG_COUNT(rx_poll);
        op_feed(c, op_clock());
    }
    op_idle(op_clock());
    return 0;
}

int terminal_op_begin(int mode, uint32_t (*clock)(void)) {
    uint32_t now;
    if (!ready || transport_error || op_active || !clock ||
        (mode != TERMINAL_OP_SCAN && mode != TERMINAL_OP_DISCARD)) return -1;
    if (tcsetattr(0, TCSANOW, &polling_raw) < 0) {
        (void)tcsetattr(0, TCSANOW, &timed_raw);
        transport_error = 1;
#ifdef KILO_D07_ENABLED
        d07_error();
#endif
        return -1;
    }
    op_clock = clock;
    now = clock();
    op_mode = mode;
    op_cancel = 0;
    op_since = now;
    /* The parser state and the queued bytes, in arrival order. */
    switch (state) {
    case ESCAPE: op_state = OP_ESC; break;
    case CSI: case SS3: case DISCARD: op_state = OP_SEQ; break;
    case QUIET: op_state = OP_QUIET; break;
    case HOLD: op_state = OP_HOLD; break;
    default: op_state = OP_IDLE; break;
    }
    while (rx_count) {
        op_feed(rx_fifo[rx_head], now);
        rx_head = (rx_head + 1U) % RX_CAPACITY;
        --rx_count;
    }
    rx_head = 0;
    state = INPUT;
    used = 0;
    op_active = 1;
    return 0;
}

int terminal_op_end(void) {
    int failed = 0;
    if (!op_active) return -1;
    op_active = 0;
    op_cancel = 0;
    /* Hand the scanner state back: a pending ESC is resolved by the next
     * timed read; the rest of a sequence is swallowed by DISCARD. */
    switch (op_state) {
    case OP_ESC: state = ESCAPE; break;
    case OP_SEQ: state = DISCARD; break;
    case OP_QUIET: state = QUIET; break;
    case OP_HOLD: state = HOLD; break;
    default: state = INPUT; break;
    }
    used = 0;
    if (!ready || transport_error) failed = 1;
    if (ready && tcsetattr(0, TCSANOW, &timed_raw) < 0) {
        failed = 1;
        transport_error = 1;
#ifdef KILO_D07_ENABLED
        d07_error();
#endif
    }
    return failed ? -1 : 0;
}

int terminal_service_rx(void) {
    int failed = 0;
    /* Called by the frame builder and between batch inputs, never inside
     * TX or cleanup. All public successful operations leave timed raw mode. */
    /* Stage 5B: inside an operation only pump into the scanner. */
    if (op_active) return terminal_op_service();
    if (!ready || transport_error) return -1;
    if (tcsetattr(0, TCSANOW, &polling_raw) < 0) failed = 1;
    if (!failed && pump_rx() < 0) failed = 1;
    /* Restore even if entering polling or pumping failed. A failed restore
     * permanently blocks subsequent reads, services and writes. */
    if (tcsetattr(0, TCSANOW, &timed_raw) < 0) failed = 1;
    if (failed) {
        transport_error = 1;
#ifdef KILO_D07_ENABLED
        d07_error();
#endif
    }
    return failed ? -1 : 0;
}

int terminal_escape_pending(void) {
    return ready && !transport_error && state == ESCAPE;
}

int terminal_service_discard(void *context) {
    (void)context;
    rx_head = rx_count = 0;
    if (terminal_service_rx() < 0) return -1;
    rx_head = rx_count = 0;
    return 0;
}

int terminal_discard_input(void) {
    unsigned int round;
    if (!ready || transport_error || op_active) return -1;
    for (round = 0; round < TERMINAL_DISCARD_ROUNDS; ++round) {
        rx_head = rx_count = 0;
        if (terminal_service_rx() < 0) return -1;
        if (!rx_count) break;
    }
    rx_head = rx_count = 0;
    state = HOLD;
    used = 0;
    return 0;
}

int terminal_write(const char *data, unsigned int count) {
    int failed = 0;
    if (!ready || transport_error || op_active) return -1;
    if (count == 0) return 0;
    if (tcsetattr(0, TCSANOW, &polling_raw) < 0) failed = 1;
    if (!failed && pump_rx() < 0) failed = 1;
    while (!failed && count) {
        /* A single-byte request cannot have a positive short result. */
        int n = rosco_termios_write(0, data, 1);
        if (n != 1) { failed = 1; break; }
        ++data;
        --count;
        if (pump_rx() < 0) failed = 1;
    }
    /* Attempt restoration even if switching to polling or I/O failed. */
    if (tcsetattr(0, TCSANOW, &timed_raw) < 0) failed = 1;
    if (failed) {
        transport_error = 1;
#ifdef KILO_D07_ENABLED
        d07_error();
#endif
    }
    return failed ? -1 : 0;
}

static int message(const char *s) {
    unsigned int n = 0;
    while (s[n]) ++n;
    return direct_write(s, n);
}

int terminal_open(void) {
    state = INPUT;
    overrun_pending = 0;
    op_active = op_cancel = 0;
    used = 0;
    bound = have_saved = ready = transport_error = 0;
    rx_head = rx_count = 0;
#ifdef KILO_D07_ENABLED
    d07_reset();
#endif
#ifdef KILO_RX_DIAGNOSTICS
    diag = (struct terminal_rx_diagnostics){0};
    diag_active = diag_frozen = 0;
#endif
    if (rosco_termios_bind(0, 0) < 0) return -1;
    bound = 1;
    if (tcgetattr(0, &saved) < 0) return -1;
    have_saved = 1;
    timed_raw = saved;
    cfmakeraw(&timed_raw);
    timed_raw.c_cc[VMIN] = 0;
    timed_raw.c_cc[VTIME] = 1;
    polling_raw = timed_raw;
    polling_raw.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSANOW, &timed_raw) < 0) return -1;
    ready = 1;
    /* The initial editor_render uses the same full layout as every redraw.
     * No preview text or separate initialization frame over document rows. */
    return 0;
}

int terminal_close(int failed) { return terminal_close_text(failed, NULL); }

int terminal_close_text(int failed, const char *text) {
    int result = failed != 0 || transport_error;
#ifdef KILO_D07_ENABLED
    if (result) d07_error();
#endif
    ready = 0;
    op_active = 0;                      /* Stage 5B: the saved mode is restored below */
    int restored = 0;
    if (bound) {
        /* Try every cleanup step even when a preceding write failed. */
        if (message("\033[0m\033[?25h\033[25;1H\033[2K") < 0) result = 1;
        if (have_saved && tcsetattr(0, TCSANOW, &saved) < 0) {
            restored = -1;
            result = 1;
        }
        if (message(restored < 0 ? "Kilo68k: terminal restore FAILED"
                    : text ? text
                    : result ? "Kilo68k: error; RAM text discarded"
                             : "Kilo68k: RAM text discarded") < 0) result = 1;
        if (message("\r") < 0) result = 1;
        if (rosco_termios_unbind(0) < 0) result = 1;
    }
    bound = have_saved = 0;
    return result;
}

static int decode(void) {
    if (used == 1) {
        switch (sequence[0]) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': return KEY_HOME;
        case 'F': return KEY_END;
        }
    }
    /* Stage 2: F1 is SS3 P (VT100, Tera Term) or CSI 11~ (PuTTY, xterm R6). */
    if (state == SS3 && used == 1 && sequence[0] == 'P') return KEY_HELP;
    if (state == CSI && used == 3 && sequence[0] == '1' && sequence[1] == '1' &&
        sequence[2] == '~') return KEY_HELP;
    /* Stage 5C: F3 is SS3 R (VT100, Tera Term) or CSI 13~ (PuTTY, xterm R6). */
    if (state == SS3 && used == 1 && sequence[0] == 'R') return KEY_FIND_NEXT;
    if (state == CSI && used == 3 && sequence[0] == '1' && sequence[1] == '3' &&
        sequence[2] == '~') return KEY_FIND_NEXT;
    if (state == CSI && used == 2 && sequence[1] == '~') {
        switch (sequence[0]) {
        case '1': case '7': return KEY_HOME;
        case '4': case '8': return KEY_END;
        case '3': return KEY_DELETE;
        case '5': return KEY_PAGE_UP;         /* Stage 4: CSI 5~ */
        case '6': return KEY_PAGE_DOWN;       /* Stage 4: CSI 6~ */
        }
    }
    return KEY_NONE;
}

static void parser_timeout(void) {
    if (state == ESCAPE || state == QUIET || state == HOLD) state = INPUT;
    else if (state == CSI || state == SS3) state = DISCARD;
    /* Incomplete CSI/SS3 stays quarantined until a final byte or ESC. */
}

static enum terminal_input_result parse_byte(unsigned char c, int *key) {
    *key = KEY_NONE;
    /* O3.1: checked before Ctrl-Q and ESC; leaves only via parser_timeout. */
    if (state == HOLD) return TERMINAL_INPUT_PROGRESS;
    if (c == 17) { *key = KEY_QUIT; return TERMINAL_INPUT_EVENT; }
    if (c == 27) {
        state = ESCAPE;
        used = 0;
        return TERMINAL_INPUT_PROGRESS;
    }
    if (state == INPUT) {
#ifdef KILO_RX_DIAGNOSTICS
        /* Raw control events only; command policy belongs to main.c. */
        if (c == 18 || c == 20) { *key = c; return TERMINAL_INPUT_EVENT; }
#ifdef KILO_D07_ENABLED
        if (c == 21 || c == 7) { *key = c; return TERMINAL_INPUT_EVENT; }
#endif
#endif
#ifdef KILO_PERF
        /* Stage 6A.1-B: Ctrl-Y (Stage 4C; was Ctrl-B) microbenchmarks,
         * Ctrl-L last report. */
        if (c == 25 || c == 12) { *key = c; return TERMINAL_INPUT_EVENT; }
#endif
        if (c == 13) *key = KEY_ENTER; /* Raw CR; LF is always ignored. */
        else if (c == 8 || c == 127) *key = KEY_BACKSPACE;
        else if (c == 15) *key = KEY_OPEN;   /* O2: Ctrl-O */
        else if (c == 21) *key = KEY_CLEAR;  /* O2: Ctrl-U */
        else if (c == 19) *key = KEY_SAVE;   /* FIO-SAVE I3: Ctrl-S */
        else if (c == 23) *key = KEY_SAVE_AS; /* FIO-SAVE I3: Ctrl-W */
        else if (c == 7) *key = KEY_HELP;     /* Stage 2: Ctrl-G */
        else if (c == 1) *key = KEY_SELECT_ALL; /* Stage 4: Ctrl-A */
        else if (c == 2) *key = KEY_MARK;     /* Stage 4: Ctrl-B */
        else if (c == 3) *key = KEY_COPY;     /* Stage 4: Ctrl-C */
        else if (c == 24) *key = KEY_CUT;     /* Stage 4: Ctrl-X */
        else if (c == 22) *key = KEY_PASTE;   /* Stage 4: Ctrl-V */
        else if (c == 6) *key = KEY_FIND;     /* Stage 5C: Ctrl-F */
        else if (c == 14) *key = KEY_FIND_NEXT; /* Stage 5C: Ctrl-N */
        else if (c == 16) *key = KEY_FIND_PREV; /* Stage 5C: Ctrl-P */
        else if (c == 5) *key = KEY_REPLACE;  /* Stage 5C: Ctrl-E */
        else if (c == 9) *key = KEY_TAB;      /* Stage 5C: Tab */
        else if (c >= 32 && c <= 126) *key = c;
    } else if (state == ESCAPE) {
        if (c == '[') state = CSI;
        else if (c == 'O') state = SS3;
        else state = QUIET; /* Unknown ESC family: discard until idle. */
    } else if (state == CSI || state == SS3 || state == DISCARD) {
        if (state != DISCARD) {
            if (used < sizeof(sequence)) sequence[used++] = c;
            else state = DISCARD;
        }
        if (c >= 0x40 && c <= 0x7e) {
            if (state != DISCARD) *key = decode();
            state = INPUT;
        } else if (c < 0x20 || c > 0x3f) {
            state = DISCARD;
        }
    }
    return *key == KEY_NONE ? TERMINAL_INPUT_PROGRESS : TERMINAL_INPUT_EVENT;
}

/* The mode flag affects direct RX and EMPTY handling only. FIFO input uses
 * the same parser without touching termios or counting RX a second time. */
static enum terminal_input_result read_input(int *key, int polling) {
    unsigned char c;
    int n = 0;
    *key = KEY_NONE;
    /* Stage 5B: no prompt input inside an operation (not latched) */
    if (!ready || transport_error || op_active) return TERMINAL_INPUT_ERROR;
    /* FIO-SAVE I4: reported (without consuming input) until acknowledged */
    if (overrun_pending) return TERMINAL_INPUT_OVERRUN;
    if (rx_count) {
        c = rx_fifo[rx_head];
        rx_head = (rx_head + 1U) % RX_CAPACITY;
        --rx_count;
        n = 1;
    } else if (polling) {
        int failed = 0;
        if (tcsetattr(0, TCSANOW, &polling_raw) < 0) failed = 1;
        if (!failed) {
#ifdef KILO_D07_ENABLED
            n = diagnostic_read(&c, D07_DIRECT_POLL);
#else
            n = rosco_termios_read(0, &c, 1);
#endif
            if (n == 1) { DIAG_COUNT(rx_direct); }
            if (n < 0 || n > 1) failed = 1;
        }
        /* Never parse a received byte if restoration failed. Keep any
         * earlier failure even if timed-mode restoration succeeds. */
        if (tcsetattr(0, TCSANOW, &timed_raw) < 0) failed = 1;
        if (failed) {
            transport_error = 1;
#ifdef KILO_D07_ENABLED
            d07_error();
#endif
            return TERMINAL_INPUT_ERROR;
        }
    } else {
#ifdef KILO_D07_ENABLED
        n = diagnostic_read(&c, D07_DIRECT_TIMED);
#else
        n = rosco_termios_read(0, &c, 1);
#endif
        if (n == 1) { DIAG_COUNT(rx_direct); }
        if (n < 0 || n > 1) {
            transport_error = 1;
#ifdef KILO_D07_ENABLED
            d07_error();
#endif
            return TERMINAL_INPUT_ERROR;
        }
    }
    if (n == 0) {
        if (!polling) {
            parser_timeout();
#ifdef KILO_D07_ENABLED
            d07_request_timeout();
#endif
        }
        return TERMINAL_INPUT_EMPTY;
    }
#ifdef KILO_D07_ENABLED
    d07_consumed();
    /* ESC aborts a partial page request, but retains original ANSI handling. */
    if (c == 27) d07_request_cancel();
    {
        enum terminal_input_result result = parse_byte(c, key);
        /* Ignored controls/high bytes also invalidate a partial page packet.
         * ANSI parser semantics remain entirely in parse_byte. */
        if (result == TERMINAL_INPUT_PROGRESS) d07_request_cancel();
        return result;
    }
#else
    return parse_byte(c, key);
#endif
}

enum terminal_input_result terminal_read_input(int *key) {
    return read_input(key, 0);
}

enum terminal_input_result terminal_poll_input(int *key) {
    return read_input(key, 1);
}

enum terminal_input_result terminal_read_input_esc(int *key) {
    int pending = terminal_escape_pending();
    enum terminal_input_result r = read_input(key, 0);
    if (r == TERMINAL_INPUT_EMPTY && pending && !terminal_escape_pending()) {
        *key = KEY_ESCAPE;
        return TERMINAL_INPUT_EVENT;
    }
    return r;
}

int terminal_read_key(int *key) {
    enum terminal_input_result result = terminal_read_input(key);
    if (result == TERMINAL_INPUT_ERROR) return -1;
    /* FIO-SAVE I4: an overrun is no key (the caller acknowledges it) */
    return result == TERMINAL_INPUT_EVENT ? 1 : 0;
}

#ifdef KILO_RX_DIAGNOSTICS
/* Fixed format: one label (<=16), ten digits and CUP/EL per row.
 * This small buffer is static; no formatter or heap dependency. */
static char report_line[64];
static int report_value(unsigned int row, const char *label, uint32_t value) {
    unsigned int n = 0, i;
    uint32_t divisor = 1000000000UL;
    report_line[n++] = 27; report_line[n++] = '[';
    if (row >= 10) report_line[n++] = (char)('0' + row / 10);
    report_line[n++] = (char)('0' + row % 10);
    report_line[n++] = ';'; report_line[n++] = '1'; report_line[n++] = 'H';
    report_line[n++] = 27; report_line[n++] = '[';
    report_line[n++] = '2'; report_line[n++] = 'K';
    for (i = 0; label[i]; ++i) {
        if (n >= sizeof(report_line) - 10U) return -1;
        report_line[n++] = label[i];
    }
    for (i = 0; i < 10; ++i) {
        if (n == sizeof(report_line)) return -1;
        report_line[n++] = (char)('0' + value / divisor);
        value %= divisor;
        divisor /= 10;
    }
    return terminal_write(report_line, n);
}
int terminal_diag_report(const struct terminal_rx_diagnostics *s) {
    static const char title[] = "\033[0m\033[2J\033[1;1HRX DIAGNOSTICS - FROZEN; Ctrl-Q exits\033[?25h";
    static const char note[] = "\033[18;1HCtrl-T included=1: RX counts include snapshot command byte.";
    uint32_t total = UINT32_MAX;
    uint8_t total_saturated = s->saturated;
    if (UINT32_MAX - s->rx_direct >= s->rx_poll)
        total = s->rx_direct + s->rx_poll;
    else total_saturated = 1;
    if (terminal_write(title, sizeof(title) - 1U) < 0 ||
        report_value(2, "RX direct: ", s->rx_direct) < 0 ||
        report_value(3, "RX pump: ", s->rx_poll) < 0 ||
        report_value(4, "RX total: ", total) < 0 ||
        report_value(5, "FIFO enqueued: ", s->enqueued) < 0 ||
        report_value(6, "FIFO peak: ", s->fifo_peak) < 0 ||
        report_value(7, "FIFO pending: ", s->fifo_pending) < 0 ||
        report_value(8, "FIFO overflow: ", s->overflows) < 0 ||
        report_value(9, "Delivered: ", s->delivered) < 0 ||
        report_value(10, "Accepted: ", s->accepted) < 0 ||
        report_value(11, "Row length: ", s->row_length) < 0 ||
        report_value(12, "Cursor column: ", s->cx) < 0 ||
        report_value(13, "Cursor row(0): ", s->cy) < 0 ||
        report_value(14, "Parser state: ", s->parser_state) < 0 ||
        report_value(15, "Transport error: ", s->transport_error) < 0 ||
        report_value(16, "Saturated: ", total_saturated) < 0 ||
        report_value(17, "Ctrl-T included: ", s->ctrl_t_included) < 0 ||
        terminal_write(note, sizeof(note) - 1U) < 0) return -1;
    return 0;
}
#endif

#ifdef KILO_D07_ENABLED
int terminal_d07_arm(int fixture_valid) {
    if (!fixture_valid || !ready || transport_error || state != INPUT ||
        rx_count || !diag_active || diag_frozen) return 0;
    return d07_arm(diag.rx_direct, diag.rx_poll);
}
void terminal_d07_freeze(void) {
    if (ready && !transport_error && state == INPUT)
        d07_freeze(diag.rx_direct, diag.rx_poll, (uint16_t)rx_count);
}
#endif
