/* Stage 4B EDIT-BLOCK core: selection, block operations and the internal
 * clipboard (editor.c, clip.c) against a plain string model. Host only. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "editor.h"
#include "clip.h"
#include "terminal.h"

/* ---- terminal stand-ins: count RX service opportunities ---- */
static unsigned long services;
static int fail_service_after = -1, quiet;
int terminal_service_rx(void) {
    if (quiet) return 0;
    ++services;
    if (fail_service_after >= 0) {
        if (fail_service_after == 0) return -1;
        --fail_service_after;
    }
    return 0;
}
int terminal_write(const char *data, unsigned int count) { (void)data; (void)count; return 0; }

#define CAP EDITOR_CAPACITY
static char storage[CAP];
static struct editor e;
static char buf[CAP + 1], buf2[CAP + 1];
static unsigned long checks;

/* ---- string model ---- */
static char model[CAP + 1];
static uint32_t mlen, mcur, manchor, mcap;
static int msel, mdirty;
static char mclip[CAP];
static uint32_t mclip_len;
static int mclip_valid;

static uint32_t cur_off(void) { return e.line_start + e.cx; }

static void text_of(char *out) {
    quiet = 1;
    assert(editor_copy_range(&e, 0, editor_length(&e), out) == 0);
    quiet = 0;
}

static void check(void) {
    uint32_t s, n;
    ++checks;
    assert(editor_check(&e) == 0);
    assert(editor_length(&e) == mlen);
    text_of(buf);
    assert(memcmp(buf, model, mlen) == 0);
    assert(cur_off() == mcur);
    assert(e.sel_active == msel);
    assert(e.dirty == mdirty);
    if (msel) {
        assert(editor_selection(&e, &s, &n) == 1);
        assert(e.anchor_off == manchor);
        assert(s == (mcur < manchor ? mcur : manchor));
        assert(n == (mcur < manchor ? manchor - mcur : mcur - manchor));
    } else assert(editor_selection(&e, &s, &n) == 0 && s == 0 && n == 0);
    if (mclip_valid) {
        uint32_t i, lf = 0, last = 0;
        assert(clip_length() == mclip_len);
        assert(memcmp(clip_data(), mclip, mclip_len) == 0);
        for (i = 0; i < mclip_len; ++i) if (mclip[i] == '\n') { ++lf; last = i; }
        assert(clip_lf_count() == lf);
        if (lf) assert(clip_last_lf() == last);
    }
}

static void load(const char *text, uint32_t length, uint32_t capacity) {
    assert(editor_init(&e, storage, capacity) == 0);
    assert(editor_load(&e, text, length) == 0);
    memcpy(model, text, length);
    mlen = length; mcur = 0; msel = 0; mdirty = 0; mcap = capacity;
    check();
}

static void reload(const char *text, uint32_t length) {   /* Open: clipboard kept */
    assert(editor_load(&e, text, length) == 0);
    memcpy(model, text, length);
    mlen = length; mcur = 0; msel = 0; mdirty = 0;
    check();
}

/* model line helpers */
static uint32_t m_bol(uint32_t p) { while (p && model[p - 1] != '\n') --p; return p; }
static uint32_t m_eol(uint32_t p) { while (p < mlen && model[p] != '\n') ++p; return p; }
static uint32_t m_line(uint32_t p) { uint32_t i, l = 0; for (i = 0; i < p; ++i) l += model[i] == '\n'; return l; }
static uint32_t m_lines(void) { return m_line(mlen) + 1U; }
static uint32_t m_line_start(uint32_t line) {
    uint32_t i, l = 0;
    if (!line) return 0;
    for (i = 0; i < mlen; ++i) if (model[i] == '\n' && ++l == line) return i + 1U;
    assert(0);
    return 0;
}

static void goto_lc(uint32_t line, uint32_t col) {
    assert(editor_goto(&e, line, col) == 0);
    mcur = m_line_start(line) + col;
    check();
}

