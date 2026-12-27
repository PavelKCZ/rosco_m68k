/* Kilo68k single-line input editor (Stage 1 UI-LINEEDIT). BSD-2-Clause;
 * see LICENSE. */
#include "lineedit.h"
#include "terminal.h"

/* Keep the cursor visible with the fewest view moves:
 * - no blank cells beyond the cursor-at-end cell (the view is filled);
 * - with text hidden on the left (cell 0 = '<'), the cursor is at cell >= 1;
 * - with text hidden on the right (last cell = '>'), the cursor is at cell
 *   <= width - 2, otherwise <= width - 1. */
static void fix_view(struct lineedit *l) {
    unsigned int w = l->width, right;
    if (l->length + 1U <= w) {
        l->offset = 0;
        return;
    }
    if (l->offset > l->length + 1U - w) l->offset = l->length + 1U - w;
    if (l->offset && l->cursor <= l->offset) l->offset = l->cursor ? l->cursor - 1U : 0;
    right = l->offset + w - 1U - (l->length - l->offset > w ? 1U : 0U);
    if (l->cursor > right) {
        l->offset = l->cursor - (w - 1U);
        if (l->length - l->offset > w) l->offset = l->cursor - (w - 2U);
    }
}

void lineedit_init(struct lineedit *l, char *text, unsigned int capacity,
                   unsigned int width, const char *prefill) {
    unsigned int n = 0;
    l->text = text;
    l->capacity = capacity;
    l->width = width < LINEEDIT_MIN_WIDTH ? LINEEDIT_MIN_WIDTH : width;
    while (prefill && n < capacity && prefill[n] >= 32 && prefill[n] <= 126) {
        text[n] = prefill[n];
        ++n;
    }
    text[n] = '\0';
    l->length = l->cursor = n;
    l->offset = 0;
    fix_view(l);
}

void lineedit_set_width(struct lineedit *l, unsigned int width) {
    l->width = width < LINEEDIT_MIN_WIDTH ? LINEEDIT_MIN_WIDTH : width;
    fix_view(l);
}

static void remove_at(struct lineedit *l, unsigned int at) {
    unsigned int i;
    for (i = at; i < l->length; ++i) l->text[i] = l->text[i + 1U];   /* moves the NUL too */
    --l->length;
}

int lineedit_key(struct lineedit *l, int key) {
    unsigned int i;
    switch (key) {
    case KEY_LEFT:
        if (!l->cursor) return 0;
        --l->cursor;
        break;
    case KEY_RIGHT:
        if (l->cursor == l->length) return 0;
        ++l->cursor;
        break;
    case KEY_HOME:
        if (!l->cursor) return 0;
        l->cursor = 0;
        break;
    case KEY_END:
        if (l->cursor == l->length) return 0;
        l->cursor = l->length;
        break;
    case KEY_BACKSPACE:
        if (!l->cursor) return 0;
        remove_at(l, --l->cursor);
        break;
    case KEY_DELETE:
        if (l->cursor == l->length) return 0;
        remove_at(l, l->cursor);
        break;
    case KEY_CLEAR:
        if (!l->length) return 0;
        l->length = l->cursor = 0;
        l->text[0] = '\0';
        break;
    default:
        if (key < 32 || key > 126 || l->length >= l->capacity) return 0;
        for (i = l->length + 1U; i > l->cursor; --i) l->text[i] = l->text[i - 1U];
        l->text[l->cursor++] = (char)key;
        ++l->length;
        break;
    }
    fix_view(l);
    return 1;
}

unsigned int lineedit_view(const struct lineedit *l, char *out) {
    unsigned int n = l->length - l->offset, i;
    if (n > l->width) n = l->width;
    for (i = 0; i < n; ++i) out[i] = l->text[l->offset + i];
    if (l->offset) out[0] = '<';
    if (l->length - l->offset > l->width) out[l->width - 1U] = '>';
    out[n] = '\0';
    return n;
}

unsigned int lineedit_cursor_cell(const struct lineedit *l) { return l->cursor - l->offset; }
