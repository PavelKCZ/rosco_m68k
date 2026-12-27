/* Gap-buffer adaptation of antirez Kilo editing concepts.
 * Copyright (c) 2016, Salvatore Sanfilippo <antirez at gmail dot com>
 * BSD-2-Clause: copyright, conditions and disclaimer retained in LICENSE.
 */
#include <stddef.h>
#include "editor.h"
#include "terminal.h"

/* Static bounded frame; never place a screen-sized buffer on the stack. */
static char frame[4096];
static unsigned int frame_length;

static uint32_t gap_size(const struct editor *e) { return e->gap_end - e->gap_start; }

uint32_t editor_length(const struct editor *e) { return e->capacity - gap_size(e); }

static char byte_at(const struct editor *e, uint32_t i) {
    return e->text[i < e->gap_start ? i : i + gap_size(e)];
}

static int printable(char c) {
    return (unsigned char)c >= 32 && (unsigned char)c <= 126;
}

/* Logical offset of the first '\n' at or after pos, or the document length.
 * Scans raw segments; services RX after every EDITOR_SCAN_SERVICE_BYTES
 * examined bytes within one call (never after the final byte), so a line of
 * n bytes before its '\n' adds floor(n / 16) service sessions. */
static int find_eol(const struct editor *e, uint32_t pos, uint32_t *out) {
    uint32_t length = editor_length(e), budget = EDITOR_SCAN_SERVICE_BYTES;
    while (pos < length) {
        const char *p;
        uint32_t n, i;
        if (pos < e->gap_start) { p = e->text; n = e->gap_start - pos; }
        else { p = e->text + gap_size(e); n = length - pos; }
        if (n > budget) n = budget;
        for (i = 0; i < n; ++i)
            if (p[pos + i] == '\n') { *out = pos + i; return 0; }
        pos += n;
        budget -= n;
        if (!budget) {
            if (pos < length && terminal_service_rx() < 0) return -1;
            budget = EDITOR_SCAN_SERVICE_BYTES;
        }
    }
    *out = length;
    return 0;
}

/* Start of the line whose text ends at logical offset end (end is either a
 * '\n' position or the document length): one past the previous '\n', or 0.
 * Services RX after every EDITOR_SCAN_SERVICE_BYTES examined bytes. */
static int find_bol(const struct editor *e, uint32_t end, uint32_t *out) {
    uint32_t budget = EDITOR_SCAN_SERVICE_BYTES;
    while (end > 0) {
        const char *p;
        uint32_t base, i;
        if (end > e->gap_start) { p = e->text + gap_size(e); base = e->gap_start; }
        else { p = e->text; base = 0; }
        if (end - base > budget) base = end - budget;
        for (i = end; i > base; --i)
            if (p[i - 1] == '\n') { *out = i; return 0; }
        budget -= end - base;
        end = base;
        if (!budget) {
            if (end > 0 && terminal_service_rx() < 0) return -1;
            budget = EDITOR_SCAN_SERVICE_BYTES;
        }
    }
    *out = 0;
    return 0;
}

/* Move the gap so that it starts at logical offset pos. The logical text is
 * identical before, during and after the move, also if an RX service fails.
 * RX is serviced after every EDITOR_MOVE_SERVICE_BYTES copied bytes while
 * the move continues (never after the last block): a move of D bytes issues
 * max(0, ceil(D / 16) - 1) services; gap bounds are updated before each. */
static int move_gap(struct editor *e, uint32_t pos) {
    while (pos < e->gap_start) {
        uint32_t n = e->gap_start - pos, i;
        if (n > EDITOR_MOVE_SERVICE_BYTES) n = EDITOR_MOVE_SERVICE_BYTES;
        /* Destination is above the source: copy downwards. */
        for (i = n; i > 0; --i)
            e->text[e->gap_end - n + i - 1U] = e->text[e->gap_start - n + i - 1U];
        e->gap_start -= n;
        e->gap_end -= n;
        if (pos < e->gap_start && terminal_service_rx() < 0) return -1;
    }
    while (pos > e->gap_start) {
        uint32_t n = pos - e->gap_start, i;
        if (n > EDITOR_MOVE_SERVICE_BYTES) n = EDITOR_MOVE_SERVICE_BYTES;
        for (i = 0; i < n; ++i) e->text[e->gap_start + i] = e->text[e->gap_end + i];
        e->gap_start += n;
        e->gap_end += n;
        if (pos > e->gap_start && terminal_service_rx() < 0) return -1;
    }
    return 0;
}

/* Stage 4: scalar anchor invariants (O(1)), only while a selection is active. */
static int anchor_valid(const struct editor *e, uint32_t length) {
    if (!e->sel_active) return 1;
    return e->sel_active == 1 && e->anchor_line < e->line_count &&
        e->anchor_line_start <= length && e->anchor_line_start >= e->anchor_line &&
        (e->anchor_line || !e->anchor_line_start) &&
        e->anchor_line_length <= length - e->anchor_line_start &&
        e->anchor_col <= e->anchor_line_length &&
        e->anchor_off == e->anchor_line_start + e->anchor_col;
}

/* Scalar invariants only (O(1)); editor_check verifies the text. */
static int state_valid(const struct editor *e) {
    uint32_t length;
    if (!e->text || e->capacity == 0 || e->capacity > EDITOR_MAX_CAPACITY ||
        e->gap_start > e->gap_end || e->gap_end > e->capacity) return 0;
    length = editor_length(e);
    /* Line k starts after k separators, so offsets are at least the index;
     * line 0 always starts at offset 0. */
    return e->line_count >= 1 && e->line_count - 1U <= length &&
        e->cy < e->line_count && e->line_start <= length &&
        e->line_start >= e->cy && (e->cy || !e->line_start) &&
        e->top_start >= e->rowoff && (e->rowoff || !e->top_start) &&
        e->line_length <= length - e->line_start && e->cx <= e->line_length &&
        e->coloff <= e->cx && e->cx - e->coloff < EDITOR_COLS &&
        e->rowoff <= e->cy && e->cy - e->rowoff < EDITOR_TEXT_ROWS &&
        e->top_start <= e->line_start && e->diagnostic <= EDITOR_DIAG_DOCUMENT_FULL &&
        anchor_valid(e, length) &&
        /* Stage 5B: a match highlight lies inside the text and never
         * coexists with a selection. */
        (!e->match_active || (e->match_active == 1 && !e->sel_active &&
            e->match_len >= 1 && e->match_off <= length &&
            e->match_len <= length - e->match_off));
}

static void reset_state(struct editor *e) {
    e->cy = e->cx = e->rowoff = e->coloff = 0;
    e->line_start = e->top_start = 0;
    e->diagnostic = EDITOR_DIAG_READY;
    e->dirty = 0;
    e->sel_active = 0;
    e->anchor_off = e->anchor_line = e->anchor_col = 0;
    e->anchor_line_start = e->anchor_line_length = 0;
    e->match_active = 0;
    e->match_off = e->match_len = 0;
}