static void m_delete(uint32_t s, uint32_t n) {
    memmove(model + s, model + s + n, mlen - s - n);
    mlen -= n;
}
static void m_insert(uint32_t at, const char *d, uint32_t n) {
    memmove(model + at + n, model + at, mlen - at);
    memcpy(model + at, d, n);
    mlen += n;
}
static void m_sel(uint32_t *s, uint32_t *n) {
    *s = mcur < manchor ? mcur : manchor;
    *n = mcur < manchor ? manchor - mcur : mcur - manchor;
}

/* model of one editor_key; returns nothing, check() compares */
static void m_key(int key) {
    uint32_t bol = m_bol(mcur), eol = m_eol(mcur), col = mcur - bol;
    if (msel && (key == KEY_BACKSPACE || key == KEY_DELETE)) {
        uint32_t s, n;
        m_sel(&s, &n);
        if (n) { m_delete(s, n); mcur = s; mdirty = 1; }
        msel = 0;
        return;
    }
    if (msel && (key == KEY_ENTER || (key >= 32 && key <= 126))) msel = 0;
    if (key == KEY_ENTER || (key >= 32 && key <= 126)) {
        char c = key == KEY_ENTER ? '\n' : (char)key;
        if (mlen == mcap) return;
        m_insert(mcur, &c, 1); ++mcur; mdirty = 1;
        return;
    }
    switch (key) {
    case KEY_LEFT: if (col) --mcur; break;
    case KEY_RIGHT: if (mcur < eol) ++mcur; break;
    case KEY_HOME: mcur = bol; break;
    case KEY_END: mcur = eol; break;
    case KEY_UP:
        if (bol) { uint32_t pb = m_bol(bol - 1U), pl = bol - 1U - pb; mcur = pb + (col < pl ? col : pl); }
        break;
    case KEY_DOWN:
        if (eol < mlen) { uint32_t nb = eol + 1U, nl = m_eol(nb) - nb; mcur = nb + (col < nl ? col : nl); }
        break;
    case KEY_PAGE_UP: case KEY_PAGE_DOWN: {
        uint32_t line = m_line(mcur), last = m_lines() - 1U, target, ts, tl;
        if (key == KEY_PAGE_DOWN) target = last - line < EDITOR_TEXT_ROWS ? last : line + EDITOR_TEXT_ROWS;
        else target = line < EDITOR_TEXT_ROWS ? 0 : line - EDITOR_TEXT_ROWS;
        if (target == line) break;
        ts = m_line_start(target); tl = m_eol(ts) - ts;
        mcur = ts + (col < tl ? col : tl);
        break;
    }
    case KEY_BACKSPACE:
        if (mcur) { m_delete(mcur - 1U, 1); --mcur; mdirty = 1; }
        break;
    case KEY_DELETE:
        if (mcur < mlen) { m_delete(mcur, 1); mdirty = 1; }
        break;
    default: break;
    }
}

static void key(int k) {
    assert(editor_key(&e, k) >= 0);
    m_key(k);
    check();
}

static void begin(void) {
    int r = editor_select_begin(&e);
    assert(r == (msel ? 0 : 1));
    if (!msel) { msel = 1; manchor = mcur; }
    check();
}

static void m_take(void) {
    uint32_t s, n;
    m_sel(&s, &n);
    memcpy(mclip, model + s, n);
    mclip_len = n;
    mclip_valid = 1;
}

static enum clip_result copy(void) {
    uint32_t s, n;
    enum clip_result r = clip_copy(&e);
    if (msel) m_sel(&s, &n);
    if (!msel || !n) assert(r == CLIP_NOTHING_SELECTED);
    else { assert(r == CLIP_OK); m_take(); msel = 0; }
    check();
    return r;
}

