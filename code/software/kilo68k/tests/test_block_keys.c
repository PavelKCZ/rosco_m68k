/* Stage 4C: terminal parser for the EDIT-BLOCK keys and lone-Esc delivery
 * (terminal.c only, scripted termios). Built in the production, KILO_PERF
 * and KILO_RX_DIAGNOSTICS configurations (see Makefile). Host only. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include "terminal.h"

#define GAP (-1)          /* a timed read times out; polling sees no byte */
static int input[256];
static unsigned int input_length, input_at;
static int polling;

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) { (void)fd; memset(t, 0, sizeof(*t)); return 0; }
void cfmakeraw(struct termios *t) { t->c_iflag = t->c_oflag = t->c_lflag = 0; }
int tcsetattr(int fd, int action, const struct termios *t) {
    (void)fd; (void)action;
    polling = t->c_cc[VTIME] == 0;
    return 0;
}
int rosco_termios_read(int fd, void *data, unsigned int count) {
    (void)fd; assert(count == 1);
    if (input_at >= input_length) return 0;
    if (input[input_at] == GAP) {
        if (!polling) ++input_at;
        return 0;
    }
    *(unsigned char *)data = (unsigned char)input[input_at++];
    return 1;
}
int rosco_termios_write(int fd, const void *data, unsigned int count) {
    (void)fd; (void)data; return (int)count;
}

static void script(const int *bytes, unsigned int n) {
    memcpy(input, bytes, n * sizeof(int));
    input_length = n;
    input_at = 0;
    assert(terminal_open() == 0);
}

/* Next result of terminal_read_input_esc as an event key, KEY_NONE for a
 * byte without event, -2 for EMPTY (no byte; script end or a gap). */
static int next(void) {
    int k;
    enum terminal_input_result r = terminal_read_input_esc(&k);
    assert(r != TERMINAL_INPUT_ERROR && r != TERMINAL_INPUT_OVERRUN);
    if (r == TERMINAL_INPUT_EMPTY) return -2;
    if (r == TERMINAL_INPUT_PROGRESS) return KEY_NONE;
    return k;
}

/* Events of the whole script, ignoring PROGRESS and EMPTY. */
static unsigned int events(int *out, unsigned int max) {
    unsigned int n = 0, idle = 0;
    while (idle < 4) {
        int k = next();
        if (k == -2) { ++idle; continue; }
        idle = 0;
        if (k != KEY_NONE) { assert(n < max); out[n++] = k; }
    }
    return n;
}

#define RUN(...) do { static const int s_[] = { __VA_ARGS__ }; \
    script(s_, sizeof(s_) / sizeof(s_[0])); n = events(ev, 32); \
    assert(terminal_close(0) == 0); } while (0)

