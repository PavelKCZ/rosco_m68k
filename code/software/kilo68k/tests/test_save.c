/* FIO-SAVE I3/I4 integration tests: the real kmain (main.c) with terminal.c,
 * editor.c, prompt.c, open.c, save.c, fsave.c, fileio.c and docid.c, the
 * REAL fat_io_lib (host build of the L1C sources) over FAT disk images
 * (hostsd.c) and a scripted termios. Every completed frame is captured from
 * the ANSI model; row-only progress writes are checked in the raw output.
 * BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <sdfat.h>
#include "editor.h"
#include "terminal.h"
#include "docid.h"
#include "fsave.h"
#include "prompt.h"
#include "ansi.h"
#include "hostsd.h"

int kmain(void);

/* ---------------- scripted terminal (test_open.c model) ---------------- */
#define GAP (-1)           /* a timed read times out; polling sees no byte */
#define BURST (-4)         /* following bytes arrive without rate limit until UNBURST */
#define UNBURST (-5)
#define FAIL_RX (-6)       /* the read reports a transport error */
#define MAX_INPUT 16384
static int input[MAX_INPUT];
static unsigned int input_length, input_at, idle_reads;
static int polling, poll_budget, unlimited;
static struct ansi_screen screen;
static char tail6[6];
struct frame { char rows[25][81]; unsigned int row, col; };
#define MAX_FRAMES 1024
static struct frame frames[MAX_FRAMES];
static unsigned int frame_count;
static char out[1 << 20];
static unsigned int out_length;
static int inject_on_write;         /* I4: inject a burst while frame N (1-based) is sent */
static int inject_bytes, inject_char, inject_size = 600;
static unsigned int frame_begins;
static const char *inject_on_text;  /* I4: inject when this text has just been sent */
static int inject_on_write2;        /* a second burst at frame N (re-arming) */
/* A8.3: a polling read reports a transport error at a storage phase:
 * 1 = after the first SD initialisation (read-only preflight), 2 = after the
 * first media write (writable phase) */
static int fail_rx_when;

/* R1 (RV-I1I4-03), DOUBLE: fl_shutdown reports an error while the card has
 * been initialised exactly shut_fail_init times (0 = off); the forced error
 * is visible to the next fl_last_error() only. */
static uint32_t shut_fail_init;
static int forced_shut_err;
void __real_fl_shutdown(void);
int __real_fl_last_error(void);
void __wrap_fl_shutdown(void) {
    __real_fl_shutdown();
    if (shut_fail_init && hsd.inits == shut_fail_init) forced_shut_err = FL_ERR_READ;
}
int __wrap_fl_last_error(void) {
    if (forced_shut_err) { int e = forced_shut_err; forced_shut_err = 0; return e; }
    return __real_fl_last_error();
}
/* R1 (RV-I1I4-05), DOUBLE: the first fl_fwrite returns its full count but
 * leaves a non-OK rollback state (fwrite_rb_fail = that code; 0 = off). */
static int fwrite_rb_fail, forced_rb;
int __real_fl_fwrite(const void *b, int s, int c, void *f);
int __real_fl_last_rollback_error(void);
int __wrap_fl_fwrite(const void *b, int s, int c, void *f) {
    int n = __real_fl_fwrite(b, s, c, f);
    forced_rb = 0;
    if (fwrite_rb_fail && n == c) { forced_rb = fwrite_rb_fail; fwrite_rb_fail = 0; }
    return n;
}
int __wrap_fl_last_rollback_error(void) {
    if (forced_rb) { int e = forced_rb; forced_rb = 0; return e; }
    return __real_fl_last_rollback_error();
}

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) { (void)fd; memset(t, 0, sizeof(*t)); t->c_lflag = ICANON | ECHO; return 0; }
void cfmakeraw(struct termios *t) { t->c_iflag = t->c_oflag = t->c_lflag = 0; }
int tcsetattr(int fd, int action, const struct termios *t) {
    (void)fd; (void)action;
    polling = t->c_lflag == 0 && t->c_cc[VTIME] == 0;
    if (polling) poll_budget = 1;
    return 0;
}