static enum clip_result cut(void) {
    uint32_t s, n;
    enum clip_result r = clip_cut(&e);
    if (msel) m_sel(&s, &n);
    if (!msel || !n) assert(r == CLIP_NOTHING_SELECTED);
    else { assert(r == CLIP_OK); m_take(); m_delete(s, n); mcur = s; msel = 0; mdirty = 1; }
    check();
    return r;
}

static enum clip_result paste(void) {
    struct editor saved = e;
    enum clip_result r = clip_paste(&e);
    if (!mclip_valid || !mclip_len) assert(r == CLIP_EMPTY);
    else if (mclip_len > mcap - mlen) {
        assert(r == CLIP_DOCUMENT_FULL);
        assert(e.diagnostic == EDITOR_DIAG_DOCUMENT_FULL);
        saved.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
        assert(memcmp(&saved, &e, sizeof(e)) == 0);   /* all-or-nothing */
    } else {
        assert(r == CLIP_OK);
        m_insert(mcur, mclip, mclip_len);
        mcur += mclip_len; msel = 0; mdirty = 1;
    }
    check();
    return r;
}

static void select_all(void) {
    assert(editor_select_all(&e) == 1);
    msel = 1; manchor = 0; mcur = mlen;
    check();
}

static void visible(void) {
    assert(e.cy >= e.rowoff && e.cy - e.rowoff < EDITOR_TEXT_ROWS);
    assert(e.cx >= e.coloff && e.cx - e.coloff < EDITOR_COLS);
}

/* ---- deterministic cases ---- */

static void test_empty(void) {
    load("", 0, CAP);
    mclip_valid = 1; mclip_len = 0;
    begin();
    begin();                                   /* repeated: ignored */
    assert(copy() == CLIP_NOTHING_SELECTED);
    assert(cut() == CLIP_NOTHING_SELECTED);
    assert(e.sel_active == 1);                 /* empty Copy/Cut keep it */
    key(KEY_DELETE);                           /* D4: empty -> cancel only */
    assert(!e.dirty);
    assert(paste() == CLIP_EMPTY);
    select_all();
    assert(copy() == CLIP_NOTHING_SELECTED);
    assert(editor_select_cancel(&e) == 1); msel = 0; check();
    assert(editor_select_cancel(&e) == 0);
}

static const char T3[] = "abc\ndef\nghi";

static void test_forward_backward(void) {
    load(T3, 11, CAP);
    /* forward multi-line copy */
    goto_lc(0, 1);
    begin();
    key(KEY_DOWN); key(KEY_DOWN);
    assert(editor_selection_lf_count(&e) == 2);
    assert(editor_selection_last_lf(&e) == 6);
    assert(copy() == CLIP_OK);
    assert(clip_length() == 8 && memcmp(clip_data(), "bc\ndef\ng", 8) == 0);
    assert(clip_lf_count() == 2 && clip_last_lf() == 6);
    assert(!e.dirty && e.cy == 2 && e.cx == 1);
    /* backward cut: anchor (2,1), cursor (0,1) */
    begin();
    key(KEY_UP); key(KEY_UP);
    assert(editor_selection_last_lf(&e) == 6);
    assert(cut() == CLIP_OK);
    assert(mlen == 3 && memcmp(model, "ahi", 3) == 0);
    assert(e.cy == 0 && e.cx == 1 && e.line_count == 1 && e.line_length == 3);
    /* paste back: original text, cursor after it */
    assert(paste() == CLIP_OK);
    assert(mlen == 11 && memcmp(model, T3, 11) == 0);
    assert(e.cy == 2 && e.cx == 1 && e.line_start == 8 && e.line_length == 3 && e.line_count == 3);
    /* forward cut: cursor ends at the anchor (start) */
    goto_lc(1, 0);
    begin();
    key(KEY_END); key(KEY_RIGHT);              /* Right stays in the line */
    key(KEY_DOWN);                             /* (2,3): includes "\n" */
    assert(cut() == CLIP_OK);
    assert(mlen == 4 && memcmp(model, "abc\n", 4) == 0);
    assert(e.cy == 1 && e.cx == 0 && e.line_count == 2 && e.line_length == 0);
    /* repeated paste */
    assert(paste() == CLIP_OK);
    assert(paste() == CLIP_OK);
    assert(memcmp(model, "abc\ndef\nghidef\nghi", 18) == 0);
    /* selection of only a newline */
    goto_lc(0, 3);
    begin();
    key(KEY_DOWN); key(KEY_HOME);              /* (1,0) */
    assert(editor_selection_lf_count(&e) == 1 && editor_selection_last_lf(&e) == 0);
    assert(copy() == CLIP_OK && clip_length() == 1 && clip_data()[0] == '\n');
    /* beginning and end of the document */
    goto_lc(0, 0);
    begin();
    goto_lc(0, 2);
    assert(cut() == CLIP_OK);
    goto_lc(e.line_count - 1U, 0);
    key(KEY_END);
    assert(mcur == mlen);
    begin();
    key(KEY_HOME);
    key(KEY_DELETE);                           /* deletes the last line's text */
    assert(model[mlen - 1] == '\n');
}

