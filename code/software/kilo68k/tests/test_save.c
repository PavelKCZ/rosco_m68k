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
#include "fileio.h"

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
    type("z"); push(GAP); push(CTRL_S); push(GAP); push(GAP);   /* dirty: Stage 3D replace */
    push(CTRL_W); push(GAP); push(ENTER); push(GAP);            /* prefill /N.TXT: exists */
    push(CTRL_W); push(GAP); push(ESC); push(GAP);              /* cancel */
    push(CTRL_Q);
    run();
    f = find25(0, "OPENED 10 B");
    f = find25(f, "NO CHANGES TO SAVE");
    f = find25(f, "SAVED AND VERIFIED 11 B LF CRC=");
    f = find25(f, "Save as: /N.TXT");
    assert(frames[f].col == 16);
    f = find25(f, "NOT SAVED: /N.TXT EXISTS (NO OVERWRITE); NOTHING WRITTEN");
    f = find25(f, "SAVE CANCELLED");
    assert(strcmp(row(f, 1), "znon-empty") == 0);
    printf("PASS UI-CTRL-S: named clean (no change), named dirty (verified replace), full-name prefill, existing target refused, Esc cancel\n");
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

/* ---------------- Stage 3C: on-disk identity with the REAL library ---------------- */
/* The entry and raw bytes of path on the current image (read-only attach). */
static void truth(const char *path, struct doc_disk *t) {
    static unsigned char buf[512];
    struct fl_lookup_result lk;
    void *f;
    int n;
    fio_unmount();
    fl_shutdown();
    assert(fl_attach_media(fio_media_read, NULL) == FAT_INIT_OK);
    assert(fl_lookup(path, FL_LOOKUP_STRICT, &lk) == 0 && lk.kind == FL_LOOKUP_FILE);
    memset(t, 0, sizeof(*t));
    t->valid = 1;
    t->attr = lk.attr;
    memcpy(t->sfn, lk.sfn, 11);
    t->size = lk.size;
    t->start_cluster = lk.start_cluster;
    f = fl_fopen(path, "r");
    assert(f);
    while ((n = fl_fread(buf, 1, sizeof(buf), f)) > 0) t->crc32 = fio_crc32(t->crc32, buf, (uint32_t)n);
    assert(fl_fclose(f) == 0);
    fl_shutdown();
}

static int disk_same(const struct doc_disk *a, const struct doc_disk *b) {
    return docid_disk_compare(a, b, 1) == DOC_DISK_MATCH && a->attr == b->attr;
}

static void open_cmd(const char *path) {
    push(CTRL_O); push(GAP); push(CTRL_U); type(path); push(ENTER); push(GAP); push(GAP);
}

