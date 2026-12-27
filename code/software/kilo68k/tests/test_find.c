/* Stage 5B EDIT-FIND/REPLACE core: KMP search, counting and Replace All
 * (find.c) and the editor primitives (editor_splice, editor_goto_offset,
 * the match highlight, the view snapshot) against a naive reference model
 * on plain strings. Host only; terminal stand-ins count RX services. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "editor.h"
#include "find.h"
#include "clip.h"
#include "terminal.h"

/* ---- terminal stand-ins ---- */
static unsigned long services;
static uint32_t last_service_steps, max_service_gap;
/* Stage 5D-R1: elementary work between services, counted independently */
static uint32_t last_service_work, max_work_gap;
static long cancel_after = -1;               /* services until a cancel request */
static int cancel_flag;
static char out[8192];
static unsigned int out_len;

int terminal_service_rx(void) {
    uint32_t gap = find_steps - last_service_steps;
    if (gap > max_service_gap) max_service_gap = gap;
    last_service_steps = find_steps;
    gap = find_work - last_service_work;
    if (gap > max_work_gap) max_work_gap = gap;
    last_service_work = find_work;
    ++services;
    if (cancel_after >= 0 && cancel_after-- == 0) cancel_flag = 1;
    return 0;
}
int terminal_op_cancelled(void) { return cancel_flag; }
int terminal_write(const char *data, unsigned int count) {
    assert(out_len + count <= sizeof(out));
    memcpy(out + out_len, data, count);
    out_len += count;
    return 0;
}

#define CAP EDITOR_CAPACITY
static char storage[CAP];
static struct editor e;
static char buf[CAP + 1];
static unsigned long checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)

static void text_of(char *dst) {
    assert(editor_copy_range(&e, 0, editor_length(&e), dst) == 0);
}
static uint32_t cur(void) { return e.line_start + e.cx; }

/* Load text and leave the gap at logical offset g (text unchanged). */
static void load_gap(const char *text, uint32_t length, uint32_t capacity, uint32_t g) {
    assert(editor_init(&e, storage, capacity) == 0);
    assert(editor_load(&e, text, length) == 0);
    if (length < capacity) {
        assert(editor_goto_offset(&e, g) >= 0);
        assert(editor_key(&e, 'x') == 1);
        assert(editor_key(&e, KEY_BACKSPACE) == 1);
        assert(e.gap_start == g);
        editor_mark_clean(&e);
    }
    assert(editor_check(&e) == 0);
}