int editor_init(struct editor *e, char *storage, uint32_t capacity) {
    if (!e || !storage || capacity == 0 || capacity > EDITOR_MAX_CAPACITY) return -1;
    e->text = storage;
    e->capacity = capacity;
    e->gap_start = 0;
    e->gap_end = capacity;
    e->line_count = 1;
    e->line_length = 0;
    reset_state(e);
    e->message_cursor = 0;
    e->message = NULL;
    e->doc = NULL;
    e->edits = 0;
    editor_render_invalidate();
    return 0;
}

void editor_set_message(struct editor *e, const char *message, uint8_t cursor) {
    e->message = message;
    e->message_cursor = message ? cursor : 0;
}

void editor_set_doc_state(struct editor *e, const struct editor_doc_state *doc) {
    e->doc = doc;
}

void editor_spans(const struct editor *e, const char *data[2], uint32_t length[2]) {
    data[0] = e->text;
    length[0] = e->gap_start;
    data[1] = e->text + e->gap_end;
    length[1] = e->capacity - e->gap_end;
}

uint32_t editor_lf_count(const struct editor *e) { return e->line_count - 1U; }

void editor_mark_clean(struct editor *e) { e->dirty = 0; }

/* Walk forward count lines from the start of a line; -1 if the document
 * has fewer lines (inconsistent caller state) or RX service fails. */
static int next_lines(const struct editor *e, uint32_t start, uint32_t count, uint32_t *out) {
    while (count--) {
        if (find_eol(e, start, &start) < 0 || start == editor_length(e)) return -1;
        ++start;
    }
    *out = start;
    return 0;
}

/* Walk backward count lines from the start of a line. */
static int previous_lines(const struct editor *e, uint32_t start, uint32_t count, uint32_t *out) {
    while (count--)
        if (start == 0 || find_bol(e, start - 1U, &start) < 0) return -1;
    *out = start;
    return 0;
}

/* Minimal scrolling to keep the cursor visible. top_start stays valid across
 * edits because every edit is at or after the start of line cy-1, and the
 * only edit before line rowoff (join at cy == rowoff) moves rowoff to cy.
 * M2.3-RXFIX1: RX is serviced right before the scan of the departing top
 * line(s), so the key's own work and the scan never form one unserviced
 * interval; rowoff and top_start are committed together, only on success. */
static int update_offsets(struct editor *e) {
    uint32_t rowoff = e->rowoff, top = e->top_start;
    if (e->cx < e->coloff) e->coloff = e->cx;
    else if (e->cx - e->coloff >= EDITOR_COLS) e->coloff = e->cx - EDITOR_COLS + 1U;
    if (e->cy < rowoff) rowoff = e->cy;
    else if (e->cy - rowoff >= EDITOR_TEXT_ROWS) rowoff = e->cy - EDITOR_TEXT_ROWS + 1U;
    if (rowoff == e->cy) top = e->line_start;
    else if (rowoff > e->rowoff) {
        if (terminal_service_rx() < 0) return -1;
        /* Stage 4: after a block insertion or a jump the view may move by a
         * whole screen or more; then walk back at most EDITOR_TEXT_ROWS - 1
         * lines from the cursor line instead of forward over everything
         * between the old and the new top. Single-key edits and movement
         * never scroll by EDITOR_TEXT_ROWS lines, so their path is
         * unchanged. */
        if (rowoff - e->rowoff >= EDITOR_TEXT_ROWS) {
            if (previous_lines(e, e->line_start, e->cy - rowoff, &top) < 0) return -1;
        } else if (next_lines(e, e->top_start, rowoff - e->rowoff, &top) < 0) return -1;
    }
    e->rowoff = rowoff;
    e->top_start = top;
    return 0;
}

static int reject(struct editor *e, uint8_t diagnostic) {
    int changed = e->diagnostic != diagnostic;
    e->diagnostic = diagnostic;
    return changed;
}

/* Caller has checked that one byte of capacity is free. */
static int insert_byte(struct editor *e, char c) {
    if (move_gap(e, e->line_start + e->cx) < 0) return -1;
    e->text[e->gap_start++] = c;
    if (c == '\n') {
        e->line_start += e->cx + 1U;
        e->line_length -= e->cx;
        e->cx = 0;
        ++e->cy;
        ++e->line_count;
    } else {
        ++e->cx;
        ++e->line_length;
    }
    return 1;
}

static int split_line(struct editor *e) {
    int result;
    D07_BEGIN(D07_SPLIT);
    if (editor_length(e) == e->capacity) {
        result = reject(e, EDITOR_DIAG_DOCUMENT_FULL);
        D07_END(D07_SPLIT, D07_REJECTED);
        return result;
    }
    result = insert_byte(e, '\n');
    D07_END(D07_SPLIT, result < 0 ? D07_FAILED : D07_SUCCESS);
    return result;
}

/* Remove the separator ending line cy-1, joining it with line cy. */
static int join_previous(struct editor *e) {
    uint32_t start;
    D07_BEGIN(D07_JOIN);
    if (!e->line_start || find_bol(e, e->line_start - 1U, &start) < 0 ||
        move_gap(e, e->line_start) < 0) {
        D07_END(D07_JOIN, D07_FAILED);
        return -1;
    }
    --e->gap_start;
    e->cx = e->line_start - 1U - start;
    e->line_length += e->cx;
    e->line_start = start;
    --e->cy;
    --e->line_count;
    D07_END(D07_JOIN, D07_SUCCESS);
    return 1;
}

/* Remove the separator ending line cy, joining line cy+1 onto it. */
static int join_next(struct editor *e) {
    uint32_t at = e->line_start + e->line_length, end;
    D07_BEGIN(D07_JOIN);
    if (at >= editor_length(e) || find_eol(e, at + 1U, &end) < 0 || move_gap(e, at) < 0) {
        D07_END(D07_JOIN, D07_FAILED);
        return -1;
    }
    ++e->gap_end;
    e->line_length += end - at - 1U;
    --e->line_count;
    D07_END(D07_JOIN, D07_SUCCESS);
    return 1;
}

static int move_up(struct editor *e) {
    uint32_t start;
    if (!e->line_start || find_bol(e, e->line_start - 1U, &start) < 0) return -1;
    e->line_length = e->line_start - 1U - start;
    e->line_start = start;
    --e->cy;
    if (e->cx > e->line_length) e->cx = e->line_length;
    return 1;
}

static int move_down(struct editor *e) {
    uint32_t start = e->line_start + e->line_length + 1U, end;
    if (start > editor_length(e) || find_eol(e, start, &end) < 0) return -1;
    e->line_start = start;
    e->line_length = end - start;
    ++e->cy;
    if (e->cx > e->line_length) e->cx = e->line_length;
    return 1;
}

