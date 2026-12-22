/* Stage 4C EDIT-BLOCK integration: selection rendering (reverse video,
 * line-break cell, status), partial redraw equivalence with full frames,
 * frame sizes, and the block commands through the real kmain with a scripted
 * terminal. Host only; links the application with inert SD/FAT stubs. */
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

int kmain(void);

/* ---------------- attribute-aware terminal model ---------------- */
struct vt {
    char ch[25][80];
    unsigned char rv[25][80];
    unsigned int row, col;
    int rev, visible, error, state, pending_wrap;
    char seq[24];
    unsigned int used;
    unsigned long el_in_reverse, bottom_right;
};

static void vt_init(struct vt *v, char fill) {
    memset(v, 0, sizeof(*v));
    memset(v->ch, fill, sizeof(v->ch));
    memset(v->rv, 2, sizeof(v->rv));          /* "unknown" attribute */
    v->row = v->col = 1;
    v->visible = 1;
}

static void vt_csi(struct vt *v) {
    unsigned int r = 0, c = 0;
    const char *p = v->seq;
    if (!strcmp(p, "2K")) {
        if (v->rev) ++v->el_in_reverse;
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
    if (v->row == 25 && v->col == 80) ++v->bottom_right;
    v->ch[v->row - 1][v->col - 1] = (char)c;
    v->rv[v->row - 1][v->col - 1] = (unsigned char)v->rev;
    if (v->col == 80) v->pending_wrap = 1; else ++v->col;
}

static int vt_same(const struct vt *a, const struct vt *b) {
    return !memcmp(a->ch, b->ch, sizeof(a->ch)) && !memcmp(a->rv, b->rv, sizeof(a->rv)) &&
        a->row == b->row && a->col == b->col && a->visible == b->visible && a->rev == b->rev;
}

/* ---------------- scripted terminal (as test_open.c) ---------------- */
#define GAP (-1)
#define MAX_INPUT 20000
static int input[MAX_INPUT];
static unsigned int input_length, input_at, idle_reads;
static int polling, poll_budget;
static struct vt screen, *target = &screen;
static unsigned long out_bytes, frame_bytes;

struct frame { struct vt v; unsigned long bytes; };
#define MAX_FRAMES 2000
static struct frame frames[MAX_FRAMES];
static unsigned int frame_count;
static char tail[6];

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) {
    (void)fd; memset(t, 0, sizeof(*t)); t->c_lflag = ICANON | ECHO; return 0;
}
void cfmakeraw(struct termios *t) { t->c_iflag = t->c_oflag = t->c_lflag = 0; }
int tcsetattr(int fd, int action, const struct termios *t) {
    (void)fd; (void)action;
    polling = t->c_lflag == 0 && t->c_cc[VTIME] == 0;
    if (polling) poll_budget = 1;
    return 0;
}
int rosco_termios_read(int fd, void *data, unsigned int count) {
    (void)fd; assert(count == 1);
    if (input_at < input_length) {
        int c = input[input_at];
        if (c == GAP) { if (!polling) ++input_at; return 0; }
        if (polling) { if (!poll_budget) return 0; --poll_budget; }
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
            assert(!screen.rev);                /* never left in reverse video */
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
    vt_init(&screen, '?');
    target = &screen;
}

/* ---------------- frame helpers ---------------- */
static const struct vt *last_frame(void) { assert(frame_count); return &frames[frame_count - 1].v; }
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
static int status_has(const struct vt *v, const char *text) {
    char t[81];
    row_text(v, 24, t);
    return strstr(t, text) != NULL;
}

/* ================= part 1: direct rendering ================= */
static char store[EDITOR_CAPACITY];
static struct editor ed;
static struct vt shown_a, ref;
static unsigned long partial_frames, full_frames, equivalence_checks, policy_full;
/* State of the previous direct frame: the renderer must send a full frame
 * after a content change, a view change or without a selection. */
static int have_prev, prev_sel;
static uint32_t prev_edits, prev_rowoff, prev_coloff;

/* Expected reverse cells from the editor state (independent of the renderer). */
static void expect_highlight(const struct editor *e, unsigned char exp[23][80]) {
    uint32_t ss = 0, sl = 0, start = e->top_start, length = editor_length(e);
    unsigned int r;
    static char text[EDITOR_CAPACITY];
    memset(exp, 0, 23 * 80);
    editor_selection(e, &ss, &sl);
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
    unsigned long before = out_bytes, size, full_size;
    unsigned char exp[23][80];
    unsigned int r, c;
    int must_be_full = !have_prev || ed.edits != prev_edits || ed.rowoff != prev_rowoff ||
        ed.coloff != prev_coloff || !(ed.sel_active || prev_sel);
    target = &shown_a;
    assert(editor_render(&ed) == 0);
    size = out_bytes - before;
    assert(size <= EDITOR_FRAME_BOUND);
    assert(!shown_a.rev && !shown_a.el_in_reverse && !shown_a.error);
    /* reference: a full frame of the same state on a fresh terminal */
    vt_init(&ref, '#');
    target = &ref;
    editor_render_invalidate();
    before = out_bytes;
    assert(editor_render(&ed) == 0);
    full_size = out_bytes - before;
    assert(full_size <= EDITOR_FRAME_BOUND && !ref.rev && !ref.el_in_reverse && !ref.error);
    if (size < full_size) ++partial_frames; else ++full_frames;
    if (must_be_full) { assert(size == full_size); ++policy_full; }
    have_prev = 1; prev_sel = ed.sel_active; prev_edits = ed.edits;
    prev_rowoff = ed.rowoff; prev_coloff = ed.coloff;
    assert(vt_same(&shown_a, &ref));
    ++equivalence_checks;
    /* highlight exactly the selection ∩ viewport (+ visible line-break cells) */
    expect_highlight(&ed, exp);
    for (r = 0; r < 23; ++r)
        for (c = 0; c < 80; ++c)
            assert(ref.rv[r][c] == exp[r][c]);
    for (c = 0; c < 80; ++c) assert(ref.rv[23][c] == 0 && ref.rv[24][c] == 0);
    target = &screen;
}

static void ed_load(const char *t, uint32_t n) {
    assert(editor_init(&ed, store, EDITOR_CAPACITY) == 0);
    assert(editor_load(&ed, t, n) == 0);
    vt_init(&shown_a, '?');
    target = &shown_a;
    assert(editor_render(&ed) == 0);          /* first frame: full */
    have_prev = 1; prev_sel = 0; prev_edits = ed.edits;
    prev_rowoff = ed.rowoff; prev_coloff = ed.coloff;
    target = &screen;
}

static void op_key(int k) { assert(editor_key(&ed, k) >= 0); }
static void op_block(int k) {
    int r = block_command(&ed, k);
    assert(r >= 0);
}

static void test_render_random(void) {
    static char text[65536];
    static const int keys[] = { KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END,
        KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_LEFT, KEY_RIGHT, KEY_DOWN, KEY_UP };
    unsigned int seed, step;
    for (seed = 1; seed <= 60; ++seed) {
        uint32_t n = 0, lines = 20 + seed * 3U, i;
        srand(seed);
        for (i = 0; i < lines; ++i) {
            uint32_t len = (uint32_t)rand() % (seed % 3 == 0 ? 200U : 90U), j;
            assert(n + len + 1U <= sizeof(text));
            for (j = 0; j < len; ++j) text[n++] = (char)('!' + rand() % 94);
            if (i + 1U < lines) text[n++] = '\n';
        }
        ed_load(text, n);
        for (step = 0; step < 250; ++step) {
            int op = rand() % 24, batch = 1 + rand() % 3, b;
            for (b = 0; b < batch; ++b) {
                if (op < 12) op_key(keys[rand() % 12]);
                else if (op < 15) op_block(KEY_MARK);
                else if (op == 15) op_block(KEY_ESCAPE);
                else if (op == 16 && rand() % 4 == 0) op_block(KEY_SELECT_ALL);
                else if (op == 17) op_block(KEY_COPY);
                else if (op == 18 && rand() % 3 == 0) op_block(KEY_CUT);
                else if (op == 19 && rand() % 3 == 0 && clip_length() < 3000) op_block(KEY_PASTE);
                else if (op == 20) op_key('a' + rand() % 26);
                else if (op == 21 && rand() % 3 == 0) op_key(rand() % 2 ? KEY_DELETE : KEY_BACKSPACE);
                else if (op == 22) editor_set_message(&ed, NULL, 0);
                else op_key(KEY_RIGHT);
            }
            render_and_compare();
        }
    }
    printf("  render: %lu equivalence checks (%lu partial, %lu full frames; %lu required full)\n",
           equivalence_checks, partial_frames, full_frames, policy_full);
    assert(partial_frames > 1000);
}

/* Representative frame sizes on a dense screen (80-column lines). */
static unsigned long frame_of(void) {
    unsigned long before = out_bytes;
    target = &shown_a;
    assert(editor_render(&ed) == 0);
    target = &screen;
    return out_bytes - before;
}

static void test_frame_sizes(void) {
    static char text[8000];
    uint32_t n = 0, i, j;
    unsigned long full_plain, full_sel, f;
    for (i = 0; i < 60; ++i) {
        for (j = 0; j < 79; ++j) text[n++] = (char)('A' + (i + j) % 26);
        text[n++] = '\n';
    }
    ed_load(text, n);
    editor_render_invalidate();
    full_plain = frame_of();
    printf("  sizes (bytes; est. at 38400 baud, 10 bits/byte):\n");
    printf("    full frame, no selection           %5lu  %4.0f ms\n", full_plain, full_plain / 3.84);
    assert(editor_goto(&ed, 5, 10) == 0);
    editor_render_invalidate(); frame_of();
    op_block(KEY_MARK);                f = frame_of();
    printf("    Ctrl-B (begin selection)           %5lu  %4.0f ms\n", f, f / 3.84);
    op_key(KEY_RIGHT);                 f = frame_of();
    printf("    Right in selection (1 row)         %5lu  %4.0f ms\n", f, f / 3.84);
    op_key(KEY_DOWN);                  f = frame_of();
    printf("    Down in selection (2 rows)         %5lu  %4.0f ms\n", f, f / 3.84);
    for (i = 0; i < 8; ++i) op_key(KEY_RIGHT);
    f = frame_of();
    printf("    8 x Right in one batch             %5lu  %4.0f ms\n", f, f / 3.84);
    for (i = 0; i < 15; ++i) op_key(KEY_DOWN);
    f = frame_of();
    printf("    15 x Down in one batch (16 rows)   %5lu  %4.0f ms\n", f, f / 3.84);
    editor_render_invalidate();
    full_sel = frame_of();
    printf("    full frame, 17-row selection       %5lu  %4.0f ms\n", full_sel, full_sel / 3.84);
    op_block(KEY_ESCAPE);              f = frame_of();
    printf("    Esc (cancel 17-row selection)      %5lu  %4.0f ms\n", f, f / 3.84);
    op_block(KEY_SELECT_ALL);          f = frame_of();
    printf("    Ctrl-A (view moves: full)          %5lu  %4.0f ms\n", f, f / 3.84);
    op_block(KEY_COPY);                f = frame_of();
    printf("    Ctrl-C after Ctrl-A (partial)      %5lu  %4.0f ms\n", f, f / 3.84);
    /* worst case for the bound: every row 79 visible bytes, selected from
     * column 2 on, line breaks selected (SGR 7 + 78 + cell + SGR 0) */
    assert(editor_goto(&ed, 0, 1) == 0);
    op_block(KEY_MARK);
    for (i = 0; i < 22; ++i) op_key(KEY_DOWN);
    editor_render_invalidate();
    f = frame_of();
    printf("    worst-case full frame (23 rows)    %5lu  %4.0f ms (bound %u)\n", f, f / 3.84,
           EDITOR_FRAME_BOUND);
    assert(f <= EDITOR_FRAME_BOUND);
    assert(f - full_plain <= 23U * 9U);
    op_block(KEY_ESCAPE);
}

/* ================= part 2: kmain integration ================= */
static void run(void) {
    assert(kmain() == 0);
}

static void quit_discard(void) {
    push(GAP); push(CTRL('q')); push(GAP); type("y"); push(GAP);
}

static void test_commands(void) {
    const struct vt *v;
    char t[81];
    unsigned int f;
    reset_script();
    type("hello world"); push(13); type("second line"); push(GAP);
    push(CTRL('b')); seq("[D"); seq("[D"); seq("[D"); seq("[D"); seq("[D"); seq("[D"); push(GAP);
    /* frame A: selection "d line" */
    push(CTRL('c')); push(GAP);                       /* B: COPIED 6 B */
    push(CTRL('c')); push(GAP);                       /* C: NOTHING SELECTED */
    seq("[F"); push(CTRL('v')); push(GAP);            /* D: PASTED 6 B */
    push(ESC); push(GAP);                             /* E: Esc, no selection: message kept */
    seq("[H"); push(CTRL('b')); seq("[C"); seq("[C"); seq("[C"); push(GAP);   /* F */
    push(ESC); push(GAP); push(GAP);                  /* G: cancelled */
    push(CTRL('b')); seq("[C"); push(ESC); type("[D"); push(GAP);
    /* H: ESC[D without a gap is Left: selection still active, empty */
    quit_discard();
    run();
    /* locate frames by content */
    for (f = 0; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 6 B")) break;
    assert(f < frame_count);
    v = &frames[f].v;
    assert(reverse_cells(v) == 6);
    assert(v->rv[1][5] == 1 && v->rv[1][10] == 1 && v->rv[1][4] == 0);
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "COPIED 6 B")) break;
    assert(f < frame_count && reverse_cells(&frames[f].v) == 0 &&
           status_has(&frames[f].v, "| READY"));
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "NOTHING SELECTED")) break;
    assert(f < frame_count);
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "PASTED 6 B")) break;
    assert(f < frame_count);
    row_text(&frames[f].v, 2, t);
    assert(!strcmp(t, "second lined line"));
    /* Esc without a selection renders nothing: the next frame is already
     * the Home/Ctrl-B/Right batch */
    ++f;
    assert(f < frame_count && status_has(&frames[f].v, "SEL 3 B") &&
           reverse_cells(&frames[f].v) == 3);
    for (; f < frame_count; ++f) if (reverse_cells(&frames[f].v) == 0) break;
    assert(f < frame_count && !status_has(&frames[f].v, "SEL"));
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 0 B")) break;
    assert(f < frame_count);                          /* ESC [ D = Left, still selecting */
}

