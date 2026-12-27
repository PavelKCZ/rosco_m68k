/* Kilo68k single-line input editor (Stage 1 UI-LINEEDIT). BSD-2-Clause;
 * see LICENSE.
 *
 * Terminal-independent editing state for one line of printable ASCII
 * (0x20-0x7E) in a caller-owned buffer, with a horizontal view of a fixed
 * width. The key codes are the terminal parser's (terminal.h); this module
 * performs no I/O. Accept, cancel and quit decisions belong to the caller. */
#ifndef KILO68K_LINEEDIT_H
#define KILO68K_LINEEDIT_H

/* Smallest supported view width (cells, cursor cell included). */
#define LINEEDIT_MIN_WIDTH 4U

struct lineedit {
    char *text;            /* capacity + 1 bytes; always NUL-terminated */
    unsigned int capacity; /* maximum characters */
    unsigned int length;   /* characters in text */
    unsigned int cursor;   /* 0..length */
    unsigned int offset;   /* first character shown in cell 0 */
    unsigned int width;    /* view cells >= LINEEDIT_MIN_WIDTH */
};

/* Start editing in text (capacity + 1 bytes) with an optional prefill
 * (NULL = empty); characters past capacity or outside 0x20-0x7E end the
 * prefill. The cursor is placed at the end. */
void lineedit_init(struct lineedit *l, char *text, unsigned int capacity,
                   unsigned int width, const char *prefill);
/* Stage 5C: change the view width (>= LINEEDIT_MIN_WIDTH); the text and
 * cursor stay, the view is adjusted to keep the cursor visible. */
void lineedit_set_width(struct lineedit *l, unsigned int width);
/* Apply one key: printable insert at the cursor (ignored when full), Left,
 * Right, Home, End, Backspace, Delete, Ctrl-U (KEY_CLEAR) clears. Returns 1
 * if the text or cursor changed, 0 for a no-op or an unhandled key. */
int lineedit_key(struct lineedit *l, int key);
/* The visible cells (at most width characters, trailing blanks omitted) into
 * out (width + 1 bytes, NUL-terminated); returns the count. Cell 0 shows '<'
 * when text is hidden on the left, the last cell '>' when text is hidden on
 * the right. The cursor never sits on a marker. */
unsigned int lineedit_view(const struct lineedit *l, char *out);
/* Cursor cell within the view, 0..width - 1. */
unsigned int lineedit_cursor_cell(const struct lineedit *l);

#endif