/* Stage 4: PgUp/PgDn move the cursor and the view by EDITOR_TEXT_ROWS
 * lines (clamped at the document ends; the view never scrolls past the last
 * full screen when paging down). The column is clamped only against the
 * final line. At most EDITOR_TEXT_ROWS one-line scans plus the
 * recomputation of top_start (at most EDITOR_TEXT_ROWS - 1 lines back), all
 * RX-serviced. 1 if anything moved, 0 at the document end/start. */
static int page(struct editor *e, int down) {
    uint32_t rowoff, cx = e->cx, steps;
    if (down) {
        uint32_t last = e->line_count - 1U;
        uint32_t max_rowoff = e->line_count > EDITOR_TEXT_ROWS ?
            e->line_count - EDITOR_TEXT_ROWS : 0;
        if (e->cy == last) return 0;
        steps = last - e->cy < EDITOR_TEXT_ROWS ? last - e->cy : EDITOR_TEXT_ROWS;
        rowoff = e->rowoff + EDITOR_TEXT_ROWS;
        if (rowoff > max_rowoff) rowoff = max_rowoff;
        if (rowoff < e->rowoff) rowoff = e->rowoff;
    } else {
        if (e->cy == 0) return 0;
        steps = e->cy < EDITOR_TEXT_ROWS ? e->cy : EDITOR_TEXT_ROWS;
        rowoff = e->rowoff >= EDITOR_TEXT_ROWS ? e->rowoff - EDITOR_TEXT_ROWS : 0;
    }
    while (steps--) {
        if ((down ? move_down(e) : move_up(e)) < 0) return -1;
    }
    /* move_up/move_down clamp cx per line; restore the original column,
     * clamped against the final line only. */
    e->cx = cx > e->line_length ? e->line_length : cx;
    if (e->cy < rowoff) rowoff = e->cy;
    else if (e->cy - rowoff >= EDITOR_TEXT_ROWS) rowoff = e->cy - EDITOR_TEXT_ROWS + 1U;
    if (previous_lines(e, e->line_start, e->cy - rowoff, &e->top_start) < 0) return -1;
    e->rowoff = rowoff;
    return 1;
}

static void cancel_selection(struct editor *e) {
    e->sel_active = 0;
    e->anchor_off = e->anchor_line = e->anchor_col = 0;
    e->anchor_line_start = e->anchor_line_length = 0;
}

int editor_key(struct editor *e, int key) {
    int changed = 0, modified = 0, cancelled = 0;
    if (!state_valid(e)) return -1;
    if (e->sel_active) {
        /* Stage 4 (D4): Backspace/Delete delete the selection. */
        if (key == KEY_BACKSPACE || key == KEY_DELETE) return editor_delete_selection(e);
        /* Stage 4 (D2): typing and Enter cancel it, then insert normally. */
        if (key == KEY_ENTER || (key >= 32 && key <= 126)) {
            cancel_selection(e);
            cancelled = 1;
        }
    }
    if (key == KEY_ENTER) {
        /* A rejection only changes the diagnostic (1 if it changed). */
        if (editor_length(e) == e->capacity) {
            changed = split_line(e);
            return changed < 0 ? -1 : (changed || cancelled);
        }
        changed = split_line(e);
        modified = 1;
    } else if (key >= 32 && key <= 126) {
        if (editor_length(e) == e->capacity)
            return reject(e, EDITOR_DIAG_DOCUMENT_FULL) || cancelled;
        changed = insert_byte(e, (char)key);
        modified = 1;
    } else {
        switch (key) {
        case KEY_UP:
            if (e->cy > 0) changed = move_up(e);
            break;
        case KEY_DOWN:
            if (e->cy + 1U < e->line_count) changed = move_down(e);
            break;
        case KEY_LEFT:
            if (e->cx) { --e->cx; changed = 1; }
            break;
        case KEY_RIGHT:
            if (e->cx < e->line_length) { ++e->cx; changed = 1; }
            break;
        case KEY_HOME:
            changed = e->cx != 0; e->cx = 0; break;
        case KEY_END:
            changed = e->cx != e->line_length; e->cx = e->line_length; break;
        case KEY_BACKSPACE:
            if (!e->cx) {
                if (e->cy) { changed = join_previous(e); modified = 1; }
                break;
            }
            if (move_gap(e, e->line_start + e->cx) < 0) return -1;
            --e->gap_start;
            --e->cx;
            --e->line_length;
            changed = modified = 1;
            break;
        case KEY_DELETE:
            if (e->cx == e->line_length) {
                if (e->cy + 1U < e->line_count) { changed = join_next(e); modified = 1; }
                break;
            }
            if (move_gap(e, e->line_start + e->cx) < 0) return -1;
            ++e->gap_end;
            --e->line_length;
            changed = modified = 1;
            break;
        case KEY_PAGE_UP:
        case KEY_PAGE_DOWN:
            changed = page(e, key == KEY_PAGE_DOWN);
            break;
        default: break;
        }
    }
    if (changed < 0) return -1;
    /* Any actual document or cursor change clears the diagnostic. */
    if (changed) {
        if (modified) {
            e->dirty = 1;
            ++e->edits;
            e->match_active = 0;            /* Stage 5B: offsets are stale */
        }
        e->diagnostic = EDITOR_DIAG_READY;
        if (update_offsets(e) < 0) return -1;
    }
    return changed;
}

int editor_load(struct editor *e, const char *data, uint32_t length) {
    uint32_t i, lines = 1, eol = length;
    if (!state_valid(e) || (!data && length) || length > e->capacity) return -1;
    for (i = 0; i < length; ++i) {
        if (data[i] == '\n') {
            if (eol == length) eol = i;
            ++lines;
        } else if (!printable(data[i])) return -1;
    }
    for (i = 0; i < length; ++i) e->text[i] = data[i];
    e->gap_start = length;
    e->gap_end = e->capacity;
    e->line_count = lines;
    e->line_length = eol;
    reset_state(e);
    ++e->edits;
    return 0;
}

uint32_t editor_read(const struct editor *e, uint32_t offset, char *out, uint32_t count) {
    uint32_t length = editor_length(e), i;
    if (offset >= length) return 0;
    if (count > length - offset) count = length - offset;
    for (i = 0; i < count; ++i) out[i] = byte_at(e, offset + i);
    return count;
}

static int recompute_top(struct editor *e) {
    return previous_lines(e, e->line_start, e->cy - e->rowoff, &e->top_start);
}