int rosco_termios_read(int fd, void *data, unsigned int count) {
    (void)fd;
    assert(count == 1);
    /* I4: a burst arriving during TX; it is complete before any later idle
     * gap (a timed read sees it before the scripted GAP) */
    if (fail_rx_when && polling &&
        ((fail_rx_when == 1 && hsd.inits >= 1) || (fail_rx_when == 2 && hsd.writes >= 1))) {
        fail_rx_when = 0;
        return -1;
    }
    if (inject_bytes) {
        --inject_bytes;
        *(unsigned char *)data = (unsigned char)inject_char;
        return 1;
    }
    while (input_at < input_length) {
        int c = input[input_at];
        if (c == BURST) { unlimited = 1; ++input_at; continue; }
        if (c == UNBURST) { unlimited = 0; ++input_at; continue; }
        if (c == FAIL_RX) { ++input_at; return -1; }
        if (c == GAP) {
            if (polling) return 0;
            ++input_at;
            return 0;
        }
        if (polling && !unlimited) {
            if (!poll_budget) return 0;
            --poll_budget;
        }
        ++input_at;
        idle_reads = 0;
        *(unsigned char *)data = (unsigned char)c;
        return 1;
    }
    if (!polling && ++idle_reads > 200) { fprintf(stderr, "test_save: script exhausted\n"); abort(); }
    return 0;
}

static void snapshot(void) {
    struct frame *f;
    unsigned int r;
    assert(frame_count < MAX_FRAMES);
    f = &frames[frame_count++];
    for (r = 0; r < 25; ++r) { memcpy(f->rows[r], screen.cells[r], 80); f->rows[r][80] = '\0'; }
    f->row = screen.row;
    f->col = screen.col;
}

int rosco_termios_write(int fd, const void *data, unsigned int count) {
    const char *p = data;
    unsigned int i;
    (void)fd;
    for (i = 0; i < count; ++i) {
        assert(ansi_feed(&screen, p + i, 1) == 0);
        if (out_length < sizeof(out) - 1) out[out_length++] = p[i];
        memmove(tail6, tail6 + 1, 5);
        tail6[5] = p[i];
        if (memcmp(tail6, "\033[?25l", 6) == 0) {      /* a frame starts */
            ++frame_begins;
            if (inject_on_write && frame_begins == (unsigned int)inject_on_write) {
                inject_bytes = inject_size;  /* more than the 512-byte FIFO, during TX */
                inject_on_write = 0;
            }
            if (inject_on_write2 && frame_begins == (unsigned int)inject_on_write2) {
                inject_bytes = inject_size;
                inject_on_write2 = 0;
            }
        }
        if (inject_on_text) {
            size_t n = strlen(inject_on_text);
            if (out_length >= n && memcmp(out + out_length - n, inject_on_text, n) == 0) {
                inject_bytes = inject_size;
                inject_on_text = NULL;
            }
        }
        if (memcmp(tail6, "\033[?25h", 6) == 0) snapshot();
    }
    return (int)count;
}

/* ---------------- harness ---------------- */
static unsigned int cases;
static void reset(const char *image) {
    char p[256];
    input_length = input_at = idle_reads = 0;
    polling = unlimited = 0;
    ansi_init(&screen, ' ');
    memset(tail6, 0, sizeof(tail6));
    frame_count = 0;
    out_length = 0;
    out[0] = 0;
    inject_on_write = inject_bytes = 0;
    inject_on_write2 = 0;
    fail_rx_when = 0;
    shut_fail_init = 0;
    forced_shut_err = 0;
    fwrite_rb_fail = forced_rb = 0;
    inject_on_text = NULL;
    inject_size = 600;
    frame_begins = 0;
    inject_char = 'x';
    snprintf(p, sizeof(p), "build/fixtures/%s.img", image);
    hostsd_load(p);
    fsave_test_reset();
    fio_unmount();
    ++cases;
}
static void push(int c) { assert(input_length < MAX_INPUT); input[input_length++] = c; }
static void type(const char *s) { while (*s) push((unsigned char)*s++); }
#define CTRL_O 15
#define CTRL_Q 17
#define CTRL_S 19
#define CTRL_U 21
#define CTRL_W 23
#define ESC 27
#define ENTER 13
#define BS 8