static void test_repeated_begin(void) {
    load(T3, 11, CAP);
    goto_lc(0, 1);
    begin();
    key(KEY_RIGHT);
    begin();                                   /* autorepeat: no re-anchor */
    begin();
    assert(e.anchor_off == 1);
    key(KEY_RIGHT);
    assert(copy() == CLIP_OK && clip_length() == 2);
}

static void test_typing_and_paste_with_selection(void) {
    load(T3, 11, CAP);
    goto_lc(0, 0);
    begin(); key(KEY_RIGHT); key(KEY_RIGHT);
    assert(copy() == CLIP_OK);                 /* "ab" */
    goto_lc(1, 0);
    begin(); key(KEY_END);
    key('X');                                  /* D2: cancel + insert, no replace */
    assert(!e.sel_active && memcmp(model, "abc\ndefX\nghi", 12) == 0);
    begin(); key(KEY_HOME);
    key(KEY_ENTER);                            /* D2 with Enter */
    assert(!e.sel_active && e.line_count == 4);
    begin(); key(KEY_DOWN);
    assert(paste() == CLIP_OK);                /* D3: insert at cursor */
    assert(memcmp(model, "abc\n\ndefX\nab", 12) == 0);
    begin(); key(KEY_LEFT); key(KEY_LEFT);
    key(KEY_BACKSPACE);                        /* D4 with Backspace */
    assert(!e.sel_active);
}

static void test_gap_crossing(void) {
    static const char text[] = "0123456789\nabcdefghij\nKLMNOPQRST\nuvwxyz";
    uint32_t n = sizeof(text) - 1U, a, b;
    load(text, n, CAP);
    /* Put the gap at many places, then select ranges around it. */
    for (a = 0; a < 4; ++a) {
        for (b = 0; b < 4; ++b) {
            goto_lc(1, 5);
            key('#'); key(KEY_BACKSPACE);      /* gap now at offset 16 */
            goto_lc(a, a * 2U);
            begin();
            goto_lc(b, 9 - b);
            if (copy() == CLIP_OK) {
                assert(paste() == CLIP_OK);    /* duplicate, then remove again */
                begin();
                { uint32_t k; for (k = 0; k < clip_length(); ++k) {
                    if (e.cx) key(KEY_LEFT);
                    else { key(KEY_UP); key(KEY_END); }
                } }
                key(KEY_DELETE);
                assert(mlen == n && memcmp(model, text, n) == 0);
            }
        }
    }
}

