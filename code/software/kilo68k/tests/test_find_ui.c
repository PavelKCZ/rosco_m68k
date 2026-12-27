/* Stage 5C EDIT-FIND/REPLACE integration: the Find/Replace commands through
 * the real kmain with a scripted terminal and the attribute-aware VT model
 * (as test_block_ui.c), plus direct full/partial frame equivalence with
 * match highlights. Host only; inert SD/FAT stubs; the host clock advances
 * one tick per read (hostclock.c). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include "editor.h"
#include "terminal.h"
#include "clip.h"
#include "block.h"
#include "help.h"
#include "findcmd.h"

int kmain(void);
extern uint32_t host_clock_now, host_clock_step;

/* ---------------- attribute-aware terminal model ---------------- */
struct vt {
    char ch[25][80];
    unsigned char rv[25][80];
    unsigned int row, col;
    int rev, visible, error, state, pending_wrap;
    char seq[24];
    unsigned int used;
};

static void vt_init(struct vt *v, char fill) {
    memset(v, 0, sizeof(*v));
    memset(v->ch, fill, sizeof(v->ch));
    memset(v->rv, 2, sizeof(v->rv));
    v->row = v->col = 1;
    v->visible = 1;
}

static void vt_csi(struct vt *v) {
    unsigned int r = 0, c = 0;
    const char *p = v->seq;
    if (!strcmp(p, "2K")) {
        memset(v->ch[v->row - 1], ' ', 80);
        memset(v->rv[v->row - 1], 0, 80);
    } else if (!strcmp(p, "2J")) {
        memset(v->ch, ' ', sizeof(v->ch));
        memset(v->rv, 0, sizeof(v->rv));
    } else if (!strcmp(p, "0m")) v->rev = 0;
    else if (!strcmp(p, "7m")) v->rev = 1;
    else if (!strcmp(p, "?25h")) v->visible = 1;
    else if (!strcmp(p, "?25l")) v->visible = 0;
    else {
        if (sscanf(p, "%u;%uH", &r, &c) != 2 || r < 1 || r > 25 || c < 1 || c > 80) {
            v->error = 1;
            return;
        }
        v->row = r; v->col = c; v->pending_wrap = 0;
    }
}

static void vt_byte(struct vt *v, unsigned char c) {
    if (c == 27) { v->state = 1; v->used = 0; return; }
    if (v->state == 1) { if (c != '[') v->error = 1; v->state = 2; return; }
    if (v->state == 2) {
        if (v->used >= sizeof(v->seq) - 1) { v->error = 1; return; }
        v->seq[v->used++] = (char)c;
        if (c >= 0x40 && c <= 0x7e) { v->seq[v->used] = 0; vt_csi(v); v->state = 0; }
        return;
    }
    if (c == '\r') { v->col = 1; return; }
    if (c < 32 || c > 126 || v->pending_wrap) { v->error = 1; return; }
    v->ch[v->row - 1][v->col - 1] = (char)c;
    v->rv[v->row - 1][v->col - 1] = (unsigned char)v->rev;
    if (v->col == 80) v->pending_wrap = 1; else ++v->col;
}

static int vt_same(const struct vt *a, const struct vt *b) {
    return !memcmp(a->ch, b->ch, sizeof(a->ch)) && !memcmp(a->rv, b->rv, sizeof(a->rv)) &&
        a->row == b->row && a->col == b->col && a->visible == b->visible && a->rev == b->rev;
}

/* ---------------- scripted terminal ----------------
 * GAP: a timed read times out (an idle line); polling sees nothing and does
 * not consume it. FAIL: the next read fails (transport error). Bytes before
 * the next GAP are all available at once (typed ahead). */
#define GAP (-1)
#define FAIL (-2)
/* LATER: the following byte arrives after the current poll (polling sees
 * nothing) but during the next timed read, without an idle gap: e.g. an
 * autorepeated key arriving right after an operation ended. */
#define LATER (-3)
#define MAX_INPUT 40000
static int input[MAX_INPUT];
static unsigned int input_length, input_at, idle_reads;
static int polling;
static struct vt screen, *target = &screen;
static unsigned long out_bytes, frame_bytes;