static const char *row(unsigned int f, unsigned int r);
static const char *exit_line(void);
static int run_status(void) {
    int r = kmain();
    assert(screen.wraps == 0 && screen.scrolls == 0 && screen.bottom_right_writes == 0);
    assert(screen.error == 0);
    out[out_length] = 0;
    return r;
}
/* A final Ctrl-Q on a dirty document is confirmed by an idle gap and y. */
static void run(void) {
    int r;
    push(GAP); push('y');
    r = run_status();
    if (r != 0) fprintf(stderr, "kmain %d; exit '%s'; last row 25 '%s' input_at %u/%u frames %u row1 '%s'\n", r, exit_line(),
                        frame_count ? row(frame_count - 1, 25) : "", input_at, input_length, frame_count,
                        frame_count ? row(frame_count - 1, 1) : "");
    assert(r == 0);
}

static const char *row(unsigned int f, unsigned int r) {
    static char t[81];
    int n;
    assert(f < frame_count);
    memcpy(t, frames[f].rows[r - 1], 81);
    for (n = 79; n >= 0 && t[n] == ' '; --n) t[n] = '\0';
    return t;
}
static unsigned int find25(unsigned int from, const char *prefix) {
    unsigned int f;
    for (f = from; f < frame_count; ++f)
        if (strncmp(frames[f].rows[24], prefix, strlen(prefix)) == 0) return f;
    fprintf(stderr, "no frame with row 25 '%s'; last: '%s'\n", prefix, frame_count ? row(frame_count - 1, 25) : "");
    abort();
}
static int has25(const char *prefix) {
    unsigned int f;
    for (f = 0; f < frame_count; ++f)
        if (strncmp(frames[f].rows[24], prefix, strlen(prefix)) == 0) return 1;
    return 0;
}
static const char *exit_line(void) {
    static char t[81];
    int n;
    memcpy(t, screen.cells[24], 80);
    t[80] = 0;
    for (n = 79; n >= 0 && t[n] == ' '; --n) t[n] = '\0';
    return t;
}
/* every row-25 text of every frame fits 79 columns (column 80 blank) */
static void all_rows_fit(void) {
    unsigned int f;
    for (f = 0; f < frame_count; ++f) assert(frames[f].rows[24][79] == ' ');
}

#define HINT " - ^W save as  ^O open  ^Q quit"

static int docid_saved_and_clean_check(void) {
    return docid_get()->origin == DOC_SAVED && strcmp(docid_get()->name, "/T.TXT") == 0;
}