static void test_capacity(void) {
    static char text[200];
    uint32_t i;
    for (i = 0; i < sizeof(text); ++i) text[i] = i % 20 == 19 ? '\n' : (char)('a' + i % 26);
    /* clipboard of 30 bytes */
    load(text, 100, 130);
    begin(); goto_lc(1, 10);                   /* 0..30 */
    assert(copy() == CLIP_OK && clip_length() == 30);
    /* exactly fits: 100 + 30 = 130 */
    goto_lc(2, 3);
    assert(paste() == CLIP_OK && mlen == 130);
    /* now full: refused with an active selection and a dirty document */
    assert(e.dirty);
    goto_lc(0, 1);
    begin(); key(KEY_DOWN);
    assert(paste() == CLIP_DOCUMENT_FULL);
    assert(e.sel_active);
    /* one byte too many: 101 + 30 = 131 > 130 */
    load(text, 101, 130);
    begin(); key(KEY_RIGHT);
    assert(paste() == CLIP_DOCUMENT_FULL);
    assert(!e.dirty && e.sel_active);
    /* typing cancels the selection; the diagnostic clears on success */
    key('x');
    assert(!e.sel_active && e.diagnostic == EDITOR_DIAG_READY && mlen == 102);
}

static void test_open_survival(void) {
    load(T3, 11, CAP);
    select_all();
    assert(copy() == CLIP_OK && clip_length() == 11);
    begin();
    reload("xyz", 3);                          /* successful Open clears selection */
    assert(!e.sel_active);
    goto_lc(0, 3);
    assert(paste() == CLIP_OK);
    assert(memcmp(model, "xyzabc\ndef\nghi", 14) == 0);
    assert(e.dirty);
}

static void test_view_after_large_edits(void) {
    static char text[CAP];
    uint32_t i, n = 0, before;
    for (i = 0; i < 1400; ++i) {
        uint32_t len = (i * 7U) % 90U, j;
        for (j = 0; j < len; ++j) text[n++] = (char)('A' + (i + j) % 26);
        text[n++] = '\n';
    }
    assert(n < CAP / 2U);
    load(text, n, CAP);
    /* copy lines 100..700 (600 lines) */
    goto_lc(100, 0);
    begin();
    for (i = 0; i < 600; ++i) key(KEY_DOWN);
    assert(copy() == CLIP_OK && clip_lf_count() == 600);
    visible();
    /* paste in the middle of a line far up, view moves by > a screen */
    goto_lc(5, 3);
    before = services;
    assert(paste() == CLIP_OK);
    assert(services - before >= clip_length() / 16U);
    assert(e.cy == 605 && e.cx == 0);
    visible();
    /* cut it again from the end backwards: cursor goes above the view */
    begin();
    for (i = 0; i < 600; ++i) key(KEY_UP);
    key(KEY_HOME); key(KEY_RIGHT); key(KEY_RIGHT); key(KEY_RIGHT);
    assert(cut() == CLIP_OK);
    assert(mlen == n && memcmp(model, text, n) == 0);
    visible();
    /* select all from the top: view jumps to the end */
    goto_lc(0, 0);
    before = services;
    select_all();
    /* first and last line + at most 22 lines back: no walk over the text */
    assert(services - before < 200);
    visible();
    assert(e.rowoff == e.line_count - EDITOR_TEXT_ROWS);
    assert(cut() == CLIP_OK && mlen == 0 && e.line_count == 1 && e.rowoff == 0);
    assert(paste() == CLIP_OK && mlen == n && memcmp(model, text, n) == 0);
    visible();
}