int editor_goto(struct editor *e, uint32_t line, uint32_t column) {
    uint32_t start, end;
    if (!state_valid(e) || line >= e->line_count) return -1;
    start = 0;
    if (next_lines(e, 0, line, &start) < 0 || find_eol(e, start, &end) < 0) return -1;
    if (column > end - start) return -1;
    e->cy = line;
    e->cx = column;
    e->line_start = start;
    e->line_length = end - start;
    e->rowoff = e->coloff = 0;
    e->top_start = 0;
    if (e->cx >= EDITOR_COLS) e->coloff = e->cx - EDITOR_COLS + 1U;
    if (e->cy >= EDITOR_TEXT_ROWS) e->rowoff = e->cy - EDITOR_TEXT_ROWS + 1U;
    return recompute_top(e);
}

int editor_set_view(struct editor *e, uint32_t rowoff, uint32_t coloff) {
    if (!state_valid(e) || rowoff > e->cy || e->cy - rowoff >= EDITOR_TEXT_ROWS ||
        coloff > e->cx || e->cx - coloff >= EDITOR_COLS) return -1;
    e->rowoff = rowoff;
    e->coloff = coloff;
    return recompute_top(e);
}

int editor_check(const struct editor *e) {
    uint32_t length, i, lines = 0, start = 0, row_start = 0, top = 0;
    int have_row = 0, have_top = 0;
    if (!state_valid(e)) return -1;
    length = editor_length(e);
    for (i = 0; i <= length; ++i) {
        if (lines == e->cy && !have_row) { row_start = start; have_row = 1; }
        if (lines == e->rowoff && !have_top) { top = start; have_top = 1; }
        if (i == length) break;
        if (byte_at(e, i) == '\n') { ++lines; start = i + 1U; }
        else if (!printable(byte_at(e, i))) return -1;
    }
    if (lines + 1U != e->line_count || !have_row || !have_top) return -1;
    if (row_start != e->line_start || top != e->top_start) return -1;
    if (e->line_start + e->line_length != length &&
        byte_at(e, e->line_start + e->line_length) != '\n') return -1;
    for (i = 0; i < e->line_length; ++i)
        if (byte_at(e, e->line_start + i) == '\n') return -1;
    if (e->sel_active) {
        /* Stage 4: the anchor line data must describe the current text. */
        uint32_t line = 0, s = 0;
        for (i = 0; i < length && line < e->anchor_line; ++i)
            if (byte_at(e, i) == '\n') { ++line; s = i + 1U; }
        if (line != e->anchor_line || s != e->anchor_line_start) return -1;
        if (s + e->anchor_line_length != length &&
            byte_at(e, s + e->anchor_line_length) != '\n') return -1;
        for (i = 0; i < e->anchor_line_length; ++i)
            if (byte_at(e, s + i) == '\n') return -1;
    }
    return 0;
}

/* ---- Stage 4 EDIT-BLOCK core ---- */

static uint32_t cursor_offset(const struct editor *e) { return e->line_start + e->cx; }

int editor_check_state(const struct editor *e) { return state_valid(e) ? 0 : -1; }

int editor_select_begin(struct editor *e) {
    if (!state_valid(e)) return -1;
    if (e->sel_active) return 0;            /* D1: never re-anchor */
    e->match_active = 0;                    /* Stage 5B: never both */
    e->anchor_off = cursor_offset(e);
    e->anchor_line = e->cy;
    e->anchor_col = e->cx;
    e->anchor_line_start = e->line_start;
    e->anchor_line_length = e->line_length;
    e->sel_active = 1;
    return 1;
}

int editor_select_cancel(struct editor *e) {
    if (!state_valid(e)) return -1;
    if (!e->sel_active) return 0;
    cancel_selection(e);
    return 1;
}

int editor_select_all(struct editor *e) {
    uint32_t length, first_end, last_start;
    if (!state_valid(e)) return -1;
    length = editor_length(e);
    /* Two one-line scans (first and last line), both RX-serviced. */
    if (find_eol(e, 0, &first_end) < 0 || terminal_service_rx() < 0 ||
        find_bol(e, length, &last_start) < 0) return -1;
    e->anchor_off = 0;
    e->anchor_line = 0;
    e->anchor_col = 0;
    e->anchor_line_start = 0;
    e->anchor_line_length = first_end;
    e->sel_active = 1;
    e->match_active = 0;                    /* Stage 5B: never both */
    e->cy = e->line_count - 1U;
    e->line_start = last_start;
    e->line_length = length - last_start;
    e->cx = e->line_length;
    /* The cursor only moves down: rowoff/top_start stay valid until
     * update_offsets scrolls (backwards from the last line if far). */
    if (update_offsets(e) < 0) return -1;
    return 1;
}

int editor_selection(const struct editor *e, uint32_t *start, uint32_t *length) {
    uint32_t cur;
    if (!e->sel_active) { *start = *length = 0; return 0; }
    cur = cursor_offset(e);
    if (cur < e->anchor_off) { *start = cur; *length = e->anchor_off - cur; }
    else { *start = e->anchor_off; *length = cur - e->anchor_off; }
    return 1;
}

uint32_t editor_selection_lf_count(const struct editor *e) {
    if (!e->sel_active) return 0;
    return e->cy > e->anchor_line ? e->cy - e->anchor_line : e->anchor_line - e->cy;
}

uint32_t editor_selection_last_lf(const struct editor *e) {
    uint32_t start, length;
    /* The later endpoint's line starts one byte after the last LF. */
    if (!editor_selection(e, &start, &length) || !editor_selection_lf_count(e)) return 0;
    return (e->cy > e->anchor_line ? e->line_start : e->anchor_line_start) - 1U - start;
}

int editor_copy_range(const struct editor *e, uint32_t offset, uint32_t count, char *out) {
    uint32_t length = editor_length(e);
    if (offset > length || count > length - offset) return -1;
    while (count) {
        const char *p;
        uint32_t n, i;
        if (offset < e->gap_start) {
            p = e->text + offset;
            n = e->gap_start - offset;
        } else {
            p = e->text + offset + gap_size(e);
            n = length - offset;
        }
        if (n > EDITOR_MOVE_SERVICE_BYTES) n = EDITOR_MOVE_SERVICE_BYTES;
        if (n > count) n = count;
        for (i = 0; i < n; ++i) out[i] = p[i];
        out += n;
        offset += n;
        count -= n;
        if (count && terminal_service_rx() < 0) return -1;
    }
    return 0;
}