static void test_disk_identity(void) {
    struct doc_disk t, base;
    const struct docid *d = docid_get();
    static const char crlf_raw[] = "alpha\r\nbeta\r\n";

    /* Open: raw baseline of a CRLF file, real entry metadata; quit clean */
    reset("f32x");
    open_cmd("/crlf.txt");                                  /* case-insensitive name */
    push(CTRL_Q);
    run();
    find25(0, "OPENED 11 B");
    truth("/CRLF.TXT", &t);
    assert(d->disk.valid && disk_same(&d->disk, &t) && d->origin == DOC_OPENED);
    assert(d->disk.size == 13 && d->disk.crc32 == fio_crc32(0, crlf_raw, 13) && d->disk.start_cluster >= 2);
    assert(memcmp(d->disk.sfn, "CRLF    TXT", 11) == 0 && !d->disk.legacy);
    base = d->disk;

    /* Edits, cancelled and refused Save As, failed and cancelled Open keep it */
    reset("f32x");
    open_cmd("/CRLF.TXT");
    type("x"); push(GAP); push(ENTER); push(GAP); push(BS); push(GAP);
    push(CTRL_W); push(GAP); push(ESC); push(GAP); push(GAP);               /* cancelled */
    push(CTRL_W); push(GAP); push(ENTER); push(GAP); push(GAP);             /* exists: refused */
    push(CTRL_O); push(GAP); type("y"); push(GAP); push(CTRL_U); type("/MISSING.TXT"); push(ENTER);
    push(GAP); push(GAP);                                                   /* failed Open */
    push(CTRL_O); push(GAP); type("y"); push(GAP); push(ESC); push(GAP); push(GAP);   /* cancelled */
    push(CTRL_Q);
    run();
    find25(0, "SAVE CANCELLED");
    find25(0, "NOT SAVED: /CRLF.TXT EXISTS (NO OVERWRITE); NOTHING WRITTEN");
    find25(0, "OPEN FAILED: CANNOT OPEN FILE; TEXT UNCHANGED");
    find25(0, "OPEN CANCELLED");
    assert(disk_same(&d->disk, &base) && d->origin == DOC_OPENED && strcmp(d->name, "/CRLF.TXT") == 0);
    assert(hsd.writes == 0);

    /* Save As of the edited CRLF document: baseline of the new file as written */
    reset("f32x");
    open_cmd("/CRLF.TXT");
    type("x"); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/NEW.TXT"); push(ENTER); push(GAP); push(GAP);
    push(CTRL_Q);
    run();
    find25(0, "SAVED AND VERIFIED 14 B CRLF");
    truth("/NEW.TXT", &t);
    assert(disk_same(&d->disk, &t) && d->origin == DOC_SAVED && strcmp(d->name, "/NEW.TXT") == 0);
    assert(t.size == 14 && t.crc32 == fio_crc32(0, "xalpha\r\nbeta\r\n", 14));
    assert(memcmp(d->disk.sfn, "NEW     TXT", 11) == 0 && d->disk.start_cluster != base.start_cluster);

    /* Mixed file: raw baseline of the mixed bytes; confirmed Save As as LF */
    reset("f32x");
    open_cmd("/MIX.TXT");
    push(CTRL_Q);
    run();
    truth("/MIX.TXT", &t);
    assert(disk_same(&d->disk, &t) && t.crc32 == fio_crc32(0, "one\ntwo\r\nthree", 14));
    reset("f32x");
    open_cmd("/MIX.TXT");
    push(CTRL_W); push(GAP); push(CTRL_U); type("/LF.TXT"); push(ENTER); push(GAP); push(GAP);
    type("y"); push(GAP); push(GAP);
    push(CTRL_Q);
    run();
    find25(0, "SAVED AND VERIFIED 13 B LF");
    truth("/LF.TXT", &t);
    assert(disk_same(&d->disk, &t) && t.crc32 == fio_crc32(0, "one\ntwo\nthree", 13));

    /* Another Open replaces the baseline; empty file: start cluster 0; long name */
    reset("f32x");
    open_cmd("/CRLF.TXT");
    open_cmd("/E.TXT");
    push(CTRL_Q);
    run();
    truth("/E.TXT", &t);
    assert(disk_same(&d->disk, &t) && t.size == 0 && t.start_cluster == 0 && t.crc32 == 0);
    reset("f32x");
    open_cmd("/a long filename.txt");
    push(CTRL_Q);
    run();
    truth("/a long filename.txt", &t);
    assert(disk_same(&d->disk, &t) && memcmp(d->disk.sfn, "ALONGF~1TXT", 11) == 0);

    /* A failed (gate) Save As after Open keeps the Open baseline */
    reset("f32x");
    open_cmd("/CRLF.TXT");
    type("q"); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/W.TXT"); push(ENTER); push(GAP); push(GAP);
    push(CTRL_Q);
    hsd.fail_write_at = 2;
    run();
    find25(0, "SAVE FAILED: WRITE ERROR AT LBA ");
    assert(disk_same(&d->disk, &base) && d->origin == DOC_OPENED && strcmp(d->name, "/CRLF.TXT") == 0);

    /* A partial Save As (clean disk full) on an unnamed document: no baseline */
    reset("f16full3");
    {
        unsigned int i;
        for (i = 0; i < 4000; ++i) {
            push(i % 40 == 39 ? ENTER : 'q');
            if (i % 32 == 31) push(GAP);
        }
    }
    push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/FULL.TXT"); push(ENTER); push(GAP); push(GAP);
    push(CTRL_Q);
    run();
    find25(0, "SAVE FAILED: DISK FULL; PARTIAL FILE KEPT");
    assert(!d->disk.valid && d->name[0] == 0 && d->origin == DOC_NEW);
    printf("PASS 3C-IDENTITY: Open/Save As baselines equal the real entries and raw bytes; edits, cancel, refusal, failed Open, gate failure keep them; partial save gives none\n");
}

/* ---------------- Stage 3D: verified replacement (REAL library) ---------------- */
const struct fsave_replace_report *save_test_replace_report(void);
#define RR save_test_replace_report()

/* Direct library access to the image (setup/inspection only; bypasses the
 * SD layer, so hsd counters are not touched). */
static int h_read(uint32 lba, uint8 *buf, uint32 n) {
    if (lba + n > hsd.sectors) return 0;
    memcpy(buf, hsd.img + (size_t)lba * 512U, (size_t)n * 512U);
    return 1;
}
static int h_write(uint32 lba, uint8 *buf, uint32 n) {
    if (lba + n > hsd.sectors) return 0;
    memcpy(hsd.img + (size_t)lba * 512U, buf, (size_t)n * 512U);
    return 1;
}
static struct fl_geometry hgeo;
static void lib_begin(int writable) {
    fio_unmount();
    fl_shutdown();
    assert(fl_attach_media(h_read, writable ? h_write : NULL) == FAT_INIT_OK);
    assert(fl_get_geometry(&hgeo) == 0);
}
static void lib_end(void) { fl_shutdown(); }

static void lib_make(const char *path, const char *data, uint32_t n) {
    void *h = fl_fcreate(path);
    assert(h);
    if (n) assert(fl_fwrite(data, 1, (int)n, h) == (int)n);
    assert(fl_fclose(h) == 0);
}

/* 1 if path exists (any kind); the entry in *lk */
static int lib_lookup(const char *path, struct fl_lookup_result *lk) {
    assert(fl_lookup(path, FL_LOOKUP_STRICT, lk) == 0);
    return lk->kind != FL_LOOKUP_NONE;
}