struct frame { struct vt v; unsigned long bytes; };
#define MAX_FRAMES 3000
static struct frame frames[MAX_FRAMES];
static unsigned int frame_count;
static char tail[6];
static char last_text[200];

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) {
    (void)fd; memset(t, 0, sizeof(*t)); t->c_lflag = ICANON | ECHO; return 0;
}
void cfmakeraw(struct termios *t) { t->c_iflag = t->c_oflag = t->c_lflag = 0; }
int tcsetattr(int fd, int action, const struct termios *t) {
    (void)fd; (void)action;
    polling = t->c_lflag == 0 && t->c_cc[VTIME] == 0;
    return 0;
}
int rosco_termios_read(int fd, void *data, unsigned int count) {
    (void)fd; assert(count == 1);
    if (input_at < input_length && input[input_at] == LATER) {
        if (polling) return 0;
        ++input_at;
    }
    if (input_at < input_length) {
        int c = input[input_at];
        if (c == FAIL) { ++input_at; return -1; }
        if (c == GAP) { if (!polling) ++input_at; return 0; }
        ++input_at;
        idle_reads = 0;
        *(unsigned char *)data = (unsigned char)c;
        return 1;
    }
    if (!polling && ++idle_reads > 200) { fprintf(stderr, "script exhausted\n"); abort(); }
    return 0;
}
int rosco_termios_write(int fd, const void *data, unsigned int count) {
    const unsigned char *p = data;
    unsigned int i;
    (void)fd;
    for (i = 0; i < count; ++i) {
        if (target == &screen && screen.row == 25 && p[i] >= 32 && p[i] <= 126) {
            size_t n = strlen(last_text);       /* rolling: the newest row-25 text */
            if (n + 1 >= sizeof(last_text)) { memmove(last_text, last_text + 1, n); --n; }
            last_text[n] = (char)p[i]; last_text[n + 1] = 0;
        }
        vt_byte(target, p[i]);
        assert(!target->error);
        ++out_bytes; ++frame_bytes;
        memmove(tail, tail + 1, 5);
        tail[5] = (char)p[i];
        if (!memcmp(tail, "\033[?25h", 6) && target == &screen) {
            assert(frame_count < MAX_FRAMES);
            frames[frame_count].v = screen;
            frames[frame_count].bytes = frame_bytes;
            ++frame_count;
            frame_bytes = 0;
            assert(!screen.rev);
        }
    }
    return (int)count;
}

static void push(int c) { assert(input_length < MAX_INPUT); input[input_length++] = c; }
static void type(const char *s) { while (*s) push((unsigned char)*s++); }
static void seq(const char *s) { push(27); type(s); }
#define CTRL(c) ((c) & 0x1f)
#define ESC 27

static void reset_script(void) {
    input_length = input_at = idle_reads = 0;
    frame_count = 0;
    frame_bytes = 0;
    last_text[0] = 0;
    vt_init(&screen, '?');
    target = &screen;
    findcmd_reset();
}

static void row_text(const struct vt *v, unsigned int r, char *out) {
    unsigned int n = 80;
    memcpy(out, v->ch[r - 1], 80);
    while (n && out[n - 1] == ' ') --n;
    out[n] = 0;
}
static unsigned int reverse_cells(const struct vt *v) {
    unsigned int r, c, n = 0;
    for (r = 0; r < 25; ++r) for (c = 0; c < 80; ++c) n += v->rv[r][c] == 1;
    return n;
}
static int row25_is(const struct vt *v, const char *text) {
    char t[81];
    row_text(v, 25, t);
    return !strcmp(t, text);
}
static int row25_has(const struct vt *v, const char *text) {
    char t[81];
    row_text(v, 25, t);
    return strstr(t, text) != NULL;
}
static int status_has(const struct vt *v, const char *text) {
    char t[81];
    row_text(v, 24, t);
    return strstr(t, text) != NULL;
}
/* First frame at or after *f whose row 25 equals text. */
static int seek25(unsigned int *f, const char *text) {
    for (; *f < frame_count; ++*f) if (row25_is(&frames[*f].v, text)) return 1;
    return 0;
}
static int seek25_has(unsigned int *f, const char *text) {
    for (; *f < frame_count; ++*f) if (row25_has(&frames[*f].v, text)) return 1;
    return 0;
}
static const struct vt *last_frame(void) { assert(frame_count); return &frames[frame_count - 1].v; }
/* reverse cells of row r (1-based) as a string mask */
static unsigned int reverse_run(const struct vt *v, unsigned int r, unsigned int *first) {
    unsigned int c, n = 0;
    *first = 99;
    for (c = 0; c < 80; ++c) if (v->rv[r - 1][c] == 1) { if (*first == 99) *first = c; ++n; }
    return n;
}