int editor_delete_selection(struct editor *e) {
    uint32_t start, count, lines;
    uint32_t s_line, s_col, s_line_start, e_col, e_line_length;
    if (!state_valid(e)) return -1;
    if (!editor_selection(e, &start, &count)) return 0;
    if (!count) {                           /* D4: empty selection: cancel only */
        cancel_selection(e);
        return 1;
    }
    lines = editor_selection_lf_count(e);
    if (e->anchor_off < cursor_offset(e)) {
        s_line = e->anchor_line; s_col = e->anchor_col; s_line_start = e->anchor_line_start;
        e_col = e->cx; e_line_length = e->line_length;
    } else {
        s_line = e->cy; s_col = e->cx; s_line_start = e->line_start;
        e_col = e->anchor_col; e_line_length = e->anchor_line_length;
    }
    /* Move the gap to the nearer end of the range, then widen it over the
     * range. The logical text is unchanged by the move, even if it fails. */
    {
        uint32_t end = start + count;
        uint32_t to_start = e->gap_start > start ? e->gap_start - start : start - e->gap_start;
        uint32_t to_end = e->gap_start > end ? e->gap_start - end : end - e->gap_start;
        if (to_end < to_start) {
            if (move_gap(e, end) < 0) return -1;
            e->gap_start -= count;
        } else {
            if (move_gap(e, start) < 0) return -1;
            e->gap_end += count;
        }
    }
    /* O(1): the joined line = start line up to the start column + the end
     * line after the end column. */
    e->cy = s_line;
    e->cx = s_col;
    e->line_start = s_line_start;
    e->line_length = s_col + (e_line_length - e_col);
    e->line_count -= lines;
    cancel_selection(e);
    e->dirty = 1;
    ++e->edits;
    e->match_active = 0;
    e->diagnostic = EDITOR_DIAG_READY;
    /* The cursor never moves below the old cursor. If its line is above the
     * view, update_offsets resets the top to the cursor line; otherwise the
     * deletion lies after top_start, which stays valid. */
    if (update_offsets(e) < 0) return -1;
    return 1;
}

int editor_insert_block(struct editor *e, const char *data, uint32_t count) {
    uint32_t i, done, lines = 0, last_lf = 0, at;
    if (!state_valid(e) || (!data && count)) return -1;
    if (count > e->capacity - editor_length(e)) {   /* cannot overflow */
        e->diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
        return EDITOR_INSERT_FULL;
    }
    if (!count) return 0;
    at = cursor_offset(e);
    if (move_gap(e, at) < 0 || terminal_service_rx() < 0) return -1;
    /* Copy into the gap without committing: the logical text stays
     * unchanged until every byte has been validated and copied. */
    for (done = 0; done < count;) {
        uint32_t n = count - done;
        if (n > EDITOR_MOVE_SERVICE_BYTES) n = EDITOR_MOVE_SERVICE_BYTES;
        for (i = 0; i < n; ++i) {
            char c = data[done + i];
            if (c == '\n') { ++lines; last_lf = done + i; }
            else if (!printable(c)) return -1;
            e->text[e->gap_start + done + i] = c;
        }
        done += n;
        if (done < count && terminal_service_rx() < 0) return -1;
    }
    e->gap_start += count;
    if (e->sel_active) cancel_selection(e); /* D3 */
    if (!lines) {
        e->cx += count;
        e->line_length += count;
    } else {
        uint32_t rest = e->line_length - e->cx;
        e->cy += lines;
        e->line_count += lines;
        e->line_start = at + last_lf + 1U;
        e->cx = count - last_lf - 1U;
        e->line_length = e->cx + rest;
    }
    e->dirty = 1;
    ++e->edits;
    e->match_active = 0;
    e->diagnostic = EDITOR_DIAG_READY;
    if (update_offsets(e) < 0) return -1;
    return 1;
}

/* ---- Stage 5B EDIT-FIND/REPLACE core ---- */

int editor_set_match(struct editor *e, uint32_t offset, uint32_t length) {
    uint32_t total;
    if (!state_valid(e) || e->sel_active) return -1;
    total = editor_length(e);
    if (!length || offset > total || length > total - offset) return -1;
    e->match_active = 1;
    e->match_off = offset;
    e->match_len = length;
    return 1;
}

int editor_clear_match(struct editor *e) {
    int was = e->match_active != 0;
    e->match_active = 0;
    e->match_off = e->match_len = 0;
    return was;
}

/* Number of '\n' in [from, to) and the offset of the last one (valid when
 * the count is non-zero). Segment-wise; RX is serviced after every
 * EDITOR_SCAN_SERVICE_BYTES examined bytes while bytes remain. */
static int count_lf(const struct editor *e, uint32_t from, uint32_t to,
                    uint32_t *count, uint32_t *last) {
    uint32_t budget = EDITOR_SCAN_SERVICE_BYTES;
    *count = 0;
    while (from < to) {
        const char *p;
        uint32_t n, i;
        if (from < e->gap_start) {
            p = e->text;
            n = (to < e->gap_start ? to : e->gap_start) - from;
        } else {
            p = e->text + gap_size(e);
            n = to - from;
        }
        if (n > budget) n = budget;
        for (i = 0; i < n; ++i)
            if (p[from + i] == '\n') { ++*count; *last = from + i; }
        from += n;
        budget -= n;
        if (!budget) {
            if (from < to && terminal_service_rx() < 0) return -1;
            budget = EDITOR_SCAN_SERVICE_BYTES;
        }
    }
    return 0;
}

int editor_goto_offset(struct editor *e, uint32_t offset) {
    uint32_t length, cur, lines, last = 0, start, end;
    if (!state_valid(e)) return -1;
    length = editor_length(e);
    if (offset > length) return -1;
    cur = cursor_offset(e);
    if (offset == cur) return 0;
    if (offset > cur) {
        /* Line breaks passed between the cursor and the target. */
        if (count_lf(e, cur, offset, &lines, &last) < 0) return -1;
        start = lines ? last + 1U : e->line_start;
        e->cy += lines;
    } else {
        if (count_lf(e, offset, cur, &lines, &last) < 0) return -1;
        e->cy -= lines;
        if (!lines) start = e->line_start;
        else if (terminal_service_rx() < 0 || find_bol(e, offset, &start) < 0) return -1;
    }
    /* The end of the target line: unchanged when it is the cursor line. */
    if (start == e->line_start) end = e->line_start + e->line_length;
    else if (terminal_service_rx() < 0 || find_eol(e, offset, &end) < 0) return -1;
    e->line_start = start;
    e->line_length = end - start;
    e->cx = offset - start;
    if (update_offsets(e) < 0) return -1;
    return 1;
}