static uint32_t lib_read(const char *path, unsigned char *buf, uint32_t max) {
    void *f = fl_fopen(path, "r");
    int n;
    assert(f);
    n = fl_fread(buf, 1, (int)max, f);
    assert(fl_fclose(f) == 0);
    return n < 0 ? 0 : (uint32_t)n;
}

static uint32_t fat_entry(uint32_t c) {
    const unsigned char *f = hsd.img + (size_t)hgeo.fat_active_lba * 512U;
    if (hgeo.fat_type == 16) return (uint32_t)(f[c * 2] | f[c * 2 + 1] << 8);
    return ((uint32_t)f[c * 4] | (uint32_t)f[c * 4 + 1] << 8 | (uint32_t)f[c * 4 + 2] << 16 |
            (uint32_t)f[c * 4 + 3] << 24) & 0x0FFFFFFFUL;
}
static unsigned chain(uint32_t start, uint32_t *list, unsigned max) {
    unsigned n = 0;
    uint32_t eoc = hgeo.fat_type == 16 ? 0xFFF8U : 0x0FFFFFF8UL;
    while (start >= 2 && start < eoc && n < max) { list[n++] = start; start = fat_entry(start); }
    return n;
}

/* Byte offset of the live short entry with this name (unique) in the image. */
static size_t entry_off(const uint8_t *sfn) {
    size_t off, found = 0;
    int n = 0;
    for (off = (size_t)hgeo.lba_begin * 512U; off + 32 <= (size_t)hsd.sectors * 512U; off += 32)
        if (memcmp(hsd.img + off, sfn, 11) == 0 && hsd.img[off + 11] != 0x0F && hsd.img[off] != 0xE5) {
            found = off; ++n;
        }
    assert(n == 1);
    return found;
}

struct before { struct fl_lookup_result lk; uint32_t chain[2048]; unsigned n; uint32_t other_crc; };
static struct before pre;

static void snap_before(const char *path, const char *other) {
    static unsigned char buf[300000];
    struct fl_lookup_result o;
    lib_begin(0);
    assert(lib_lookup(path, &pre.lk) && pre.lk.kind == FL_LOOKUP_FILE);
    pre.n = chain(pre.lk.start_cluster, pre.chain, 2048);
    pre.other_crc = 0;
    if (other) {
        assert(lib_lookup(other, &o));
        pre.other_crc = fio_crc32(0, buf, lib_read(other, buf, sizeof(buf)));
    }
    lib_end();
}

/* After a successful replacement: content, name/SFN kept, identity, TMP gone,
 * old chain free, unrelated file unchanged. */
static void check_replaced(const char *path, const char *tmp, const char *want, uint32_t want_n,
                           const char *other) {
    static unsigned char buf[300000];
    struct fl_lookup_result lk, t;
    const struct docid *d = docid_get();
    unsigned i;
    uint32_t n;
    lib_begin(0);
    assert(lib_lookup(path, &lk) && lk.kind == FL_LOOKUP_FILE);
    assert(memcmp(lk.sfn, pre.lk.sfn, 11) == 0 && lk.attr == pre.lk.attr);
    n = lib_read(path, buf, sizeof(buf));
    assert(n == want_n && lk.size == want_n && memcmp(buf, want, want_n) == 0);
    assert(!lib_lookup(tmp, &t));
    for (i = 0; i < pre.n; ++i) assert(fat_entry(pre.chain[i]) == 0);     /* old chain released */
    assert(want_n == 0 ? lk.start_cluster == 0 : lk.start_cluster != pre.lk.start_cluster || pre.n == 0);
    if (other) assert(fio_crc32(0, buf, lib_read(other, buf, sizeof(buf))) == pre.other_crc);
    lib_end();
    assert(d->origin == DOC_SAVED && strcmp(d->name, path) == 0 && d->disk.valid);
    assert(d->disk.size == want_n && d->disk.crc32 == fio_crc32(0, want, want_n) &&
           d->disk.start_cluster == lk.start_cluster && memcmp(d->disk.sfn, pre.lk.sfn, 11) == 0);
    assert(RR->status == FREP_OK && !fsave_writes_blocked());
}

static void open_edit_save(const char *path, const char *keys) {
    open_cmd(path);
    if (keys) { type(keys); push(GAP); }
    push(CTRL_S); push(GAP); push(GAP);
}

static void setup_fragmented(void) {
    static char a[65536], b[65536];
    void *ha, *hb;
    uint32_t c = (uint32_t)hgeo.sectors_per_cluster * 512U, oa = 0, ob = 0, i;
    for (i = 0; i < sizeof(a); ++i) { a[i] = (char)('a' + i % 26); b[i] = (char)('A' + i % 26); }
    for (i = 79; i < sizeof(a); i += 80) a[i] = b[i] = '\n';
    assert(6U * c <= sizeof(a));
    ha = fl_fcreate("/FRAGA.TXT"); hb = fl_fcreate("/FRAGB.TXT");
    assert(ha && hb);
    while (oa < 6U * c || ob < 4U * c) {
        if (oa < 6U * c) { assert(fl_fwrite(a + oa, 1, (int)c, ha) == (int)c); oa += c; }
        if (ob < 4U * c) { assert(fl_fwrite(b + ob, 1, (int)c, hb) == (int)c); ob += c; }
    }
    assert(fl_fclose(ha) == 0 && fl_fclose(hb) == 0);
    assert(fl_createdirectory("/Sub dir") == 1);
    lib_make("/Sub dir/A long name in a subdirectory.txt", "line one\nline two\n", 18);
}