static void dump25(void) {
    unsigned int f;
    char t[81], u[81];
    for (f = 0; f < frame_count; ++f) {
        row_text(&frames[f].v, 24, u); row_text(&frames[f].v, 25, t);
        fprintf(stderr, "%3u %5lu | %s | %s\n", f, frames[f].bytes, u, t);
    }
}
static void run_ok(void) { assert(kmain() == 0); if (getenv("FIND_UI_DUMP")) dump25(); }
static void quit_discard(void) { push(GAP); push(CTRL('q')); push(GAP); type("y"); push(GAP); }
static void enter(void) { push(13); }

/* ================= part 1: direct rendering with match highlights ================= */
static char store[EDITOR_CAPACITY];
static struct editor ed;
static struct vt shown_a, ref;
static unsigned long eq_checks, eq_partial;

static void expect_highlight(const struct editor *e, unsigned char exp[23][80]) {
    uint32_t ss = 0, sl = 0, start = e->top_start, length = editor_length(e);
    unsigned int r;
    static char text[EDITOR_CAPACITY];
    memset(exp, 0, 23 * 80);
    editor_selection(e, &ss, &sl);
    if (e->match_active) { ss = e->match_off; sl = e->match_len; }
    if (!sl) return;
    assert(editor_copy_range(e, 0, length, text) == 0);
    for (r = 0; r < 23 && e->rowoff + r < e->line_count; ++r) {
        uint32_t end = start, c;
        while (end < length && text[end] != '\n') ++end;
        for (c = 0; c < 80; ++c) {
            uint32_t off = start + e->coloff + c;
            if (off < end) exp[r][c] = off >= ss && off < ss + sl;
            else if (off == end && end < length) exp[r][c] = end >= ss && end < ss + sl;
        }
        start = end + 1U;
    }
}

static void render_and_compare(void) {
    unsigned long before = out_bytes, size, full;
    unsigned char exp[23][80];
    unsigned int r, c;
    target = &shown_a;
    assert(editor_render(&ed) == 0);
    size = out_bytes - before;
    vt_init(&ref, '#');
    target = &ref;
    editor_render_invalidate();
    before = out_bytes;
    assert(editor_render(&ed) == 0);
    full = out_bytes - before;
    assert(full <= EDITOR_FRAME_BOUND);
    if (size < full) ++eq_partial;
    assert(vt_same(&shown_a, &ref));
    expect_highlight(&ed, exp);
    for (r = 0; r < 23; ++r) for (c = 0; c < 80; ++c) assert(ref.rv[r][c] == exp[r][c]);
    for (c = 0; c < 80; ++c) assert(ref.rv[23][c] == 0 && ref.rv[24][c] == 0);
    if (ed.match_active) {
        char t[81];
        row_text(&ref, 24, t);
        assert(strstr(t, "| MATCH") || strstr(t, "| DOCUMENT FULL"));
    }
    ++eq_checks;
    target = &screen;
}

static void test_render_matches(void) {
    static char text[40000];
    unsigned int seed, step;
    for (seed = 1; seed <= 40; ++seed) {
        uint32_t n = 0, lines = 30 + seed * 4U, i;
        srand(seed);
        for (i = 0; i < lines; ++i) {
            uint32_t len = (uint32_t)rand() % (seed % 3 == 0 ? 160U : 70U), j;
            for (j = 0; j < len; ++j) text[n++] = (char)('a' + rand() % 4);
            if (i + 1U < lines) text[n++] = '\n';
        }
        assert(editor_init(&ed, store, EDITOR_CAPACITY) == 0);
        assert(editor_load(&ed, text, n) == 0);
        vt_init(&shown_a, '?');
        target = &shown_a;
        editor_render_invalidate();
        assert(editor_render(&ed) == 0);
        target = &screen;
        for (step = 0; step < 200; ++step) {
            int op = rand() % 10;
            if (op < 5) {
                /* a match somewhere: near (same view) or far */
                uint32_t off = op < 4 ? ed.top_start + (uint32_t)rand() % 400U : (uint32_t)rand() % n;
                uint32_t len = 1U + (uint32_t)rand() % 5U, j;
                char ch = 0;
                int ok = 1;
                if (off + len > n) continue;
                for (j = 0; j < len; ++j) { assert(editor_read(&ed, off + j, &ch, 1) == 1); if (ch == '\n') ok = 0; }
                if (!ok) continue;
                if (ed.sel_active) assert(editor_select_cancel(&ed) == 1);
                assert(editor_goto_offset(&ed, off) >= 0);
                assert(editor_set_match(&ed, off, len) == 1);
            } else if (op == 5) editor_clear_match(&ed);
            else if (op == 6) { editor_clear_match(&ed); assert(block_command(&ed, KEY_MARK) >= 0); }
            else if (op == 7) assert(editor_key(&ed, rand() % 2 ? KEY_RIGHT : KEY_DOWN) >= 0);
            else if (op == 8) assert(block_command(&ed, KEY_ESCAPE) >= 0);
            else editor_set_message(&ed, rand() % 2 ? "FOUND (WRAPPED)" : NULL, 0);
            render_and_compare();
        }
    }
    printf("  render: %lu match/selection equivalence checks, %lu partial frames\n", eq_checks, eq_partial);
    assert(eq_partial > 500);
}