static void test_held_keys(void) {
    unsigned int f, i;
    char t[81];
    reset_script();
    type("abcdefghij"); seq("[H"); push(GAP);
    /* held Ctrl-B with Right in between: anchor stays at the first press */
    push(CTRL('b'));
    for (i = 0; i < 4; ++i) { seq("[C"); push(CTRL('b')); }
    push(GAP);                                        /* SEL 4 B: "abcd" */
    /* held Delete: the first deletes the range, the next ones single bytes */
    seq("[3~"); seq("[3~"); seq("[3~"); push(GAP);    /* "ghij" */
    /* repeated Ctrl-X after success */
    push(CTRL('a')); push(CTRL('x')); push(GAP); push(CTRL('x')); push(GAP);
    /* held Ctrl-V: three pastes */
    push(CTRL('v')); push(CTRL('v')); push(CTRL('v')); push(GAP);
    /* held Backspace with a selection: range "ij", then one byte */
    push(CTRL('b')); seq("[D"); seq("[D"); push(8); push(8); push(GAP);
    quit_discard();
    run();
    for (f = 0; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 4 B")) break;
    assert(f < frame_count && reverse_cells(&frames[f].v) == 4);
    for (; f < frame_count; ++f) { row_text(&frames[f].v, 1, t); if (!strcmp(t, "ghij")) break; }
    assert(f < frame_count);
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "CUT 4 B")) break;
    assert(f < frame_count);
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "NOTHING SELECTED")) break;
    assert(f < frame_count);
    row_text(&frames[f].v, 1, t);
    assert(t[0] == 0);
    for (; f < frame_count; ++f) { row_text(&frames[f].v, 1, t); if (!strcmp(t, "ghijghijghij")) break; }
    assert(f < frame_count && row25_is(&frames[f].v, "PASTED 4 B"));
    row_text(last_frame(), 1, t);
    assert(!strcmp(t, "ghijghijg"));
}