static void test_replace_success(void) {
    static char big[12000];
    unsigned i;
    /* shorter (dirty after deletions), unrelated file kept */
    reset("f32x");
    snap_before("/N.TXT", "/CRLF.TXT");
    open_cmd("/N.TXT");
    push(ESC); push('['); push('3'); push('~'); push(GAP);              /* Delete: 'n' */
    push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    run();
    find25(0, "SAVED AND VERIFIED 9 B LF CRC=");
    check_replaced("/N.TXT", "/KILOSAVE.TMP", "on-empty\n", 9, "/CRLF.TXT");
    assert(strcmp(exit_line(), "Kilo68k: exited (text matches verified save)") == 0);
    assert(RR->x.w.attempted == 2);                                        /* W1, W2 */
    hostsd_save("build/out/r_short.img");

    /* longer (several clusters), CRLF kept */
    reset("f32x");
    snap_before("/CRLF.TXT", "/N.TXT");
    open_cmd("/CRLF.TXT");
    push(ESC); push('['); push('B'); push(ESC); push('['); push('B'); push(GAP);   /* to the end */
    for (i = 0; i < 6000; ++i) { push(i % 60 == 59 ? ENTER : 'k'); if (i % 32 == 31) push(GAP); }
    push(GAP); push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    run();
    {
        uint32_t n = 0;
        memcpy(big, "alpha\r\nbeta\r\n", 13); n = 13;
        for (i = 0; i < 6000; ++i) {
            if (i % 60 == 59) { big[n++] = '\r'; big[n++] = '\n'; } else big[n++] = 'k';
        }
        find25(0, "SAVED AND VERIFIED ");
        check_replaced("/CRLF.TXT", "/KILOSAVE.TMP", big, n, "/N.TXT");
        assert(n > 4096);
    }
    hostsd_save("build/out/r_long.img");

    /* same length, repeated Ctrl-S, mixed -> LF with confirmation */
    reset("f32x");
    snap_before("/MIX.TXT", NULL);
    open_cmd("/MIX.TXT");
    type("X"); push(GAP);
    push(CTRL_S); push(GAP); type("y"); push(GAP); push(GAP);            /* mixed: LF */
    push(BS); push(GAP); type("Y"); push(GAP);                            /* same length again */
    push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    run();
    find25(0, "Mixed line endings will be saved as LF only.");
    find25(find25(0, "SAVED AND VERIFIED 14 B LF"), "SAVED AND VERIFIED 14 B LF");
    pre.n = 0;                                        /* the 1st save's chain was replaced again */
    check_replaced("/MIX.TXT", "/KILOSAVE.TMP", "Yone\ntwo\nthree", 14, NULL);

    /* empty replacement and empty original */
    reset("f32x");
    snap_before("/N.TXT", NULL);
    open_cmd("/N.TXT");
    for (i = 0; i < 12; ++i) { push(ESC); push('['); push('3'); push('~'); }
    push(GAP); push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    run();
    find25(0, "SAVED AND VERIFIED 0 B LF");
    check_replaced("/N.TXT", "/KILOSAVE.TMP", "", 0, NULL);
    reset("f32x");
    snap_before("/E.TXT", NULL);
    open_edit_save("/E.TXT", "now text");
    push(CTRL_Q);
    run();
    check_replaced("/E.TXT", "/KILOSAVE.TMP", "now text", 8, NULL);

    /* long name (SFN alias kept), subdirectory, Save As then Ctrl-S */
    reset("f32x");
    snap_before("/a long filename.txt", NULL);
    open_edit_save("/a long filename.txt", "+");
    push(CTRL_Q);
    run();
    check_replaced("/a long filename.txt", "/KILOSAVE.TMP", "+alias\n", 7, NULL);
    assert(memcmp(docid_get()->disk.sfn, "ALONGF~1TXT", 11) == 0);
    reset("f32x");
    snap_before("/SRC.C/X.TXT", "/N.TXT");
    open_edit_save("/SRC.C/X.TXT", "in ");
    push(CTRL_Q);
    run();
    check_replaced("/SRC.C/X.TXT", "/SRC.C/KILOSAVE.TMP", "in inside\n", 10, "/N.TXT");
    reset("f32");
    type("first"); push(GAP);
    push(CTRL_W); push(GAP); push(CTRL_U); type("/NEW.TXT"); push(ENTER); push(GAP); push(GAP);
    type("!"); push(GAP); push(CTRL_S); push(GAP); push(GAP);
    push(CTRL_S); push(GAP); push(GAP);                                    /* clean: no change */
    push(CTRL_Q);
    run();
    find25(0, "SAVED AND VERIFIED 5 B LF");
    find25(find25(0, "SAVED AND VERIFIED 6 B LF"), "NO CHANGES TO SAVE");
    {
        static unsigned char b2[16];
        struct fl_lookup_result lk, t;
        lib_begin(0);
        assert(lib_lookup("/NEW.TXT", &lk) && !lib_lookup("/KILOSAVE.TMP", &t));
        assert(lib_read("/NEW.TXT", b2, sizeof(b2)) == 6 && memcmp(b2, "first!", 6) == 0);
        lib_end();
    }

    /* FAT16: fragmented chains, long name in a subdirectory */
    reset("f16");
    lib_begin(1); setup_fragmented(); lib_end();
    snap_before("/FRAGA.TXT", "/FRAGB.TXT");
    assert(pre.n == 6 && pre.chain[1] != pre.chain[0] + 1U);               /* really fragmented */
    open_edit_save("/FRAGA.TXT", "Z");
    push(CTRL_Q);
    run();
    {
        static char want[65537];
        uint32_t c = (uint32_t)hgeo.sectors_per_cluster * 512U;
        want[0] = 'Z';
        for (i = 0; i < 6U * c; ++i) want[i + 1] = (char)(i % 80 == 79 ? '\n' : 'a' + i % 26);
        check_replaced("/FRAGA.TXT", "/KILOSAVE.TMP", want, 6U * c + 1U, "/FRAGB.TXT");
    }
    reset("f16");
    lib_begin(1); setup_fragmented(); lib_end();
    snap_before("/Sub dir/A long name in a subdirectory.txt", "/FRAGB.TXT");
    open_edit_save("/Sub dir/A long name in a subdirectory.txt", "0 ");
    push(CTRL_Q);
    run();
    check_replaced("/Sub dir/A long name in a subdirectory.txt", "/Sub dir/KILOSAVE.TMP",
                   "0 line one\nline two\n", 20, "/FRAGB.TXT");
    hostsd_save("build/out/r_f16_sub.img");
    printf("PASS 3D-SUCCESS: shorter/longer/same/empty/empty-original, LF/CRLF/mixed, SFN/LFN, subdirectory, fragmented FAT16, repeated, Save As then Ctrl-S, clean Ctrl-S\n");
}