/* ================= part 2: kmain integration ================= */

/* Find, Next (Ctrl-N, both F3 forms), Previous, wraparound, not found. */
static void test_find_basic(void) {
    unsigned int f, first, n;
    char t[81];
    reset_script();
    type("foo bar FOO baz"); enter(); type("xfoox"); seq("[H"); seq("[A"); push(GAP);
    push(CTRL('f')); type("foo"); enter(); push(GAP);          /* A: match at 0 */
    push(CTRL('n')); push(GAP);                                /* B: FOO at 8 */
    seq("OR"); push(GAP);                                      /* C: F3 (SS3): line 2 */
    seq("[13~"); push(GAP);                                    /* D: F3 (CSI): wraps to 0 */
    push(CTRL('p')); push(GAP);                                /* E: back, wraps to line 2 */
    push(CTRL('p')); push(GAP);                                /* F: 8 */
    push(CTRL('f')); push(CTRL('u')); type("zzz"); enter(); push(GAP);   /* G: not found */
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count);
    n = reverse_run(&frames[f].v, 1, &first);
    assert(n == 3 && first == 0 && status_has(&frames[f].v, "Row 1/2 Col 0/"));
    ++f;
    assert(status_has(&frames[f].v, "Col 8/") && reverse_run(&frames[f].v, 1, &first) == 3 && first == 8);
    assert(frames[f].bytes < frames[0].bytes);                 /* partial: same view */
    ++f;
    assert(status_has(&frames[f].v, "Row 2/2 Col 1/") && reverse_run(&frames[f].v, 2, &first) == 3);
    assert(reverse_run(&frames[f].v, 1, &first) == 0);
    ++f;
    assert(row25_is(&frames[f].v, "FOUND (WRAPPED)") && status_has(&frames[f].v, "Row 1/2 Col 0/"));
    ++f;
    assert(row25_is(&frames[f].v, "FOUND (WRAPPED)") && status_has(&frames[f].v, "Row 2/2 Col 1/"));
    ++f;
    assert(status_has(&frames[f].v, "Row 1/2 Col 8/") && reverse_cells(&frames[f].v) == 3);
    assert(seek25(&f, "NOT FOUND: zzz"));
    assert(reverse_cells(&frames[f].v) == 0 && status_has(&frames[f].v, "Row 1/2 Col 8/15"));
    row_text(&frames[f].v, 1, t);
    assert(!strcmp(t, "foo bar FOO baz"));
    printf("  find/next/F3/previous/wrap/not found: OK\n");
}

/* Prompt: Tab toggles match case (label), retained values and option,
 * 64-character limit with horizontal scrolling, cancel, empty. */