int editor_splice(struct editor *e, uint32_t at, uint32_t count,
                  const char *replacement, uint32_t rcount, int cursor_after) {
    uint32_t length, i, cur, line_end;
    int identical, on_line;
    if (!state_valid(e) || e->sel_active || (!replacement && rcount)) return -1;
    length = editor_length(e);
    if (at > length || count > length - at || count > EDITOR_SPLICE_MAX ||
        rcount > EDITOR_SPLICE_MAX) return -1;
    /* Validation (text unchanged): RX is serviced after every
     * EDITOR_MOVE_SERVICE_BYTES examined bytes, as in the copies below. */
    for (i = 0; i < rcount; ++i) {
        if (!printable(replacement[i])) return -1;
        if ((i + 1U) % EDITOR_MOVE_SERVICE_BYTES == 0 && terminal_service_rx() < 0) return -1;
    }
    /* At most EDITOR_SPLICE_MAX bytes; no line break may be replaced. */
    identical = rcount == count;
    for (i = 0; i < count; ++i) {
        char c = byte_at(e, at + i);
        if (c == '\n') return -1;
        if (identical && c != replacement[i]) identical = 0;
        if ((i + 1U) % EDITOR_MOVE_SERVICE_BYTES == 0 && terminal_service_rx() < 0) return -1;
    }
    line_end = e->line_start + e->line_length;
    on_line = at >= e->line_start && at + count <= line_end;
    if (cursor_after && !on_line) return -1;
    if (identical) return 0;                /* nothing would change */
    if (rcount > count && rcount - count > e->capacity - length) {
        e->diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
        return EDITOR_INSERT_FULL;
    }
    cur = cursor_offset(e);
    if (move_gap(e, at) < 0) return -1;
    if (rcount <= gap_size(e)) {
        /* Copy into the gap first; the text changes only at the commit. */
        for (i = 0; i < rcount; ++i) {
            e->text[e->gap_start + i] = replacement[i];
            if ((i + 1U) % EDITOR_MOVE_SERVICE_BYTES == 0 && i + 1U < rcount &&
                terminal_service_rx() < 0) return -1;
        }
        e->gap_end += count;
    } else {
        /* Nearly full: the deleted bytes provide the room. */
        e->gap_end += count;
        for (i = 0; i < rcount; ++i) {
            e->text[e->gap_start + i] = replacement[i];
            if ((i + 1U) % EDITOR_MOVE_SERVICE_BYTES == 0 && i + 1U < rcount &&
                terminal_service_rx() < 0) return -1;
        }
    }
    e->gap_start += rcount;
    /* O(1) bookkeeping; the line structure is unchanged (no '\n'). A range
     * before the start of a line ends before its preceding '\n'. */
    if (at < e->top_start) e->top_start = e->top_start - count + rcount;
    if (at < e->line_start) {
        e->line_start = e->line_start - count + rcount;
    } else if (on_line) {
        e->line_length = e->line_length - count + rcount;
        if (cursor_after) e->cx = at - e->line_start + rcount;
        else if (cur >= at + count) e->cx = e->cx - count + rcount;
        else if (cur > at) e->cx = at - e->line_start;
    }
    e->dirty = 1;
    ++e->edits;
    e->match_active = 0;
    e->diagnostic = EDITOR_DIAG_READY;
    if (update_offsets(e) < 0) return -1;
    return 1;
}

void editor_mark_save(const struct editor *e, struct editor_mark *m) {
    m->cy = e->cy; m->cx = e->cx;
    m->line_start = e->line_start; m->line_length = e->line_length;
    m->rowoff = e->rowoff; m->coloff = e->coloff; m->top_start = e->top_start;
    m->anchor_off = e->anchor_off; m->anchor_line = e->anchor_line;
    m->anchor_col = e->anchor_col; m->anchor_line_start = e->anchor_line_start;
    m->anchor_line_length = e->anchor_line_length;
    m->edits = e->edits;
    m->sel_active = e->sel_active;
    m->diagnostic = e->diagnostic;
}

int editor_mark_restore(struct editor *e, const struct editor_mark *m) {
    struct editor t;
    if (!state_valid(e) || m->edits != e->edits) return -1;
    t = *e;
    t.cy = m->cy; t.cx = m->cx;
    t.line_start = m->line_start; t.line_length = m->line_length;
    t.rowoff = m->rowoff; t.coloff = m->coloff; t.top_start = m->top_start;
    t.anchor_off = m->anchor_off; t.anchor_line = m->anchor_line;
    t.anchor_col = m->anchor_col; t.anchor_line_start = m->anchor_line_start;
    t.anchor_line_length = m->anchor_line_length;
    t.sel_active = m->sel_active;
    t.diagnostic = m->diagnostic;
    t.match_active = 0;
    t.match_off = t.match_len = 0;
    if (!state_valid(&t)) return -1;
    *e = t;
    return 0;
}

static int append(const char *data, unsigned int count) {
    unsigned int i;
    if (count > sizeof(frame) - frame_length) return -1;
    for (i = 0; i < count; ++i) frame[frame_length++] = data[i];
    return 0;
}

static int literal(const char *s) {
    unsigned int n = 0;
    while (s[n]) ++n;
    return append(s, n);
}

/* Unsigned decimal without leading zeros; at most 7 digits by design.
 * M2.3-RXFIX3: digits by subtracting powers of ten (at most 9 per digit).
 * The MC68010 has no 32-bit divide; the former n % 10 / n / 10 loop called
 * __umodsi3/__udivsi3 for every digit, ~1.5-2.4 ms without RX service for
 * the 16 status digits of an H3-C6 frame (estimate from the KM23R2
 * disassembly). Output and the 7-digit limit are unchanged. */
static const uint32_t decimal_powers[7] = {
    1000000UL, 100000UL, 10000UL, 1000UL, 100UL, 10UL, 1UL
};

static int decimal(uint32_t n) {
    char digits[7];
    unsigned int count = 0, i;
    if (n > 9999999UL) return -1;
    for (i = 0; i < 7U; ++i) {
        char digit = '0';
        while (n >= decimal_powers[i]) {
            n -= decimal_powers[i];
            ++digit;
        }
        if (count || digit != '0' || i == 6U) digits[count++] = digit;
    }
    return append(digits, count);
}

/* CUP coordinates are 1..25 and 1..80: one or two decimal digits. */
static int coordinate(unsigned int n) {
    char digits[2];
    if (n < 1 || n > 80) return -1;
    if (n >= 10) {
        digits[0] = (char)('0' + n / 10);
        digits[1] = (char)('0' + n % 10);
        return append(digits, 2);
    }
    digits[0] = (char)('0' + n);
    return append(digits, 1);
}

/* O2: up to EDITOR_MESSAGE_MAX printable characters of a row-25 string. */
static int message_text(const char *s) {
    unsigned int n = 0;
    while (s[n] && n < EDITOR_MESSAGE_MAX) {
        if (!printable(s[n])) return -1;
        ++n;
    }
    return append(s, n);
}