/* ---- refusals and faults ---- */
static uint32_t fail_init_no, mutate_init_no;
static void (*mutate)(void);
static void phase_hook(uint32_t n) {
    hsd.init_fail = n == fail_init_no;
    if (n == mutate_init_no && mutate) mutate();
}
static size_t n_off;            /* entry of /N.TXT in the image */
static void m_delete(void) { hsd.img[n_off] = 0xE5; }
static void m_size(void) { hsd.img[n_off + 28] ^= 0x01; }
static void m_start(void) { hsd.img[n_off + 26] ^= 0x01; }
static void m_ro(void) { hsd.img[n_off + 11] |= 0x01; }
static void m_hidden(void) { hsd.img[n_off + 11] |= 0x02; }
static void m_data(void) {       /* same length and metadata, other content */
    size_t lba = hgeo.data_lba + (size_t)(pre.lk.start_cluster - 2U) * hgeo.sectors_per_cluster;
    hsd.img[lba * 512U + 3] ^= 0x20;
}

static void arm(uint32_t fail_init, uint32_t mutate_init, void (*m)(void)) {
    fail_init_no = fail_init;
    mutate_init_no = mutate_init;
    mutate = m;
    hsd.on_init = phase_hook;
}

static void add_fillers(void) {
    char name[16];
    unsigned i;
    lib_begin(1);
    for (i = 0; i < 20; ++i) { snprintf(name, sizeof(name), "/P%02u.TXT", i); lib_make(name, "", 0); }
    lib_end();
}

/* f32x + fillers, Open /N.TXT, type z, Ctrl-S; then the extra commands */
static void fault_script(const char *extra) {
    reset("f32x");
    add_fillers();
    snap_before("/N.TXT", "/CRLF.TXT");
    n_off = entry_off(pre.lk.sfn);
    open_cmd("/N.TXT");
    type("z"); push(GAP);
    push(CTRL_S); push(GAP); push(GAP);
    if (extra && strcmp(extra, "retry") == 0) {
        push(CTRL_S); push(GAP); push(GAP);                 /* blocked or refused again */
        push(CTRL_W); push(GAP); push(GAP);
        push(ESC); push(GAP); push(GAP);                    /* (cancels a prompt if one opened) */
    }
    push(CTRL_Q);
}

static void expect_original(void) {
    static unsigned char b[64];
    struct fl_lookup_result lk;
    lib_begin(0);
    assert(lib_lookup("/N.TXT", &lk) && lk.start_cluster == pre.lk.start_cluster && lk.size == 10);
    assert(lib_read("/N.TXT", b, sizeof(b)) == 10 && memcmp(b, "non-empty\n", 10) == 0);
    lib_end();
}
static int tmp_exists(void) {
    struct fl_lookup_result lk;
    int r;
    lib_begin(0); r = lib_lookup("/KILOSAVE.TMP", &lk); lib_end();
    return r;
}