static void test_prompt(void) {
    unsigned int f, i;
    char t[81];
    reset_script();
    type("abc ABC"); seq("[H"); push(GAP);
    push(CTRL('f')); type("ABC"); push(GAP); push(9); push(GAP); enter(); push(GAP);   /* match case */
    push(CTRL('f')); push(GAP); push(ESC); push(GAP); push(GAP);            /* prefill, Esc */
    push(CTRL('f')); push(CTRL('u')); push(GAP); enter(); push(GAP);         /* empty */
    push(CTRL('f')); push(CTRL('u'));
    for (i = 0; i < 70; ++i) push('a' + (int)(i % 26U));
    push(GAP); enter(); push(GAP);                                          /* 64 chars */
    push(CTRL('f')); push(GAP); push(ESC); push(GAP); push(GAP);
    /* the longest label: 57 cells for 64 characters, horizontal scrolling */
    push(CTRL('a')); push(GAP);
    push(CTRL('e')); push(CTRL('u'));            /* case retained: "[Case]" label */
    for (i = 0; i < 70; ++i) push('a' + (int)(i % 26U));
    push(GAP); seq("[H"); push(GAP); push(ESC); push(GAP); push(GAP);
    quit_discard();
    run_ok();
    f = 0;
    assert(seek25(&f, "Find: ABC"));
    assert(seek25(&f, "Find [Case]: ABC"));
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Col 4/"));        /* "ABC", not "abc" */
    assert(seek25(&f, "Find [Case]: ABC"));                                /* retained */
    assert(seek25(&f, "FIND CANCELLED"));
    assert(status_has(&frames[f].v, "Col 4/"));
    assert(seek25(&f, "NOTHING TO FIND"));
    /* 64 characters kept of 70 typed */
    assert(seek25(&f, "Find [Case]: abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"));
    assert(seek25(&f, "NOT FOUND: abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"));
    assert(seek25(&f, "Find [Case]: abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"));
    assert(seek25(&f, "FIND CANCELLED"));
    /* "Block replace [Case]: " (22) + 57 cells: the tail with '<' and the
     * cursor cell at the end, then Home shows the head with '>' (79) */
    assert(seek25(&f, "Block replace [Case]: <jklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijkl"));
    assert(seek25(&f, "Block replace [Case]: abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcd>"));
    row_text(&frames[f].v, 25, t);
    assert(strlen(t) == 79 && frames[f].v.col <= 80);
    assert(seek25(&f, "REPLACE CANCELLED") && status_has(&frames[f].v, "SEL 7 B"));
    printf("  prompt: Tab case toggle, retention, 64-char scrolling, cancel/empty: OK\n");
}

/* Match versus selection; selection restored after a failed search. */
static void test_selection_interplay(void) {
    unsigned int f;
    reset_script();
    type("one two one two"); seq("[H"); push(GAP);
    push(CTRL('b')); seq("[C"); seq("[C"); seq("[C"); push(GAP);     /* SEL 3 B */
    push(CTRL('f')); type("zz"); enter(); push(GAP);                 /* not found: SEL back */
    push(CTRL('f')); push(CTRL('u')); type("two"); enter(); push(GAP);   /* found: SEL gone */
    push(CTRL('b')); push(GAP);                                      /* match -> selection */
    seq("[C"); push(GAP);
    push(ESC); push(GAP); push(GAP);
    push(CTRL('n')); push(GAP);                                      /* match at 12 */
    push(ESC); push(GAP); push(GAP);                                 /* Esc clears the match */
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 3 B")) break;
    assert(f < frame_count);
    assert(seek25(&f, "NOT FOUND: zz"));
    assert(status_has(&frames[f].v, "SEL 3 B") && reverse_cells(&frames[f].v) == 3);
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && !status_has(&frames[f].v, "SEL") && status_has(&frames[f].v, "Col 4/"));
    ++f;
    assert(status_has(&frames[f].v, "SEL 0 B") && reverse_cells(&frames[f].v) == 0);
    ++f;
    assert(status_has(&frames[f].v, "SEL 1 B"));
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Col 12/"));
    ++f;
    assert(status_has(&frames[f].v, "| READY") && reverse_cells(&frames[f].v) == 0 &&
           status_has(&frames[f].v, "Col 12/"));
    printf("  match/selection interplay and restoration: OK\n");
}

/* Matches across the viewport: the view scrolls minimally; Help keeps the
 * highlight; held Ctrl-N (each after the previous search) visits all. */
static void test_viewport_and_help(void) {
    unsigned int f, i, before, help = 0;
    reset_script();
    for (i = 0; i < 100; ++i) { type(i % 30 == 7 ? "hit here" : "line"); enter(); push(GAP); }
    seq("[5~"); seq("[5~"); seq("[5~"); seq("[5~"); seq("[5~"); push(GAP);
    push(CTRL('f')); type("hit"); enter(); push(GAP);              /* line 8 */
    for (i = 0; i < 4; ++i) { push(CTRL('n')); push(GAP); }        /* 38, 68, 98, wrap 8 */
    seq("OP"); push(GAP); push(ESC); push(GAP); push(GAP);        /* help keeps it */
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Row 8/101"));
    ++f; assert(status_has(&frames[f].v, "Row 38/101") && reverse_cells(&frames[f].v) == 3);
    ++f; assert(status_has(&frames[f].v, "Row 68/101") && reverse_cells(&frames[f].v) == 3);
    ++f; assert(status_has(&frames[f].v, "Row 98/101") && reverse_cells(&frames[f].v) == 3);
    ++f; assert(status_has(&frames[f].v, "Row 8/101") && row25_is(&frames[f].v, "FOUND (WRAPPED)"));
    before = f;
    for (; f < frame_count; ++f) {
        char t[81];
        row_text(&frames[f].v, 1, t);
        if (!strcmp(t, help_text[0])) { help = f; break; }
    }
    assert(help == before + 1U);
    assert(vt_same(&frames[help + 1].v, &frames[before].v));     /* same match after help */
    printf("  viewport moves, held Ctrl-N, help keeps the highlight: OK\n");
}