/* ---------------- I3: commands, prompts, status ---------------- */
static void test_save_as_new(void) {
    unsigned int f;
    reset("f32");
    type("hello"); push(ENTER); type("world"); push(GAP);
    push(CTRL_W); push(GAP);
    type("NOTE.TXT"); push(GAP); push(ENTER); push(GAP);
    type("!"); push(GAP); push(BS); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "NEW TEXT (NOT SAVED)" HINT);
    f = find25(f, "Save as: /");
    assert(frames[f].row == 25 && frames[f].col == 11);         /* prefill "/" */
    f = find25(f, "Save as: /NOTE.TXT");
    f = find25(f, "SAVING /NOTE.TXT - DO NOT REMOVE THE CARD");
    f = find25(f, "SAVED AND VERIFIED 11 B LF CRC=");
    assert(strcmp(row(f, 1), "hello") == 0 && strcmp(row(f, 2), "world") == 0);
    f = find25(f, "FILE /NOTE.TXT (MODIFIED)" HINT);                /* after '!' */
    f = find25(f, "FILE /NOTE.TXT (MODIFIED)" HINT);                /* BS: still modified */
    assert(strstr(out, "WRITING 1/1 KB - DO NOT REMOVE THE CARD"));  /* row-only progress */
    assert(strstr(out, "VERIFYING 1/1 KB - DO NOT REMOVE THE CARD"));
    /* the dirty quit needed the confirmation (scripted GAP y) */
    assert(strcmp(exit_line(), "Kilo68k: exited; unsaved changes discarded") == 0);
    all_rows_fit();
    hostsd_save("build/out/ui_note.img");

    /* clean after save: (SAVED) and the truthful exit text */
    reset("f32");
    type("abc"); push(GAP); push(CTRL_S); push(GAP);              /* unnamed: Save As */
    push(CTRL_U); type("/A B.TXT"); push(ENTER); push(GAP);
    type("x"); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "Save as: /");
    f = find25(f, "SAVED AND VERIFIED 3 B LF");
    f = find25(f, "FILE /A B.TXT (MODIFIED)" HINT);
    reset("f32");
    type("abc"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/C.TXT"); push(ENTER);
    push(GAP); push(GAP); push(ESC); push('['); push('C'); push(GAP); push(CTRL_Q);
    run();
    find25(0, "FILE /C.TXT (SAVED)" HINT);
    assert(strcmp(exit_line(), "Kilo68k: exited (text matches verified save)") == 0);
    printf("PASS UI-SAVE: Ctrl-W/Ctrl-S on unnamed text, prefill, progress rows, (SAVED)/(MODIFIED), exit texts\n");
}

static void test_ctrl_s_named(void) {
    unsigned int f;
    reset("f32x");
    push(CTRL_O); push(GAP); type("/N.TXT"); push(ENTER); push(GAP);
    push(GAP); push(CTRL_S); push(GAP);                         /* clean */
    type("z"); push(GAP); push(CTRL_S); push(GAP);              /* dirty */
    push(CTRL_W); push(GAP); push(ENTER); push(GAP);            /* prefill /N.TXT: exists */
    push(CTRL_W); push(GAP); push(ESC); push(GAP);              /* cancel */
    push(CTRL_Q);
    run();
    f = find25(0, "OPENED 10 B");
    f = find25(f, "NO CHANGES TO SAVE");
    f = find25(f, "OVERWRITE NOT SUPPORTED YET; USE Ctrl-W TO SAVE AS A NEW FILE");
    f = find25(f, "Save as: /N.TXT");
    assert(frames[f].col == 16);
    f = find25(f, "NOT SAVED: /N.TXT EXISTS (NO OVERWRITE); NOTHING WRITTEN");
    f = find25(f, "SAVE CANCELLED");
    assert(strcmp(row(f, 1), "znon-empty") == 0);
    assert(hsd.writes == 0);
    printf("PASS UI-CTRL-S: named clean/dirty, full-name prefill, existing target refused, Esc cancel, no write\n");
}

static void test_mixed(void) {
    unsigned int f;
    reset("f32x");
    push(CTRL_O); push(GAP); type("/MIX.TXT"); push(ENTER); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/M1.TXT"); push(ENTER); push(GAP);
    type("n"); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/M2.TXT"); push(ENTER); push(GAP);
    push(ESC); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/M3.TXT"); push(ENTER); push(GAP);
    type("y"); push(GAP); push(GAP); push(ESC); push('['); push('D'); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "Mixed line endings will be saved as LF only. Continue? (y/n)");
    f = find25(f, "SAVE CANCELLED");
    f = find25(f, "Mixed line endings");
    f = find25(f, "SAVE CANCELLED");
    f = find25(f, "Mixed line endings");
    f = find25(f, "SAVED AND VERIFIED 13 B LF");
    f = find25(f, "FILE /M3.TXT (SAVED)" HINT);
    assert(docid_get()->eol == DOC_EOL_LF);
    /* uniform CRLF is preserved without a question */
    reset("f32x");
    push(CTRL_O); push(GAP); type("/CRLF.TXT"); push(ENTER); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/C2.TXT"); push(ENTER); push(GAP); push(GAP);
    push(CTRL_Q);
    run();
    assert(!has25("Mixed"));
    find25(0, "SAVED AND VERIFIED 13 B CRLF");   /* "alpha\r\nbeta\r\n" byte-exact */
    printf("PASS UI-MIXED: mixed EOL needs y (n/Esc cancel, nothing written); CRLF preserved\n");
}