/* Help, Esc and PgUp/PgDn with an active selection (D6). */
static void test_help_and_paging(void) {
    unsigned int f, r, help = 0, before;
    reset_script();
    for (r = 0; r < 60; ++r) { type("line"); push(13); }
    push(GAP);
    seq("[5~"); seq("[5~"); seq("[5~"); push(GAP);    /* to the top */
    push(CTRL('b'));
    for (r = 0; r < 5; ++r) seq("[B");
    push(GAP);                                         /* SEL 25 B */
    seq("OP"); push(GAP);                              /* F1 */
    push(ESC); push(GAP); push(GAP);                   /* back to the editor */
    push(ESC); push(GAP); push(GAP);                   /* cancel */
    seq("[6~"); push(GAP);                             /* line 5 -> 28 */
    quit_discard();
    run();
    for (f = 0; f < frame_count; ++f) if (status_has(&frames[f].v, "Row 1/61")) break;
    assert(f < frame_count);
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "SEL 25 B")) break;
    assert(f < frame_count && reverse_cells(&frames[f].v) == 25);
    before = f;
    for (; f < frame_count; ++f) {
        char t[81];
        row_text(&frames[f].v, 1, t);
        if (!strcmp(t, help_text[0])) { help = f; break; }
    }
    assert(help == before + 1U);
    for (r = 0; r < HELP_ROWS; ++r) {
        char t[81];
        row_text(&frames[help].v, r + 1U, t);
        assert(!strcmp(t, help_text[r]));
    }
    /* after help: the same selection again (full frame) */
    assert(status_has(&frames[help + 1].v, "SEL 25 B"));
    assert(vt_same(&frames[help + 1].v, &frames[before].v));
    assert(reverse_cells(&frames[help + 2].v) == 0 && status_has(&frames[help + 2].v, "| READY"));
    assert(status_has(&frames[help + 3].v, "Row 29/61"));
}