/* Interactive Replace: y/n/Esc, the dialog text, retention, typed-ahead
 * answers dropped, identical replacements, clipboard preserved. */
static void test_replace_dialog(void) {
    unsigned int f;
    char t[81];
    reset_script();
    type("a1 a2 a3 a4"); seq("[H"); push(GAP);
    push(CTRL('b')); seq("[C"); seq("[C"); push(CTRL('c')); push(GAP);   /* clipboard "a1" */
    seq("[H"); push(GAP);
    push(CTRL('e')); type("a"); push(GAP); enter(); push(GAP); type("bb"); push(GAP); enter(); push(GAP);
    type("y"); push(GAP); type("n"); push(GAP); type("y"); push(GAP); push(ESC); push(GAP); push(GAP);
    /* typed-ahead answer: the first y arrives with Enter and is dropped */
    seq("[H"); push(GAP);
    push(CTRL('e')); enter(); push(GAP); enter(); type("y"); push(GAP);
    type("n"); push(GAP); type("n"); push(GAP); push(GAP);   /* a2, a4: the dialog ends */
    /* identical bytes: case-insensitive "BB" -> "bb" on "bb" is unchanged */
    seq("[H"); push(GAP);
    push(CTRL('e')); push(CTRL('u')); type("BB"); enter(); push(GAP); enter(); push(GAP);
    type("y"); push(GAP); push(ESC); push(GAP); push(GAP);
    seq("[F"); push(CTRL('v')); push(GAP);                                /* paste "a1" */
    quit_discard();
    run_ok();
    f = 0;
    assert(seek25(&f, "Replace: a"));
    assert(seek25(&f, "With: bb"));
    assert(seek25(&f, "Replace? (y)es (n)o (a)ll  Esc=stop"));
    assert(reverse_cells(&frames[f].v) == 1 && status_has(&frames[f].v, "Col 0/"));
    assert(seek25(&f, "REPLACED 2"));
    row_text(&frames[f].v, 1, t);
    assert(!strcmp(t, "bb1 a2 bb3 a4"));
    assert(seek25(&f, "Replace: a"));                                     /* retained */
    assert(seek25(&f, "With: bb"));
    assert(seek25(&f, "NOTHING REPLACED"));
    row_text(&frames[f].v, 1, t);
    assert(!strcmp(t, "bb1 a2 bb3 a4") && status_has(&frames[f].v, "Col 0/"));
    assert(seek25(&f, "NOTHING REPLACED, 1 UNCHANGED"));
    row_text(last_frame(), 1, t);
    assert(!strcmp(t, "bb1 a2 bb3 a4a1"));
    printf("  replace dialog y/n/Esc, typed-ahead answer dropped, identical, clipboard: OK\n");
}

/* Replace in a block; the selection restored after a cancelled prompt and
 * after a dialog without edits. */
static void test_replace_block(void) {
    unsigned int f;
    char t[81];
    reset_script();
    type("x x x x x x"); seq("[H"); seq("[C"); seq("[C"); push(GAP);
    push(CTRL('b')); seq("[C"); seq("[C"); seq("[C"); seq("[C"); seq("[C"); push(GAP);  /* "x x x" 2..7 */
    push(CTRL('e')); push(GAP); push(ESC); push(GAP); push(GAP);              /* cancelled */
    push(CTRL('e')); type("x"); push(GAP); enter(); push(GAP); type("Y"); enter(); push(GAP);
    type("n"); push(GAP); type("n"); push(GAP); type("n"); push(GAP); push(GAP);   /* no edit */
    push(CTRL('e')); push(GAP); enter(); push(GAP); enter(); push(GAP);
    type("a"); push(GAP); type("y"); push(GAP); push(GAP);                    /* all in block */
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 5 B")) break;
    assert(f < frame_count);
    assert(seek25(&f, "Block replace:"));
    assert(seek25(&f, "REPLACE CANCELLED") && status_has(&frames[f].v, "SEL 5 B"));
    assert(seek25(&f, "Block replace: x"));
    assert(seek25(&f, "NOTHING REPLACED") && status_has(&frames[f].v, "SEL 5 B") &&
           reverse_cells(&frames[f].v) == 5);
    assert(seek25(&f, "Replace 3 occurrences? (y/n)"));
    assert(seek25(&f, "REPLACED 3"));
    row_text(&frames[f].v, 1, t);
    assert(!strcmp(t, "x Y Y Y x x"));
    printf("  block scope, cancel and no-edit restoration, Replace All in block: OK\n");
}