static void test_quit(void) {
    unsigned int f, i;
    /* autorepeat Ctrl-Q never confirms; n and Esc cancel; only y exits */
    reset("f32");
    type("dirty"); push(GAP); push(CTRL_Q);
    for (i = 0; i < 20; ++i) push(CTRL_Q);                     /* no gap: HOLD */
    push(GAP); push(CTRL_Q); push(GAP);                        /* ignored inside */
    type("n"); push(GAP);
    push(CTRL_Q); push(GAP); push(ESC); push(GAP);
    push(CTRL_Q); push(GAP); push('Y');
    assert(run_status() == 0);
    f = find25(0, "Unsaved changes. Discard them and quit? (y/n)");
    f = find25(f, "QUIT CANCELLED");
    f = find25(f, "Unsaved changes.");
    f = find25(f, "QUIT CANCELLED");
    f = find25(f, "Unsaved changes.");
    assert(strcmp(exit_line(), "Kilo68k: exited; unsaved changes discarded") == 0);
    /* a y already queued before the boundary is discarded */
    reset("f32");
    type("d"); push(GAP); push(BURST); push(CTRL_Q); push('y'); push(UNBURST);
    push(GAP); push(GAP); push('y');
    assert(run_status() == 0);
    find25(0, "Unsaved changes.");
    assert(input_at == input_length);
    /* Ctrl-Q in the Save As prompt: one dialog, no nested prompt */
    reset("f32");
    type("d"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_Q); push(GAP); push('y');
    assert(run_status() == 0);
    f = find25(0, "Save as: /");
    f = find25(f, "Unsaved changes.");
    for (i = f; i < frame_count; ++i) assert(strncmp(frames[i].rows[24], "Save as:", 8) != 0);
    /* clean documents exit at once, with the right texts */
    reset("f32");
    push(CTRL_Q);
    assert(run_status() == 0 && strcmp(exit_line(), "Kilo68k: exited (no text entered)") == 0);
    reset("f32x");
    push(CTRL_O); push(GAP); type("/N.TXT"); push(ENTER); push(GAP); push(GAP); push(CTRL_Q);
    assert(run_status() == 0 && strcmp(exit_line(), "Kilo68k: exited (text unchanged since Open)") == 0);
    printf("PASS UI-QUIT: Ctrl-Q autorepeat never confirms, n/Esc cancel, explicit y exits, queued y discarded, single quit level, clean exit texts\n");
}

