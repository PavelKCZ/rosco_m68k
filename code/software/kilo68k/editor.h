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
 * warning (+21 bytes: 2264 -> 2285). Stage 4C: selection highlighting adds
 * at most 9 bytes per text row (SGR 7, SGR 0, the line-break cell):
 * 2285 + 23 * 9 = 2492. */
#define EDITOR_FRAME_BOUND 2492U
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
    /* Stage 4 EDIT-BLOCK: 1 while a selection is active. The selection is
     * the logical range between the anchor and the cursor offset
     * (line_start + cx), in either order. While it is active the document
     * text never changes: every content change either consumes the
     * selection (range delete) or cancels it first, so the cached anchor
     * line data below stays valid without adjustment. */
    uint8_t sel_active;
    const char *message;
    /* FIO-SAVE I3: document state shown on row 25 when no message is set
     * (NULL = an unnamed document that was never opened or saved). */
    const struct editor_doc_state *doc;
    /* Stage 4 EDIT-BLOCK: anchor offset, its line and column, and the start
     * and length of that line (meaningful only while sel_active). */
    uint32_t anchor_off, anchor_line, anchor_col;
    uint32_t anchor_line_start, anchor_line_length;
    /* Stage 4C: incremented on every content change (editing keys, block
     * operations, editor_load); lets the renderer detect a changed text. */
    uint32_t edits;
    /* Stage 5B EDIT-FIND: the highlighted search match [match_off,
     * match_off + match_len) while match_active. Never active together with
     * a selection; cleared by every content change and by the selection
     * commands. */
    uint8_t match_active;
    uint32_t match_off, match_len;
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
/* Full frame, or (Stage 4C) a partial frame with only the changed rows
 * while a selection is shown or was just removed, when the document
 * (edits), view (rowoff, coloff) and the rows on the terminal are those of
 * the previous frame. Selected text is drawn in reverse video (SGR 7, reset
 * by SGR 0 within the row); a selected line break as a reverse space in the
 * cell after the line when visible; row 24 shows "SEL <n> B". */
int editor_render(const struct editor *e);
/* Stage 4C: the terminal no longer shows the last editor frame (a modal
 * screen or other output was written); the next editor_render is full. */
void editor_render_invalidate(void);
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

/* Stage 4 EDIT-BLOCK core. The selection is cleared by editor_init and
 * editor_load (a successful Open). All functions return -1 for an invalid
 * state or an RX service failure (fatal, as for editor_key).
 *
 * editor_key with an active selection: movement keys (including
 * KEY_PAGE_UP/KEY_PAGE_DOWN) extend or reduce it; Backspace and Delete
 * delete the selected range (an empty selection is only cancelled);
 * printable keys and Enter cancel the selection and then insert at the
 * cursor (never replacing the selected text). */

/* O(1) scalar invariants (including the anchor): 0 valid, -1 invalid. */
int editor_check_state(const struct editor *e);
/* Begin a selection anchored at the cursor. Ignored (0) while a selection is
 * already active (no re-anchoring); 1 when started. */
int editor_select_begin(struct editor *e);
/* Cancel the selection: 1 if one was active, 0 otherwise. */
int editor_select_cancel(struct editor *e);
/* Select the whole document: anchor at offset 0, cursor at the end of the
 * document (view scrolled to keep it visible). Replaces any existing
 * selection. 1 on success. */
int editor_select_all(struct editor *e);
/* 1 and the range [*start, *start + *length) if a selection is active
 * (length may be 0); 0 and an empty range otherwise. */
int editor_selection(const struct editor *e, uint32_t *start, uint32_t *length);
/* Number of line separators inside the active selection (0 without one);
 * O(1): the line distance between anchor and cursor. */
uint32_t editor_selection_lf_count(const struct editor *e);
/* Offset of the last line separator inside the active selection, relative
 * to the selection start; only meaningful when the LF count is non-zero. */
uint32_t editor_selection_last_lf(const struct editor *e);
/* Copy count logical bytes from offset to out, servicing RX after every
 * 16 copied bytes while the copy continues. The range must lie inside the
 * document. 0 success, -1 range error or RX failure (out is then partial). */
int editor_copy_range(const struct editor *e, uint32_t offset, uint32_t count, char *out);
/* Delete the selected range and cancel the selection; the cursor moves to
 * the start of the range. An empty selection is only cancelled. dirty is
 * set when at least one byte was deleted. 1 changed, 0 no selection. */
int editor_delete_selection(struct editor *e);
/* Insert count bytes (0x20..0x7E or '\n') at the cursor as one operation;
 * the cursor ends after the inserted text. Refusal without any change other
 * than the diagnostic (EDITOR_DIAG_DOCUMENT_FULL) when count exceeds the
 * free capacity: returns EDITOR_INSERT_FULL. -1 for an invalid byte (the
 * document is unchanged), invalid state or RX failure. On success an active
 * selection is cancelled, dirty is set if count > 0, and 1 is returned
 * (0 for count == 0, nothing changes). */
#define EDITOR_INSERT_FULL 2
int editor_insert_block(struct editor *e, const char *data, uint32_t count);

/* ---- Stage 5B EDIT-FIND/REPLACE core ---- */

/* Highlight the match [offset, offset + length) (length >= 1, inside the
 * document, no active selection). 1 on success, -1 otherwise. */
int editor_set_match(struct editor *e, uint32_t offset, uint32_t length);
/* Remove the match highlight: 1 if one was shown, 0 otherwise. */
int editor_clear_match(struct editor *e);
/* Move the cursor to the logical offset (0..length) with the minimal view
 * change (as cursor movement). Walks the lines between the old and the new
 * cursor (RX-serviced). The selection and the text are unchanged.
 * 1 moved, 0 already there, -1 invalid offset/state or RX failure. */
int editor_goto_offset(struct editor *e, uint32_t offset);

/* Longest range and replacement accepted by editor_splice (the find/replace
 * strings are at most this long). */
#define EDITOR_SPLICE_MAX 64U
/* Replace the logical range [at, at + count) by the replacement bytes as one
 * edit. Neither range nor replacement may contain '\n' (the line structure
 * is unchanged) and the replacement must be printable; no selection may be
 * active. A byte-identical replacement changes nothing and returns 0 (dirty
 * and edits untouched). Growth beyond the free capacity is refused with only
 * the DOCUMENT FULL diagnostic changed (EDITOR_INSERT_FULL). On success
 * (1): dirty is set, edits incremented, the match highlight cleared, and the
 * cursor, its line and the view top are adjusted in O(1): a cursor after the
 * range shifts with it, a cursor inside it moves to at. With cursor_after
 * the cursor must be on the line of the range; it moves to at + rcount.
 * -1 for invalid arguments or state, or an RX service failure (the gap move
 * keeps the text intact; nothing is committed before every byte is valid). */
int editor_splice(struct editor *e, uint32_t at, uint32_t count,
                  const char *replacement, uint32_t rcount, int cursor_after);

/* Cursor, view and selection snapshot (no text). Restoring is allowed only
 * while the text is unchanged (same edits counter); it brings back the
 * cursor, view, selection and diagnostic exactly and clears a match
 * highlight. 0 restored, -1 refused (the text changed or invalid state). */
struct editor_mark {
    uint32_t cy, cx, line_start, line_length, rowoff, coloff, top_start;
    uint32_t anchor_off, anchor_line, anchor_col, anchor_line_start, anchor_line_length;
    uint32_t edits;
    uint8_t sel_active, diagnostic;
};
void editor_mark_save(const struct editor *e, struct editor_mark *m);
int editor_mark_restore(struct editor *e, const struct editor_mark *m);

#endif
