/* Stage 5B EDIT-FIND: operation-scoped input mode and the cancellation
 * scanner (terminal.c only) with a scripted termios and a test clock.
 * Covers the FIFO/scanner/parser boundary (B-R1), lone Esc versus escape
 * sequences, clock wraparound, entry/exit and error paths, FIFO safety
 * under continuous input and the typed-ahead confirmation barrier. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include "terminal.h"

/* ---- scripted termios: bytes become available when pushed ---- */
#define QCAP 70000U
static unsigned char queue[QCAP];
static unsigned int q_head, q_tail;
static int polling, fail_set_after = -1, fail_read_after = -1;
static unsigned long tcset_calls, reads;

static void push(const char *s, unsigned int n) {
    while (n--) { assert(q_tail < QCAP); queue[q_tail++] = (unsigned char)*s++; }
}
#define PUSH(lit) push(lit, sizeof(lit) - 1U)
static unsigned int pending(void) { return q_tail - q_head; }

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) { (void)fd; memset(t, 0, sizeof(*t)); return 0; }
void cfmakeraw(struct termios *t) { t->c_iflag = t->c_oflag = t->c_lflag = 0; }
int tcsetattr(int fd, int action, const struct termios *t) {
    (void)fd; (void)action;
    ++tcset_calls;
    if (fail_set_after >= 0 && fail_set_after-- == 0) return -1;
    polling = t->c_cc[VTIME] == 0;
    return 0;
}
int rosco_termios_read(int fd, void *data, unsigned int count) {
    (void)fd; assert(count == 1);
    ++reads;
    if (fail_read_after >= 0 && fail_read_after-- == 0) return -1;
    if (q_head == q_tail) return 0;          /* polling: nothing; timed: timeout */
    *(unsigned char *)data = queue[q_head++];
    return 1;
}
int rosco_termios_write(int fd, const void *data, unsigned int count) {
    (void)fd; (void)data; return (int)count;
}

/* ---- test clock ---- */
static uint32_t now_ticks;
static uint32_t test_clock(void) { return now_ticks; }

static void reset(void) {
    q_head = q_tail = 0;
    fail_set_after = fail_read_after = -1;
    now_ticks = 1000;
    assert(terminal_open() == 0);
    assert(!polling);
}
static void finish(void) { assert(terminal_close(0) == 0); assert(!terminal_op_active()); }

/* Key events from the normal input path until the queue is empty and a
 * timeout has been seen (the timeout resolves a pending lone Esc). */
static unsigned int events(int *out, unsigned int max) {
    unsigned int n = 0, empty = 0;
    while (empty < 3) {
        int k;
        enum terminal_input_result r = terminal_read_input_esc(&k);
        assert(r != TERMINAL_INPUT_ERROR && r != TERMINAL_INPUT_OVERRUN);
        if (r == TERMINAL_INPUT_EMPTY) { ++empty; continue; }
        empty = 0;
        if (r == TERMINAL_INPUT_EVENT) { assert(n < max); out[n++] = k; }
    }
    return n;
}

/* Queue bytes into the software FIFO through the normal service path. */
static void into_fifo(void) {
    while (pending()) assert(terminal_service_rx() == 0);
}

static unsigned long checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)