static void test_replace_refusals(void) {
    struct { const char *name; uint32_t init; void (*m)(void); const char *msg; } cases[] = {
        { "missing", 2, m_delete, "NOT SAVED: FILE NO LONGER ON CARD; USE Ctrl-W" },
        { "length", 2, m_size, "NOT SAVED: FILE CHANGED ON CARD; USE Ctrl-W" },
        { "crc", 2, m_data, "NOT SAVED: FILE CHANGED ON CARD; USE Ctrl-W" },
        { "start", 2, m_start, "NOT SAVED: FILE CHANGED ON CARD; USE Ctrl-W" },
        { "readonly", 2, m_ro, "NOT SAVED: FILE IS READ-ONLY, HIDDEN OR SYSTEM; USE Ctrl-W" },
        { "hidden", 2, m_hidden, "NOT SAVED: FILE IS READ-ONLY, HIDDEN OR SYSTEM; USE Ctrl-W" },
    };
    unsigned i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        fault_script("retry");
        arm(0, cases[i].init, cases[i].m);
        run();
        hsd.on_init = NULL;
        find25(0, cases[i].msg);
        if (hsd.writes != 0 || fsave_writes_blocked() || RR->status != FREP_REFUSED) {
            fprintf(stderr, "refusal %s: writes %u status %d\n", cases[i].name, hsd.writes, RR->status);
            abort();
        }
        assert(docid_get()->origin == DOC_OPENED);
    }
    /* KILOSAVE.TMP exists (exact and as a case variant of a long name) */
    {
        static const char *names[2] = { "/KILOSAVE.TMP", "/Kilosave.tmp" };
        for (i = 0; i < 2; ++i) {
            fault_script(NULL);
            lib_begin(1); lib_make(names[i], "x", 1); lib_end();
            run();
            find25(0, "NOT SAVED: KILOSAVE.TMP EXISTS IN THAT FOLDER");
            assert(hsd.writes == 0 && RR->reason == FR_TMPEXISTS);
        }
    }
    /* the document is KILOSAVE.TMP itself */
    reset("f32x");
    lib_begin(1); lib_make("/KILOSAVE.TMP", "t\n", 2); lib_end();
    open_edit_save("/kilosave.tmp", "q");
    push(CTRL_Q);
    run();
    find25(0, "NOT SAVED: KILOSAVE.TMP IS A RESERVED NAME; USE Ctrl-W");
    assert(hsd.writes == 0);
    /* not enough free space for the whole replacement */
    reset("f16full3");
    lib_begin(1); lib_make("/S.TXT", "s\n", 2); assert(fl_get_geometry(&hgeo) == 0); lib_end();
    open_cmd("/S.TXT");
    for (i = 0; i < 4U * (uint32_t)hgeo.sectors_per_cluster * 512U; ++i) {
        push(i % 60 == 59 ? ENTER : 'w');
        if (i % 32 == 31) push(GAP);
    }
    push(GAP); push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    run();
    find25(0, "NOT SAVED: NOT ENOUGH FREE SPACE; NOTHING WRITTEN");
    assert(hsd.writes == 0 && RR->reason == FR_NOSPACE);
    /* FAT16 fixed root full: KILOSAVE.TMP cannot be created; refused before any write */
    reset("f16rootfull");
    open_edit_save("/R000000.TXT", "r");
    push(CTRL_Q);
    run();
    find25(0, "NOT SAVED: DIRECTORY FULL; NOTHING WRITTEN");
    assert(hsd.writes == 0 && RR->status == FREP_TMP_FAILED && RR->tmp.status == FSAVE_REFUSED &&
           RR->tmp.reason == FR_DIRFULL && !fsave_writes_blocked());
    /* already latched: a failed Save As blocks the later Ctrl-S of an opened file */
    reset("f32x");
    type("t"); push(GAP); push(CTRL_W); push(GAP); push(CTRL_U); type("/W.TXT"); push(ENTER); push(GAP); push(GAP);
    open_cmd("/N.TXT");
    type("y"); push(GAP);
    {
        /* Ctrl-O on a dirty document asks first: answer y inside open_cmd's flow */
    }
    push(CTRL_S); push(GAP); push(GAP); push(CTRL_Q);
    hsd.fail_write_at = 1;
    run();
    find25(0, "SAVE FAILED: WRITE ERROR AT LBA ");
    assert(hsd.writes == 1 && fsave_writes_blocked());
    /* direct calls: no baseline, loose name, reserved name, path overflow */
    {
        static char store[64], longp[300];
        struct editor ed;
        struct doc_disk b;
        static struct fsave_replace_report r;
        reset("f32x");
        assert(editor_init(&ed, store, sizeof(store)) == 0 && editor_load(&ed, "abc", 3) == 0);
        memset(&b, 0, sizeof(b));
        assert(fsave_replace(&ed, "/N.TXT", DOC_EOL_LF, &b, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_NOBASE);
        assert(fsave_replace(&ed, "/N.TXT", DOC_EOL_LF, NULL, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_NOBASE);
        b.valid = 1; b.legacy = 1;
        assert(fsave_replace(&ed, "/N.TXT", DOC_EOL_LF, &b, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_LEGACY);
        b.legacy = 0;
        assert(fsave_replace(&ed, "/D/kilosave.tmp", DOC_EOL_LF, &b, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_TMPNAME);
        memcpy(b.sfn, "KILOSAVETMP", 11);
        assert(fsave_replace(&ed, "/OTHER.TXT", DOC_EOL_LF, &b, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_TMPNAME);
        memcpy(b.sfn, "N       TXT", 11);
        longp[0] = '/';
        memset(longp + 1, 'd', 245);
        memcpy(longp + 246, "/A.TXT", 7);
        assert(strlen(longp) == 252);
        assert(fsave_replace(&ed, longp, DOC_EOL_LF, &b, NULL, NULL, NULL, NULL, &r) == FREP_REFUSED && r.reason == FR_TMPPATH);
        assert(hsd.writes == 0 && hsd.inits == 0);
    }
    printf("PASS 3D-REFUSALS: missing, length, CRC-only, start cluster, read-only, hidden, TMP exists (exact/alias), reserved name, no space, FAT16 root full, latched, no baseline, loose name, path overflow: zero writes\n");
}

struct fcase {
    const char *name;
    uint32_t fail_write, drop_write, l3_corrupt, fail_init, mutate_init;   /* write numbers relative: see below */
    int rel;                /* 1 = write numbers are T + n */
    int incomplete;         /* arm the read failure of W2's sector after W1 */
    enum fsave_rstatus status;
    const char *msg;
    int latched, dirty, tmp_left, original_kept;
    int writes;             /* expected total writes (relative to T when rel), -1 = not checked */
};

static void test_replace_faults(void) {
    uint32_t T, R, lba_w1, lba_w2;
    static const struct fcase cases[] = {
        { "tmp_write_fw", 1, 0, 0, 0, 0, 0, 0, FREP_TMP_FAILED,
          "NOT SAVED: KILOSAVE.TMP WRITE FAILED; WRITES BLOCKED; CHECK ON A PC", 1, 1, -1, 1, 1 },
        { "tmp_write_l3", 0, 0, 1, 0, 0, 0, 0, FREP_TMP_FAILED,
          "NOT SAVED: KILOSAVE.TMP WRITE FAILED; WRITES BLOCKED; CHECK ON A PC", 1, 1, -1, 1, 1 },
        { "tmp_preflight_init", 0, 0, 0, 3, 0, 0, 0, FREP_TMP_FAILED,
          "NOT SAVED: SD INIT FAILED; NOTHING WRITTEN", 0, 1, 0, 1, 0 },
        { "tmp_verify_init", 0, 0, 0, 5, 0, 0, 0, FREP_TMP_FAILED,
          "NOT SAVED: KILOSAVE.TMP WRITE FAILED; WRITES BLOCKED; CHECK ON A PC", 1, 1, 1, 1, -1 },
        { "exchange_init", 0, 0, 0, 6, 0, 1, 0, FREP_NOT_EXCHANGED,
          "NOT SAVED: ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT; CHECK ON A PC", 0, 1, 1, 1, 0 },
        { "revalidation", 0, 0, 0, 0, 6, 1, 0, FREP_NOT_EXCHANGED,
          "NOT SAVED: ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT; CHECK ON A PC", 0, 1, 1, -1, 0 },
        { "w1_fw", 1, 0, 0, 0, 0, 1, 0, FREP_UNCERTAIN_W1,
          "SAVE UNCERTAIN (STEP 1); WRITES BLOCKED; CHECK THE CARD ON A PC", 1, 1, 1, 1, 1 },
        { "w1_dropped", 0, 1, 0, 0, 0, 1, 0, FREP_UNCERTAIN_W1,
          "SAVE UNCERTAIN (STEP 1); WRITES BLOCKED; CHECK THE CARD ON A PC", 1, 1, 1, 1, 1 },
        { "incomplete", 0, 0, 0, 0, 0, 1, 1, FREP_INCOMPLETE,
          "SAVE INCOMPLETE: CARD INCONSISTENT; WRITES BLOCKED; CHECK ON A PC", 1, 1, 1, 1, 1 },
        { "w2_fw", 2, 0, 0, 0, 0, 1, 0, FREP_UNCERTAIN_W2,
          "SAVE UNCERTAIN (STEP 2); WRITES BLOCKED; CHECK THE CARD ON A PC", 1, 1, 1, 1, 2 },
        { "w2_dropped", 0, 2, 0, 0, 0, 1, 0, FREP_UNCERTAIN_W2,
          "SAVE UNCERTAIN (STEP 2); WRITES BLOCKED; CHECK THE CARD ON A PC", 1, 1, 1, 1, 2 },
        { "final_verify_init", 0, 0, 0, 7, 0, 1, 0, FREP_VERIFY_FAILED,
          "SAVE NOT VERIFIED; WRITES BLOCKED; DELETE NOTHING; CHECK CARD ON PC", 1, 1, 1, 0, 2 },
        { "cleanup_init", 0, 0, 0, 8, 0, 1, 0, FREP_OK_CLEANUP,
          "SAVED AND VERIFIED; CLEANUP FAILED; WRITES BLOCKED; CHECK CARD ON PC", 1, 0, 1, 0, 2 },
        { "cleanup_fw", 3, 0, 0, 0, 0, 1, 0, FREP_OK_CLEANUP,
          "SAVED AND VERIFIED; CLEANUP FAILED; WRITES BLOCKED; CHECK CARD ON PC", 1, 0, 1, 0, 3 },
        { "post_verify_init", 0, 0, 0, 9, 0, 1, 0, FREP_FINAL_UNCERTAIN,
          "SAVE STATE UNCERTAIN AFTER CLEANUP; WRITES BLOCKED; CHECK ON A PC", 1, 1, 0, 0, 1000 },
    };
    unsigned i;
    /* clean reference run */
    fault_script(NULL);
    run();
    assert(RR->status == FREP_OK && hsd.inits == 9);
    T = RR->tmp.w.attempted;
    R = RR->c.w.attempted;
    assert(T + 2U + R == hsd.writes && T + 2U <= HOSTSD_LOG);
    lba_w1 = hsd.write_log[T];
    lba_w2 = hsd.write_log[T + 1U];
    assert(lba_w1 != lba_w2);                         /* TMP and N.TXT in different sectors */
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct fcase *k = &cases[i];
        char nm[64];
        fault_script(k->latched ? "retry" : NULL);      /* a retry after an unlatched failure would save */
        if (k->fail_write) hsd.fail_write_at = k->rel ? T + k->fail_write : k->fail_write;
        if (k->drop_write) hsd.drop_write_at = T + k->drop_write;
        if (k->l3_corrupt) hsd.l3_corrupt_at = k->l3_corrupt;
        if (k->incomplete) { hsd.arm_rf_at = T + 1U; hsd.arm_rf_lba = lba_w2; }
        if (k->fail_init || k->mutate_init) arm(k->fail_init, k->mutate_init, k->mutate_init ? m_size : NULL);
        run();
        hsd.on_init = NULL;
        if (RR->status != k->status) {
            fprintf(stderr, "%s: status %d (x_outcome %d), want %d\n", k->name, RR->status, RR->x_outcome, k->status);
            abort();
        }
        find25(0, k->msg);
        assert(fsave_writes_blocked() == k->latched);
        assert((docid_get()->origin == DOC_SAVED) == !k->dirty);
        if (k->latched) {
            unsigned int f = find25(0, k->msg);
            f = find25(f + 1, "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC");   /* Ctrl-S */
            find25(f + 1, "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC");       /* Ctrl-W */
        }
        if (k->writes == 1000) assert(hsd.writes == T + 2U + R);
        else if (k->writes >= 0) assert(hsd.writes == (k->rel ? T : 0U) + (uint32_t)k->writes);
        hsd.fail_read_lba = 0xFFFFFFFFUL;
        if (k->original_kept == 1 && k->status != FREP_UNCERTAIN_W2) expect_original();
        if (k->tmp_left >= 0) assert(tmp_exists() == k->tmp_left);
        if (k->status == FREP_INCOMPLETE || k->status == FREP_UNCERTAIN_W2 || k->status == FREP_OK_CLEANUP ||
            k->status == FREP_UNCERTAIN_W1) {
            snprintf(nm, sizeof(nm), "build/out/r_fault_%s.img", k->name);
            hostsd_save(nm);
        }
    }
    printf("PASS 3D-FAULTS: TMP write/L3/init/verify, exchange init, revalidation, W1 FW/dropped, incomplete, W2 FW/dropped, final verify, cleanup init/FW, post-cleanup verify: outcomes, latch, retries blocked, write counts\n");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(system("mkdir -p build/out") == 0);
    hostsd_trace_mark("test_save_as_new");
    test_save_as_new();
    hostsd_trace_mark("test_ctrl_s_named");
    test_ctrl_s_named();
    hostsd_trace_mark("test_mixed");
    test_mixed();
    hostsd_trace_mark("test_quit");
    test_quit();
    hostsd_trace_mark("test_blocked_and_partial");
    test_blocked_and_partial();
    hostsd_trace_mark("test_long_paths");
    test_long_paths();
    hostsd_trace_mark("test_cleanup_failure");
    test_cleanup_failure();
    hostsd_trace_mark("test_disk_identity");
    test_disk_identity();
    hostsd_trace_mark("test_replace_success");
    test_replace_success();
    hostsd_trace_mark("test_replace_refusals");
    test_replace_refusals();
    hostsd_trace_mark("test_replace_faults");
    test_replace_faults();
#ifndef KILO_TEST_I3_ONLY
    hostsd_trace_mark("test_overrun");
    test_overrun();
    hostsd_trace_mark("test_transport_failure");
    test_transport_failure();
#endif
    hostsd_free();
    printf("save integration tests passed: %u runs\n", cases);
    return 0;
}