/* Large clipboard operations with queued input; capacity refusal. */
static void test_large(void) {
    unsigned int f, i, overrun = 0;
    char line[64];
    reset_script();
    memset(line, 'k', 63);
    line[63] = 0;
    type(line); push(13); push(GAP);                          /* 64 B */
    for (i = 0; i < 11; ++i) {                                /* doubles to 131072 */
        push(CTRL('a')); push(CTRL('c')); push(CTRL('v'));
        if (i < 10) { type("zz"); push(GAP); push(8); push(8); }  /* queued during the paste */
        push(GAP);
    }
    push(CTRL('v')); push(GAP);                               /* refused */
    push(CTRL('a')); push(CTRL('x')); push(GAP);              /* CUT 131072 B */
    push(CTRL('v')); push(GAP);                               /* PASTED 131072 B */
    quit_discard();
    run();
    for (f = 0; f < frame_count; ++f) {
        char t[81];
        row_text(&frames[f].v, 25, t);
        if (strstr(t, "OVERRUN")) ++overrun;
    }
    assert(!overrun);
    for (f = 0; f < frame_count; ++f) if (status_has(&frames[f].v, "Used 65538/131072")) break;
    assert(f < frame_count);                                  /* "zz" typed after a 32 KiB paste */
    for (; f < frame_count; ++f) if (status_has(&frames[f].v, "Used 131072/131072")) break;
    assert(f < frame_count);
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "PASTE REFUSED: DOCUMENT FULL")) break;
    assert(f < frame_count && status_has(&frames[f].v, "DOCUMENT FULL"));
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "CUT 131072 B")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Used 0/131072"));
    for (; f < frame_count; ++f) if (row25_is(&frames[f].v, "PASTED 131072 B")) break;
    assert(f < frame_count && status_has(&frames[f].v, "Used 131072/131072"));
    printf("  kmain: pastes up to 64 KiB with queued input, 128 KiB cut/paste, no overrun\n");
}

int main(void) {
    assert(terminal_open() == 0);
    test_render_random();
    test_frame_sizes();
    assert(terminal_close(0) == 0);
    test_commands();
    test_held_keys();
    test_help_and_paging();
    test_large();
    printf("test-block-ui: OK\n");
    return 0;
}