int main(void) {
    int ev[64];
    unsigned int n;
    unsigned long before;

    /* 1. entry/exit: one mode switch each way, pump-only services */
    reset();
    before = tcset_calls;
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    CHECK(polling && terminal_op_active() && tcset_calls == before + 1U);
    PUSH("abc");
    CHECK(terminal_service_rx() == 0 && terminal_op_service() == 0);
    CHECK(tcset_calls == before + 1U && pending() == 0);
    CHECK(terminal_op_end() == 0 && !polling && !terminal_op_active());
    CHECK(tcset_calls == before + 2U);
    CHECK(events(ev, 64) == 0);              /* typed bytes were dropped */
    PUSH("x");
    CHECK(events(ev, 64) == 1 && ev[0] == 'x');
    finish();

    /* 2. a lone Esc cancels after > 100 ms, not before */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    now_ticks += 10U;                        /* 100 ms: not yet (> 100 ms) */
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    now_ticks += 1U;                         /* 110 ms */
    CHECK(terminal_op_service() == 0 && terminal_op_cancelled());
    CHECK(terminal_op_end() == 0 && !terminal_op_cancelled());
    CHECK(events(ev, 64) == 0);              /* the Esc was consumed */
    finish();

    /* 3. clock wraparound during the Esc wait */
    reset();
    now_ticks = 0xFFFFFFFAUL;
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0);
    now_ticks += TERMINAL_OP_ESC_TICKS - 1U;  /* wrapped past zero */
    CHECK(now_ticks < 0xFFFFFFFAUL && terminal_op_service() == 0 && !terminal_op_cancelled());
    now_ticks += 1U;
    CHECK(terminal_op_service() == 0 && terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    finish();

    /* 4. escape sequences never cancel: whole, split over services with
     * long pauses inside, function keys, an ESC restarting a sequence */
    {
        static const char *const seqs[] = { "\033[A", "\033OP", "\033[11~", "\033[5~",
                                             "\033[\033[B", "\033O\033[3~" };
        unsigned int s, i;
        for (s = 0; s < sizeof(seqs) / sizeof(seqs[0]); ++s) {
            reset();
            CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
            for (i = 0; seqs[s][i]; ++i) {
                push(&seqs[s][i], 1);
                CHECK(terminal_op_service() == 0);
                /* a byte after ESC arrives within the gap */
                now_ticks += seqs[s][i] == '\033' ? TERMINAL_OP_ESC_TICKS - 1U : 50U;
                CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
            }
            CHECK(terminal_op_end() == 0);
            PUSH("y");
            n = events(ev, 64);
            CHECK(n == 1 && ev[0] == 'y');  /* no fragment, nothing lost after */
            finish();
        }
    }

    /* 5. hand-over at the end: an unfinished sequence is swallowed by the
     * parser, a pending ESC becomes the lone-Esc key, quiet state holds */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033[1");
    CHECK(terminal_op_service() == 0);
    CHECK(terminal_op_end() == 0);
    PUSH("1~z");                             /* rest of F1, then z */
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == 'z');
    finish();

    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == KEY_ESCAPE);
    finish();

    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0);
    CHECK(terminal_op_end() == 0);
    PUSH("[D");                              /* the arrow completes afterwards */
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == KEY_LEFT);
    finish();

    reset();                                 /* SS3 split at the end: F1's P swallowed */
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033O");
    CHECK(terminal_op_service() == 0);
    CHECK(terminal_op_end() == 0);
    PUSH("Pz");
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == 'z');
    finish();

    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033x");                           /* unknown ESC family: quiet */
    CHECK(terminal_op_service() == 0);
    now_ticks += 100U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    PUSH("q");
    CHECK(events(ev, 64) == 1 && ev[0] == 'q');
    finish();

    /* 6. B-R1: bytes already in the software FIFO are scanned first, in
     * order, together with the parser state; never replayed afterwards */
    reset();
    PUSH("ab\033[");                         /* queued before the command */
    into_fifo();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("Acd");                             /* the final byte arrives later */
    CHECK(terminal_op_service() == 0);
    now_ticks += 200U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    PUSH("e");
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == 'e');           /* no a, b, A, c, d; no reordering */
    finish();

    reset();                                 /* FIFO: ESC [ 1; op: 1 ~; after: z */
    PUSH("\033[1");
    into_fifo();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("1");
    CHECK(terminal_op_service() == 0);
    CHECK(terminal_op_end() == 0);
    PUSH("~z");
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == 'z');
    finish();

    reset();                                 /* lone ESC queued before the command */
    PUSH("k\033");
    into_fifo();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    now_ticks += TERMINAL_OP_ESC_TICKS;
    CHECK(terminal_op_service() == 0 && terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    CHECK(events(ev, 64) == 0);
    finish();

    reset();                                 /* queued ESC + arrow arriving in the op */
    PUSH("\033");
    into_fifo();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("[B");
    CHECK(terminal_op_service() == 0);
    now_ticks += 100U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    CHECK(events(ev, 64) == 0);
    finish();

    /* 7. Ctrl-Q is dropped and never changes the scanner state */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\021\033\021[C\021");
    CHECK(terminal_op_service() == 0);
    now_ticks += 100U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    CHECK(events(ev, 64) == 0);
    finish();

    reset();                                 /* ESC, Ctrl-Q: the Esc stays pending */
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033\021");
    CHECK(terminal_op_service() == 0);
    now_ticks += 11U;
    CHECK(terminal_op_service() == 0 && terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    finish();

    /* 8. DISCARD mode never cancels; HOLD before the op is kept */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_DISCARD, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0);
    now_ticks += 100U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    CHECK(events(ev, 64) == 0);
    finish();

    reset();
    CHECK(terminal_discard_input() == 0);    /* HOLD */
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");                            /* HOLD ignores ESC: no cancel */
    CHECK(terminal_op_service() == 0);
    now_ticks += 5U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);
    PUSH("w");                               /* still HOLD: ignored */
    {
        int k;
        enum terminal_input_result r = terminal_read_input(&k);
        CHECK(r == TERMINAL_INPUT_PROGRESS);
    }
    CHECK(events(ev, 64) == 0);
    finish();

    reset();                                 /* HOLD, ESC, a long gap: no cancel */
    CHECK(terminal_discard_input() == 0);
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("\033");
    CHECK(terminal_op_service() == 0);
    now_ticks += 50U;
    CHECK(terminal_op_service() == 0 && !terminal_op_cancelled());
    CHECK(terminal_op_end() == 0);           /* the idle gap ended HOLD */
    PUSH("v");
    CHECK(events(ev, 64) == 1 && ev[0] == 'v');
    finish();

    /* 9. continuous input during a long operation: the software FIFO never
     * grows and no overrun is raised (60000 bytes, arrows and text) */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    {
        unsigned int i;
        for (i = 0; i < 6000U; ++i) {
            PUSH("\033[Aabcdefg");
            if (i % 3U == 0) CHECK(terminal_op_service() == 0);
            ++now_ticks;
        }
        while (pending()) CHECK(terminal_op_service() == 0);
    }
    CHECK(!terminal_op_cancelled() && !terminal_overrun_pending());
    CHECK(terminal_op_end() == 0 && !terminal_overrun_pending());
    {
        int k;
        CHECK(terminal_poll_input(&k) == TERMINAL_INPUT_EMPTY);   /* nothing queued */
    }
    finish();

    /* 10. prompts and output are refused inside the mode (not latched) */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    {
        int k;
        CHECK(terminal_read_input(&k) == TERMINAL_INPUT_ERROR);
        CHECK(terminal_poll_input(&k) == TERMINAL_INPUT_ERROR);
        CHECK(terminal_read_input_esc(&k) == TERMINAL_INPUT_ERROR);
        CHECK(terminal_write("x", 1) == -1);
        CHECK(terminal_discard_input() == -1);
        CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == -1);   /* no nesting */
    }
    CHECK(terminal_op_end() == 0);
    CHECK(terminal_op_end() == -1);          /* not active */
    CHECK(terminal_write("x", 1) == 0);
    PUSH("m");
    CHECK(events(ev, 64) == 1 && ev[0] == 'm');
    CHECK(terminal_op_begin(0, test_clock) == -1 && terminal_op_begin(TERMINAL_OP_SCAN, NULL) == -1);
    CHECK(terminal_op_service() == -1 && !terminal_op_cancelled());
    finish();

    /* 11. error paths: failed switch at entry, failed pump, failed restore */
    reset();
    fail_set_after = 0;
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == -1 && !terminal_op_active());
    CHECK(!polling);                         /* restoration attempted */
    CHECK(terminal_service_rx() == -1);      /* latched */
    CHECK(terminal_close(0) != 0);

    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    fail_read_after = 0;
    PUSH("a");
    CHECK(terminal_service_rx() == -1);
    CHECK(terminal_op_end() == -1 && !terminal_op_active() && !polling);
    CHECK(terminal_close(0) != 0);

    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    fail_set_after = 0;
    CHECK(terminal_op_end() == -1 && !terminal_op_active());
    CHECK(terminal_service_rx() == -1);
    CHECK(terminal_close(0) != 0);

    reset();                                 /* close inside the mode (fatal path) */
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    CHECK(terminal_close(1) != 0 && !terminal_op_active());

    /* 12. repeated entry and exit leaves no state behind */
    reset();
    {
        unsigned int i;
        for (i = 0; i < 2000U; ++i) {
            CHECK(terminal_op_begin(i & 1U ? TERMINAL_OP_DISCARD : TERMINAL_OP_SCAN, test_clock) == 0);
            if (i % 7U == 0) PUSH("\033[C");
            CHECK(terminal_op_service() == 0);
            CHECK(terminal_op_end() == 0 && !polling && !terminal_op_active());
        }
    }
    PUSH("r");
    CHECK(events(ev, 64) == 1 && ev[0] == 'r');
    finish();

    /* 13. typed-ahead confirmation: after the preflight the input boundary
     * (HOLD) ignores a 'y' sent without an idle gap; a later 'y' counts */
    reset();
    CHECK(terminal_op_begin(TERMINAL_OP_SCAN, test_clock) == 0);
    PUSH("yy");                              /* during the count */
    CHECK(terminal_op_service() == 0);
    CHECK(terminal_op_end() == 0);
    PUSH("y");                               /* queued right after: drained */
    CHECK(terminal_discard_input() == 0 && pending() == 0);
    PUSH("y");                               /* still within the burst: ignored */
    {
        int k;
        CHECK(terminal_read_input(&k) == TERMINAL_INPUT_PROGRESS);
    }
    n = events(ev, 64);
    CHECK(n == 0);
    PUSH("y");
    n = events(ev, 64);
    CHECK(n == 1 && ev[0] == 'y');
    finish();

    printf("test_find_rx: %lu checks passed\n", checks);
    return 0;
}