static void test_blocked_and_partial(void) {
    unsigned int f;
    char want[80];
    /* a gate failure blocks writes for the session; Open still works */
    reset("f32x");
    type("text"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/W.TXT"); push(ENTER);
    push(GAP); push(GAP); push(ESC); push('['); push('D'); push(GAP);
    push(CTRL_W); push(GAP); push(GAP);
    push(CTRL_S); push(GAP); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP); push(CTRL_U); type("/N.TXT"); push(ENTER); push(GAP); push(GAP);
    push(ESC); push('['); push('D'); push(GAP);
    push(CTRL_Q);
    hsd.fail_write_at = 2;
    run();
    f = find25(0, "SAVE FAILED: WRITE ERROR AT LBA ");
    snprintf(want, sizeof(want), "SAVE FAILED: WRITE ERROR AT LBA %u; WRITES BLOCKED", hsd.write_log[1]);
    assert(strcmp(row(f, 25), want) == 0);
    assert(strcmp(row(f, 1), "text") == 0);                    /* RAM text kept */
    f = find25(f, "NEW TEXT (NOT SAVED) - WRITES BLOCKED  ^O open  ^Q quit");
    f = find25(f, "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC");
    f = find25(f + 1, "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC");
    f = find25(f, "OPENED 10 B");
    f = find25(f, "FILE /N.TXT - WRITES BLOCKED  ^O open  ^Q quit");
    assert(hsd.writes == 2);
    /* clean disk full: partial file kept, document stays dirty and unnamed */
    reset("f16full3");
    {
        unsigned int i;
        for (i = 0; i < 4000; ++i) {
            push(i % 40 == 39 ? ENTER : 'q');
            if (i % 32 == 31) push(GAP);    /* typing pace: no FIFO overflow */
        }
    }
    push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/FULL.TXT"); push(ENTER); push(GAP); push(GAP);
    push(ESC); push('['); push('D'); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "SAVE FAILED: DISK FULL; PARTIAL FILE KEPT, 1536 B VERIFIED");
    find25(f, "NEW TEXT (NOT SAVED)" HINT);
    assert(!fsave_writes_blocked());
    printf("PASS UI-BLOCKED/PARTIAL: WRITES BLOCKED latch, file line and refusals; Open still works; clean partial keeps the text dirty\n");
}

/* R1 (RV-I1I4-03): an unsuccessful card release is not shown as a normal
 * refusal: no "NOTHING WRITTEN", latch set, Save refused afterwards without
 * card access, read-only Open still works. REAL library + DOUBLE shutdown error. */
