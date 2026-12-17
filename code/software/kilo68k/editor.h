/* Kilo68k, BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_EDITOR_H
#define KILO68K_EDITOR_H

#include <stdint.h>

/* Document capacity in bytes of stored text. Line separators ('\n') are
 * stored text and count towards it; there is no terminating NUL and no other
 * per-line overhead. An empty document (0 bytes) has one empty line; a
 * document of N bytes containing L separators has L + 1 lines. */
#define EDITOR_CAPACITY 131072UL
/* Upper bound accepted by editor_init. It keeps every status-line number at
 * no more than 7 decimal digits (line count <= capacity + 1). */
#define EDITOR_MAX_CAPACITY 8388608UL
#define EDITOR_COLS 80U
#define EDITOR_TEXT_ROWS 23U
/* M2.3-RXFIX2: gap moves (move_gap) service terminal RX after this many
 * copied bytes while the move continues (was 1024). H3-D DIAG (2026-11-28)
 * lost UART bytes during a 4080-byte move with 1024-byte unserviced blocks. */
#define EDITOR_MOVE_SERVICE_BYTES 16U
/* M2.3-RXFIX1: line scans (find_eol/find_bol) service terminal RX after this
 * many examined bytes. DIAG1 Stage 1 (2026-11-28) lost UART bytes while
 * update_offsets scanned a departing top line of >= ~23 bytes unserviced. */
#define EDITOR_SCAN_SERVICE_BYTES 16U
/* Exact upper bound of one rendered frame for this layout and the status
 * format, for any capacity <= EDITOR_MAX_CAPACITY. O2: row 25 may carry up
 * to EDITOR_MESSAGE_MAX characters instead of the fixed 58-character
 * warning (+21 bytes: 2264 -> 2285). */
#define EDITOR_FRAME_BOUND 2285U
/* Maximum characters on row 25 (column 80 of the last row is never written,
 * so the terminal cannot scroll). */
#define EDITOR_MESSAGE_MAX 79U

/* FIO-SAVE I3: row-25 document state (owned by docid.c). origin is one of
 * EDITOR_ORIGIN_*; name "" or NULL means unnamed. */
#define EDITOR_ORIGIN_NEW 0U
#define EDITOR_ORIGIN_OPENED 1U
#define EDITOR_ORIGIN_SAVED 2U
struct editor_doc_state {
    const char *name;
    uint8_t origin;
    uint8_t writes_blocked;
};

enum editor_diagnostic {
    EDITOR_DIAG_READY = 0,
    EDITOR_DIAG_DOCUMENT_FULL
};

/* Gap buffer. Logical text is text[0, gap_start) followed by
 * text[gap_end, capacity). Storage is owned by the caller so it can be a
 * static array today and a malloc'd block later without editor changes.
 * The cursor is kept as (line cy, byte column cx) plus the cached logical
 * offset and length of line cy; top_start caches the offset of line rowoff.
 * Treat all fields as read-only outside editor.c. */
struct editor {
    char *text;
    uint32_t capacity;
    uint32_t gap_start, gap_end;
    uint32_t line_count;
    uint32_t cy, cx;
    uint32_t line_start, line_length;
    uint32_t rowoff, coloff;
    uint32_t top_start;
    uint8_t diagnostic;
    /* O2: 1 after a content change since init or the last editor_load. */
    uint8_t dirty;
    /* O2: row 25 shows message (prompt or command result) if non-NULL, else
     * the FIO-SAVE file line built from doc and dirty (editor_set_doc_state).
     * message_cursor 1..80 puts the cursor on row 25; 0 keeps it in the
     * document. The strings are owned by the caller. */
    uint8_t message_cursor;
    const char *message;
    /* FIO-SAVE I3: document state shown on row 25 when no message is set
     * (NULL = an unnamed document that was never opened or saved). */
    const struct editor_doc_state *doc;
};

/* 0 on success; -1 for NULL storage or capacity outside 1..MAX. */
int editor_init(struct editor *e, char *storage, uint32_t capacity);
/* -1 = invalid state or RX service failure, 1 = display changed,
 * 0 = unchanged. Quit is handled by main. Up/Down clamp cx without a
 * preferred column; Left/Right/Home/End stay within the current line.
 * Inserting or deleting text (characters or line separators) sets dirty;
 * movement, no-ops and DOCUMENT FULL rejections do not. */
int editor_key(struct editor *e, int key);
/* Row-25 message (NULL to clear) and cursor column (0 = document cursor).
 * At most EDITOR_MESSAGE_MAX printable characters are shown. */
void editor_set_message(struct editor *e, const char *message, uint8_t cursor);
/* FIO-SAVE I3: document state for the row-25 file line (NULL = unnamed NEW).
 * Row 25 without a message shows, at most 79 characters:
 *   NEW TEXT[ (NOT SAVED)]<hint>            unnamed
 *   FILE <name>[ (SAVED)| (MODIFIED)]<hint> named (SAVED only when clean)
 * <hint> = " - ^W save as  ^O open  ^Q quit", or with writes blocked
 * " - WRITES BLOCKED  ^O open  ^Q quit". A long name keeps its tail behind
 * "...". */
void editor_set_doc_state(struct editor *e, const struct editor_doc_state *doc);
int editor_render(const struct editor *e);
/* FIO-SAVE I3: rewrite row 25 only with text (at most EDITOR_MESSAGE_MAX
 * printable characters), then put the cursor back at its document position.
 * At most EDITOR_STATUS_ROW_BOUND bytes; used for storage progress, where a
 * full frame must not be sent. 0 success, -1 invalid state or write error. */
#define EDITOR_STATUS_ROW_BOUND 99U
int editor_render_status_row(const struct editor *e, const char *text);
/* Stage 1: redraw only row 25 (the message or file line) and the cursor as
 * editor_render would place it; used by prompts while the rest of the
 * screen is unchanged. At most EDITOR_ROW25_BOUND bytes. 0 success, -1
 * invalid state or write error. */
#define EDITOR_ROW25_BOUND 111U
int editor_render_row25(const struct editor *e);
/* FIO-SAVE I1: the logical document as two read-only spans: text[0,
 * gap_start) and text[gap_end, capacity). Valid until the next edit. */
void editor_spans(const struct editor *e, const char *data[2], uint32_t length[2]);
/* FIO-SAVE I1: number of line separators ('\n') = line_count - 1. */
uint32_t editor_lf_count(const struct editor *e);
/* FIO-SAVE I1: clear dirty only (Save As commit point); nothing else changes. */
void editor_mark_clean(struct editor *e);

/* Number of stored text bytes (including separators). */
uint32_t editor_length(const struct editor *e);
/* Replace the whole document. Bytes must be 0x20..0x7E or '\n'. On any
 * invalid byte or length > capacity returns -1 and leaves the document
 * unchanged. Cursor and view are reset to the start; dirty is cleared. */
int editor_load(struct editor *e, const char *data, uint32_t length);
/* Copy up to count logical bytes starting at offset; returns bytes copied. */
uint32_t editor_read(const struct editor *e, uint32_t offset, char *out, uint32_t count);
/* Move the cursor to (line, column) with a freshly computed minimal view
 * (as if scrolled from the origin). -1 if outside the document. */
int editor_goto(struct editor *e, uint32_t line, uint32_t column);
/* Set an explicit view that keeps the cursor visible; -1 otherwise. */
int editor_set_view(struct editor *e, uint32_t rowoff, uint32_t coloff);
/* Full O(length) consistency check of every cached field and every byte.
 * 0 = consistent. Intended for tests and diagnostics, not per keystroke. */
int editor_check(const struct editor *e);

#endif