static void test_page(void) {
    static char text[3000];
    uint32_t i, n = 0, line;
    for (i = 0; i < 100; ++i) {
        uint32_t len = i % 5 == 0 ? 2 : 20, j;
        for (j = 0; j < len; ++j) text[n++] = (char)('a' + j);
        text[n++] = '\n';
    }
    load(text, n, CAP);                        /* 101 lines, the last empty */
    goto_lc(1, 10);
    key(KEY_PAGE_DOWN);                        /* line 24: col kept (not clamped by line 5) */
    assert(e.cy == 24 && e.cx == 10);
    assert(e.rowoff == 23);
    visible();
    for (line = 0; line < 6; ++line) { key(KEY_PAGE_DOWN); visible(); }
    assert(e.cy == 100 && e.cx == 0);
    assert(e.rowoff == 101 - EDITOR_TEXT_ROWS);
    assert(editor_key(&e, KEY_PAGE_DOWN) == 0);
    key(KEY_UP); key(KEY_END);
    key(KEY_PAGE_UP); visible();
    assert(e.cy == 76);
    for (line = 0; line < 6; ++line) { key(KEY_PAGE_UP); visible(); }
    assert(e.cy == 0 && e.rowoff == 0);
    assert(editor_key(&e, KEY_PAGE_UP) == 0);
    /* selection extends with paging */
    begin();
    key(KEY_PAGE_DOWN); key(KEY_PAGE_DOWN);
    assert(editor_selection_lf_count(&e) == 46);
    assert(copy() == CLIP_OK);
    /* short document: no scroll */
    load("a\nb\nc", 5, CAP);
    key(KEY_PAGE_DOWN);
    assert(e.cy == 2 && e.rowoff == 0);
    key(KEY_PAGE_UP);
    assert(e.cy == 0);
}

static void test_dirty(void) {
    load(T3, 11, CAP);
    begin(); key(KEY_DOWN);
    copy();
    assert(!e.dirty);
    begin(); assert(editor_select_cancel(&e) == 1); msel = 0; check();
    select_all(); assert(!e.dirty);
    key(KEY_DELETE);                           /* delete all */
    assert(e.dirty && mlen == 0);
    reload(T3, 11);
    begin(); key(KEY_DELETE);                  /* empty: not dirty */
    assert(!e.dirty);
    mclip_valid = 1;
    {   /* empty-copy keeps a populated clipboard */
        uint32_t len = clip_length();
        begin();
        assert(copy() == CLIP_NOTHING_SELECTED && clip_length() == len);
        assert(cut() == CLIP_NOTHING_SELECTED && clip_length() == len);
        assert(editor_select_cancel(&e) == 1); msel = 0; check();
        assert(copy() == CLIP_NOTHING_SELECTED && clip_length() == len);
    }
}

static void test_invalid_insert(void) {
    struct editor saved;
    load(T3, 11, CAP);
    goto_lc(1, 1);
    saved = e;
    text_of(buf2);
    assert(editor_insert_block(&e, "ok\tbad", 6) == -1);    /* TAB is invalid */
    assert(e.line_start == saved.line_start && e.cx == saved.cx &&
           e.line_count == saved.line_count && !e.dirty);
    text_of(buf);
    assert(memcmp(buf, buf2, 11) == 0 && editor_length(&e) == 11);
    assert(editor_check(&e) == 0);
    assert(editor_insert_block(&e, "", 0) == 0);
    check();
}

static void test_maximum(void) {
    static char text[CAP];
    uint32_t i;
    unsigned long before;
    srand(4);
    for (i = 0; i < CAP; ++i) text[i] = rand() % 60 == 0 ? '\n' : (char)(32 + rand() % 95);
    load(text, CAP, CAP);
    select_all();
    before = services;
    assert(copy() == CLIP_OK && clip_length() == CAP);
    assert(services - before >= CAP / 16U - 1U);
    printf("  max: copy 131072 B, %lu RX services\n", services - before);
    /* full: typing and pasting are refused */
    key('x');
    assert(e.diagnostic == EDITOR_DIAG_DOCUMENT_FULL);
    assert(paste() == CLIP_DOCUMENT_FULL);
    select_all();
    before = services;
    assert(cut() == CLIP_OK);
    printf("  max: cut 131072 B, %lu RX services\n", services - before);
    /* the gap already ends at the range end: no gap move for the delete */
    assert(services - before <= CAP / 16U + 4U);
    assert(mlen == 0 && e.line_count == 1 && e.cy == 0 && e.cx == 0 && e.rowoff == 0);
    before = services;
    assert(paste() == CLIP_OK);
    printf("  max: paste 131072 B, %lu RX services\n", services - before);
    assert(services - before >= CAP / 16U);
    text_of(buf);
    assert(memcmp(buf, text, CAP) == 0);
    assert(e.cy == e.line_count - 1U);
    visible();
    /* paste into the middle of a fully moved gap: cut half, paste at start */
    goto_lc(0, 0);
    begin();
    for (i = 0; i < 1000; ++i) key(KEY_DOWN);
    assert(cut() == CLIP_OK);
    goto_lc(e.line_count - 1U, 0);
    assert(paste() == CLIP_OK);
    assert(mlen == CAP);
}