int main(void) {
    int ev[32];
    unsigned int n;
    /* Stage 4 control keys */
    RUN(1, 2, 3, 24, 22, 'a');
    assert(n == 6 && ev[0] == KEY_SELECT_ALL && ev[1] == KEY_MARK && ev[2] == KEY_COPY &&
           ev[3] == KEY_CUT && ev[4] == KEY_PASTE && ev[5] == 'a');
    /* PgUp/PgDn (CSI 5~ / 6~) and the existing sequences */
    RUN(27, '[', '5', '~', 27, '[', '6', '~', 27, '[', '3', '~', 27, '[', 'A', 27, 'O', 'P');
    assert(n == 5 && ev[0] == KEY_PAGE_UP && ev[1] == KEY_PAGE_DOWN && ev[2] == KEY_DELETE &&
           ev[3] == KEY_UP && ev[4] == KEY_HELP);
    /* Lone Esc: reported only after the timeout */
    RUN(27, GAP);
    assert(n == 1 && ev[0] == KEY_ESCAPE);
    RUN(27);                                      /* script end = timeout */
    assert(n == 1 && ev[0] == KEY_ESCAPE);
    /* A complete sequence is never an Esc */
    RUN(27, '[', 'D', GAP, 27, '[', '6', '~', GAP);
    assert(n == 2 && ev[0] == KEY_LEFT && ev[1] == KEY_PAGE_DOWN);
    /* Fragmented at the timeout: Esc, then the rest is typed text */
    RUN(27, GAP, '[', 'A');
    assert(n == 3 && ev[0] == KEY_ESCAPE && ev[1] == '[' && ev[2] == 'A');
    /* Fragment inside CSI (after '['): the sequence is quarantined, no Esc */
    RUN(27, '[', GAP, 'A', 'b');
    assert(n == 1 && ev[0] == 'b');
    /* Consecutive Esc keys: separated by timeouts -> two; back to back -> one */
    RUN(27, GAP, 27, GAP);
    assert(n == 2 && ev[0] == KEY_ESCAPE && ev[1] == KEY_ESCAPE);
    RUN(27, 27, GAP);
    assert(n == 1 && ev[0] == KEY_ESCAPE);
    /* Esc Esc [ B: the second ESC starts the arrow */
    RUN(27, 27, '[', 'B', GAP);
    assert(n == 1 && ev[0] == KEY_DOWN);
    /* Mixed: text, Esc, arrow, Ctrl-C */
    RUN('x', 27, GAP, 27, '[', 'C', 3, 'y');
    assert(n == 5 && ev[0] == 'x' && ev[1] == KEY_ESCAPE && ev[2] == KEY_RIGHT &&
           ev[3] == KEY_COPY && ev[4] == 'y');
    /* Unknown ESC family (QUIET): no Esc event, Ctrl-Q keeps priority */
    RUN(27, ']', 17, 'a', GAP, 'c');
    assert(n == 2 && ev[0] == KEY_QUIT && ev[1] == 'c');
    /* Ctrl-Q while an ESC is pending */
    RUN(27, 17, GAP);
    assert(n == 2 && ev[0] == KEY_QUIT && ev[1] == KEY_ESCAPE);
    /* HOLD after a blocking operation: an ESC arriving in HOLD is ignored
     * and the idle gap only ends HOLD (no Esc event); the next lone ESC is
     * an Esc again. */
    {
        static const int s[] = { 27, GAP, 27, GAP };
        script(s, 0);
        assert(terminal_discard_input() == 0);
        memcpy(input, s, sizeof(s));
        input_length = 4;
        input_at = 0;
        n = events(ev, 32);
        assert(n == 1 && ev[0] == KEY_ESCAPE);
        assert(input_at == 4);
        assert(terminal_close(0) == 0);
        script(s, 0);
        assert(terminal_discard_input() == 0);
        memcpy(input, s, 2 * sizeof(int));
        input_length = 2;
        input_at = 0;
        n = events(ev, 32);
        assert(n == 0);
        assert(terminal_close(0) == 0);
    }
    /* terminal_read_input (prompts, help) never reports KEY_ESCAPE */
    {
        static const int s[] = { 27, GAP, 'q' };
        int k, seen = 0, i;
        script(s, 3);
        for (i = 0; i < 6; ++i) {
            enum terminal_input_result r = terminal_read_input(&k);
            if (r == TERMINAL_INPUT_EVENT) { assert(k == 'q'); ++seen; }
        }
        assert(seen == 1);
        assert(terminal_close(0) == 0);
    }
    /* Diagnostic configurations: raw diagnostic bytes, no conflicts */
#ifdef KILO_PERF
    RUN(25, 12, 2);
    assert(n == 3 && ev[0] == 25 && ev[1] == 12 && ev[2] == KEY_MARK);
    printf("test-block-keys (KILO_PERF): Ctrl-Y=25 Ctrl-L=12 raw, Ctrl-B=KEY_MARK\n");
#elif defined(KILO_RX_DIAGNOSTICS)
    RUN(18, 20, 1, 2, 3, 22, 24, 25);
    assert(n == 7 && ev[0] == 18 && ev[1] == 20 && ev[2] == KEY_SELECT_ALL &&
           ev[3] == KEY_MARK && ev[4] == KEY_COPY && ev[5] == KEY_PASTE && ev[6] == KEY_CUT);
    printf("test-block-keys (KILO_RX_DIAGNOSTICS): Ctrl-R/Ctrl-T raw, block keys mapped\n");
#else
    RUN(25, 12, 2);                               /* Ctrl-Y, Ctrl-L ignored */
    assert(n == 1 && ev[0] == KEY_MARK);
    printf("test-block-keys (production): Ctrl-Y/Ctrl-L ignored\n");
#endif
    /* Stage 5C: Find/Replace keys and F3 in every configuration; Ctrl-K and
     * Ctrl-Z stay ignored; an F3 split by a pause is still F3. */
    RUN(6, 14, 16, 5, 9, 11, 26, 27, 'O', 'R', 27, '[', '1', '3', '~', 27, '[', '1', GAP, '3', '~');
    assert(n == 7 && ev[0] == KEY_FIND && ev[1] == KEY_FIND_NEXT && ev[2] == KEY_FIND_PREV &&
           ev[3] == KEY_REPLACE && ev[4] == KEY_TAB && ev[5] == KEY_FIND_NEXT &&
           ev[6] == KEY_FIND_NEXT);
    /* other function keys and CSI 13 with other finals are not F3 */
    RUN(27, 'O', 'Q', 27, '[', '1', '3', ';', '2', '~', 27, '[', '1', '2', '~', 'z');
    assert(n == 1 && ev[0] == 'z');
    printf("test-block-keys: Ctrl-F/N/P/E, Tab, F3 (SS3 R, CSI 13~) mapped\n");
    printf("test-block-keys: OK\n");
    return 0;
}