/* FIO-SAVE I3: the row-25 file line (see editor.h), at most 79 characters. */
#define HINT_NORMAL " - ^W save as  ^O open  ^Q quit"
#define HINT_BLOCKED " - WRITES BLOCKED  ^O open  ^Q quit"
static unsigned int text_length(const char *s) {
    unsigned int n = 0;
    while (s[n]) ++n;
    return n;
}
static int file_line(const struct editor *e) {
    const char *name = e->doc ? e->doc->name : NULL;
    const char *hint = e->doc && e->doc->writes_blocked ? HINT_BLOCKED : HINT_NORMAL;
    const char *state;
    unsigned int n, room;
    if (!name || !name[0]) {
        if (literal(e->dirty ? "NEW TEXT (NOT SAVED)" : "NEW TEXT") < 0) return -1;
        return literal(hint);
    }
    state = e->dirty ? " (MODIFIED)" :
            e->doc->origin == EDITOR_ORIGIN_SAVED ? " (SAVED)" : "";
    n = text_length(name);
    for (room = 0; room < n; ++room)
        if (!printable(name[room])) return -1;
    room = EDITOR_MESSAGE_MAX - 5U - text_length(state) - text_length(hint);
    if (literal("FILE ") < 0) return -1;
    if (n > room) {
        if (literal("...") < 0) return -1;
        name += n - (room - 3U);
        n = room - 3U;
    }
    if (append(name, n) < 0 || literal(state) < 0) return -1;
    return literal(hint);
}

static int cup(unsigned int row, unsigned int column) {
    if (row < 1 || row > 25 || column < 1 || column > EDITOR_COLS) return -1;
    if (literal("\033[") < 0 || coordinate(row) < 0 || literal(";") < 0 ||
        coordinate(column) < 0 || literal("H") < 0) return -1;
    return 0;
}

/* Stage 4C: what the terminal currently shows, row by row (rows 1..25),
 * as the exact bytes last sent for each row (CUP, EL, content). A partial
 * frame (selection rendering only) sends just the rows whose bytes differ.
 * shown_valid is cleared by editor_render_invalidate (modal screens and
 * other output), by the row-25-only renderers and by any failed write. */
#define ROW_STORE 104U
static char shown[25][ROW_STORE];
static unsigned char shown_length[25];
static int shown_valid;
static uint8_t shown_selection;        /* Stage 5B: a selection or a match */
static uint32_t shown_rowoff, shown_coloff, shown_edits, shown_capacity;
static const char *shown_text;
static unsigned int row_offset[25], row_bytes[25];

void editor_render_invalidate(void) { shown_valid = 0; }

/* Close row index (0..24) that started at frame offset begin: in a partial
 * frame an unchanged row is dropped again; otherwise it is kept and
 * remembered for the store update after a successful write. */
static int row_done(unsigned int index, unsigned int begin, int partial) {
    unsigned int n = frame_length - begin, i;
    if (n > ROW_STORE) return -1;
    if (partial && n == shown_length[index]) {
        for (i = 0; i < n && frame[begin + i] == shown[index][i]; ++i) {}
        if (i == n) {
            frame_length = begin;
            row_bytes[index] = 0;
            return 0;
        }
    }
    row_offset[index] = begin;
    row_bytes[index] = n;
    return 0;
}

/* Visible document bytes [from, from + count) in <=16-byte blocks with RX
 * service after each block (unchanged cadence for an unselected row). */
static int row_bytes_out(const struct editor *e, uint32_t from, unsigned int count) {
    unsigned int i;
    for (i = 0; i < count;) {
        char chunk[16];
        unsigned int j, n = count - i;
        if (n > 16U) n = 16U;
        for (j = 0; j < n; ++j) {
            chunk[j] = byte_at(e, from + i + j);
            if (!printable(chunk[j])) return -1;
        }
        if (append(chunk, n) < 0 || terminal_service_rx() < 0) return -1;
        i += n;
    }
    return 0;
}

#define SGR_REVERSE "\033[7m"
#define SGR_RESET "\033[0m"

