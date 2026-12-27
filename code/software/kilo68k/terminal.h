/* Kilo68k, BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_TERMINAL_H
#define KILO68K_TERMINAL_H
#include "d07_diag.h"

enum terminal_key {
    KEY_NONE = 256, KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN,
    KEY_HOME, KEY_END, KEY_BACKSPACE, KEY_DELETE, KEY_QUIT, KEY_ENTER,
    /* O2: Ctrl-O (0x0F) and Ctrl-U (0x15) in the input state. */
    KEY_OPEN, KEY_CLEAR,
    /* FIO-SAVE I3: Ctrl-S (0x13) and Ctrl-W (0x17) in the input state. */
    KEY_SAVE, KEY_SAVE_AS,
    /* Stage 2 UI-HELP: F1 (SS3 P or CSI 11~) and Ctrl-G (0x07). */
    KEY_HELP,
    /* Stage 4 EDIT-BLOCK: PgUp/PgDn (CSI 5~ / 6~), handled by editor_key. */
    KEY_PAGE_UP, KEY_PAGE_DOWN,
    /* Stage 4 EDIT-BLOCK commands (main.c): a lone Esc (only from
     * terminal_read_input_esc), Ctrl-A (0x01), Ctrl-B (0x02), Ctrl-C (0x03),
     * Ctrl-X (0x18) and Ctrl-V (0x16) in the input state. */
    KEY_ESCAPE, KEY_SELECT_ALL, KEY_MARK, KEY_COPY, KEY_CUT, KEY_PASTE,
    /* Stage 5C EDIT-FIND/REPLACE (main.c, findcmd.c): Ctrl-F (0x06),
     * Ctrl-N (0x0E) and F3 (SS3 R, CSI 13~), Ctrl-P (0x10), Ctrl-E (0x05);
     * Tab (0x09) toggles the case mode in the Find/Replace prompts and is
     * otherwise ignored. */
    KEY_FIND, KEY_FIND_NEXT, KEY_FIND_PREV, KEY_REPLACE, KEY_TAB
};

enum terminal_input_result {
    TERMINAL_INPUT_ERROR = -1,
    TERMINAL_INPUT_EMPTY = 0,
    TERMINAL_INPUT_PROGRESS = 1,
    TERMINAL_INPUT_EVENT = 2,
    /* FIO-SAVE I4: the software RX FIFO overflowed (see terminal_overrun_*) */
    TERMINAL_INPUT_OVERRUN = 3
};

/* Call close even after open fails. No Unix file descriptors are used. */
int terminal_open(void);
int terminal_close(int failed);
/* FIO-SAVE I3: close with a caller-supplied exit text (NULL = the historical
 * texts of terminal_close). A failed terminal restore always reports
 * "Kilo68k: terminal restore FAILED" instead. */
int terminal_close_text(int failed, const char *text);
/* FIO-SAVE I4: recoverable software RX FIFO overflow. When the 512-byte FIFO
 * is full and another byte arrives, the queued input and any partial escape
 * sequence are dropped, the parser enters HOLD and an overrun is pending.
 * While pending, every input call returns TERMINAL_INPUT_OVERRUN (no key).
 * Overflows while the parser is already in HOLD are counted but raise no new
 * event (coalescing); detection re-arms when HOLD ends after an idle gap.
 * This is not a transport error. DUART overruns remain undetectable. */
int terminal_overrun_pending(void);
void terminal_overrun_ack(void);
/* All input operations require a valid non-NULL key pointer. They consume
 * at most one byte, preferring FIFO data. Only EVENT sets a key; all other
 * results set KEY_NONE. ERROR latches transport failure until a new open.
 * PROGRESS means one byte consumed without an event; EMPTY means no byte.
 * An ERROR may follow successful RX if restoring timed mode failed; that
 * byte remains accounted for in diagnostics but is not parsed/dispatched. */
/* FIFO first, otherwise timed input. A genuine timeout applies the existing
 * parser timeout transition and returns EMPTY. */
enum terminal_input_result terminal_read_input(int *key);
/* FIFO first without mode changes; otherwise a single nonblocking read in
 * temporary polling mode, always attempting timed-mode restoration.
 * EMPTY polling never applies a parser timeout. No pumping or prefetch. */
enum terminal_input_result terminal_poll_input(int *key);
/* Stage 4C: terminal_read_input, except that a lone Esc is reported as the
 * event KEY_ESCAPE: the parser held an ESC (terminal_escape_pending) and this
 * timed read timed out without a following byte, returning the parser to
 * its input state. The same rule as the prompts (prompt.c wait_key); an ESC
 * that starts a CSI/SS3 sequence, an ESC in HOLD and an ESC followed by
 * another byte within the timeout are never reported. Consumes no byte. */
enum terminal_input_result terminal_read_input_esc(int *key);
/* Transport failures latch until a new open; close must still be called.
 * Reads consume the bounded RX FIFO before performing a timed read.
 * Compatibility wrapper: ERROR -> -1, EMPTY/PROGRESS -> 0, EVENT -> 1.
 * Printable ASCII is returned as its byte value; other keys are above 255. */