/* ---- naive reference (the oracle) ---- */
static int fold_c(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int match_at(const char *t, uint32_t s, const char *p, uint32_t m, int fold) {
    uint32_t i;
    for (i = 0; i < m; ++i) {
        int a = (unsigned char)t[s + i], b = (unsigned char)p[i];
        if (fold ? fold_c(a) != fold_c(b) : a != b) return 0;
    }
    return 1;
}
/* -1 none, else start; *w = from the wrap pass */
static long naive_search(const char *t, uint32_t lo, uint32_t hi, uint32_t from,
                         const char *p, uint32_t m, int fold, int back, int wrap, int *w) {
    long s;
    *w = 0;
    if (hi - lo < m) return -1;
    if (!back) {
        for (s = from; s + (long)m <= (long)hi; ++s) if (match_at(t, (uint32_t)s, p, m, fold)) return s;
        if (!wrap) return -1;
        for (s = lo; s < (long)from && s + (long)m <= (long)hi; ++s)
            if (match_at(t, (uint32_t)s, p, m, fold)) { *w = 1; return s; }
    } else {
        for (s = (long)from - 1; s >= (long)lo; --s)
            if (s + (long)m <= (long)hi && match_at(t, (uint32_t)s, p, m, fold)) return s;
        if (!wrap) return -1;
        for (s = (long)hi - (long)m; s >= (long)from; --s)
            if (match_at(t, (uint32_t)s, p, m, fold)) { *w = 1; return s; }
    }
    return -1;
}
/* Replace All on a string; returns matches, changes; tracks the cursor. */
static uint32_t naive_replace(char *t, uint32_t *len, uint32_t lo, uint32_t hi,
                              const char *p, uint32_t m, int fold, const char *r,
                              uint32_t rn, uint32_t *changes, uint32_t *cursor, int apply) {
    uint32_t s = lo, k = 0;
    *changes = 0;
    while (s + m <= hi) {
        if (!match_at(t, s, p, m, fold)) { ++s; continue; }
        ++k;
        if (rn == m && !memcmp(t + s, r, m)) { s += m; continue; }
        ++*changes;
        if (apply) {
            memmove(t + s + rn, t + s + m, *len - s - m);
            memcpy(t + s, r, rn);
            *len = *len - m + rn;
            if (*cursor >= s + m) *cursor = *cursor - m + rn;
            else if (*cursor > s) *cursor = s;
            hi = hi - m + rn;
            s += rn;
        } else s += m;
    }
    return k;
}
static uint32_t line_of(const char *t, uint32_t off) {
    uint32_t i, n = 0;
    for (i = 0; i < off; ++i) if (t[i] == '\n') ++n;
    return n;
}

static uint32_t rnd(uint32_t n) { return n ? (uint32_t)rand() % n : 0; }
static void rnd_text(char *t, uint32_t n, const char *alpha) {
    uint32_t i, a = (uint32_t)strlen(alpha);
    for (i = 0; i < n; ++i) t[i] = alpha[rnd(a)];
}

/* ---- 1. randomised search, count and Replace All against the oracle ---- */
static void random_suite(void) {
    static char t[400], model[1200];
    unsigned int it;
    for (it = 0; it < 30000U; ++it) {
        uint32_t len = rnd(it % 10U == 0 ? 2U : 300U), m = 1U + rnd(it % 50U == 0 ? 64U : 5U);
        uint32_t lo, hi, from, at = 0, k, ch, nk, nch, cursor, mlen, rn, cap, need, done;
        char p[64], r[64];
        int fold = (int)rnd(2), back = (int)rnd(2), wrap = (int)rnd(2), wrapped, res, w;
        long expect;
        struct find_pattern fp;
        rnd_text(t, len, it % 3U ? "aAb\n" : "ab");
        rnd_text(p, m, it % 3U ? "aAb" : "ab");
        if (m <= len && rnd(3) == 0) memcpy(p, t + rnd(len - m + 1U), m), p[0] = p[0] == '\n' ? 'a' : p[0];
        {
            uint32_t i;
            for (i = 0; i < m; ++i) if (p[i] == '\n') p[i] = 'b';
        }
        load_gap(t, len, CAP, rnd(len + 1U));
        assert(find_prepare(&fp, p, m, fold) == 0);
        lo = rnd(len + 1U);
        hi = lo + rnd(len - lo + 1U);
        if (rnd(4) == 0) { lo = 0; hi = len; }
        from = lo + rnd(hi - lo + 1U);
        res = find_search(&e, &fp, lo, hi, from, back, wrap, 1, &at, &wrapped);
        expect = naive_search(t, lo, hi, from, p, m, fold, back, wrap, &w);
        CHECK(res == (expect >= 0 ? FIND_FOUND : FIND_NONE));
        if (expect >= 0) CHECK(at == (uint32_t)expect && wrapped == w);
        /* count + Replace All */
        rn = rnd(it % 5U == 0 ? 1U : 6U);
        rnd_text(r, rn, "aAbx");
        if (rnd(4) == 0 && rn <= m) { memcpy(r, p, m); rn = m; }   /* identical cases */
        memcpy(model, t, len);
        mlen = len;
        cursor = rnd(len + 1U);
        assert(editor_goto_offset(&e, cursor) >= 0);
        nk = naive_replace(model, &mlen, lo, hi, p, m, fold, r, rn, &nch, &cursor, 0);
        res = find_count(&e, &fp, lo, hi, r, rn, &k, &ch);
        CHECK(res == (nk ? FIND_FOUND : FIND_NONE) && k == nk && ch == nch);
        cap = len + rnd(30);
        if (cap > CAP) cap = CAP;
        if (cap == 0) cap = 1;
        {
            uint32_t saved_cursor = cur(), edits, i;
            int dirty = (int)rnd(2);
            load_gap(t, len, cap < len ? len : cap, len < cap ? rnd(len + 1U) : len);
            assert(editor_goto_offset(&e, saved_cursor) >= 0);
            if (dirty) e.dirty = 1;
            edits = e.edits;
            res = find_fits(len, e.capacity, ch, m, rn, &need);
            if (res != 1) {
                CHECK(res == 0 && need > 0 && len + ch * (rn - m) == e.capacity + need);
                CHECK(find_replace_all(&e, &fp, lo, hi, r, rn, k, ch, &done) == FIND_ERROR);
                text_of(buf);
                CHECK(!memcmp(buf, t, len) && editor_length(&e) == len && e.edits == edits);
                continue;
            }
            cursor = saved_cursor;
            memcpy(model, t, len);
            mlen = len;
            naive_replace(model, &mlen, lo, hi, p, m, fold, r, rn, &nch, &cursor, 1);
            res = find_replace_all(&e, &fp, lo, hi, r, rn, k, ch, &done);
            CHECK(res == (ch ? 1 : 0) && done == ch);
            CHECK(editor_check(&e) == 0 && editor_length(&e) == mlen);
            text_of(buf);
            CHECK(!memcmp(buf, model, mlen));
            CHECK(cur() == cursor && e.cy == line_of(model, cursor));
            CHECK(e.dirty == (dirty || ch));
            CHECK(e.edits == edits + ch && !e.match_active);
            for (i = 0; i < mlen; ++i) assert(buf[i] != 0);
        }
    }
}

/* ---- 2. every gap position under a match, both directions ---- */
static void gap_suite(void) {
    static const char text[] = "xxABCDEFxxabcdefxx";
    uint32_t len = (uint32_t)strlen(text), g, at = 0;
    int w;
    struct find_pattern fp;
    assert(find_prepare(&fp, "abcdef", 6, 1) == 0);
    for (g = 0; g <= len; ++g) {
        load_gap(text, len, 64, g);
        CHECK(find_search(&e, &fp, 0, len, 0, 0, 0, 0, &at, &w) == FIND_FOUND && at == 2);
        CHECK(find_search(&e, &fp, 0, len, 3, 0, 0, 0, &at, &w) == FIND_FOUND && at == 10);
        CHECK(find_search(&e, &fp, 0, len, len, 1, 0, 0, &at, &w) == FIND_FOUND && at == 10);
        CHECK(find_search(&e, &fp, 0, len, 10, 1, 0, 0, &at, &w) == FIND_FOUND && at == 2);
        CHECK(find_search(&e, &fp, 0, len, 11, 0, 1, 0, &at, &w) == FIND_FOUND && at == 2 && w);
        CHECK(find_search(&e, &fp, 0, len, 2, 1, 1, 0, &at, &w) == FIND_FOUND && at == 10 && w);
        /* block-scope boundaries: a match touching the end is inside */
        CHECK(find_search(&e, &fp, 10, 16, 10, 0, 0, 0, &at, &w) == FIND_FOUND && at == 10);
        CHECK(find_search(&e, &fp, 10, 15, 10, 0, 1, 0, &at, &w) == FIND_NONE);
        CHECK(find_search(&e, &fp, 11, 16, 11, 1, 1, 0, &at, &w) == FIND_NONE);
    }
}

/* ---- 3. edge cases: empty document, long pattern, offsets 0 and end ---- */
static void edge_suite(void) {
    struct find_pattern fp;
    uint32_t at = 0, k, ch, need, done;
    int w;
    char p64[65];
    memset(p64, 'q', 64);
    CHECK(find_prepare(&fp, "", 0, 0) == -1);
    CHECK(find_prepare(&fp, p64, 65, 0) == -1);
    CHECK(find_prepare(&fp, "a\nb", 3, 0) == -1);
    CHECK(find_prepare(&fp, "a\tb", 3, 0) == -1);
    CHECK(find_prepare(&fp, p64, 64, 0) == 0);
    load_gap("", 0, 16, 0);
    CHECK(find_search(&e, &fp, 0, 0, 0, 0, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_search(&e, &fp, 0, 0, 0, 1, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_count(&e, &fp, 0, 0, "x", 1, &k, &ch) == FIND_NONE && !k && !ch);
    load_gap("qqq", 3, 16, 1);               /* pattern longer than the text */
    CHECK(find_search(&e, &fp, 0, 3, 3, 0, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_search(&e, &fp, 0, 3, 0, 1, 1, 1, &at, &w) == FIND_NONE);
    assert(find_prepare(&fp, "ab", 2, 0) == 0);
    load_gap("abxxab", 6, 16, 3);
    CHECK(find_search(&e, &fp, 0, 6, 0, 0, 0, 0, &at, &w) == FIND_FOUND && at == 0);
    CHECK(find_search(&e, &fp, 0, 6, 6, 1, 0, 0, &at, &w) == FIND_FOUND && at == 4);
    CHECK(find_search(&e, &fp, 0, 6, 6, 0, 1, 0, &at, &w) == FIND_FOUND && at == 0 && w);
    CHECK(find_search(&e, &fp, 0, 6, 0, 1, 1, 0, &at, &w) == FIND_FOUND && at == 4 && w);
    CHECK(find_search(&e, &fp, 0, 6, 0, 1, 0, 0, &at, &w) == FIND_NONE);
    CHECK(find_search(&e, &fp, 0, 6, 7, 0, 0, 0, &at, &w) == FIND_ERROR);
    CHECK(find_search(&e, &fp, 2, 1, 2, 0, 0, 0, &at, &w) == FIND_ERROR);
    CHECK(find_search(&e, &fp, 0, 7, 0, 0, 0, 0, &at, &w) == FIND_ERROR);
    /* overlapping visits for Find, non-overlapping for counting */
    assert(find_prepare(&fp, "aa", 2, 0) == 0);
    load_gap("aaaa", 4, 16, 2);
    CHECK(find_search(&e, &fp, 0, 4, 1, 0, 0, 0, &at, &w) == FIND_FOUND && at == 1);
    CHECK(find_search(&e, &fp, 0, 4, 2, 0, 0, 0, &at, &w) == FIND_FOUND && at == 2);
    CHECK(find_count(&e, &fp, 0, 4, "a", 1, &k, &ch) == FIND_FOUND && k == 2 && ch == 2);
    /* the replacement contains the pattern: terminates, no rescans */
    CHECK(find_fits(4, 16, 2, 2, 3, &need) == 1);
    CHECK(find_replace_all(&e, &fp, 0, 4, "aaa", 3, 2, 2, &done) == 1 && done == 2);
    text_of(buf);
    CHECK(editor_length(&e) == 6 && !memcmp(buf, "aaaaaa", 6));
    /* invalid fits arguments */
    CHECK(find_fits(5, 4, 1, 1, 2, &need) == -1 && find_fits(1, 4, 1, 0, 2, &need) == -1);
    CHECK(find_fits(1, 4, 1, 1, 65, &need) == -1);
}

/* ---- 4. linear worst case and the RX service cadence ---- */
static void linear_suite(void) {
    static char t[CAP];
    struct find_pattern fp;
    char p[64];
    uint32_t at = 0, before, k, ch;
    int w;
    memset(t, 'a', CAP);
    memset(p, 'a', 64);
    p[63] = 'b';
    load_gap(t, CAP, CAP, 0);
    assert(find_prepare(&fp, p, 64, 0) == 0);
    max_service_gap = 0;
    before = find_steps;
    CHECK(find_search(&e, &fp, 0, CAP, 0, 0, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_steps - before <= 2U * CAP + 64U);
    printf("  forward a^n vs a^63 b: %lu steps for %lu bytes\n",
           (unsigned long)(find_steps - before), (unsigned long)CAP);
    p[63] = 'a'; p[0] = 'b';
    assert(find_prepare(&fp, p, 64, 0) == 0);
    before = find_steps;
    CHECK(find_search(&e, &fp, 0, CAP, CAP, 1, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_steps - before <= 2U * CAP + 64U);
    /* (ab)^n with abababac, both directions, folded */
    {
        uint32_t i;
        for (i = 0; i < CAP; ++i) t[i] = i & 1U ? 'B' : 'a';
    }
    load_gap(t, CAP, CAP, 0);
    assert(find_prepare(&fp, "abababac", 8, 1) == 0);
    before = find_steps;
    CHECK(find_search(&e, &fp, 0, CAP, 0, 0, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_search(&e, &fp, 0, CAP, CAP, 1, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_count(&e, &fp, 0, CAP, "x", 1, &k, &ch) == FIND_NONE);
    CHECK(find_steps - before <= 3U * (2U * CAP + 64U));
    /* the fast path alone: no first byte anywhere, both directions */
    memset(t, 'x', CAP);
    load_gap(t, CAP, CAP, CAP / 3U);
    assert(find_prepare(&fp, "a", 1, 1) == 0);
    before = find_steps;
    CHECK(find_search(&e, &fp, 0, CAP, CAP / 2U, 0, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_search(&e, &fp, 0, CAP, CAP / 2U, 1, 1, 1, &at, &w) == FIND_NONE);
    CHECK(find_steps - before == 2U * CAP);
    CHECK(max_service_gap <= FIND_SERVICE_STEPS);
    printf("  max search steps between RX services: %lu (limit %u)\n",
           (unsigned long)max_service_gap, FIND_SERVICE_STEPS);
}

/* ---- 5. cancellation ---- */
static void cancel_suite(void) {
    static char t[20000];
    struct find_pattern fp;
    uint32_t at = 0, k, ch, done;
    int w;
    memset(t, 'a', sizeof(t));
    load_gap(t, sizeof(t), CAP, 5000);
    assert(find_prepare(&fp, "ab", 2, 0) == 0);
    cancel_flag = 0; cancel_after = 10;
    CHECK(find_search(&e, &fp, 0, sizeof(t), 0, 0, 1, 1, &at, &w) == FIND_CANCELLED);
    cancel_flag = 0; cancel_after = 10;
    CHECK(find_search(&e, &fp, 0, sizeof(t), 7000, 1, 1, 1, &at, &w) == FIND_CANCELLED);
    cancel_flag = 0; cancel_after = 10;
    CHECK(find_count(&e, &fp, 0, sizeof(t), "x", 1, &k, &ch) == FIND_CANCELLED);
    cancel_flag = 0; cancel_after = 0;       /* not cancellable: completes */
    CHECK(find_search(&e, &fp, 0, sizeof(t), 0, 0, 1, 0, &at, &w) == FIND_NONE);
    cancel_flag = 0; cancel_after = -1;
    t[100] = 'b'; t[15000] = 'b';
    load_gap(t, sizeof(t), CAP, 5000);
    CHECK(find_count(&e, &fp, 0, sizeof(t), "xyz", 3, &k, &ch) == FIND_FOUND && k == 2 && ch == 2);
    cancel_flag = 1;                         /* a request does not stop the mutation */
    CHECK(find_replace_all(&e, &fp, 0, sizeof(t), "xyz", 3, k, ch, &done) == 1 && done == 2);
    cancel_flag = 0;
    CHECK(editor_check(&e) == 0 && editor_length(&e) == sizeof(t) + 2U);
}

/* ---- 6. high-count workloads and the exact capacity boundary (B-R2) ---- */
static void capacity_suite(void) {
    static char t[CAP + 1];
    struct find_pattern fp;
    uint32_t k, ch, need, done, i, edits;
    /* shrink: 65536 x "ab" -> "x" */
    for (i = 0; i < CAP; ++i) t[i] = i & 1U ? 'b' : 'a';
    load_gap(t, CAP, CAP, CAP / 2U);
    assert(find_prepare(&fp, "ab", 2, 0) == 0);
    CHECK(find_count(&e, &fp, 0, CAP, "x", 1, &k, &ch) == FIND_FOUND && k == 65536U && ch == k);
    CHECK(find_fits(CAP, CAP, ch, 2, 1, &need) == 1);
    CHECK(find_replace_all(&e, &fp, 0, CAP, "x", 1, k, ch, &done) == 1 && done == 65536U);
    text_of(buf);
    for (i = 0; i < 65536U; ++i) assert(buf[i] == 'x');
    CHECK(editor_length(&e) == 65536U && editor_check(&e) == 0);
    /* empty replacement: 131072 x "a" -> "" */
    memset(t, 'a', CAP);
    load_gap(t, CAP, CAP, 0);
    assert(find_prepare(&fp, "a", 1, 0) == 0);
    CHECK(find_count(&e, &fp, 0, CAP, "", 0, &k, &ch) == FIND_FOUND && k == CAP && ch == CAP);
    CHECK(find_replace_all(&e, &fp, 0, CAP, "", 0, k, ch, &done) == 1 && done == CAP);
    CHECK(editor_length(&e) == 0 && editor_check(&e) == 0 && e.line_count == 1);
    /* growth to exactly the capacity: 65536 x "a" -> "aa" = 131072 B */
    load_gap(t, 65536U, CAP, 65536U);
    CHECK(find_count(&e, &fp, 0, 65536U, "aa", 2, &k, &ch) == FIND_FOUND && ch == 65536U);
    CHECK(find_fits(65536U, CAP, ch, 1, 2, &need) == 1);
    CHECK(find_replace_all(&e, &fp, 0, 65536U, "aa", 2, k, ch, &done) == 1);
    CHECK(editor_length(&e) == CAP && editor_check(&e) == 0);
    text_of(buf);
    CHECK(!memcmp(buf, t, CAP));
    /* one byte too many: 65536 x "a" + "b" -> 131073 B, refused unchanged */
    t[65536] = 'b';
    load_gap(t, 65537U, CAP, 30000U);
    assert(editor_goto_offset(&e, 777U) == 1);
    edits = e.edits;
    CHECK(find_count(&e, &fp, 0, 65537U, "aa", 2, &k, &ch) == FIND_FOUND && ch == 65536U);
    CHECK(find_fits(65537U, CAP, ch, 1, 2, &need) == 0 && need == 1U);
    CHECK(find_replace_all(&e, &fp, 0, 65537U, "aa", 2, k, ch, &done) == FIND_ERROR && !done);
    text_of(buf);
    CHECK(editor_length(&e) == 65537U && !memcmp(buf, t, 65537U) && e.edits == edits);
    CHECK(cur() == 777U && !e.dirty && e.diagnostic == EDITOR_DIAG_READY);
    t[65536] = 'a';
}

/* ---- 7. identical replacements, dirty state, clipboard, document state ---- */
static void identity_suite(void) {
    static const char text[] = "abc ABC Abc\nabc";
    struct editor_doc_state doc = { "/T.TXT", EDITOR_ORIGIN_OPENED, 0 };
    struct find_pattern fp;
    uint32_t k, ch, done, edits, clip_len;
    char clip_copy_buf[16];
    load_gap(text, 15, 64, 5);
    editor_set_doc_state(&e, &doc);
    /* put something into the clipboard first */
    assert(editor_goto_offset(&e, 0) >= 0 && editor_select_begin(&e) == 1);
    assert(editor_key(&e, KEY_RIGHT) == 1 && editor_key(&e, KEY_RIGHT) == 1);
    assert(clip_copy(&e) == CLIP_OK);
    clip_len = clip_length();
    memcpy(clip_copy_buf, clip_data(), clip_len);
    /* case-sensitive identical: nothing changes, a clean document stays clean */
    assert(find_prepare(&fp, "abc", 3, 0) == 0);
    edits = e.edits;
    CHECK(find_count(&e, &fp, 0, 15, "abc", 3, &k, &ch) == FIND_FOUND && k == 2 && ch == 0);
    CHECK(find_replace_all(&e, &fp, 0, 15, "abc", 3, k, ch, &done) == 0 && done == 0);
    CHECK(!e.dirty && e.edits == edits);
    /* folded: only the literally different matches change */
    assert(find_prepare(&fp, "ABC", 3, 1) == 0);
    CHECK(find_count(&e, &fp, 0, 15, "abc", 3, &k, &ch) == FIND_FOUND && k == 4 && ch == 2);
    CHECK(find_replace_all(&e, &fp, 0, 15, "abc", 3, k, ch, &done) == 1 && done == 2);
    text_of(buf);
    CHECK(!memcmp(buf, "abc abc abc\nabc", 15) && e.dirty && e.edits == edits + 2U);
    CHECK(e.doc == &doc && doc.origin == EDITOR_ORIGIN_OPENED && !strcmp(doc.name, "/T.TXT"));
    CHECK(clip_length() == clip_len && !memcmp(clip_data(), clip_copy_buf, clip_len));
    /* a previously dirty document stays dirty after an identical-only pass */
    assert(find_prepare(&fp, "abc", 3, 0) == 0);
    CHECK(find_count(&e, &fp, 0, 15, "abc", 3, &k, &ch) == FIND_FOUND && ch == 0);
    CHECK(find_replace_all(&e, &fp, 0, 15, "abc", 3, k, ch, &done) == 0 && e.dirty);
}

/* ---- 8. editor_splice, cursor and view bookkeeping ---- */
static void splice_suite(void) {
    static char t[4000];
    uint32_t i, edits;
    /* 200 lines "line NNN text" so the view scrolls */
    t[0] = 0;
    for (i = 0; i < 200U; ++i) sprintf(t + strlen(t), "l%03u abc def\n", i);
    load_gap(t, (uint32_t)strlen(t), CAP, 0);
    /* cursor far down: scroll the view, then splice above the view top */
    assert(editor_goto_offset(&e, 150U * 13U + 5U) == 1);
    CHECK(e.rowoff > 0 && editor_check(&e) == 0);
    CHECK(editor_splice(&e, 13U + 5U, 3, "ABCDEFG", 7, 0) == 1);   /* line 1, above the view */
    CHECK(editor_check(&e) == 0 && cur() == 150U * 13U + 5U + 4U && e.cy == 150U);
    CHECK(editor_splice(&e, cur() + 4U, 3, "", 0, 0) == 1);          /* same line, after cursor */
    CHECK(editor_check(&e) == 0 && e.cx == 5U);
    CHECK(editor_splice(&e, cur() - 5U, 3, "Z", 1, 0) == 1);         /* before the cursor */
    CHECK(editor_check(&e) == 0 && e.cx == 3U);
    CHECK(editor_splice(&e, cur() - 1U, 3, "QQQQ", 4, 0) == 1);      /* cursor inside */
    CHECK(editor_check(&e) == 0 && e.cx == 2U);
    CHECK(editor_splice(&e, cur(), 1, "rr", 2, 1) == 1);             /* cursor after */
    CHECK(editor_check(&e) == 0 && e.cx == 4U);
    CHECK(editor_splice(&e, 199U * 13U, 2, "x", 1, 1) == -1);        /* cursor_after off line */
    CHECK(editor_splice(&e, 12U, 2, "x", 1, 0) == -1);               /* range with '\n' */
    CHECK(editor_splice(&e, 0, 1, "\n", 1, 0) == -1);                /* replacement '\n' */
    edits = e.edits;
    CHECK(editor_splice(&e, 0, 4, "l000", 4, 0) == 0 && e.edits == edits);
    /* refusal at capacity: only the diagnostic changes */
    load_gap("abc", 3, 4, 1);
    CHECK(editor_splice(&e, 0, 1, "xyz", 3, 0) == EDITOR_INSERT_FULL);
    CHECK(e.diagnostic == EDITOR_DIAG_DOCUMENT_FULL && editor_length(&e) == 3 && !e.dirty);
    CHECK(editor_splice(&e, 0, 1, "xy", 2, 0) == 1 && editor_length(&e) == 4);
    CHECK(e.diagnostic == EDITOR_DIAG_READY && editor_check(&e) == 0);
    /* the nearly-full path: replacement longer than the gap */
    load_gap("abcdefgh", 8, 10, 8);
    CHECK(editor_splice(&e, 2, 4, "123456", 6, 0) == 1);
    text_of(buf);
    CHECK(!memcmp(buf, "ab123456gh", 10) && editor_check(&e) == 0);
    /* no splice while a selection is active */
    load_gap("abcdef", 6, 16, 3);
    assert(editor_select_begin(&e) == 1);
    CHECK(editor_splice(&e, 0, 1, "x", 1, 0) == -1);
}

/* ---- 9. goto_offset against the oracle ---- */
static void goto_suite(void) {
    static char t[3000];
    unsigned int it;
    for (it = 0; it < 3000U; ++it) {
        uint32_t len = rnd(2500), target, i;
        rnd_text(t, len, it % 4U ? "ab\n" : "\n\n\nabcdefghijklmnopqrstuvwxyz0123456789");
        load_gap(t, len, CAP, rnd(len + 1U));
        for (i = 0; i < 4U; ++i) {
            uint32_t ls;
            target = rnd(len + 1U);
            CHECK(editor_goto_offset(&e, target) >= 0 && cur() == target);
            CHECK(editor_check(&e) == 0 && e.cy == line_of(t, target));
            for (ls = target; ls && t[ls - 1U] != '\n'; --ls) {}
            CHECK(e.line_start == ls);
        }
        CHECK(editor_goto_offset(&e, len + 1U) == -1);
    }
}

/* ---- 10. match highlight lifecycle and the view snapshot ---- */
static void match_suite(void) {
    struct editor_mark mk;
    load_gap("hello world\nsecond line\n", 24, 64, 4);
    CHECK(editor_set_match(&e, 6, 5) == 1 && e.match_active && editor_check_state(&e) == 0);
    CHECK(editor_set_match(&e, 20, 5) == -1 && editor_set_match(&e, 3, 0) == -1);
    CHECK(editor_key(&e, KEY_RIGHT) == 1 && e.match_active);          /* core keeps it */
    CHECK(editor_key(&e, 'x') == 1 && !e.match_active);               /* content change */
    CHECK(editor_set_match(&e, 6, 5) == 1);
    CHECK(editor_select_begin(&e) == 1 && !e.match_active);           /* never both */
    CHECK(editor_set_match(&e, 6, 5) == -1);
    assert(editor_select_cancel(&e) == 1);
    CHECK(editor_set_match(&e, 6, 5) == 1 && editor_select_all(&e) == 1 && !e.match_active);
    assert(editor_select_cancel(&e) == 1);
    CHECK(editor_set_match(&e, 6, 5) == 1 && editor_clear_match(&e) == 1 && editor_clear_match(&e) == 0);
    /* snapshot with a selection; restore after moves; refused after an edit */
    assert(editor_goto_offset(&e, 2) >= 0 && editor_select_begin(&e) == 1);
    assert(editor_key(&e, KEY_DOWN) == 1);
    editor_mark_save(&e, &mk);
    assert(editor_select_cancel(&e) == 1);
    assert(editor_goto_offset(&e, 20) >= 0 && editor_set_match(&e, 20, 2) == 1);
    CHECK(editor_mark_restore(&e, &mk) == 0);
    CHECK(e.sel_active && e.anchor_off == 2 && e.cy == 1 && !e.match_active && editor_check(&e) == 0);
    assert(editor_select_cancel(&e) == 1 && editor_key(&e, 'q') == 1);
    CHECK(editor_mark_restore(&e, &mk) == -1);
    CHECK(editor_load(&e, "abc", 3) == 0 && !e.match_active);
}

/* ---- 11. rendering: the match uses the selection highlight; partial
 * frames moving the match are equivalent to full frames ---- */
struct vt { char ch[25][80]; unsigned char rv[25][80]; unsigned int row, col; int rev; };
static void vt_apply(struct vt *v, const char *s, unsigned int n) {
    unsigned int i = 0;
    while (i < n) {
        if (s[i] == 27) {
            char seq[24];
            unsigned int u = 0, r, c;
            i += 2;
            while (i < n && !(s[i] >= 0x40 && s[i] <= 0x7e)) seq[u++] = s[i++];
            seq[u++] = s[i++];
            seq[u] = 0;
            if (!strcmp(seq, "2K")) { memset(v->ch[v->row - 1], ' ', 80); memset(v->rv[v->row - 1], 0, 80); }
            else if (!strcmp(seq, "0m")) v->rev = 0;
            else if (!strcmp(seq, "7m")) v->rev = 1;
            else if (sscanf(seq, "%u;%uH", &r, &c) == 2) { v->row = r; v->col = c; }
            continue;
        }
        if (v->col <= 80) { v->ch[v->row - 1][v->col - 1] = s[i]; v->rv[v->row - 1][v->col - 1] = (unsigned char)v->rev; }
        ++v->col;
        ++i;
    }
}
static void render_into(struct vt *v) {
    out_len = 0;
    assert(editor_render(&e) == 0);
    vt_apply(v, out, out_len);
}
static void render_suite(void) {
    static char t[4000];
    struct vt a, b;
    unsigned int i;
    unsigned long partial = 0;
    t[0] = 0;
    for (i = 0; i < 60U; ++i) sprintf(t + strlen(t), "row %02u foo bar baz foo\n", i);
    load_gap(t, (uint32_t)strlen(t), CAP, 0);
    memset(&a, 0, sizeof(a));
    editor_render_invalidate();
    render_into(&a);
    for (i = 0; i < 200U; ++i) {
        uint32_t off = rnd(editor_length(&e) - 3U), len = 1U + rnd(3);
        char c;
        assert(editor_read(&e, off, &c, 1) == 1);
        editor_clear_match(&e);
        assert(editor_goto_offset(&e, off) >= 0);
        if (rnd(4)) {
            uint32_t j, ok = 1;
            for (j = 0; j < len; ++j) { assert(editor_read(&e, off + j, &c, 1) == 1); if (c == '\n') ok = 0; }
            if (ok) assert(editor_set_match(&e, off, len) == 1);
        }
        render_into(&a);
        {
            unsigned int moved = out_len;
            memset(&b, 0, sizeof(b));
            editor_render_invalidate();
            render_into(&b);
            if (moved < out_len) ++partial;
        }
        CHECK(!memcmp(a.ch, b.ch, sizeof(a.ch)) && !memcmp(a.rv, b.rv, sizeof(a.rv)));
        CHECK(a.row == b.row && a.col == b.col);
    }
    printf("  render: 200 match moves, %lu partial frames, all equal to full frames\n", partial);
    /* a match is drawn exactly like the same range selected (rows 1-23) */
    load_gap(t, (uint32_t)strlen(t), CAP, 0);
    assert(editor_goto_offset(&e, 4) >= 0);
    assert(editor_set_match(&e, 4, 2) == 1);
    memset(&a, 0, sizeof(a)); editor_render_invalidate(); render_into(&a);
    CHECK(!strncmp(&a.ch[23][0], "Row 1/61", 8) && strstr(a.ch[23], "| MATCH") != NULL);
    editor_clear_match(&e);
    assert(editor_select_begin(&e) == 1);
    assert(editor_key(&e, KEY_RIGHT) == 1 && editor_key(&e, KEY_RIGHT) == 1);
    memset(&b, 0, sizeof(b)); editor_render_invalidate(); render_into(&b);
    CHECK(!memcmp(a.ch, b.ch, 23 * 80) && !memcmp(a.rv, b.rv, 23 * 80));
}

/* ---- 12. Stage 5D-R1: dense single-byte counting (RX accounting defect) ---- */
static void reset_gaps(void) {
    last_service_steps = find_steps;
    last_service_work = find_work;
    max_service_gap = max_work_gap = 0;
}
static void dense_bounds(const char *what, unsigned long services_before, uint32_t matches) {
    unsigned long n = services - services_before;
    /* the work after the last service of the call counts as well */
    if (find_work - last_service_work > max_work_gap) max_work_gap = find_work - last_service_work;
    printf("  dense %-34s %6lu services for %6lu matches, max work %u (bound %u)\n", what, n,
           (unsigned long)matches, (unsigned)max_work_gap, 3U * FIND_SERVICE_STEPS);
    CHECK(max_work_gap <= 3U * FIND_SERVICE_STEPS);
    CHECK(max_service_gap <= FIND_SERVICE_STEPS);
    CHECK(n >= matches / FIND_SERVICE_STEPS);
}
static void dense_suite(void) {
    static char t[CAP + 1], before[CAP];
    struct find_pattern fp;
    struct editor_mark mk;
    struct editor_doc_state doc = { "/DENSE.TXT", EDITOR_ORIGIN_OPENED, 0 };
    uint32_t k, ch, need, done, i, edits, clip_len;
    unsigned long s0;
    char clipb[8];
    memset(t, 'a', CAP);
    assert(find_prepare(&fp, "a", 1, 0) == 0);
    /* 131072 consecutive single-byte matches: growing replacement (refused by
     * capacity), empty replacement (then executed), identical replacement */
    load_gap(t, CAP, CAP, CAP / 2U);
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, CAP, "aa", 2, &k, &ch) == FIND_FOUND && k == CAP && ch == CAP);
    dense_bounds("count a->aa (131072)", s0, k);
    CHECK(find_fits(CAP, CAP, ch, 1, 2, &need) == 0 && need == CAP);
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, CAP, "a", 1, &k, &ch) == FIND_FOUND && k == CAP && ch == 0);
    dense_bounds("count a->a identical (131072)", s0, k);
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, CAP, "", 0, &k, &ch) == FIND_FOUND && k == CAP && ch == CAP);
    dense_bounds("count a->'' (131072)", s0, k);
    reset_gaps();
    CHECK(find_replace_all(&e, &fp, 0, CAP, "", 0, k, ch, &done) == 1 && done == CAP);
    CHECK(max_work_gap <= 3U * FIND_SERVICE_STEPS);
    CHECK(editor_length(&e) == 0 && editor_check(&e) == 0);
    /* case-insensitive, a mixture of identical and changing replacement bytes */
    for (i = 0; i < CAP; ++i) t[i] = i & 1U ? 'A' : 'a';
    load_gap(t, CAP, CAP, 0);
    assert(find_prepare(&fp, "a", 1, 1) == 0);               /* ASCII case-insensitive */
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, CAP, "a", 1, &k, &ch) == FIND_FOUND && k == CAP && ch == CAP / 2U);
    dense_bounds("count folded a->a, half identical", s0, k);
    edits = e.edits;
    reset_gaps();
    CHECK(find_replace_all(&e, &fp, 0, CAP, "a", 1, k, ch, &done) == 1 && done == CAP / 2U);
    CHECK(max_work_gap <= 3U * FIND_SERVICE_STEPS && e.edits == edits + CAP / 2U);
    text_of(buf);
    for (i = 0; i < CAP; ++i) assert(buf[i] == 'a');
    /* cancellation during dense counting keeps everything: text, cursor,
     * selection, view, dirty flag, clipboard and the disk baseline */
    assert(find_prepare(&fp, "a", 1, 0) == 0);
    memset(t, 'a', CAP);
    for (i = 0; i < CAP; i += 100U) t[i] = '\n';
    load_gap(t, CAP, CAP, 40000U);
    editor_set_doc_state(&e, &doc);
    assert(editor_goto_offset(&e, 3001U) == 1 && editor_select_begin(&e) == 1);
    assert(editor_goto_offset(&e, 3005U) == 1 && clip_copy(&e) == CLIP_OK);
    clip_len = clip_length();
    memcpy(clipb, clip_data(), clip_len);
    assert(editor_goto_offset(&e, 90050U) == 1 && editor_select_begin(&e) == 1);
    assert(editor_goto_offset(&e, 70020U) == 1);
    e.dirty = 1;
    editor_mark_save(&e, &mk);
    edits = e.edits;
    memcpy(before, t, CAP);
    cancel_flag = 0; cancel_after = 40; s0 = services;
    CHECK(find_count(&e, &fp, 0, CAP, "aa", 2, &k, &ch) == FIND_CANCELLED);
    cancel_flag = 0; cancel_after = -1;
    CHECK(services - s0 >= 41U && services - s0 <= 42U && k < CAP);   /* stopped at once */
    text_of(buf);
    CHECK(!memcmp(buf, before, CAP) && e.edits == edits && e.dirty == 1);
    CHECK(e.cy == mk.cy && e.cx == mk.cx && e.rowoff == mk.rowoff && e.coloff == mk.coloff &&
          e.top_start == mk.top_start && e.sel_active && e.anchor_off == mk.anchor_off &&
          e.line_start == mk.line_start && editor_check(&e) == 0);
    CHECK(clip_length() == clip_len && !memcmp(clip_data(), clipb, clip_len));
    CHECK(e.doc == &doc && doc.origin == EDITOR_ORIGIN_OPENED && !strcmp(doc.name, "/DENSE.TXT"));
    /* exact capacity acceptance and one byte over (B-R2 fixtures) */
    memset(t, 'a', 65537U);
    load_gap(t, 65536U, CAP, 100U);
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, 65536U, "aa", 2, &k, &ch) == FIND_FOUND && ch == 65536U);
    dense_bounds("count a->aa, exact capacity", s0, k);
    CHECK(find_fits(65536U, CAP, ch, 1, 2, &need) == 1);
    CHECK(find_replace_all(&e, &fp, 0, 65536U, "aa", 2, k, ch, &done) == 1 && editor_length(&e) == CAP);
    t[65536] = 'b';
    load_gap(t, 65537U, CAP, 100U);
    edits = e.edits;
    reset_gaps(); s0 = services;
    CHECK(find_count(&e, &fp, 0, 65537U, "aa", 2, &k, &ch) == FIND_FOUND && ch == 65536U);
    dense_bounds("count a->aa, one byte over", s0, k);
    CHECK(find_fits(65537U, CAP, ch, 1, 2, &need) == 0 && need == 1U);
    CHECK(find_replace_all(&e, &fp, 0, 65537U, "aa", 2, k, ch, &done) == FIND_ERROR);
    text_of(buf);
    CHECK(!memcmp(buf, t, 65537U) && e.edits == edits && editor_length(&e) == 65537U);
}

int main(void) {
    srand(5);
    random_suite();
    printf("random oracle suite done (%lu checks)\n", checks);
    gap_suite();
    edge_suite();
    linear_suite();
    cancel_suite();
    capacity_suite();
    identity_suite();
    splice_suite();
    goto_suite();
    match_suite();
    render_suite();
    dense_suite();
    printf("test_find: %lu checks passed, %lu RX services\n", checks, services);
    return 0;
}