#ifdef KILO_D07_TRACE_TIMING
static int render_frame(const struct editor *e) {
#else
int editor_render(const struct editor *e) {
#endif
    uint32_t start, sel_start = 0, sel_length = 0, sel_end;
    unsigned int s, screen_row, screen_column, begin;
    int partial;
    if (!state_valid(e)) return -1;
    screen_row = (unsigned int)(e->cy - e->rowoff) + 1U;
    screen_column = (unsigned int)(e->cx - e->coloff) + 1U;
    if (terminal_service_rx() < 0) return -1;
    editor_selection(e, &sel_start, &sel_length);
    /* Stage 5B: a match highlight uses the same range (never both). */
    if (e->match_active) { sel_start = e->match_off; sel_length = e->match_len; }
    sel_end = sel_start + sel_length;
    /* Stage 4C (D8): a partial frame only around selection changes, and
     * only when the shown rows can be trusted and the document and view are
     * those of the last frame. Everything else is a full frame, exactly as
     * before Stage 4. */
    partial = shown_valid && (e->sel_active || e->match_active || shown_selection) &&
        shown_text == e->text && shown_capacity == e->capacity &&
        shown_edits == e->edits && shown_rowoff == e->rowoff && shown_coloff == e->coloff;
    frame_length = 0;
    start = e->top_start;
    if (literal("\033[0m\033[?25l") < 0) return -1;
    for (s = 1; s <= EDITOR_TEXT_ROWS; ++s) {
        uint32_t document_row = e->rowoff + s - 1U;
        if (terminal_service_rx() < 0) return -1;
        begin = frame_length;
        if (cup(s, 1) < 0 || literal("\033[2K") < 0) return -1;
        if (document_row < e->line_count) {
            uint32_t end, visible = 0, from, hs, he;
            int reverse = 0;
            /* M2.3-RXFIX3 (B1): service after the row prefix, before the
             * line end is determined (find_eol for non-cursor rows). */
            if (terminal_service_rx() < 0) return -1;
            if (document_row == e->cy) {
                if (start != e->line_start) return -1;
                end = start + e->line_length;
            } else {
                if (find_eol(e, start, &end) < 0) return -1;
                /* M2.3-RXFIX3 (B2): find_eol never services after its last
                 * examined block; service before the first copied chunk. */
                if (terminal_service_rx() < 0) return -1;
            }
            /* A short neighbouring row may end before coloff. */
            if (end - start > e->coloff) {
                visible = end - start - e->coloff;
                if (visible > EDITOR_COLS) visible = EDITOR_COLS;
            }
            from = start + e->coloff;
            /* Stage 4C: the selected part of the visible bytes in reverse
             * video: [hs, he) = selection ∩ [from, from + visible). */
            hs = sel_start > from ? sel_start : from;
            he = sel_end < from + visible ? sel_end : from + visible;
            if (!sel_length || hs >= he) hs = he = from + visible;
            /* At most 80 visible bytes, copied in <=16-byte blocks. RX
             * service cannot mutate the document or assembled frame. */
            if (row_bytes_out(e, from, (unsigned int)(hs - from)) < 0) return -1;
            if (he > hs) {
                if (literal(SGR_REVERSE) < 0 ||
                    row_bytes_out(e, hs, (unsigned int)(he - hs)) < 0) return -1;
                reverse = 1;
                if (he < from + visible) {
                    if (literal(SGR_RESET) < 0) return -1;
                    reverse = 0;
                }
            }
            if (row_bytes_out(e, he, (unsigned int)(from + visible - he)) < 0) return -1;
            /* D7: a selected line break as one reverse-video space in the
             * cell after the line, if that cell is visible. */
            if (sel_length && end < editor_length(e) && sel_start <= end && end < sel_end &&
                end - start >= e->coloff && end - start - e->coloff < EDITOR_COLS) {
                if (!reverse && literal(SGR_REVERSE) < 0) return -1;
                if (literal(" ") < 0) return -1;
                reverse = 1;
            }
            /* Never leave reverse video active after a row. */
            if (reverse && literal(SGR_RESET) < 0) return -1;
            start = end + 1U;
        }
        if (row_done(s - 1U, begin, partial) < 0) return -1;
    }
    if (terminal_service_rx() < 0) return -1;
    begin = frame_length;
    if (cup(24, 1) < 0 || literal("\033[2KRow ") < 0 || decimal(e->cy + 1U) < 0 ||
        literal("/") < 0 || decimal(e->line_count) < 0 ||
        literal(" Col ") < 0 || decimal(e->cx) < 0 ||
        literal("/") < 0 || decimal(e->line_length) < 0)
        return -1;
    /* M2.3-RXFIX3 (A): split the status line between Col and Used. */
    if (terminal_service_rx() < 0) return -1;
    if (literal(" Used ") < 0 || decimal(editor_length(e)) < 0 ||
        literal("/") < 0 || decimal(e->capacity) < 0 ||
        literal(" | ") < 0)
        return -1;
    /* Stage 4C: "SEL <n> B" (at most 13 characters, as DOCUMENT FULL)
     * while a selection is active and no diagnostic is shown. */
    if (e->diagnostic == EDITOR_DIAG_DOCUMENT_FULL) {
        if (literal("DOCUMENT FULL") < 0) return -1;
    } else if (e->sel_active) {
        if (literal("SEL ") < 0 || decimal(sel_length) < 0 || literal(" B") < 0) return -1;
    } else if (e->match_active) {
        if (literal("MATCH") < 0) return -1;
    } else if (literal("READY") < 0) return -1;
    if (row_done(23U, begin, partial) < 0) return -1;
    /* One service covers both after status and before warning. */
    if (terminal_service_rx() < 0) return -1;
    begin = frame_length;
    if (cup(25, 1) < 0 || literal("\033[2K") < 0) return -1;
    if (e->message) {
        if (message_text(e->message) < 0) return -1;
    } else if (file_line(e) < 0) return -1;
    if (row_done(24U, begin, partial) < 0) return -1;
    if (terminal_service_rx() < 0) return -1;
    if (e->message_cursor) {
        if (cup(25, e->message_cursor) < 0) return -1;
    } else if (cup(screen_row, screen_column) < 0) return -1;
    if (literal("\033[?25h") < 0) return -1;
    /* Bound: 10 + 2084 + (11 + 76) + (11 + 79) + 14 = 2285 for 7-digit
     * numbers; row 25 holds at most EDITOR_MESSAGE_MAX characters (messages
     * and the FIO-SAVE file line). Stage 4C adds at most 9 bytes per text
     * row (SGR 7, SGR 0, the line-break cell): 2285 + 23 * 9 = 2492. A
     * partial frame is a subset of the full one. No ED/CR/LF, padding or
     * colors are emitted. Assemble everything before issuing any write,
     * including on errors. */
    if (frame_length > EDITOR_FRAME_BOUND) return -1;
    if (terminal_service_rx() < 0) return -1;
    shown_valid = 0;
    {
        int result;
#ifdef KILO_D07_TRACE_TIMING
        D07_END(D07_BUILD, D07_SUCCESS);
        D07_BEGIN(D07_TX);
        result = terminal_write(frame, frame_length);
        D07_END(D07_TX, result < 0 ? D07_FAILED : D07_SUCCESS);
#else
        result = terminal_write(frame, frame_length);
#endif
        if (result < 0) return result;
    }
    for (s = 0; s < 25U; ++s) {
        unsigned int i;
        if (!row_bytes[s]) continue;
        for (i = 0; i < row_bytes[s]; ++i) shown[s][i] = frame[row_offset[s] + i];
        shown_length[s] = (unsigned char)row_bytes[s];
    }
    shown_valid = 1;
    shown_selection = e->sel_active || e->match_active;
    shown_text = e->text;
    shown_capacity = e->capacity;
    shown_edits = e->edits;
    shown_rowoff = e->rowoff;
    shown_coloff = e->coloff;
    return 0;
}

#ifdef KILO_D07_TRACE_TIMING
int editor_render(const struct editor *e) {
    int result;
    D07_BEGIN(D07_RENDER);
    D07_BEGIN(D07_BUILD);
    result = render_frame(e);
    /* BUILD is still active only if construction failed before TX. */
    D07_END(D07_BUILD, result < 0 ? D07_FAILED : D07_SUCCESS);
    D07_END(D07_RENDER, result < 0 ? D07_FAILED : D07_SUCCESS);
    return result;
}
#endif

/* FIO-SAVE I3: row 25 only: CUP(25,1) EL text CUP(row,col); <= 99 bytes. */
int editor_render_status_row(const struct editor *e, const char *text) {
    if (!state_valid(e) || !text) return -1;
    shown_valid = 0;                        /* Stage 4C: row 25 changes */
    frame_length = 0;
    if (cup(25, 1) < 0 || literal("\033[2K") < 0 || message_text(text) < 0 ||
        cup((unsigned int)(e->cy - e->rowoff) + 1U, (unsigned int)(e->cx - e->coloff) + 1U) < 0)
        return -1;
    if (frame_length > EDITOR_STATUS_ROW_BOUND) return -1;
    return terminal_write(frame, frame_length);
}

/* Stage 1: row 25 exactly as editor_render draws it, cursor included:
 * ?25l CUP(25,1) EL <row 25> CUP ?25h; <= 111 bytes. */
int editor_render_row25(const struct editor *e) {
    if (!state_valid(e)) return -1;
    shown_valid = 0;                        /* Stage 4C: row 25 changes */
    frame_length = 0;
    if (literal("\033[?25l") < 0 || cup(25, 1) < 0 || literal("\033[2K") < 0) return -1;
    if (e->message) {
        if (message_text(e->message) < 0) return -1;
    } else if (file_line(e) < 0) return -1;
    if (e->message_cursor) {
        if (cup(25, e->message_cursor) < 0) return -1;
    } else if (cup((unsigned int)(e->cy - e->rowoff) + 1U, (unsigned int)(e->cx - e->coloff) + 1U) < 0)
        return -1;
    if (literal("\033[?25h") < 0 || frame_length > EDITOR_ROW25_BOUND) return -1;
    return terminal_write(frame, frame_length);
}