int terminal_read_key(int *key);
/* Sends single-byte segments while polling RX into a 512-byte FIFO.
 * FIO-SAVE I4: an overflow is recoverable (see terminal_overrun_pending).
 * Restores timed raw mode even after output errors.
 * A zero count is a no-op on a healthy open transport. */
int terminal_write(const char *data, unsigned int count);
/* Bounded nonblocking RX during frame construction or between batch inputs,
 * outside terminal_write. Call only after handling any command barrier.
 * No TX, parsing, dispatch or document changes. 0 success, -1 latched error.
 * Attempts timed-mode restoration on every mode-switch/pump error path. */
int terminal_service_rx(void);

/* O2 Open support. */
/* 1 while the parser holds a lone ESC that a timed-read timeout would turn
 * back into the input state; lets a prompt recognise the Esc key. */
int terminal_escape_pending(void);
/* Service callback for blocking operations: pumps RX like
 * terminal_service_rx and drops every queued byte (no FIFO overflow, no
 * later replay). context is unused. 0 success, -1 latched error. */
int terminal_service_discard(void *context);
/* Discard boundary after a blocking operation: drains at most
 * TERMINAL_DISCARD_ROUNDS service rounds (16 bytes each) of pending input,
 * empties the FIFO and puts the parser in its hold state, in which every
 * byte (Ctrl-Q and ESC included) is ignored until a timed read times out
 * (an idle line for about 0.1 s with an empty FIFO; polling never ends it).
 * Never waits for the line to become idle. 0 success, -1 latched error. */
#define TERMINAL_DISCARD_ROUNDS 32U
int terminal_discard_input(void);

/* Stage 5B EDIT-FIND: operation-scoped input mode for long operations
 * (search, Replace All preflight and mutation).
 *
 * terminal_op_begin enters polling mode once and takes over the input: the
 * parser state and the bytes still queued in the software FIFO are fed, in
 * their arrival order, to the operation scanner, and the FIFO is emptied.
 * While the mode is active terminal_service_rx (and terminal_op_service) only
 * pumps the DUART (at most 16 bytes, no tcsetattr) into the scanner; no byte
 * is queued, so the software FIFO cannot overflow. Every byte is dropped
 * except that the scanner tracks escape sequences: in TERMINAL_OP_SCAN mode a
 * lone Esc (no further byte for TERMINAL_OP_ESC_TICKS clock ticks) requests
 * cancellation; ESC [ and ESC O start a sequence (never a cancellation)
 * that is swallowed to its final byte. terminal_op_end restores timed mode
 * and hands the scanner state back to the parser (a pending ESC, an
 * unfinished sequence, quiet or hold state), so no sequence fragment can
 * reach the editor. Prompts and output are refused while the mode is
 * active (terminal_read_input/poll/write/discard return an error without
 * latching). The clock returns a free-running tick counter (100 Hz on the
 * target); its wraparound is handled. */
#include <stdint.h>
#define TERMINAL_OP_SCAN 1
#define TERMINAL_OP_DISCARD 2
/* > 100 ms with a 100 Hz clock: the parser's VTIME of 0.1 s */
#define TERMINAL_OP_ESC_TICKS 11U
/* 0, or -1 (not open, a latched error, already active, invalid mode or a
 * failed mode switch, which latches the transport error). */
int terminal_op_begin(int mode, uint32_t (*clock)(void));
/* Pump once: 0, or -1 for a latched transport error. */
int terminal_op_service(void);
/* 1 after a cancellation request in TERMINAL_OP_SCAN mode (sticky until the
 * operation ends); 0 otherwise, also outside the mode. */
int terminal_op_cancelled(void);
/* 1 while the mode is active. */
int terminal_op_active(void);
/* Leave the mode (always, even after errors): 0, or -1 if the restoration of
 * timed mode failed or a transport error is latched. */
int terminal_op_end(void);
#ifdef KILO_PERF
/* Stage 5C instrumentation: operation-mode services and the empty ones
 * (no byte available), cumulative. */
extern uint32_t terminal_op_services, terminal_op_empty;
#endif

#ifdef KILO_RX_DIAGNOSTICS
#include <stdint.h>
struct terminal_rx_diagnostics {
    uint32_t rx_direct, rx_poll, enqueued, overflows;
    uint32_t delivered, accepted;
    uint16_t fifo_peak, fifo_pending;
    uint32_t row_length, cx, cy;
    uint8_t saturated, parser_state, transport_error, ctrl_t_included;
};
/* Reset never reads/flushes input. Snapshot freezes until the next reset.
 * triggered is true only for a Ctrl-T returned by a terminal input operation. */
int terminal_diag_reset(void);
void terminal_diag_snapshot(struct terminal_rx_diagnostics *out, int triggered);
void terminal_diag_delivered(void);
void terminal_diag_accepted(void);
int terminal_diag_report(const struct terminal_rx_diagnostics *snapshot);
/* Shared saturating primitive; exposed to verify the boundary in host tests. */
void terminal_diag_increment(uint32_t *counter, uint8_t *saturated);
#endif

#ifdef KILO_D07_ENABLED
/* Caller validates document; terminal owns parser/FIFO/transport/D2 checks.
 * ARM: 0 ignored/rejected, 1 acknowledged, -1 TX failure. No RX prefetch. */
int terminal_d07_arm(int fixture_valid);
void terminal_d07_freeze(void);
#endif

#endif