static void test_cleanup_failure(void) {
    unsigned int f;
    char want[80];
    uint32_t inits;
    reset("f32x");
    type("text"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/C.TXT"); push(ENTER);
    push(GAP); push(GAP); push(ESC); push('['); push('D'); push(GAP);
    push(CTRL_W); push(GAP); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP); push(CTRL_U); type("/N.TXT"); push(ENTER); push(GAP); push(GAP);
    push(CTRL_Q);
    shut_fail_init = 1;                       /* the read-only preflight */
    run();
    snprintf(want, sizeof(want), "NOT SAVED: CARD RELEASE FAILED (ERR %d); WRITES BLOCKED", FL_ERR_READ);
    f = find25(0, "NOT SAVED: CARD RELEASE FAILED");
    assert(strcmp(row(f, 25), want) == 0 && strcmp(row(f, 1), "text") == 0);
    assert(!has25("NOTHING WRITTEN"));
    f = find25(f, "NEW TEXT (NOT SAVED) - WRITES BLOCKED  ^O open  ^Q quit");
    f = find25(f, "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC");
    f = find25(f, "OPENED 10 B");
    inits = hsd.inits;
    assert(inits == 2 && hsd.writes == 0 && fsave_writes_blocked());   /* preflight + Open only */
    all_rows_fit();
    /* a full-count write with a non-OK rollback state: not a success; the
     * message reports the real rollback code, not ERR 0 */
    reset("f32");
    type("w"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/RB.TXT"); push(ENTER);
    push(GAP); push(GAP); push(CTRL_Q);
    fwrite_rb_fail = FL_ERR_CHAIN;
    run();
    snprintf(want, sizeof(want), "SAVE FAILED: WRITE ERR %d; WRITES BLOCKED", FL_ERR_CHAIN);
    f = find25(0, "SAVE FAILED: WRITE ERR ");
    assert(strcmp(row(f, 25), want) == 0 && !has25("SAVED AND VERIFIED"));
    assert(fsave_writes_blocked());
    printf("PASS UI-CLEANUP (R1, DOUBLE shutdown error): CARD RELEASE FAILED shown instead of a refusal, latch, later Save refused without card access, Open still works; a full-count write with a non-OK rollback state reports WRITE ERR <rollback code> (DOUBLE)\n");
}

static void test_long_paths(void) {
    static char longp[300];
    unsigned int i, f;
    reset("f32");
    longp[0] = '/';
    for (i = 1; i < 255; ++i) longp[i] = (char)('a' + i % 26);
    longp[255] = 0;
    type("t"); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type(longp); push(ENTER); push(GAP); push(GAP);
    push(ESC); push('['); push('D'); push(GAP);
    push(CTRL_W); push(GAP); push(ENTER); push(GAP); push(GAP);   /* prefill: exists */
    push(CTRL_Q);
    run();
    f = find25(0, "SAVING ...");
    assert(strlen(row(f, 25)) == 79);
    f = find25(f, "SAVED AND VERIFIED 1 B LF");
    f = find25(f, "FILE ...");
    assert(strlen(row(f, 25)) == 79 && strstr(row(f, 25), " (SAVED)" HINT));
    f = find25(f, "Save as: <");
    f = find25(f, "NOT SAVED: ...");
    assert(strlen(row(f, 25)) == 79 && strstr(row(f, 25), " EXISTS (NO OVERWRITE); NOTHING WRITTEN"));
    all_rows_fit();
    printf("PASS UI-LONG: 255-character paths: SAVING, file line and EXISTS texts cut to exactly 79 columns\n");
}

/* ---------------- I4: recoverable overflow ---------------- */
static void test_overrun(void) {
    unsigned int f;
    /* overflow during an editing render: recovered, text kept, no command
     * from the burst (it is all Ctrl-W/Ctrl-Q/Ctrl-O bytes) */
    reset("f32");
    type("abc"); push(GAP); type("d"); push(GAP); push(GAP); push(GAP); push(CTRL_Q);
    inject_on_write = 2;          /* while frame 2 is sent */
    inject_char = CTRL_W;
    run();

    f = find25(0, "INPUT OVERRUN: SOME KEYS WERE LOST; TEXT KEPT");
    assert(strcmp(row(f, 1), "abc") == 0);                 /* text kept */
    assert(strcmp(row(frame_count - 1, 1), "abcd") == 0);  /* typing works after the gap */
    assert(!has25("Save as:") && hsd.inits == 0);
    /* overflow during the Save As prompt: cancelled, nothing written */
    reset("f32");
    type("abc"); push(GAP); push(CTRL_W); push(GAP); push(GAP); push(GAP); push(CTRL_Q);
    inject_on_write = 3;          /* the prompt frame */
    inject_char = 'z';
    run();
    find25(0, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
    assert(hsd.inits == 0 && hsd.writes == 0);
    /* overflow during the SAVING render: cancelled before any card access */
    reset("f32");
    type("abc"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/O.TXT"); push(ENTER);
    push(GAP); push(GAP); push(GAP); push(CTRL_Q);
    inject_on_text = "SAVING /O.TXT";
    inject_char = CTRL_S;
    run();
    find25(0, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
    assert(!has25("SAVED") && hsd.inits == 0 && hsd.writes == 0);
    /* a burst of 'y' overflowing while the quit dialog is sent arrives in
     * HOLD (the dialog's input boundary): coalesced silently, never a
     * confirmation; only the explicit y after the idle gap exits */
    reset("f32");
    type("q"); push(GAP); push(CTRL_Q); push(GAP); push(GAP); push(CTRL_Q); push(GAP); push('n');
    push(GAP); push(CTRL_Q); push(GAP);
    inject_on_write = 3;          /* the dialog frame */
    inject_char = 'y';
    run();
    f = find25(0, "Unsaved changes.");
    f = find25(f, "QUIT CANCELLED");                 /* the scripted n, not the burst */
    assert(strcmp(row(f, 1), "q") == 0 && input_at == input_length);
    assert(!has25("INPUT OVERRUN"));
    /* repeated overflows inside one HOLD episode give one event; after the
     * idle gap a new overflow raises a new event (re-arming) */
    reset("f32");
    type("r"); push(GAP); push(GAP); type("s"); push(GAP); push(GAP); push(GAP); push(CTRL_Q);
    inject_on_write = 2;
    inject_size = 3000;           /* about six FIFO fills in one HOLD episode */
    inject_char = 'k';
    run();
    {
        unsigned int n = 0;
        for (f = 0; f < frame_count; ++f) n += strncmp(frames[f].rows[24], "INPUT OVERRUN", 13) == 0;
        assert(n == 1);
        assert(strcmp(row(frame_count - 1, 1), "rs") == 0);
    }
    reset("f32");
    type("r"); push(GAP); push(GAP); type("s"); push(GAP); push(GAP); push(GAP); push(CTRL_Q);
    inject_on_write = 2;
    inject_on_write2 = 4;         /* frames: 1 initial, 2 r, 3 overrun message, 4 s (HOLD ended) */
    inject_char = 'k';
    run();
    {
        unsigned int n = 0;
        for (f = 0; f < frame_count; ++f) n += strncmp(frames[f].rows[24], "INPUT OVERRUN", 13) == 0;
        assert(n == 2);
    }
    /* overflow during storage (a burst while a progress row is sent) is
     * absorbed: storage completes, the verified save stands, no command */
    reset("f32");
    type("s"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/S.TXT"); push(ENTER);
    push(GAP); push(GAP); push(ESC); push('['); push('D'); push(GAP); push(CTRL_Q);
    inject_on_text = "WRITING 1/1 KB";
    inject_size = 2000;
    inject_char = CTRL_W;
    run();
    f = find25(0, "SAVED AND VERIFIED 1 B LF");
    find25(f, "FILE /S.TXT (SAVED)" HINT);
    assert(!has25("INPUT OVERRUN") && !fsave_writes_blocked());
    assert(strcmp(exit_line(), "Kilo68k: exited (text matches verified save)") == 0);
    printf("PASS UI-OVERRUN: recoverable FIFO overflow in editing, prompts, SAVING render and quit dialog; burst commands ignored; text kept\n");
}

static void test_transport_failure(void) {
    /* A8.3, writable phase: the storage sequence completes and verifies,
     * the commit happens, then the fatal exit reports the verified save */
    reset("f32");
    type("v"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/T.TXT"); push(ENTER);
    push(GAP);
    fail_rx_when = 2;
    assert(run_status() == 1);
    assert(strcmp(exit_line(), "Kilo68k: terminal error; text matches verified save") == 0);
    assert(docid_saved_and_clean_check());
    /* A8.3, read-only preflight: refused (no write), fatal exit, unsaved */
    reset("f32");
    type("v"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/T.TXT"); push(ENTER);
    push(GAP);
    fail_rx_when = 1;
    assert(run_status() == 1 && hsd.writes == 0);
    assert(strcmp(exit_line(), "Kilo68k: terminal error; unsaved changes lost") == 0);
    /* before any card access */
    reset("f32");
    type("v"); push(GAP); push(CTRL_W); push(GAP); push(FAIL_RX);
    assert(run_status() == 1 && hsd.inits == 0);
    assert(strcmp(exit_line(), "Kilo68k: terminal error; unsaved changes lost") == 0);
    printf("PASS UI-TRANSPORT (A8.3): failure in the writable phase completes, verifies and commits; in the read-only preflight it refuses with no write; before card access nothing is touched; truthful fatal exit texts\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(system("mkdir -p build/out") == 0);
    test_save_as_new();
    test_ctrl_s_named();
    test_mixed();
    test_quit();
    test_blocked_and_partial();
    test_long_paths();
    test_cleanup_failure();
#ifndef KILO_TEST_I3_ONLY
    test_overrun();
    test_transport_failure();
#endif
    hostsd_free();
    printf("save integration tests passed: %u runs\n", cases);
    return 0;
}