/* Replace All at the capacity boundary (B-R2): 65536 x "a" -> "aa" fits
 * exactly; with one more byte it is refused without any change. Also a
 * typed-ahead 'y' cannot confirm. */
static void build_doubled(int extra) {
    unsigned int i;
    for (i = 0; i < 64; ++i) push('a');
    push(GAP);
    for (i = 0; i < 10; ++i) { push(CTRL('a')); push(CTRL('c')); seq("[F"); push(CTRL('v')); push(GAP); }
    if (extra) { type("b"); push(GAP); }
    seq("[H"); push(GAP);
}
static void test_capacity(void) {
    unsigned int f;
    reset_script();
    build_doubled(0);
    push(CTRL('e')); type("a"); enter(); push(GAP); type("aa"); enter(); push(GAP);
    type("a"); type("y"); push(GAP); type("n"); push(GAP); push(GAP);   /* y typed ahead: dropped */
    push(CTRL('e')); enter(); push(GAP); enter(); push(GAP);
    type("a"); push(GAP); type("y"); push(GAP); push(GAP);
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "Used 65536/131072")) break;
    assert(f < frame_count);
    assert(seek25(&f, "Replace 65536 occurrences? (y/n)"));
    assert(seek25(&f, "REPLACE ALL CANCELLED") && status_has(&frames[f].v, "Used 65536/131072"));
    assert(seek25(&f, "Replace 65536 occurrences? (y/n)"));
    assert(seek25(&f, "REPLACED 65536") && status_has(&frames[f].v, "Used 131072/131072"));

    reset_script();
    build_doubled(1);
    push(CTRL('e')); type("a"); enter(); push(GAP); type("aa"); enter(); push(GAP);
    type("a"); push(GAP); push(GAP);
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "Used 65537/131072")) break;
    assert(f < frame_count);
    assert(seek25(&f, "REPLACE REFUSED: DOCUMENT FULL (NEEDS 1 B)"));
    assert(status_has(&frames[f].v, "Used 65537/131072") && status_has(&frames[f].v, "Col 0/65537"));
    assert(reverse_cells(&frames[f].v) == 0);
    printf("  Replace All: exact capacity accepted, +1 B refused unchanged, typed-ahead y dropped: OK\n");
}

/* Operation-mode boundaries: Esc cancels a long search and restores; an
 * arrow sequence during a search neither cancels nor leaks; keys typed
 * during a search are dropped; a transport failure inside the operation is
 * fatal (the editor exits). */
static void test_operation_boundaries(void) {
    unsigned int f, i;
    char t[81];
    reset_script();
    for (i = 0; i < 64; ++i) push('q');
    push(GAP);
    for (i = 0; i < 6; ++i) { push(CTRL('a')); push(CTRL('c')); seq("[F"); push(CTRL('v')); push(GAP); }
    type("END"); seq("[H"); push(GAP);                                    /* 4099 B, one line */
    push(CTRL('f')); type("END"); enter(); push(ESC); push(GAP); push(GAP);   /* lone Esc */
    push(CTRL('f')); enter(); seq("[A"); type("xyz"); push(GAP);              /* arrow + text */
    quit_discard();
    host_clock_step = 1;
    run_ok();
    f = 0;
    assert(seek25(&f, "SEARCH CANCELLED"));
    assert(status_has(&frames[f].v, "Col 0/4099") && reverse_cells(&frames[f].v) == 0);
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Col 4096/4099"));
    row_text(last_frame(), 1, t);
    assert(!strchr(t, 'x') && !strchr(t, 'A'));
    assert(status_has(last_frame(), "Used 4099/131072"));

    /* Esc completing while the cursor is positioned: Ctrl-N from the end
     * wraps and finds "hit" at 0 within the first service (the search has
     * no further service), then the cursor walks back over 4096 bytes with
     * a service every 16: the cancellation comes from the positioning, and
     * the start state is restored. */
    reset_script();
    for (i = 0; i < 64; ++i) push('q');
    push(GAP);
    for (i = 0; i < 6; ++i) { push(CTRL('a')); push(CTRL('c')); seq("[F"); push(CTRL('v')); push(GAP); }
    seq("[H"); type("hit"); push(GAP);                                      /* "hit" + 4096 q */
    push(CTRL('f')); type("hit"); enter(); push(GAP);
    seq("[F"); push(GAP);
    push(CTRL('n')); push(ESC); push(GAP); push(GAP);
    quit_discard();
    run_ok();
    f = 0;
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "| MATCH")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Col 0/4099"));
    assert(seek25(&f, "SEARCH CANCELLED"));
    assert(status_has(&frames[f].v, "Col 4099/4099") && reverse_cells(&frames[f].v) == 0);

    /* transport failure during the operation: fatal exit */
    reset_script();
    type("abc"); push(GAP);
    push(CTRL('f')); type("b"); enter(); push(FAIL); push(GAP);
    last_text[0] = 0;
    assert(kmain() != 0);
    assert(strstr(last_text, "terminal error; unsaved changes lost") != NULL);
    printf("  operation boundaries: Esc cancel, sequences, typed bytes, fatal failure: OK\n");
}