static void test_service_failure(void) {
    /* An RX failure during a copy is fatal (-1); the document is unchanged,
     * the clipboard is emptied (never stale metadata over new bytes). */
    static char t100[100];
    uint32_t k;
    for (k = 0; k < sizeof(t100); ++k) t100[k] = k % 30 == 29 ? '\n' : 'm';
    load(t100, 100, CAP);
    select_all();
    assert(copy() == CLIP_OK);
    goto_lc(0, 0);
    begin(); goto_lc(3, 10);
    fail_service_after = 0;
    assert(clip_copy(&e) == CLIP_ERROR);
    fail_service_after = -1;
    assert(clip_length() == 0);
    mclip_valid = 0; mclip_len = 0;
    check();
    /* failure during a paste copy loop: logical text unchanged */
    {
        static char big[1000];
        uint32_t i;
        for (i = 0; i < sizeof(big); ++i) big[i] = (char)('a' + i % 26);
        fail_service_after = 3;
        assert(editor_insert_block(&e, big, sizeof(big)) == -1);
        fail_service_after = -1;
        text_of(buf);
        assert(editor_length(&e) == 100 && memcmp(buf, t100, 100) == 0);
    }
    check();
}

/* ---- randomised sequences against the model ---- */

static void random_text(char *t, uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; ++i) t[i] = rand() % 6 == 0 ? '\n' : (char)('a' + rand() % 26);
}

static void test_random(unsigned seeds, unsigned steps) {
    static const int keys[] = { KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END,
        KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_BACKSPACE, KEY_DELETE, KEY_ENTER, 'q', 'z' };
    unsigned seed, step;
    static char t[400];
    for (seed = 1; seed <= seeds; ++seed) {
        uint32_t cap = 40 + seed % 300, n;
        srand(seed);
        n = (uint32_t)rand() % (cap + 1U);
        random_text(t, n);
        load(t, n, cap);
        for (step = 0; step < steps; ++step) {
            int op = rand() % 20;
            if (op < 9) key(keys[rand() % (int)(sizeof(keys) / sizeof(keys[0]))]);
            else if (op < 11) begin();
            else if (op == 11) { int r = editor_select_cancel(&e); assert(r == msel); msel = 0; check(); }
            else if (op == 12) { if (rand() % 4 == 0) select_all(); }
            else if (op == 13) copy();
            else if (op == 14) cut();
            else if (op < 17) paste();
            else if (op == 17 && rand() % 10 == 0) {
                uint32_t m = (uint32_t)rand() % (cap + 1U);
                random_text(t, m);
                reload(t, m);
            } else key('a' + rand() % 26);
        }
    }
}

int main(void) {
    test_empty();
    test_forward_backward();
    test_repeated_begin();
    test_typing_and_paste_with_selection();
    test_gap_crossing();
    test_capacity();
    test_open_survival();
    test_view_after_large_edits();
    test_page();
    test_dirty();
    test_invalid_insert();
    test_maximum();
    test_service_failure();
    test_random(400, 600);
    printf("test-block: OK (%lu model checks)\n", checks);
    return 0;
}