/* Answers that arrive after the operation, before an idle gap, never
 * count: the Replace dialog and the Replace All confirmation start after an
 * input boundary (an autorepeated y is ignored until the key is released). */
static void test_answer_boundaries(void) {
    unsigned int f;
    char t[81];
    reset_script();
    type("a1 a2"); seq("[H"); push(GAP);
    push(CTRL('e')); type("a"); push(GAP); enter(); push(GAP); type("b"); push(GAP); enter();
    push(LATER); type("y"); push(GAP);                 /* dialog: y without a gap: ignored */
    push(ESC); push(GAP); push(GAP);
    push(CTRL('e')); push(GAP); enter(); push(GAP); enter(); push(GAP);
    type("a"); push(LATER); type("y"); push(GAP);      /* confirmation: ignored */
    type("n"); push(GAP); push(GAP);
    quit_discard();
    run_ok();
    f = 0;
    assert(seek25(&f, "Replace? (y)es (n)o (a)ll  Esc=stop"));
    assert(seek25(&f, "NOTHING REPLACED"));
    assert(seek25(&f, "Replace 2 occurrences? (y/n)"));
    assert(seek25(&f, "REPLACE ALL CANCELLED"));
    row_text(&frames[f].v, 1, t);
    assert(!strcmp(t, "a1 a2"));
    printf("  answers arriving right after an operation are ignored (boundary): OK\n");
}

/* Stage 5D-R1: Esc during a dense single-byte Replace All count (65536 x
 * "a", block = the whole text): cancelled, the selection restored. */
static void test_dense_count_cancel(void) {
    unsigned int f;
    reset_script();
    build_doubled(0);
    push(CTRL('a')); push(GAP);
    push(CTRL('e')); type("a"); push(GAP); enter(); push(GAP); type("aa"); push(GAP); enter(); push(GAP);
    type("a"); push(ESC); push(GAP); push(GAP);      /* Esc arrives during the count */
    quit_discard();
    run_ok();
    f = 0;
    assert(seek25(&f, "Replace? (y)es (n)o (a)ll  Esc=stop"));
    assert(seek25(&f, "REPLACE ALL CANCELLED"));
    assert(status_has(&frames[f].v, "SEL 65536 B") && status_has(&frames[f].v, "Used 65536/131072"));
    printf("  dense single-byte count: Esc cancels, selection restored: OK\n");
}

/* Ctrl-Q from the Find prompt follows the quit policy. */
static void test_quit_from_prompt(void) {
    reset_script();
    type("abc"); push(GAP);
    push(CTRL('f')); push(GAP); push(CTRL('q')); push(GAP); type("y"); push(GAP);
    run_ok();
    assert(strstr(last_text, "unsaved changes discarded") != NULL);
}

int main(void) {
    assert(terminal_open() == 0);
    test_render_matches();
    assert(terminal_close(0) == 0);
    test_find_basic();
    test_prompt();
    test_selection_interplay();
    test_viewport_and_help();
    test_replace_dialog();
    test_replace_block();
    test_capacity();
    test_operation_boundaries();
    test_answer_boundaries();
    test_dense_count_cancel();
    test_quit_from_prompt();
    printf("test-find-ui: OK\n");
    return 0;
}
