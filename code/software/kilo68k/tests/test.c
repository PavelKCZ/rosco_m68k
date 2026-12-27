/* Native B1.1/B1.2/B1.3a/M2.3 tests against production sources, with termios mocks.
 * BSD-2-Clause; see ../LICENSE. No serial device or filesystem is used. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include "editor.h"
#include "terminal.h"
#include "ansi.h"

static struct editor e, before;
static char reference[EDITOR_CAPACITY + 1U];
static char output[8192];
static unsigned int output_length;
static unsigned int largest_frame;
static struct ansi_screen screen;
static char expected_screen[25][80];
static int model_output;
static int input[512], input_length, input_at;
static int fault, writes, fail_write, partial, sets, restores, unbinds;
static struct termios original;
static int polling, fail_set, rx_failure, invalid_write;
static unsigned int poll_reads;
/* Bytes become available after a specified number of TX calls. */
static unsigned char arrivals[2048];
static int arrival_time[2048];
static unsigned int arrival_count, arrival_at;
static int arrival_service[2048], poll_sessions, fail_set_second;
/* Optional shared stream for direct API tests. -1 is an explicit timed
 * timeout: polling sees no byte and leaves that marker for the timed read.
 * Old tests retain their separate timed input / polling-arrival model. */
static int shared_input, shared_available;
static unsigned int read_calls, api_poll_sets, api_timed_sets, api_cases;
enum batch_case {
    B_SINGLE, B_MULTI, B_130, B_CONTINUOUS, B_PROGRESS,
    B_ESC_BOUNDARY, B_SS3_BOUNDARY, B_CSI_EMPTY, B_SS3_EMPTY,
    B_ESC_TIMEOUT, B_UNKNOWN, B_MALFORMED, B_DISCARD, B_QUIET,
    B_NOOPS, B_MOVES, B_LONG_LINE, B_MANY_LINES, B_QUIT, B_JOIN_BS, B_JOIN_DELETE,
    B_RX_ERROR, B_POLL_ENTRY, B_POLL_RESTORE, B_RENDER_ERROR, B_TX_ERROR,
    B_OVERFLOW, B_RESET, B_RESET_FIFO, B_RESET_EDIT, B_RESET_DIRTY,
    B_SNAPSHOT, B_REPORT_ERROR
};
static int batch_testing, batch_kind, batch_start, batch_first_end;
static int batch_target_frames, batch_release, batch_reset_pending;
static int batch_frames, batch_started, batch_reports, batch_frame_open;
static int batch_reset_sets, batch_generated, batch_progress_timed;
static unsigned int batch_prefix, batch_show, batch_report_prefix, batch_cases;
/* RX02 one-byte releases at successive service opportunities; no clock model. */
static int batch_stagger, batch_stagger_session;
/* FIO-SAVE (delta D-I3-01): quit confirmation frames seen in batch runs */
static int batch_quit_dialogs;
/* FIO-SAVE I4 (delta D-I4-01): recovery frames after a FIFO overflow */
static int batch_overrun_frames;
static unsigned int batch_stagger_calls;
static unsigned int batch_render_prefix;
static int batch_render_failed;
static void batch_before_rx(int poll);
static void batch_after_rx(int byte, int poll);
static void batch_observe_tx(const void *data, unsigned int count);
static void arrive_service(unsigned char c, int session) {
    assert(arrival_count < sizeof(arrivals));
    arrivals[arrival_count] = c;
    arrival_time[arrival_count] = 0;
    arrival_service[arrival_count++] = session;
}
static void arrive(unsigned char c, int after_writes) {
    assert(arrival_count < sizeof(arrivals));
    arrivals[arrival_count] = c;
    arrival_service[arrival_count] = 0;
    arrival_time[arrival_count++] = after_writes;
}
int kmain(void);

static void reset_io(void) {
    output_length = 0;
    output[0] = '\0';
    input_length = input_at = fault = writes = fail_write = partial = 0;
    sets = restores = unbinds = 0;
    polling = fail_set = rx_failure = invalid_write = 0;
    poll_sessions = fail_set_second = 0;
    shared_input = shared_available = 0;
    read_calls = api_poll_sets = api_timed_sets = 0;
    batch_testing = 0;
    poll_reads = arrival_count = arrival_at = 0;
    model_output = 0;
    ansi_init(&screen, '#');
    memset(&original, 0, sizeof(original));
    original.c_lflag = ICANON | ECHO;
}

int rosco_termios_bind(int fd, uint8_t device) {
    assert(fd == 0 && device == 0);
    return fault == 1 ? -1 : 0;
}

int tcgetattr(int fd, struct termios *t) {
    assert(fd == 0);
    if (fault == 2) return -1;
    *t = original;
    return 0;
}

void cfmakeraw(struct termios *t) {
    t->c_iflag = t->c_oflag = t->c_lflag = 0;
}

int tcsetattr(int fd, int action, const struct termios *t) {
    assert(fd == 0 && action == TCSANOW);
    ++sets;
    if (memcmp(t, &original, sizeof(original)) == 0) {
        ++restores;
        return fault == 4 ? -1 : 0;
    }
    assert(t->c_cc[VMIN] == 0 && t->c_cc[VTIME] <= 1);
    assert(t->c_lflag == 0);
    if (shared_input) {
        if (t->c_cc[VTIME] == 0) ++api_poll_sets;
        else ++api_timed_sets;
    }
    if ((sets == 1 && fault == 3) || sets == fail_set || sets == fail_set_second) return -1;
    polling = t->c_cc[VTIME] == 0;
    if (polling) ++poll_sessions;
    return 0;
}

int rosco_termios_unbind(int fd) {
    assert(fd == 0);
    ++unbinds;
    return fault == 5 ? -1 : 0;
}

int rosco_termios_read(int fd, void *data, unsigned int count) {
    int c;
    assert(fd == 0 && count == 1);
    ++read_calls;
    if (shared_input) {
        if (batch_testing) batch_before_rx(polling);
        if (polling) ++poll_reads;
        if (rx_failure) return rx_failure;
        /* Controlled burst after the payload has been received, not parsed.
         * This is a FIFO overflow stimulus, not a UART timing model. */
        if (batch_testing && batch_kind == B_OVERFLOW && polling &&
            input_at == batch_start + 64 && batch_generated < 513) {
            ++batch_generated;
            *(unsigned char *)data = 'x';
            return 1;
        }
        if (input_at == shared_available) {
            assert(polling); /* Timed reads need an explicit timeout marker. */
            return 0;
        }
        c = input[input_at];
        if (c == -1 && polling) return 0;
        ++input_at;
        if (c == -1) return 0;
        if (c == -2) return -1;
        assert(c >= 0 && c <= 255);
        if (batch_testing) batch_after_rx(c, polling);
        *(unsigned char *)data = (unsigned char)c;
        return 1;
    }
    if (polling) {
        ++poll_reads;
        if (rx_failure) return rx_failure;
        if (arrival_at == arrival_count || arrival_time[arrival_at] > writes ||
            arrival_service[arrival_at] > poll_sessions)
            return 0;
        *(unsigned char *)data = arrivals[arrival_at++];
        return 1;
    }
    assert(input_at < input_length);
    c = input[input_at++];
    if (c == -1) return 0; /* timeout */
    if (c == -2) return -1;
    *(unsigned char *)data = (unsigned char)c;
    return 1;
}

int rosco_termios_write(int fd, const void *data, unsigned int count) {
    assert(fd == 0);
    ++writes;
    if (batch_testing && batch_kind == B_RENDER_ERROR && batch_frames == 1 &&
        polling && count == 1 && !batch_render_failed) {
        static const char prefix[] = "\033[0m\033";
        /* Production editor_render -> terminal_write sends this frame
         * prefix in single-byte polling TX. Input polls never write, and
         * cleanup uses direct writes after restoring timed mode. */
        assert(input_at == batch_start + 1 && !fail_set && !fail_write);
        assert(*(const char *)data == prefix[batch_render_prefix]);
        if (batch_render_prefix == sizeof(prefix) - 2U) {
            batch_render_failed = 1;
            return -1; /* Fail inside this renderer's TX, after a complete SGR. */
        }
        ++batch_render_prefix;
    }
    if (writes == fail_write) return -1;
    if (fault == 6) return 0;
    if (invalid_write) return (int)count + 1;
    if (partial && count > (unsigned int)partial) count = (unsigned int)partial;
    if (batch_testing) batch_observe_tx(data, count);
    else if (model_output) assert(ansi_feed(&screen, data, count) == 0);
    /* The screen interpreter streams indefinitely; keep only a bounded
     * recent capture for frame-size/byte checks and legacy diagnostics. */
    assert(count < sizeof(output));
    if (output_length + count >= sizeof(output)) output_length = 0;
    memcpy(output + output_length, data, count);
    output_length += count;
    output[output_length] = '\0';
    return (int)count;
}

/* ---- M2.3 gap-buffer editor model helpers ---------------------------- */

static char store[EDITOR_CAPACITY];
static char before_text[EDITOR_CAPACITY];
static uint32_t before_length;
static char build[EDITOR_CAPACITY + 1U];
static uint32_t build_length;
static unsigned int build_lines;
static char line_buffer[EDITOR_CAPACITY + 1U];
static char compare_buffer[4096];
static char model[EDITOR_CAPACITY];
static uint32_t model_length;

static char at(uint32_t i) {
    char c = 0;
    assert(editor_read(&e, i, &c, 1) == 1);
    return c;
}

static void invariants(void) {
    assert(editor_check(&e) == 0);
    assert(e.coloff <= e.cx && e.cx - e.coloff < EDITOR_COLS);
    assert(e.rowoff <= e.cy && e.cy - e.rowoff < EDITOR_TEXT_ROWS);
    assert(e.diagnostic <= EDITOR_DIAG_DOCUMENT_FULL);
    assert(editor_length(&e) <= e.capacity);
}

/* Start offset of line index by an independent scan from the origin. */
static uint32_t line_start_of(uint32_t index) {
    uint32_t i = 0, total = editor_length(&e);
    while (index) {
        assert(i < total);
        if (at(i++) == '\n') --index;
    }
    return i;
}

static uint32_t line_len_at(uint32_t start) {
    uint32_t n = 0, total = editor_length(&e);
    while (start + n < total && at(start + n) != '\n') ++n;
    return n;
}

static const char *line_text(uint32_t index) {
    uint32_t start = line_start_of(index), n = line_len_at(start);
    assert(editor_read(&e, start, line_buffer, n) == n);
    line_buffer[n] = '\0';
    return line_buffer;
}

static uint32_t line_len(uint32_t index) { return line_len_at(line_start_of(index)); }

static void check_editor_screen(void) {
    /* FIO-SAVE (delta D-I1-04): the M2.3 RAM-only warning became the file
     * line of an unnamed document (S1-R2 §12.5, finding F-5). */
    const char *warning = e.dirty ? "NEW TEXT (NOT SAVED) - ^W save as  ^O open  ^Q quit"
                                  : "NEW TEXT - ^W save as  ^O open  ^Q quit";
    char status[128];
    const char *diagnostic;
    int length;
    uint32_t pos = e.top_start;
    /* Expected cells from document coordinates (top_start itself is verified
     * independently by editor_check), not from the renderer's helpers. */
    memset(expected_screen, ' ', sizeof(expected_screen));
    for (uint32_t y = 0; y < 23 && e.rowoff + y < e.line_count; ++y) {
        uint32_t n = line_len_at(pos);
        for (uint32_t x = 0; x < 80 && e.coloff + x < n; ++x)
            expected_screen[y][x] = at(pos + e.coloff + x);
        pos += n + 1U;
    }
    diagnostic = e.diagnostic == EDITOR_DIAG_READY ? "READY" : "DOCUMENT FULL";
    length = snprintf(status, sizeof(status), "Row %lu/%lu Col %lu/%lu Used %lu/%lu | %s",
             (unsigned long)e.cy + 1UL, (unsigned long)e.line_count,
             (unsigned long)e.cx, (unsigned long)e.line_length,
             (unsigned long)editor_length(&e), (unsigned long)e.capacity, diagnostic);
    assert(length >= 0 && length <= 76);
    memcpy(expected_screen[23], status, (unsigned int)length);
    memcpy(expected_screen[24], warning, strlen(warning));
    assert(memcmp(screen.cells, expected_screen, sizeof(expected_screen)) == 0);
    assert(screen.row == e.cy - e.rowoff + 1U);
    assert(screen.col == e.cx - e.coloff + 1U);
    assert(screen.visible && !screen.pending_wrap && screen.state == 0 && !screen.error);
    assert(screen.wraps == 0 && screen.scrolls == 0 && screen.bottom_right_writes == 0);
}

static void render_check(void) {
    invariants();
    output_length = 0;
    model_output = 1;
    assert(editor_render(&e) == 0);
    model_output = 0;
    assert(output_length <= EDITOR_FRAME_BOUND && output_length < 4096);
    if (output_length > largest_frame) largest_frame = output_length;
    check_editor_screen();
    assert(!strchr(output, '\n') && !strchr(output, '\r'));
}

static int key(int k) {
    int result = editor_key(&e, k);
    assert(result >= 0);
    invariants();
    render_check();
    return result;
}

/* Bulk edits for large documents: result checked, full checks done later. */
static int fast_key(int k) {
    int result = editor_key(&e, k);
    assert(result >= 0);
    return result;
}

static void init_capacity(char *storage, uint32_t capacity) {
    assert(editor_init(&e, storage, capacity) == 0);
    assert(e.line_count == 1 && e.cx == 0 && e.cy == 0 && editor_length(&e) == 0);
    assert(e.coloff == 0 && e.rowoff == 0 && e.diagnostic == EDITOR_DIAG_READY);
    invariants();
}

static void init(void) { init_capacity(store, EDITOR_CAPACITY); }

static void doc_begin(void) { build_length = 0; build_lines = 0; }
static void doc_add(const char *s, uint32_t n) {
    if (build_lines++) build[build_length++] = '\n';
    assert(build_length + n <= EDITOR_CAPACITY);
    memcpy(build + build_length, s, n);
    build_length += n;
}
static void doc_str(const char *s) { doc_add(s, (uint32_t)strlen(s)); }
static void doc_end(void) {
    assert(editor_load(&e, build, build_length) == 0);
    assert(e.line_count == (build_lines ? build_lines : 1U));
    invariants();
}

/* Cursor with the minimal view scrolled from the origin. */
static void cursor(uint32_t cy, uint32_t cx) {
    assert(editor_goto(&e, cy, cx) == 0);
    assert(e.coloff == (cx >= 80 ? cx - 79 : 0));
    assert(e.rowoff == (cy >= 23 ? cy - 22 : 0));
    invariants();
}

static void snapshot(void) {
    before = e;
    before_length = editor_read(&e, 0, before_text, EDITOR_CAPACITY);
    assert(before_length == editor_length(&e));
}

static int same_text(void) {
    uint32_t done = 0;
    if (editor_length(&e) != before_length) return 0;
    while (done < before_length) {
        uint32_t n = editor_read(&e, done, compare_buffer, sizeof(compare_buffer));
        if (memcmp(compare_buffer, before_text + done, n) != 0) return 0;
        done += n;
    }
    return 1;
}

/* The only permitted state change is the diagnostic. */
static void unchanged(uint8_t diagnostic) {
    assert(same_text());
    assert(e.line_count == before.line_count && e.cy == before.cy && e.cx == before.cx);
    assert(e.line_start == before.line_start && e.line_length == before.line_length);
    assert(e.rowoff == before.rowoff && e.coloff == before.coloff);
    assert(e.top_start == before.top_start && e.capacity == before.capacity);
    assert(e.diagnostic == diagnostic);
}

static void fill_reference(uint32_t n, char base) {
    for (uint32_t i = 0; i < n; ++i) reference[i] = (char)(base + i % 26);
    reference[n] = '\0';
}

/* ---- tests -------------------------------------------------------------- */

static void basic_tests(void) {
    init(); render_check();
    snapshot();
    const int noops[] = {KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END,
                         KEY_BACKSPACE, KEY_DELETE, KEY_NONE, 0, 9, 27, 127, 128, 255};
    for (unsigned int i = 0; i < sizeof(noops) / sizeof(*noops); ++i) {
        assert(key(noops[i]) == 0);
        unchanged(EDITOR_DIAG_READY);
    }
    const char *word = "hello";
    for (unsigned int i = 0; word[i]; ++i) assert(key(word[i]) == 1);
    assert(e.line_count == 1 && e.cx == 5 && editor_length(&e) == 5);
    assert(key(KEY_ENTER) == 1 && e.line_count == 2 && e.cy == 1 && e.cx == 0);
    for (unsigned int i = 0; word[i]; ++i) key("world"[i]);
    assert(strcmp(line_text(0), "hello") == 0 && strcmp(line_text(1), "world") == 0);
    assert(editor_length(&e) == 11 && e.line_length == 5);
    /* Every non-printable byte value is ignored without any change. */
    snapshot();
    for (int i = 0; i < 256; ++i) {
        if (i >= 32 && i <= 126) continue;
        assert(key(i) == 0);
        unchanged(EDITOR_DIAG_READY);
    }
    /* Empty lines only: Enter on an empty document. */
    init(); key(KEY_ENTER); key(KEY_ENTER);
    assert(e.line_count == 3 && editor_length(&e) == 2 && e.cy == 2);
    assert(key(KEY_BACKSPACE) == 1 && e.line_count == 2 && e.cy == 1);
    assert(key(KEY_UP) == 1 && key(KEY_DELETE) == 1 && e.line_count == 1);
    assert(editor_length(&e) == 0);
    /* init validation */
    struct editor bad;
    assert(editor_init(&bad, NULL, 10) == -1);
    assert(editor_init(&bad, store, 0) == -1);
    assert(editor_init(&bad, store, EDITOR_MAX_CAPACITY + 1UL) == -1);
    /* load validation: invalid bytes and over-capacity leave the document. */
    doc_begin(); doc_str("keep"); doc_str("me"); doc_end(); cursor(1, 1);
    snapshot();
    assert(editor_load(&e, "a\tb", 3) == -1); unchanged(EDITOR_DIAG_READY);
    assert(editor_load(&e, "a\rb", 3) == -1); unchanged(EDITOR_DIAG_READY);
    assert(editor_load(&e, "\x80", 1) == -1); unchanged(EDITOR_DIAG_READY);
    assert(editor_goto(&e, 2, 0) == -1 && editor_goto(&e, 1, 3) == -1);
    unchanged(EDITOR_DIAG_READY);
    assert(editor_set_view(&e, 2, 0) == -1 && editor_set_view(&e, 0, 2) == -1);
    unchanged(EDITOR_DIAG_READY);
    assert(editor_load(&e, "", 0) == 0 && e.line_count == 1 && editor_length(&e) == 0);
    assert(editor_load(&e, "\n", 1) == 0 && e.line_count == 2 && e.line_length == 0);
    render_check();
    puts("PASS M2.3 basics: empty, single/multi-line, no-op keys, init/load/goto/view validation");
}

static void split_tests(void) {
    unsigned int n, p, cases = 0;
    for (n = 0; n <= 300; ++n) {
        fill_reference(n, 'a');
        for (p = 0; p <= n; ++p) {
            init();
            doc_begin(); doc_str("before"); doc_str(reference); doc_str("after1");
            doc_str("after2"); doc_end();
            cursor(1, p);
            assert(key(KEY_ENTER) == 1);
            assert(e.line_count == 5 && e.cy == 2 && e.cx == 0 && e.coloff == 0);
            assert(line_len(1) == p && line_len(2) == n - p);
            assert(memcmp(line_text(1), reference, p) == 0);
            assert(strcmp(line_text(2), reference + p) == 0);
            assert(strcmp(line_text(0), "before") == 0);
            assert(strcmp(line_text(3), "after1") == 0);
            assert(strcmp(line_text(4), "after2") == 0);
            ++cases;
        }
    }
    /* Far more than 64 lines through Enter, with the view following. */
    init();
    for (unsigned int i = 1; i < 200; ++i) {
        fast_key('a' + (int)(i % 26));
        fast_key(KEY_ENTER);
    }
    invariants(); render_check();
    assert(e.line_count == 200 && e.cy == 199 && e.rowoff == 177);
    assert(key(KEY_ENTER) == 1 && e.line_count == 201 && e.rowoff == 178);
    printf("PASS M2.3 splits: %u length/position cases up to 300 bytes, 200+ lines and view\n", cases);
}

static void editing_tests(void) {
    unsigned int n, p, i, cases = 0;
    for (n = 0; n <= 300; ++n) {
        for (p = 0; p <= n; ++p) {
            for (int op = 0; op < 3; ++op) {
                init();
                fill_reference(n, 'a');
                doc_begin(); doc_str("left"); doc_str(reference); doc_str("right"); doc_end();
                cursor(1, p);
                ++cases;
                if ((op == 1 && p == 0) || (op == 2 && p == n)) {
                    assert(key(op == 1 ? KEY_BACKSPACE : KEY_DELETE) == 1);
                    assert(e.line_count == 2 && e.cy == (op == 1 ? 0U : 1U));
                    assert(e.cx == (op == 1 ? 4U : n));
                    if (op == 1) {
                        assert(memcmp(line_text(0), "left", 4) == 0);
                        assert(strcmp(line_text(0) + 4, reference) == 0);
                        assert(strcmp(line_text(1), "right") == 0);
                    } else {
                        assert(strcmp(line_text(0), "left") == 0);
                        assert(memcmp(line_text(1), reference, n) == 0);
                        assert(strcmp(line_text(1) + n, "right") == 0);
                    }
                    continue;
                }
                if (op == 0) {
                    assert(key('X') == 1);
                    memmove(reference + p + 1, reference + p, n - p + 1);
                    reference[p] = 'X';
                    assert(e.cx == p + 1 && e.line_length == n + 1);
                } else if (op == 1) {
                    key(KEY_BACKSPACE);
                    memmove(reference + p - 1, reference + p, n - p + 1);
                    assert(e.cx == p - 1 && e.line_length == n - 1);
                } else {
                    key(KEY_DELETE);
                    memmove(reference + p, reference + p + 1, n - p);
                    assert(e.cx == p && e.line_length == n - 1);
                }
                assert(strcmp(line_text(1), reference) == 0);
                assert(strcmp(line_text(0), "left") == 0);
                assert(strcmp(line_text(2), "right") == 0);
            }
        }
    }
    /* A line far longer than the old 256-byte limit, edited in the middle. */
    init();
    for (i = 0; i < 1000; ++i) fast_key('a' + (int)(i % 26));
    render_check();
    assert(e.cx == 1000 && e.coloff == 921 && e.line_length == 1000);
    key(KEY_HOME); assert(e.cx == 0 && e.coloff == 0);
    snapshot();
    assert(key(KEY_LEFT) == 0 && key(KEY_BACKSPACE) == 0);
    unchanged(EDITOR_DIAG_READY);
    for (i = 0; i < 500; ++i) fast_key(KEY_RIGHT);
    render_check(); assert(e.cx == 500 && e.coloff == 421);
    key('X'); key('Y'); key(KEY_BACKSPACE); key(KEY_DELETE);
    assert(e.line_length == 1000 && e.cx == 501 && at(500) == 'X');
    assert(at(501) == 'a' + 501 % 26 && at(499) == 'a' + 499 % 26);
    key(KEY_END); assert(e.cx == 1000 && e.coloff == 921);
    snapshot();
    assert(key(KEY_RIGHT) == 0 && key(KEY_DELETE) == 0);
    unchanged(EDITOR_DIAG_READY);
    key(KEY_ENTER); assert(e.line_count == 2 && e.cx == 0 && e.coloff == 0);
    assert(key(KEY_BACKSPACE) == 1 && e.line_count == 1 && e.cx == 1000);
    printf("PASS M2.3 editing: %u insert/BS/Delete/boundary-join cases, 1000-byte line edits\n", cases);
}

static void join_tests(void) {
    static const unsigned int lengths[] = {0,1,79,80,81,255,256,257,1000,3000};
    static const unsigned int positions[] = {0,1,22,62,98};
    unsigned int cases = 0, rounds = 0;
    static const struct { const char *left, *right, *joined; } basic[] = {
        {"abc","de","abcde"}, {"","",""}, {"","abc","abc"}, {"abc","","abc"}
    };
    for (unsigned int i = 0; i < sizeof(basic) / sizeof(*basic); ++i)
    for (unsigned int back = 0; back < 2; ++back) {
        init(); doc_begin(); doc_str(basic[i].left); doc_str(basic[i].right); doc_end();
        uint32_t boundary = (uint32_t)strlen(basic[i].left);
        cursor(back, back ? 0 : boundary); render_check();
        assert(key(back ? KEY_BACKSPACE : KEY_DELETE) == 1);
        assert(e.line_count == 1 && e.cy == 0 && e.cx == boundary);
        assert(strcmp(line_text(0), basic[i].joined) == 0);
    }
    for (unsigned int a = 0; a < sizeof(lengths) / sizeof(*lengths); ++a)
    for (unsigned int b = 0; b < sizeof(lengths) / sizeof(*lengths); ++b)
    for (unsigned int p = 0; p < sizeof(positions) / sizeof(*positions); ++p)
    for (unsigned int back = 0; back < 2; ++back) {
        unsigned int left = positions[p], alen = lengths[a], blen = lengths[b];
        init(); doc_begin();
        for (unsigned int r = 0; r < 100; ++r) {
            unsigned int length = r == left ? alen : r == left + 1 ? blen : 40;
            for (unsigned int x = 0; x < length; ++x) reference[x] = (char)(' ' + (r + x) % 95);
            doc_add(reference, length);
        }
        doc_end();
        cursor(left + back, back ? 0 : alen);
        e.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
        snapshot();
        assert(key(back ? KEY_BACKSPACE : KEY_DELETE) == 1);
        ++cases;
        assert(e.line_count == 99 && e.cy == left && e.cx == alen);
        assert(e.diagnostic == EDITOR_DIAG_READY);
        assert(e.coloff == (back ? (alen >= 80 ? alen - 79 : 0) : before.coloff));
        assert(e.rowoff == (before.rowoff > left ? left : before.rowoff));
        assert(e.line_length == alen + blen);
        /* Logical text equals the old one with exactly one separator removed. */
        uint32_t removed = before.line_start + (back ? 0 : before.line_length) - (back ? 1U : 0U);
        assert(before_text[removed] == '\n' && editor_length(&e) == before_length - 1U);
        for (uint32_t x = 0; x < before_length - 1U; x += 997U)
            assert(at(x) == before_text[x < removed ? x : x + 1U]);
        { uint32_t last = before_length - 2U; /* last byte of the joined text */
          assert(at(last) == before_text[last < removed ? last : last + 1U]); }
        /* Enter at the joining boundary is the inverse. */
        assert(key(KEY_ENTER) == 1 && e.line_count == 100);
        assert(line_len(left) == alen && line_len(left + 1) == blen);
        assert(same_text());
    }
    /* Every split position, both inverses, up to 300 bytes. */
    for (unsigned int n = 0; n <= 300; ++n)
    for (unsigned int split = 0; split <= n; ++split)
    for (unsigned int back = 0; back < 2; ++back) {
        init(); fill_reference(n, 'a');
        doc_begin(); doc_str(reference); doc_str("tail"); doc_end(); cursor(0, split);
        assert(editor_key(&e, KEY_ENTER) == 1); invariants();
        if (!back) {
            assert(editor_key(&e, KEY_UP) == 1); invariants();
            assert(editor_key(&e, KEY_END) >= 0); invariants();
        }
        assert(editor_key(&e, back ? KEY_BACKSPACE : KEY_DELETE) == 1); invariants();
        assert(e.line_count == 2 && e.cy == 0 && e.cx == split);
        assert(strcmp(line_text(0), reference) == 0 && strcmp(line_text(1), "tail") == 0);
        if (split == 0 || split == n) render_check();
        ++rounds;
    }
    /* Explicit viewport fixtures; offsets need not compact. */
    static const struct { unsigned int left, back, ro, co, len, out_ro, out_co; } views[] = {
        {22,1,23,0,3,22,0}, {22,1,1,0,3,1,0}, {62,1,41,0,3,41,0},
        {22,0,0,0,3,0,0}, {0,0,0,60,128,0,60}
    };
    for (unsigned int i = 0; i < sizeof(views) / sizeof(*views); ++i) {
        init(); doc_begin();
        for (unsigned int r = 0; r < 64; ++r) {
            if (r == views[i].left) {
                memset(reference, 'a', views[i].len); doc_add(reference, views[i].len);
            } else if (r == views[i].left + 1) doc_str("b");
            else doc_str("");
        }
        doc_end();
        cursor(views[i].left + views[i].back, views[i].back ? 0 : views[i].len);
        assert(editor_set_view(&e, views[i].ro, views[i].co) == 0);
        invariants(); render_check();
        assert(key(views[i].back ? KEY_BACKSPACE : KEY_DELETE) == 1);
        assert(e.cy == views[i].left && e.cx == views[i].len);
        assert(e.rowoff == views[i].out_ro && e.coloff == views[i].out_co);
    }
    init(); e.diagnostic = EDITOR_DIAG_DOCUMENT_FULL; snapshot();
    assert(key(KEY_BACKSPACE) == 0 && key(KEY_DELETE) == 0);
    unchanged(EDITOR_DIAG_DOCUMENT_FULL);
    printf("PASS M2.3 joins: %u length/direction/position cases, %u split/join round trips, viewport fixtures\n", cases, rounds);
}

static void expect_position(uint32_t cy, uint32_t cx, uint32_t rowoff, uint32_t coloff) {
    assert(e.cy == cy && e.cx == cx && e.rowoff == rowoff && e.coloff == coloff);
}

static void navigation(int k, uint32_t cy, uint32_t cx, uint32_t rowoff, uint32_t coloff) {
    snapshot();
    assert(key(k) == 1);
    expect_position(cy, cx, rowoff, coloff);
    assert(e.line_count == before.line_count && same_text());
    assert(e.diagnostic == EDITOR_DIAG_READY);
}

static void navigation_noop(int k) {
    snapshot();
    for (unsigned int i = 0; i < 10; ++i) {
        assert(key(k) == 0); /* Main must not redraw for this return value. */
        unchanged(before.diagnostic);
    }
}

static void navigation_tests(void) {
    unsigned int i, p, from, to;
    const unsigned int lengths[] = {0,1,79,80,81,255,256,257,600};
    init();
    navigation_noop(KEY_UP); navigation_noop(KEY_DOWN);
    e.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
    navigation_noop(KEY_UP); navigation_noop(KEY_DOWN);

    init(); doc_begin(); doc_str("abcd"); doc_str("efgh"); doc_end();
    cursor(0, 3); e.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
    navigation(KEY_DOWN, 1, 3, 0, 0);
    navigation_noop(KEY_DOWN);
    navigation(KEY_UP, 0, 3, 0, 0);
    navigation_noop(KEY_UP);

    /* Long -> short -> empty -> short -> long: no preferred column. */
    init(); memset(reference, 'a', 600);
    doc_begin(); doc_add(reference, 600); doc_str("xy"); doc_str(""); doc_end();
    cursor(0, 600);
    navigation(KEY_DOWN, 1, 2, 0, 2);
    navigation(KEY_DOWN, 2, 0, 0, 0);
    navigation(KEY_UP, 1, 0, 0, 0);
    assert(key(KEY_END) == 1); expect_position(1, 2, 0, 0);
    navigation(KEY_UP, 0, 2, 0, 0);
    assert(key(KEY_END) == 1); expect_position(0, 600, 0, 521);
    assert(key(KEY_HOME) == 1); expect_position(0, 0, 0, 0);

    for (from = 0; from < sizeof(lengths)/sizeof(*lengths); ++from)
    for (to = 0; to < sizeof(lengths)/sizeof(*lengths); ++to)
    for (p = 0; p <= lengths[from]; p += lengths[from] > 300 ? 7U : 1U) {
        unsigned int x = p < lengths[to] ? p : lengths[to];
        unsigned int off = p >= 80 ? p - 79 : 0;
        unsigned int after_off = x < off ? x : off;
        init();
        memset(reference, 'a', lengths[from]);
        memset(reference + lengths[from], 'b', lengths[to]);
        doc_begin(); doc_add(reference, lengths[from]);
        doc_add(reference + lengths[from], lengths[to]); doc_end();
        cursor(0, p);
        navigation(KEY_DOWN, 1, x, 0, after_off);
        navigation(KEY_UP, 0, x, 0, after_off);
        doc_begin(); doc_add(reference + lengths[from], lengths[to]);
        doc_add(reference, lengths[from]); doc_end();
        cursor(1, p);
        navigation(KEY_UP, 0, x, 0, after_off);
    }

    /* Scroll through 300 lines (well beyond the former 64-line limit). */
    init(); doc_begin();
    for (i = 0; i < 300; ++i) doc_str("abc");
    doc_end(); cursor(0, 2);
    for (i = 1; i < 300; ++i)
        navigation(KEY_DOWN, i, 2, i >= 23 ? i - 22 : 0, 0);
    expect_position(299, 2, 277, 0);
    navigation_noop(KEY_DOWN);
    for (i = 299; i > 0; --i) {
        unsigned int y = i - 1;
        navigation(KEY_UP, y, 2, y < 277 ? y : 277, 0);
    }
    expect_position(0, 2, 0, 0);
    navigation_noop(KEY_UP);

    /* Split plus actual navigation, including long-line offset reset. */
    init(); for (i = 0; i < 85; ++i) key('a');
    key(KEY_ENTER); key('x'); key('y');
    navigation(KEY_UP, 0, 2, 0, 0);
    key(KEY_END); expect_position(0, 85, 0, 6);
    navigation(KEY_DOWN, 1, 2, 0, 2);
    key(KEY_ENTER); expect_position(2, 0, 0, 0);
    navigation(KEY_UP, 1, 0, 0, 0);
    key('X'); assert(strcmp(line_text(1), "Xxy") == 0);
    puts("PASS M2.3 navigation: Up/Down clamping, no preferred column, 23x80 view, 300-line scroll");
}

static void interpreter_tests(void) {
    static struct ansi_screen m;
    const char *bad[] = {"\033[0;1H", "\033[26;1H", "\033[1;0H", "\033[1;81H",
        "\033[1H", "\033[;1H", "\033[1;;1H", "\033[999;1H", "\033[31m",
        "\033[1A", "\033[0K", "\033[3J", "\033[?7l", "\033X", "\n"};
    for (unsigned int i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        ansi_init(&m, '#');
        assert(ansi_feed(&m, bad[i], (unsigned int)strlen(bad[i])) == -1);
    }
    ansi_init(&m, '#');
    assert(ansi_feed(&m, "\033[2J", 4) == 0);
    for (unsigned int y = 0; y < 25; ++y)
        for (unsigned int x = 0; x < 80; ++x) assert(m.cells[y][x] == ' ');
    assert(ansi_feed(&m, "\033[?25l", 6) == 0 && !m.visible);
    assert(ansi_feed(&m, "\033[?25h\033[0m", 10) == 0 && m.visible);
    assert(ansi_feed(&m, "\033[1;80H", 7) == 0);
    assert(ansi_feed(&m, "A", 1) == 0 && m.pending_wrap && !m.wraps);
    assert(ansi_feed(&m, "B", 1) == 0 && m.wraps == 1 && m.row == 2);
    assert(m.cells[0][79] == 'A' && m.cells[1][0] == 'B');
    assert(ansi_feed(&m, "\033[2;1H\033[2K", 10) == 0);
    assert(m.cells[1][0] == ' ' && m.cells[0][79] == 'A');
    assert(ansi_feed(&m, "\033[25;80HAB", 10) == 0);
    assert(m.scrolls == 1 && m.bottom_right_writes == 1);
    ansi_init(&m, '#');
    assert(ansi_feed(&m, "\033[", 2) == 0 && m.state == 2);
    assert(ansi_feed(&m, "X", 1) == -1); /* Unknown completed CSI. */
    puts("PASS ANSI model: strict grammar/ranges, ED/EL/SGR/visibility and pending-wrap/scroll detection");
}

/* 64 lines x 256 printable bytes; cursor (22,79); DOCUMENT FULL shown.
 * F3: 23 visible rows of 80 bytes = 143 RX services per frame. M2.3-RXFIX1
 * adds floor(256/16) = 16 line-scan services for each of the 22 non-cursor
 * rows (find_eol over the whole row): 143 + 352 = 495. M2.3-RXFIX3 adds one
 * service per document row after its prefix (B1: 23), one after the line
 * scan of every non-cursor row (B2: 22) and one inside the status line (A):
 * 495 + 46 = 541 (FULL_FRAME_SESSIONS). */
#define FULL_FRAME_SESSIONS 541
static void full_fixture(void) {
    init(); doc_begin();
    for (unsigned int r = 0; r < 64; ++r) {
        for (unsigned int x = 0; x < 256; ++x)
            reference[x] = (char)('!' + (r * 7U + x) % 94U);
        doc_add(reference, 256);
    }
    doc_end();
    cursor(22, 79);
    e.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
}

static unsigned int full_fixture_frame(void) {
    full_fixture(); render_check();
    return output_length;
}

static void renderer_tests(void) {
    const unsigned int counts[] = {1,5,23,24,64,100};
    const unsigned int lengths[] = {0,1,79,80,81,256,300};
    const unsigned int offsets[] = {0,1,6,177};
    const unsigned int row_offsets[] = {0,1,41,77};
    reset_io(); assert(terminal_open() == 0); init(); render_check();
    doc_begin(); doc_str("short row"); doc_end(); cursor(0, 4); render_check();
    for (unsigned int a = 0; a < sizeof(counts)/sizeof(*counts); ++a)
    for (unsigned int b = 0; b < sizeof(row_offsets)/sizeof(*row_offsets); ++b) {
        if (row_offsets[b] >= counts[a]) continue;
        for (unsigned int edge = 0; edge < 2; ++edge) {
            unsigned int y = row_offsets[b];
            if (edge) { y += 22; if (y >= counts[a]) y = counts[a] - 1; }
            init(); doc_begin();
            for (unsigned int r = 0; r < counts[a]; ++r) {
                unsigned int length = r == y ? 256U : lengths[r % 7];
                for (unsigned int x = 0; x < length; ++x)
                    reference[x] = (char)(r == y ? 'x' : 'A' + (r + x) % 26);
                doc_add(reference, length);
            }
            doc_end();
            for (unsigned int c = 0; c < 4; ++c) {
                cursor(y, offsets[c] + 79);
                assert(editor_set_view(&e, row_offsets[b], offsets[c]) == 0);
                render_check();
            }
        }
    }
    unsigned int full = full_fixture_frame();
    assert(full <= EDITOR_FRAME_BOUND);
    e.diagnostic = EDITOR_DIAG_READY; render_check();
    for (int chunk = 1; chunk <= 3; ++chunk) { partial = chunk; render_check(); }
    partial = 0;
    for (unsigned int i = 0; i < 100; ++i) render_check(); /* No accumulating capture overflow. */
    cursor(22, 3); render_check();
    init(); render_check(); /* Previously occupied rows become blank. */
    memset(screen.cells[24], '!', 80); render_check(); /* Persistent warning restored. */
    /* A corrupt byte in a later visible row is found after part of the frame
     * is assembled, yet no bytes of that frame may be transmitted. */
    for (int bad = 0; bad < 3; ++bad) {
        static const char values[] = {27, 0, (char)200};
        full_fixture();
        uint32_t target = line_start_of(10) + 5U;
        uint32_t physical = target < e.gap_start ? target : target + (e.gap_end - e.gap_start);
        char saved = e.text[physical];
        e.text[physical] = values[bad];
        output_length = 0; int old_writes = writes;
        assert(editor_render(&e) == -1 && writes == old_writes && output_length == 0);
        e.text[physical] = saved;
    }
    /* Inconsistent cached state is rejected before any output. */
    full_fixture(); snapshot();
    e.line_start += 1U;
    { int old_writes = writes; assert(editor_render(&e) == -1 && writes == old_writes); }
    assert(editor_check(&e) == -1);
    e = before;
    assert(editor_check(&e) == 0);
    assert(terminal_close(0) == 0);
    printf("PASS M2.3 renderer: all 2000 cells, viewport boundaries, %u-byte fixture frame, atomic assembly errors\n", full);
}

static void renderer_failure_tests(void) {
    unsigned int full;
    reset_io(); assert(terminal_open() == 0); full = full_fixture_frame();
    assert(terminal_close(0) == 0);
    const unsigned int cutoffs[] = {1,2,8,12,25,full - 1U,full};
    for (unsigned int i = 0; i < sizeof(cutoffs)/sizeof(*cutoffs); ++i) {
        reset_io(); assert(terminal_open() == 0);
        model_output = 1; partial = 1; fail_write = (int)cutoffs[i];
        assert(editor_render(&e) == -1);
        /* Cleanup's new ESC cancels a possibly interrupted CSI prefix. */
        assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
        assert(screen.visible && screen.state == 0 && !screen.error);
        assert(!screen.wraps && !screen.scrolls && !screen.bottom_right_writes);
    }
    reset_io(); assert(terminal_open() == 0);
    fault = 6; screen.visible = 0; model_output = 1;
    assert(editor_render(&e) == -1);
    assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
    assert(!screen.visible); /* Cannot guarantee visibility when every send fails. */
    assert(writes == 4); /* Failed frame plus all three cleanup write attempts. */
    puts("PASS renderer failures: interrupted CSI, zero writes, restore/unbind and best-effort cursor cleanup");
}

/* ---- capacity, large documents, gap moves and integrity ----------------- */

static void capacity_tests(void) {
    reset_io(); assert(terminal_open() == 0);
    /* Exactly 131072 bytes via load; one more byte is refused atomically. */
    init();
    for (uint32_t i = 0; i < EDITOR_CAPACITY; ++i)
        build[i] = (i % 100U) == 99U ? '\n' : (char)('a' + i % 26U);
    assert(editor_load(&e, build, EDITOR_CAPACITY) == 0);
    invariants();
    assert(editor_length(&e) == EDITOR_CAPACITY && e.line_count == 1U + EDITOR_CAPACITY / 100U);
    snapshot();
    assert(editor_load(&e, build, EDITOR_CAPACITY + 1U) == -1);
    unchanged(EDITOR_DIAG_READY);
    /* Full: printable and Enter rejected at start, middle and end. */
    const uint32_t lines[] = {0, 600, e.line_count - 1U};
    for (unsigned int i = 0; i < 3; ++i) {
        cursor(lines[i], line_len(lines[i]) / 2U);
        e.diagnostic = EDITOR_DIAG_READY;
        snapshot();
        assert(key('Z') == 1); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
        assert(key('Z') == 0); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
        assert(key(KEY_ENTER) == 0); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
        /* Navigation and deletion still work; freeing space re-enables input. */
        assert(key(KEY_LEFT) == 1 && e.diagnostic == EDITOR_DIAG_READY);
        assert(key(KEY_RIGHT) == 1);
        assert(key(KEY_BACKSPACE) == 1 && editor_length(&e) == EDITOR_CAPACITY - 1U);
        assert(key('Q') == 1 && editor_length(&e) == EDITOR_CAPACITY);
        assert(at(e.line_start + e.cx - 1U) == 'Q');
        assert(key('Q') == 1 && e.diagnostic == EDITOR_DIAG_DOCUMENT_FULL);
        assert(key(KEY_DELETE) >= 0 && key(KEY_ENTER) == 1);
        assert(editor_length(&e) == EDITOR_CAPACITY);
    }
    /* Just below capacity: CAP-1 then exactly one more byte, then refusal. */
    assert(editor_load(&e, build, EDITOR_CAPACITY - 1U) == 0);
    cursor(5, 3);
    assert(key(KEY_ENTER) == 1 && editor_length(&e) == EDITOR_CAPACITY);
    snapshot();
    assert(key(KEY_ENTER) == 1); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
    /* Typing a whole 128 KiB document from empty, mixed lines. */
    init();
    for (uint32_t i = 0; i < EDITOR_CAPACITY; ++i)
        assert(fast_key(i % 61U == 60U ? KEY_ENTER : 'A' + (int)(i % 26U)) == 1);
    invariants(); render_check();
    assert(editor_length(&e) == EDITOR_CAPACITY && e.line_count == 1U + EDITOR_CAPACITY / 61U);
    for (uint32_t i = 0; i < EDITOR_CAPACITY; i += 4093U)
        assert(at(i) == (i % 61U == 60U ? '\n' : (char)('A' + i % 26U)));
    assert(fast_key('x') == 1 && e.diagnostic == EDITOR_DIAG_DOCUMENT_FULL);
    render_check();
    /* Tiny capacities: every boundary is reached quickly and exhaustively. */
    static char tiny[8];
    for (uint32_t cap = 1; cap <= 8; ++cap) {
        init_capacity(tiny, cap);
        for (uint32_t i = 0; i < cap; ++i) assert(key(i % 3U == 2U ? KEY_ENTER : 'a') == 1);
        snapshot();
        assert(key('b') == 1); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
        assert(key(KEY_ENTER) == 0); unchanged(EDITOR_DIAG_DOCUMENT_FULL);
        assert(key(KEY_BACKSPACE) == 1 && key('b') == 1);
        assert(editor_length(&e) == cap);
    }
    assert(terminal_close(0) == 0);
    puts("PASS M2.3 capacity: exactly 131072 bytes, CAP-1, atomic refusal of insert/Enter, free-and-reinsert, typing 128 KiB");
}

static void large_document_tests(void) {
    reset_io(); assert(terminal_open() == 0);
    /* 1000 lines typed, then random access by goto and edits at both ends. */
    init();
    for (unsigned int i = 0; i < 1000; ++i) {
        char label[16];
        int n = snprintf(label, sizeof(label), "line %u", i);
        for (int j = 0; j < n; ++j) fast_key(label[j]);
        if (i != 999) fast_key(KEY_ENTER);
    }
    invariants(); render_check();
    assert(e.line_count == 1000 && strcmp(line_text(777), "line 777") == 0);
    cursor(0, 0); render_check(); key('#');
    cursor(999, 8); render_check(); key('#');
    cursor(500, 4); key(KEY_DELETE); key(KEY_ENTER); /* "line 500" -> "line" / "500" */
    assert(e.line_count == 1001 && strcmp(line_text(0), "#line 0") == 0);
    assert(strcmp(line_text(500), "line") == 0 && strcmp(line_text(501), "500") == 0);
    assert(strcmp(line_text(502), "line 501") == 0 && strcmp(line_text(1000), "line 999#") == 0);
    /* One 128 KiB-1 line: long scans and gap moves service RX. */
    init();
    memset(build, 'q', EDITOR_CAPACITY - 1U);
    assert(editor_load(&e, build, EDITOR_CAPACITY - 1U) == 0);
    cursor(0, 70000); render_check();
    unsigned int sessions = (unsigned int)poll_sessions;
    assert(key('M') == 1); /* gap moves from the end to 70000 */
    assert((unsigned int)poll_sessions > sessions + 50U);
    assert(at(70000) == 'M' && editor_length(&e) == EDITOR_CAPACITY);
    key(KEY_HOME); key(KEY_DELETE); key(KEY_END); key(KEY_BACKSPACE);
    assert(e.line_length == EDITOR_CAPACITY - 2U && at(69999) == 'M');
    /* Up/Down across a huge line: line 1 is the huge one. */
    memset(model, 'q', 100000); /* separate source: doc_* writes into build */
    init(); doc_begin(); doc_str("top");
    doc_add(model, 100000); doc_str("end"); doc_end();
    cursor(2, 3); render_check();
    assert(key(KEY_UP) == 1 && e.cx == 3 && e.line_length == 100000);
    assert(key(KEY_UP) == 1 && e.cy == 0);
    assert(key(KEY_DOWN) == 1 && key(KEY_DOWN) == 1 && e.cy == 2);
    /* An RX failure during a long gap move: -1, logical text unchanged. */
    init(); assert(editor_load(&e, model, 60000) == 0); /* 60000 x 'q' */
    cursor(0, 60000); key('E');
    cursor(0, 0); snapshot();
    rx_failure = -1;
    assert(editor_key(&e, 'S') == -1);
    rx_failure = 0;
    assert(same_text() && e.cx == 0 && editor_check(&e) == 0);
    assert(terminal_close(1) == 1);
    /* 7-digit status numbers at the maximum supported capacity. */
    static char huge[EDITOR_MAX_CAPACITY];
    reset_io(); assert(terminal_open() == 0);
    init_capacity(huge, EDITOR_MAX_CAPACITY);
    static char big_doc[2000000];
    memset(big_doc, '\n', 999999); memset(big_doc + 999999, 'x', 1000000);
    assert(editor_load(&e, big_doc, 1999999) == 0);
    assert(e.line_count == 1000000);
    assert(editor_goto(&e, 999999, 1000000) == 0);
    render_check();
    assert(output_length <= EDITOR_FRAME_BOUND);
    assert(strstr(output, "Row 1000000/1000000 Col 1000000/1000000 Used 1999999/8388608 | READY"));
    assert(terminal_close(0) == 0);
    puts("PASS M2.3 large documents: 1000 lines, 128 KiB single line, huge-line Up/Down, RX service in gap moves, 7-digit status");
}

/* Reference model: flat text plus (line, column) cursor (declared above). */

static uint32_t model_line_start(uint32_t line) {
    uint32_t i = 0;
    while (line) { assert(i < model_length); if (model[i++] == '\n') --line; }
    return i;
}

static uint32_t model_line_len(uint32_t start) {
    uint32_t n = 0;
    while (start + n < model_length && model[start + n] != '\n') ++n;
    return n;
}

static void integrity_tests(void) {
    uint32_t seed = 12345, cy = 0, cx = 0, lines = 1, ops = 0;
    reset_io(); assert(terminal_open() == 0);
    static char small_store[6000];
    init_capacity(small_store, sizeof(small_store));
    model_length = 0;
    for (unsigned int step = 0; step < 60000; ++step) {
        seed = seed * 1103515245U + 12345U;
        unsigned int r = (seed >> 16) % 100U;
        int k;
        if (r < 45) k = ' ' + (int)((seed >> 8) % 95U);
        else if (r < 52) k = KEY_ENTER;
        else if (r < 62) k = KEY_BACKSPACE;
        else if (r < 70) k = KEY_DELETE;
        else if (r < 77) k = KEY_UP;
        else if (r < 84) k = KEY_DOWN;
        else if (r < 90) k = KEY_LEFT;
        else if (r < 95) k = KEY_RIGHT;
        else if (r < 97) k = KEY_HOME;
        else k = KEY_END;
        /* Apply to the model. */
        uint32_t start = model_line_start(cy), len = model_line_len(start), pos = start + cx;
        int full = model_length == sizeof(small_store);
        if ((k >= 32 && k <= 126) || k == KEY_ENTER) {
            if (!full) {
                memmove(model + pos + 1, model + pos, model_length - pos);
                model[pos] = k == KEY_ENTER ? '\n' : (char)k;
                ++model_length;
                if (k == KEY_ENTER) { ++cy; cx = 0; ++lines; } else ++cx;
            }
        } else if (k == KEY_BACKSPACE) {
            if (cx || cy) {
                if (!cx) { uint32_t ps = model_line_start(cy - 1U); cx = model_line_len(ps); --cy; --lines; }
                else --cx;
                memmove(model + pos - 1, model + pos, model_length - pos);
                --model_length;
            }
        } else if (k == KEY_DELETE) {
            if (cx < len || cy + 1U < lines) {
                if (cx == len) --lines;
                memmove(model + pos, model + pos + 1, model_length - pos - 1U);
                --model_length;
            }
        } else if (k == KEY_UP) {
            if (cy) { --cy; uint32_t l = model_line_len(model_line_start(cy)); if (cx > l) cx = l; }
        } else if (k == KEY_DOWN) {
            if (cy + 1U < lines) { ++cy; uint32_t l = model_line_len(model_line_start(cy)); if (cx > l) cx = l; }
        } else if (k == KEY_LEFT) { if (cx) --cx; }
        else if (k == KEY_RIGHT) { if (cx < len) ++cx; }
        else if (k == KEY_HOME) cx = 0;
        else cx = len;
        assert(editor_key(&e, k) >= 0);
        ++ops;
        assert(e.cy == cy && e.cx == cx && e.line_count == lines);
        assert(editor_length(&e) == model_length);
        if (step % 97U == 0) {
            invariants();
            for (uint32_t i = 0; i < model_length; ++i) assert(at(i) == model[i]);
        }
        if (step % 1999U == 0) render_check();
    }
    invariants();
    for (uint32_t i = 0; i < model_length; ++i) assert(at(i) == model[i]);
    assert(terminal_close(0) == 0);
    printf("PASS M2.3 integrity: %u random edits against a flat reference model (6000-byte capacity, full/empty transitions)\n", ops);
}

static void gap_stress_tests(void) {
    reset_io(); assert(terminal_open() == 0);
    /* Edits alternating between far-apart positions in a ~128 KiB document. */
    init();
    for (uint32_t i = 0; i < EDITOR_CAPACITY - 2000U; ++i)
        build[i] = (i % 128U) == 127U ? '\n' : (char)('a' + i % 26U);
    assert(editor_load(&e, build, EDITOR_CAPACITY - 2000U) == 0);
    memcpy(model, build, EDITOR_CAPACITY - 2000U);
    model_length = EDITOR_CAPACITY - 2000U;
    uint32_t seed = 777;
    for (unsigned int step = 0; step < 400; ++step) {
        seed = seed * 1103515245U + 12345U;
        uint32_t line = (seed >> 8) % e.line_count;
        uint32_t start = model_line_start(line), len = model_line_len(start);
        uint32_t column = len ? (seed >> 4) % (len + 1U) : 0;
        assert(editor_goto(&e, line, column) == 0);
        uint32_t pos = start + column;
        if (step % 2U == 0) {
            if (model_length < EDITOR_CAPACITY) {
                memmove(model + pos + 1, model + pos, model_length - pos);
                model[pos] = '*'; ++model_length;
            }
            assert(editor_key(&e, '*') >= 0);
        } else if (column < len) {
            memmove(model + pos, model + pos + 1, model_length - pos - 1U);
            --model_length;
            assert(editor_key(&e, KEY_DELETE) == 1);
        }
        assert(editor_length(&e) == model_length);
        if (step % 50U == 0) {
            invariants(); render_check();
            for (uint32_t i = 0; i < model_length; ++i) assert(at(i) == model[i]);
        }
    }
    invariants();
    for (uint32_t i = 0; i < model_length; ++i) assert(at(i) == model[i]);
    assert(terminal_close(0) == 0);
    puts("PASS M2.3 gap stress: 400 far-apart edits in a 126 KiB document match the reference model");
}

static void parser_case(const int *bytes, unsigned int count,
                        const int *expected, unsigned int events) {
    unsigned int i, at = 0;
    reset_io();
    assert(terminal_open() == 0);
    init();
    for (i = 0; i < count; ++i) input[input_length++] = bytes[i];
    for (i = 0; i < count; ++i) {
        int k, result = terminal_read_key(&k);
        assert(result >= 0);
        if (result) {
            assert(at < events && k == expected[at++]);
            if (k != KEY_QUIT) key(k);
        } else invariants();
    }
    assert(at == events);
    assert(terminal_close(0) == 0);
}

#define PARSE(bytes, expected) parser_case(bytes, sizeof(bytes)/sizeof(*(bytes)), \
                                         expected, sizeof(expected)/sizeof(*(expected)))

static void parser_tests(void) {
    const int cr[] = {13}, lf[] = {10}, crlf[] = {13,10};
    const int delayed[] = {13,-1,10}, twice[] = {13,10,13,10};
    const int enter[] = {KEY_ENTER}, two[] = {KEY_ENTER,KEY_ENTER};
    PARSE(cr, enter); assert(e.line_count == 2);
    parser_case(lf, 1, NULL, 0); assert(e.line_count == 1);
    PARSE(crlf, enter); assert(e.line_count == 2);
    PARSE(delayed, enter); assert(e.line_count == 2);
    PARSE(twice, two); assert(e.line_count == 3);
    const int two_cr[] = {13,13};
    PARSE(two_cr, two); assert(e.line_count == 3);
    const int cr_inside[] = {27,'[',13,'3','~',27,'O',13,'F',27,13,-1};
    parser_case(cr_inside, sizeof(cr_inside)/sizeof(*cr_inside), NULL, 0);
    assert(e.line_count == 1);
    const int normal[] = {27,'[','D',27,'O','C',27,'[','H',27,'O','F',
                          27,'[','3','~',27,'[','7','~',27,'[','8','~',8,127,28,9};
    /* Stage 5C: Tab (9) is the KEY_TAB event (ignored by the main loop). */
    const int keys[] = {KEY_LEFT,KEY_RIGHT,KEY_HOME,KEY_END,KEY_DELETE,
                        KEY_HOME,KEY_END,KEY_BACKSPACE,KEY_BACKSPACE,KEY_TAB};
    PARSE(normal, keys);
    const int recovery[] = {27,27,'[','D',27,-1,'x',27,'[','9','~','y',
                            27,'[',-1,13,'3','~','z',27,']','a','b',10,-1,'v'};
    const int recovered[] = {KEY_LEFT,'x','y','z','v'};
    PARSE(recovery, recovered);
    assert(e.line_count == 1 && strcmp(line_text(0),"xyzv") == 0);
    int long_sequence[40];
    long_sequence[0] = 27; long_sequence[1] = '[';
    for (int i = 2; i < 35; ++i) long_sequence[i] = '1';
    long_sequence[35] = 13; long_sequence[36] = '~'; long_sequence[37] = 'x';
    const int x[] = {'x'};
    parser_case(long_sequence, 38, x, 1); assert(e.line_count == 1);
    const int quit[] = {KEY_QUIT};
    const int prefixes[][4] = {{0,0,0,0},{27,0,0,0},{27,'[',0,0},
        {27,'O',0,0},{27,'[',-1,0},{27,']',0,0}};
    const unsigned int lengths[] = {0,1,2,2,3,2};
    for (unsigned int i = 0; i < 6; ++i) {
        int bytes[5];
        for (unsigned int j = 0; j < lengths[i]; ++j) bytes[j] = prefixes[i][j];
        bytes[lengths[i]] = 17;
        parser_case(bytes, lengths[i] + 1, quit, 1);
    }
    puts("PASS parser: CR/LF/CRLF, timeout, sequence recovery and Ctrl-Q priority");
}

static void lifecycle_tests(void) {
    int normal_writes;
    reset_io(); input[input_length++] = 17;
    assert(kmain() == 0 && restores == 1 && unbinds == 1);
    normal_writes = writes;
    for (int i = 1; i <= normal_writes; ++i) {
        reset_io(); fail_write = i; input[input_length++] = 17;
        assert(kmain() == 1 && restores == 1 && unbinds == 1);
    }
    for (int f = 1; f <= 6; ++f) {
        reset_io(); fault = f; input[input_length++] = 17;
        assert(kmain() == 1 && unbinds == (f != 1));
        if (f >= 3) assert(restores == 1);
    }
    reset_io(); input[input_length++] = -2;
    assert(kmain() == 1 && restores == 1 && unbinds == 1);
    reset_io(); input[input_length++] = -1; input[input_length++] = 17;
    assert(kmain() == 0 && writes == normal_writes);
    reset_io();
    input[input_length++] = 27; input[input_length++] = '['; input[input_length++] = 'A';
    input[input_length++] = 27; input[input_length++] = '['; input[input_length++] = 'B';
    input[input_length++] = 17;
    assert(kmain() == 0 && writes == normal_writes); /* Actual no-op: no redraw. */
    reset_io(); partial = 1; input[input_length++] = 17;
    assert(kmain() == 0 && restores == 1 && unbinds == 1);
    /* Failure on the redraw after an Enter, not just on initial output. */
    reset_io(); fail_write = 2; input[input_length++] = 13;
    assert(kmain() == 1 && restores == 1 && unbinds == 1);
    reset_io();
    input[input_length++] = 'a'; input[input_length++] = 'b';
    input[input_length++] = 13; input[input_length++] = 10;
    input[input_length++] = 'x'; input[input_length++] = 17;
    /* FIO-SAVE (delta D-I3-01): a dirty document needs an explicit y after
     * the idle gap that ends the quit boundary (HOLD) */
    input[input_length++] = -1; input[input_length++] = 'y';
    assert(kmain() == 0 && restores == 1 && unbinds == 1);
    assert(strstr(output, "Row 2/2 Col 1/1 Used 4/131072 | READY"));
    puts("PASS lifecycle: I/O errors, partial writes, timeout without redraw and cleanup");
}

static void read_expected(int expected) {
    int k = KEY_NONE;
    assert(terminal_read_key(&k) == 1 && k == expected);
}

static void transport_tests(void) {
    int k;
    /* Pre-TX input, plus one fragment per write, followed by real A/B. */
    reset_io(); assert(terminal_open() == 0);
    arrive('x', 0);
    for (int i = 0; i < 90; ++i) {
        arrive(27, 1 + i * 3); arrive('[', 2 + i * 3);
        arrive((unsigned char)(i % 2 ? 'B' : 'A'), 3 + i * 3);
    }
    arrive('A', 271); arrive('B', 272);
    for (int i = 0; i < 272; ++i) assert(terminal_write("t", 1) == 0);
    assert(!polling && arrival_at == arrival_count);
    read_expected('x');
    for (int i = 0; i < 90; ++i) {
        assert(terminal_read_key(&k) == 0 && k == KEY_NONE);
        /* Empty polls between fragments must not expire ESC/CSI. */
        assert(terminal_write("", 0) == 0);
        assert(terminal_write("t", 1) == 0);
        assert(terminal_read_key(&k) == 0);
        read_expected(i % 2 ? KEY_DOWN : KEY_UP);
    }
    read_expected('A'); read_expected('B');
    assert(terminal_close(0) == 0);

    /* A prefix consumed by the parser survives empty polling during TX;
     * receive each continuation in a later write, not a timed read. */
    reset_io(); assert(terminal_open() == 0);
    input[input_length++] = 27;
    assert(terminal_read_key(&k) == 0);
    assert(terminal_write("idle", 4) == 0);
    arrive('[', writes + 1);
    assert(terminal_write("t", 1) == 0);
    assert(terminal_read_key(&k) == 0);
    assert(terminal_write("idle", 4) == 0);
    arrive('A', writes + 1);
    assert(terminal_write("t", 1) == 0);
    read_expected(KEY_UP);
    assert(terminal_close(0) == 0);

    /* Actual frame bytes remain identical while RX arrives inside ANSI
     * sequences. Use static captures; no additional target allocation. */
    {
        static char frame_copy[EDITOR_FRAME_BOUND];
        unsigned int length;
        reset_io(); assert(terminal_open() == 0); full_fixture();
        assert(editor_render(&e) == 0);
        length = output_length; assert(length <= sizeof(frame_copy));
        memcpy(frame_copy, output, length);
        output_length = 0;
        arrive(27, writes + 1); arrive('[', writes + 2); arrive('B', writes + 3);
        assert(editor_render(&e) == 0);
        assert(output_length == length && memcmp(frame_copy, output, length) == 0);
        assert(terminal_read_key(&k) == 0);
        assert(terminal_read_key(&k) == 0); read_expected(KEY_DOWN);
        assert(terminal_close(0) == 0);
    }

    /* Exactly 512 queued bytes, wrap-around, then FIFO before fresh RX. */
    reset_io(); assert(terminal_open() == 0);
    for (int i = 0; i < 512; ++i) arrive((unsigned char)(' ' + i % 95), 0);
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    for (int i = 0; i < 300; ++i) read_expected(' ' + i % 95);
    for (int i = 0; i < 300; ++i) arrive((unsigned char)(' ' + i % 95), writes);
    assert(terminal_write("abcdefghijklmnopqrst", 20) == 0);
    for (int i = 300; i < 512; ++i) read_expected(' ' + i % 95);
    for (int i = 0; i < 300; ++i) read_expected(' ' + i % 95);
    input[input_length++] = 'z'; read_expected('z');
    assert(terminal_close(0) == 0);

    /* FIO-SAVE I4 (delta D-I4-01): the software FIFO overflow is recoverable, not fatal. */
    /* Overflow across an escape prefix: the queued input (incl. the partial
     * ESC [ A and the overflowing Ctrl-Q) is dropped, the frame completes,
     * HOLD follows, an OVERRUN is reported until acknowledged, and input
     * resumes after an idle gap without any stale key. */
    reset_io(); assert(terminal_open() == 0);
    for (int i = 0; i < 510; ++i) arrive('x', 0);
    arrive(27, 0); arrive('[', 0); arrive('A', 0); arrive(17, 0);
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    /* the 513th byte ('A') overflows; the Ctrl-Q after it lands in HOLD */
    assert(arrival_at == 514 && writes == 36);
    assert(terminal_overrun_pending());
    assert(terminal_read_input(&k) == TERMINAL_INPUT_OVERRUN && k == KEY_NONE);
    assert(terminal_poll_input(&k) == TERMINAL_INPUT_OVERRUN && k == KEY_NONE);
    assert(terminal_read_key(&k) == 0 && k == KEY_NONE);
    terminal_overrun_ack();
    input[input_length++] = 'q';              /* HOLD: ignored, no Ctrl-Q survived */
    input[input_length++] = -1;               /* idle gap ends HOLD */
    input[input_length++] = 'z';
    assert(terminal_read_key(&k) == 0 && k == KEY_NONE);   /* queued Ctrl-Q: HOLD */
    assert(terminal_read_key(&k) == 0 && k == KEY_NONE);   /* 'q': HOLD */
    assert(terminal_read_key(&k) == 0);                    /* idle gap */
    read_expected('z');
    assert(terminal_write("x", 1) == 0);
    assert(terminal_close(0) == 0 && restores == 1 && unbinds == 1);
    assert(strstr(output, "\033[?25h") && !polling);

    /* Fail polling entry and timed restoration separately. Both attempt
     * timed restoration; no input may be dispatched after either failure. */
    for (int failure = 2; failure <= 3; ++failure) {
        reset_io(); assert(terminal_open() == 0); fail_set = failure;
        assert(terminal_write("x", 1) == -1 && sets == 3);
        assert(writes == (failure == 2 ? 0 : 1));
        assert(terminal_read_key(&k) == -1);
        assert(terminal_close(0) == 1 && restores == 1 && unbinds == 1);
    }
    for (int failure = 0; failure < 4; ++failure) {
        reset_io(); assert(terminal_open() == 0);
        if (failure == 0) rx_failure = -1;
        if (failure == 1) rx_failure = 2;
        if (failure == 2) invalid_write = 1;
        if (failure == 3) fault = 6;
        assert(terminal_write("x", 1) == -1 && !polling);
        assert(terminal_read_key(&k) == -1);
        assert(terminal_close(0) == 1 && restores == 1 && unbinds == 1);
    }
    /* A frame is byte-identical under one-byte TX; cleanup direct writes
     * still handle positive short writes. All 2000 cells checked elsewhere. */
    reset_io(); assert(terminal_open() == 0); partial = 1;
    assert(terminal_write("\033[2;3Habc\033[?25h", 15) == 0);
    assert(output_length == 15 && memcmp(output, "\033[2;3Habc\033[?25h", 15) == 0);
    assert(terminal_close(0) == 0 && restores == 1);
    puts("PASS H07-F1: RX during TX, FIFO order/capacity/wrap/overflow, fragmented autorepeat, mode failures and cleanup");
}

static void rx_service_tests(void) {
    static char expected_frame[EDITOR_FRAME_BOUND];
    unsigned int expected_length;
    int k;
    /* Public calls never nest inside TX. Every successful service restores
     * timed mode, does not transmit, and has exactly one 16-read budget. */
    reset_io(); assert(terminal_open() == 0);
    unsigned int polls = poll_reads;
    assert(terminal_service_rx() == 0 && !polling && writes == 0);
    assert(poll_reads == polls + 1 && sets == 3);
    for (int i = 0; i < 17; ++i) arrive((unsigned char)('a' + i), 0);
    polls = poll_reads;
    assert(terminal_service_rx() == 0 && poll_reads == polls + 16);
    assert(arrival_at == 16 && writes == 0);
    assert(terminal_service_rx() == 0 && arrival_at == 17);
    for (int i = 0; i < 17; ++i) read_expected('a' + i);
    assert(terminal_close(0) == 0);
    assert(terminal_service_rx() == -1);

    /* 29 fixed services (RXFIX3: +1 in the status line), one per rendered
     * document row (RXFIX3 B1), one per scanned non-cursor row (RXFIX3 B2),
     * plus ceil(visible/16) per rendered document row plus
     * (RXFIX1) floor(length/16) per scanned non-cursor row. All construction
     * sessions precede the single F1 TX session. Since RXFIX1 the fixture's
     * own editor_goto also services RX, so counts are taken after it. */
    reset_io(); assert(terminal_open() == 0); full_fixture();
    before = e;
    {
        int base = poll_sessions, base_sets = sets;
        assert(editor_render(&e) == 0 && output_length <= sizeof(expected_frame));
        assert(poll_sessions - base == FULL_FRAME_SESSIONS + 1);
        assert(sets - base_sets == 2 * (FULL_FRAME_SESSIONS + 1));
    }
    expected_length = output_length;
    memcpy(expected_frame, output, expected_length);
    /* One byte becomes available at each construction session and must be
     * pumped by exactly that session. RXFIX3: 541 sessions exceed the
     * 512-byte FIFO when nothing is consumed during a render, so two passes
     * of 512 sessions (1..512 and 30..541) cover every session. */
    for (int pass = 0; pass < 2; ++pass) {
        const int first = pass ? FULL_FRAME_SESSIONS - 511 : 1;
        const int last = pass ? FULL_FRAME_SESSIONS : 512;
        reset_io(); assert(terminal_open() == 0);
        for (int session = first; session <= last; ++session)
            arrive_service((unsigned char)(' ' + (session - 1) % 95), session);
        assert(editor_render(&e) == 0 && arrival_at == (unsigned int)(last - first + 1));
        assert(output_length == expected_length);
        assert(memcmp(output, expected_frame, expected_length) == 0);
        assert(memcmp(&e, &before, sizeof(e)) == 0);
        for (int session = first; session <= last; ++session)
            read_expected(' ' + (session - 1) % 95);
        assert(terminal_close(0) == 0);
    }

    /* Zero/80/256-character row cases have 30/35/35 services (RXFIX3: 29
     * fixed + B1 for the single, cursor, row; no B2). The viewport
     * clips the 256-character row before chunk construction; the single row
     * is the cursor row, which is never scanned (unchanged by RXFIX1). */
    const unsigned int lengths[] = {0,80,256};
    for (unsigned int t = 0; t < 3; ++t) {
        reset_io(); assert(terminal_open() == 0); init();
        memset(reference, 'a', lengths[t]);
        doc_begin(); doc_add(reference, lengths[t]); doc_end();
        int sessions = t ? 35 : 30;
        assert(editor_render(&e) == 0 && poll_sessions == sessions + 1);
        assert(sets == 1 + 2 * (sessions + 1));
        assert(terminal_close(0) == 0);
    }

    /* Fragmented sequence prefix is already in the production parser.
     * Continuations and commands stay ordered without renderer dispatch. */
    /* Session numbers are relative to the end of the fixture (RXFIX1: its
     * editor_goto services RX); the last ones are the frame's last services. */
    reset_io(); assert(terminal_open() == 0); full_fixture(); before = e;
    input[input_length++] = 27; assert(terminal_read_key(&k) == 0);
    {
        int base = poll_sessions, n = FULL_FRAME_SESSIONS;
        arrive_service('[', base + 3); arrive_service('A', base + 7);
        arrive_service(27, base + n - 9); arrive_service('[', base + n - 3);
        arrive_service('B', base + n - 2); arrive_service(17, base + n - 1);
#ifdef KILO_RX_DIAGNOSTICS
        arrive_service(18, base + n); arrive_service(20, base + n);
#endif
    }
    assert(editor_render(&e) == 0 && memcmp(&e, &before, sizeof(e)) == 0);
    assert(terminal_read_key(&k) == 0); read_expected(KEY_UP);
    assert(terminal_read_key(&k) == 0); assert(terminal_read_key(&k) == 0);
    read_expected(KEY_DOWN); read_expected(KEY_QUIT);
#ifdef KILO_RX_DIAGNOSTICS
    read_expected(18); read_expected(20);
#endif
    assert(terminal_close(0) == 0);

    /* Full capacity is legal until a further byte is actually available. */
    reset_io(); assert(terminal_open() == 0); init();
    for (int i = 0; i < 512; ++i) arrive_service('x', 1);
    assert(editor_render(&e) == 0 && arrival_at == 512);
    for (int i = 0; i < 512; ++i) read_expected('x');
    assert(terminal_close(0) == 0);
    reset_io(); assert(terminal_open() == 0); full_fixture(); before = e;
    for (int i = 0; i < 513; ++i) arrive_service('x', 1);
    /* FIO-SAVE I4 (delta D-I4-01): the software FIFO overflow is recoverable, not fatal. */
    assert(editor_render(&e) == 0 && writes > 0);          /* the frame is sent */
    assert(memcmp(&e, &before, sizeof(e)) == 0);
    assert(terminal_overrun_pending() && terminal_read_key(&k) == 0 && !polling);
    terminal_overrun_ack();
    assert(terminal_service_rx() == 0);
    assert(terminal_close(0) == 0 && restores == 1 && unbinds == 1);

    /* Entry/restore failures at EVERY full-frame construction service.
     * Not even a frame prefix may be transmitted. */
    for (int session = 1; session <= FULL_FRAME_SESSIONS; ++session) {
        for (int restore = 0; restore <= 1; ++restore) {
            reset_io(); assert(terminal_open() == 0); full_fixture(); before = e;
            int base_sets = sets; /* 1 before RXFIX1 (open only) */
            fail_set = base_sets - 1 + 2 * session + restore;
            assert(editor_render(&e) == -1 && writes == 0 && output_length == 0);
            assert(sets == base_sets + 2 * session);
            assert(memcmp(&e, &before, sizeof(e)) == 0);
            assert(terminal_read_key(&k) == -1 && terminal_service_rx() == -1);
            assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
        }
    }
    reset_io(); assert(terminal_open() == 0); init(); rx_failure = -1;
    assert(editor_render(&e) == -1 && writes == 0 && !polling && sets == 3);
    assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
    reset_io(); assert(terminal_open() == 0); init();
    fail_set = 2; fail_set_second = 3;
    assert(editor_render(&e) == -1 && writes == 0 && poll_reads == 0);
    assert(terminal_read_key(&k) == -1);
    fault = 4; fail_write = 1;
    assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
    puts("PASS F3: all construction services, <=16 RX budget, no TX, ordered keys, FIFO boundaries, immutable document/frame and all switch failures");
}

/* ---- M2.3-RXFIX1: RX service during line scans ------------------------- */

/* Independent reference for find_eol/find_bol: bytes are examined one at a
 * time; after every 16th examined byte RX is serviced, but only while the
 * terminator ('\n' found, or document start/end reached) is still ahead.
 * `chars` line bytes are followed by a '\n' iff `terminated`. */
static unsigned int ref_scan_services(uint32_t chars, int terminated) {
    unsigned int services = 0;
    uint32_t total = chars + (terminated ? 1U : 0U);
    for (uint32_t examined = 1; examined < total; ++examined)
        if (examined % EDITOR_SCAN_SERVICE_BYTES == 0U) ++services;
    return services;
}

/* Sessions of one editor_render: 29 fixed construction services (RXFIX3:
 * +1 in the status line), one per document row (RXFIX3 B1), one after the
 * scan of every non-cursor row (RXFIX3 B2), one per
 * 16-byte chunk of visible text, the scan of every non-cursor row, and the
 * final TX session. Derived from the document by independent scanning. */
static unsigned int ref_render_sessions(void) {
    unsigned int sessions = 29;
    uint32_t pos = e.top_start;
    for (uint32_t y = 0; y < EDITOR_TEXT_ROWS && e.rowoff + y < e.line_count; ++y) {
        uint32_t row = e.rowoff + y, n = line_len_at(pos);
        uint32_t visible = n > e.coloff ? n - e.coloff : 0U;
        if (visible > EDITOR_COLS) visible = EDITOR_COLS;
        sessions += 1U + (visible + 15U) / 16U;
        if (row != e.cy) sessions += 1U + ref_scan_services(n, row + 1U < e.line_count);
        pos += n + 1U;
    }
    return sessions + 1U;
}

/* rows lines: line 0 has top_len bytes, lines 1..rows-2 are short, the last
 * line has last_len bytes. */
static void scan_doc(uint32_t top_len, unsigned int rows, uint32_t last_len) {
    static char line[1200];
    assert(top_len < sizeof(line) && last_len < sizeof(line));
    init(); doc_begin();
    memset(line, 't', top_len); doc_add(line, top_len);
    for (unsigned int r = 1; r + 1U < rows; ++r) {
        char label[16];
        int n = snprintf(label, sizeof(label), "r%02u", r);
        doc_add(label, (uint32_t)n);
    }
    for (uint32_t i = 0; i < last_len; ++i) line[i] = (char)('a' + i % 26U);
    doc_add(line, last_len);
    doc_end();
}

static unsigned int counted_key(int k, int expected_result) {
    int base = poll_sessions;
    assert(editor_key(&e, k) == expected_result);
    return (unsigned int)(poll_sessions - base);
}

static void rxfix1_tests(void) {
    static const uint32_t tops[] = {0, 15, 16, 17, 31, 47, 79, 133, 200, 1023, 1024, 1025, 1100};
    static const uint32_t closed[][2] = {{0,0},{15,0},{16,1},{17,1},{31,1},{47,2},{79,4},
        {133,8},{200,12},{1023,63},{1024,64},{1025,64},{1100,68}};
    unsigned int cases = 0;
    reset_io(); assert(terminal_open() == 0);
    /* The reference agrees with the closed form at every boundary. */
    for (unsigned int i = 0; i < sizeof(closed)/sizeof(*closed); ++i) {
        assert(ref_scan_services(closed[i][0], 1) == closed[i][1]);
        assert(ref_scan_services(closed[i][0], 0) == (closed[i][0] ? (closed[i][0] - 1U) / 16U : 0U));
    }

    /* A. Enter on the last visible row: one service before the scan plus
     * the scan of the departing top line; with horizontal scroll (last line
     * of 200 bytes, coloff 121) and without (short last line). */
    for (unsigned int t = 0; t < sizeof(tops)/sizeof(*tops); ++t)
    for (unsigned int h = 0; h < 2; ++h) {
        uint32_t last = h ? 200U : 3U;
        scan_doc(tops[t], 23, last);
        cursor(22, last);
        assert(e.rowoff == 0 && e.coloff == (h ? 121U : 0U));
        snapshot();
        assert(counted_key(KEY_ENTER, 1) == 1U + ref_scan_services(tops[t], 1));
        invariants(); render_check();
        assert(e.cy == 23 && e.rowoff == 1 && e.coloff == 0 && e.top_start == tops[t] + 1U);
        assert(e.line_count == before.line_count + 1U && editor_length(&e) == before_length + 1U);
        ++cases;
    }

    /* B. Up scans the previous line backwards (first line: no terminator),
     * also across the gap and when scrolling up; Down scans the next line
     * forwards and, at the bottom row, the departing top line. */
    static const uint32_t lens[] = {0, 1, 15, 16, 17, 79, 80, 200, 1023, 1024, 1025, 1100};
    for (unsigned int i = 0; i < sizeof(lens)/sizeof(*lens); ++i) {
        uint32_t n = lens[i];
        scan_doc(n, 2, 1); cursor(1, 1);
        assert(counted_key(KEY_UP, 1) == ref_scan_services(n, 0));
        invariants(); render_check();
        assert(e.cy == 0 && e.line_length == n);
        /* Middle line, then the same with the gap inside the scanned line. */
        init(); doc_begin(); doc_str("a");
        memset(reference, 'm', n); doc_add(reference, n); doc_str("x"); doc_end();
        cursor(2, 1);
        assert(counted_key(KEY_UP, 1) == ref_scan_services(n, 1));
        invariants(); render_check();
        cursor(1, n / 2U); assert(editor_key(&e, 'G') == 1);
        assert(e.gap_start == line_start_of(1) + n / 2U + 1U);
        cursor(2, 1);
        assert(counted_key(KEY_UP, 1) == ref_scan_services(n + 1U, 1));
        invariants(); render_check();
        assert(e.line_length == n + 1U);
        /* Scroll up: the cursor on the top row, previous line (29) long. */
        {
            init(); doc_begin();
            for (unsigned int r = 0; r < 40; ++r) {
                if (r == 29) { memset(reference, 'u', n); doc_add(reference, n); }
                else doc_str("row");
            }
            doc_end();
        }
        cursor(30, 0); assert(editor_set_view(&e, 30, 0) == 0);
        assert(counted_key(KEY_UP, 1) == ref_scan_services(n, 1));
        invariants(); render_check();
        assert(e.cy == 29 && e.rowoff == 29 && e.top_start == e.line_start);
        /* Down without scrolling: next line terminated / last line. */
        init(); doc_begin(); doc_str("a"); doc_add(reference, n); doc_str("z"); doc_end();
        cursor(0, 1);
        assert(counted_key(KEY_DOWN, 1) == ref_scan_services(n, 1));
        invariants(); render_check();
        cursor(1, 0);
        assert(counted_key(KEY_DOWN, 1) == ref_scan_services(1, 0));
        /* Down at the bottom row: scan of line 23 (last line, n bytes), one
         * service before the top scan, then the 200-byte top line. */
        scan_doc(200, 24, n); cursor(22, 0);
        assert(counted_key(KEY_DOWN, 1) == ref_scan_services(n, 0) + 1U + ref_scan_services(200, 1));
        invariants(); render_check();
        assert(e.cy == 23 && e.rowoff == 1 && e.top_start == 201U);
        cases += 7;
    }

    /* D. RX service failure before the scan, at the first, a middle and the
     * last service of the scan (entry and restore). Enter has already split
     * the line: the text is valid and complete, rowoff/top_start keep their
     * old consistent pair, the latched transport error stops all output. */
    {
        const unsigned int total = 1U + ref_scan_services(200, 1);
        const unsigned int which[] = {1, 2, total / 2U, total};
        for (unsigned int w = 0; w < 4; ++w)
        for (int restore = 0; restore <= 1; ++restore) {
            reset_io(); assert(terminal_open() == 0);
            scan_doc(200, 23, 40); cursor(22, 40); snapshot();
            int base_sets = sets;
            fail_set = base_sets + 2 * (int)which[w] - 1 + restore;
            assert(editor_key(&e, KEY_ENTER) == -1);
            assert(sets == base_sets + 2 * (int)which[w]);
            assert(e.rowoff == before.rowoff && e.top_start == before.top_start);
            assert(e.cy == before.cy + 1U && e.cx == 0 && e.coloff == 0);
            assert(e.line_count == before.line_count + 1U);
            assert(e.gap_start <= e.gap_end && e.gap_end <= e.capacity);
            assert(editor_length(&e) == before_length + 1U && at(before_length) == '\n');
            for (uint32_t i = 0; i < before_length; ++i) assert(at(i) == before_text[i]);
            assert(editor_check(&e) == -1); /* cursor outside the old view */
            int old_writes = writes;
            assert(editor_key(&e, 'x') == -1 && editor_length(&e) == before_length + 1U);
            assert(editor_render(&e) == -1 && writes == old_writes);
            assert(terminal_service_rx() == -1);
            assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
            ++cases;
        }
        /* A read error during the first service. */
        reset_io(); assert(terminal_open() == 0);
        scan_doc(200, 23, 3); cursor(22, 3); snapshot();
        rx_failure = -1;
        assert(editor_key(&e, KEY_ENTER) == -1);
        rx_failure = 0;
        assert(e.rowoff == before.rowoff && e.top_start == before.top_start);
        assert(editor_length(&e) == before_length + 1U);
        assert(terminal_close(1) == 1);
        /* Up failing in the middle of the backward scan: nothing changes. */
        for (unsigned int s = 1; s <= ref_scan_services(200, 1); s += 6) {
            reset_io(); assert(terminal_open() == 0);
            init(); doc_begin(); doc_str("a"); memset(reference, 'm', 200);
            doc_add(reference, 200); doc_str("x"); doc_end();
            cursor(2, 1); snapshot();
            fail_set = sets + 2 * (int)s - 1;
            assert(editor_key(&e, KEY_UP) == -1);
            unchanged(before.diagnostic);
            assert(editor_check(&e) == 0);
            assert(terminal_close(1) == 1);
            ++cases;
        }
        /* Down at the bottom row failing at the service before the top scan:
         * the cursor already moved, rowoff/top_start keep the old pair. */
        reset_io(); assert(terminal_open() == 0);
        scan_doc(200, 24, 40); cursor(22, 0); snapshot();
        fail_set = sets + 2 * (int)(ref_scan_services(40, 0) + 1U) - 1;
        assert(editor_key(&e, KEY_DOWN) == -1);
        assert(e.cy == 23 && e.rowoff == 0 && e.top_start == 0 && same_text());
        assert(terminal_close(1) == 1);
        ++cases;
    }

    /* F. Renderer: rows of every scan boundary, with and without horizontal
     * and vertical scroll; session counts against the independent reference. */
    {
        static const uint32_t rl[] = {0, 15, 16, 17, 80, 200, 1023, 1024, 1025, 1100};
        static const uint32_t spots[][2] = {{0,0},{5,10},{22,3},{25,150},{39,0},{17,1000}};
        reset_io(); assert(terminal_open() == 0);
        init(); doc_begin();
        for (unsigned int r = 0; r < 40; ++r) {
            uint32_t n = rl[r % 10];
            for (uint32_t x = 0; x < n; ++x) reference[x] = (char)('A' + (r + x) % 26U);
            doc_add(reference, n);
        }
        doc_end();
        for (unsigned int i = 0; i < sizeof(spots)/sizeof(*spots); ++i) {
            uint32_t cy = spots[i][0], cx = spots[i][1];
            if (cx > line_len(cy)) cx = line_len(cy);
            cursor(cy, cx);
            int base = poll_sessions;
            render_check();
            assert((unsigned int)(poll_sessions - base) == ref_render_sessions());
            ++cases;
        }
        assert(terminal_close(0) == 0);
    }
    printf("PASS M2.3-RXFIX1: %u cases; scans service RX every %u bytes, service before the top-line scan, failures keep rowoff/top_start consistent\n",
           cases, EDITOR_SCAN_SERVICE_BYTES);
}

/* ---- M2.3-RXFIX2: RX service during gap moves -------------------------- */

/* Independent reference for move_gap: bytes are copied one at a time; after
 * every 16th copied byte RX is serviced, but only while bytes remain. */
static unsigned int ref_move_services(uint32_t distance) {
    unsigned int services = 0;
    for (uint32_t copied = 1; copied < distance; ++copied)
        if (copied % EDITOR_MOVE_SERVICE_BYTES == 0U) ++services;
    return services;
}

/* Whole logical text equals model[0..length). */
static int text_is_model(void) {
    uint32_t done = 0;
    if (editor_length(&e) != model_length) return 0;
    while (done < model_length) {
        uint32_t n = editor_read(&e, done, compare_buffer, sizeof(compare_buffer));
        if (n == 0 || memcmp(compare_buffer, model + done, n) != 0) return 0;
        done += n;
    }
    return 1;
}

/* One line of `length` pattern bytes with the gap at `gap` (0 or the end),
 * cursor at column `column`; model[] holds the same text. No RX service is
 * needed for this setup's own key presses beyond those counted by callers. */
static void move_doc(uint32_t length, int gap_at_start, uint32_t column) {
    for (uint32_t i = 0; i < length; ++i) model[i] = (char)('a' + i % 26U);
    model_length = length;
    init();
    assert(editor_load(&e, model, length) == 0);
    if (gap_at_start) {
        /* Insert and remove one byte at 0: text unchanged, gap now at 0. */
        cursor(0, 0);
        assert(editor_key(&e, 'Z') == 1 && editor_key(&e, KEY_BACKSPACE) == 1);
        assert(e.gap_start == 0 && text_is_model());
    }
    assert(editor_goto(&e, 0, column) == 0);
    invariants();
}

static void model_insert(uint32_t at, char c) {
    memmove(model + at + 1, model + at, model_length - at);
    model[at] = c;
    ++model_length;
}

static void rxfix2_tests(void) {
    static const uint32_t distances[] = {0, 1, 15, 16, 17, 31, 32, 33, 1023, 1024, 1025,
                                         4096, 8192, 32768, 131071};
    unsigned int cases = 0;
    reset_io(); assert(terminal_open() == 0);
    /* The reference agrees with max(0, ceil(D/16) - 1) at every distance. */
    for (unsigned int i = 0; i < sizeof(distances)/sizeof(*distances); ++i) {
        uint32_t d = distances[i];
        assert(ref_move_services(d) == (d ? (d + 15U) / 16U - 1U : 0U));
    }
    /* Both directions: one line of 131071 bytes, the gap at the end (move
     * down by D) or at 0 (move up by D). Inserting one byte on a single line
     * needs no scan, so every service of the key is a move_gap service. */
    for (unsigned int i = 0; i < sizeof(distances)/sizeof(*distances); ++i)
    for (int up = 0; up <= 1; ++up) {
        const uint32_t length = 131071U;
        uint32_t d = distances[i], at = up ? d : length - d;
        move_doc(length, up, at);
        uint32_t gap_before = e.gap_start;
        assert(gap_before == (up ? 0U : length));
        snapshot();
        assert(counted_key('Q', 1) == ref_move_services(d));
        model_insert(at, 'Q');
        assert(text_is_model());
        assert(e.gap_start == at + 1U && e.gap_end - e.gap_start == e.capacity - editor_length(&e));
        assert(e.cy == 0 && e.cx == at + 1U && e.line_start == 0 && e.line_length == length + 1U);
        invariants();
        ++cases;
    }
    /* Backspace and Delete also move the gap first (down by D). */
    for (unsigned int i = 0; i < 9; ++i) {
        uint32_t d = distances[i] + 1U;
        move_doc(4000, 0, 4000U - d + 1U);
        assert(counted_key(KEY_BACKSPACE, 1) == ref_move_services(d - 1U));
        memmove(model + 4000 - d, model + 4000 - d + 1, d - 1U); --model_length;
        assert(text_is_model()); invariants();
        move_doc(4000, 0, 4000U - d);
        assert(counted_key(KEY_DELETE, 1) == ref_move_services(d));
        memmove(model + 4000 - d, model + 4000 - d + 1, d - 1U); --model_length;
        assert(text_is_model()); invariants();
        cases += 2;
    }

    /* A 12-byte burst during a 4096-byte move, one byte per service and
     * all at once: every byte reaches the FIFO in order. (Service-driven
     * arrival model: not a proof of the hardware timing margin.) */
    for (int at_once = 0; at_once <= 1; ++at_once)
    for (int up = 0; up <= 1; ++up) {
        static const char burst[] = "Xabcdefghijk";
        reset_io(); assert(terminal_open() == 0);
        move_doc(8192, up, 4096U);
        int base = poll_sessions;
        for (int b = 0; b < 12; ++b) arrive_service((unsigned char)burst[b], base + 1 + (at_once ? 0 : b));
        assert(editor_key(&e, 'Q') == 1 && arrival_at == 12);
        model_insert(4096, 'Q');
        assert(text_is_model()); invariants();
        for (int b = 0; b < 12; ++b) read_expected(burst[b]);
        assert(terminal_close(0) == 0);
        ++cases;
    }

    /* RX failure at the first, a middle and the last service of an 8192-byte
     * move in both directions (mode entry and restore), and a read error at
     * the first: -1, logical text, cursor and line caches unchanged, gap
     * bounds consistent at a 16-byte boundary, no further output. */
    {
        const unsigned int total = ref_move_services(8192);
        const unsigned int which[] = {1, total / 2U, total};
        for (unsigned int w = 0; w < 3; ++w)
        for (int up = 0; up <= 1; ++up)
        for (int mode = 0; mode <= 2; ++mode) {
            if (mode == 2 && w) continue; /* read error: first service only */
            reset_io(); assert(terminal_open() == 0);
            move_doc(8192, up, up ? 8192U : 0U);
            uint32_t gap0 = e.gap_start;
            snapshot();
            int base_sets = sets;
            if (mode == 2) rx_failure = -1;
            else fail_set = base_sets + 2 * (int)which[w] - 1 + mode;
            assert(editor_key(&e, 'Q') == -1);
            rx_failure = 0;
            unsigned int done = mode == 2 ? 1U : which[w];
            if (mode != 2) assert(sets == base_sets + 2 * (int)which[w]);
            assert(text_is_model() && same_text());
            assert(e.cy == before.cy && e.cx == before.cx && e.line_start == before.line_start);
            assert(e.line_length == before.line_length && e.line_count == before.line_count);
            assert(e.rowoff == before.rowoff && e.top_start == before.top_start);
            assert(e.gap_start == (up ? gap0 + 16U * done : gap0 - 16U * done));
            assert(e.gap_end - e.gap_start == e.capacity - editor_length(&e));
            assert(editor_check(&e) == 0); /* valid buffer, operation not applied */
            int old_writes = writes;
            assert(editor_render(&e) == -1 && writes == old_writes);
            assert(terminal_service_rx() == -1);
            assert(terminal_close(1) == 1 && restores == 1 && unbinds == 1);
            ++cases;
        }
    }

    /* Software FIFO: 512 bytes arriving during a long move fit; 513 overflow
     * during the move. FIO-SAVE I4 (delta D-I4-01): the software FIFO overflow is recoverable, not fatal.
     * The key completes (the gap move keeps the text consistent), the queued
     * bytes are dropped and the overrun is reported. */
    for (int over = 0; over <= 1; ++over) {
        reset_io(); assert(terminal_open() == 0);
        move_doc(16384, 0, 0);
        snapshot();
        for (int b = 0; b < 512 + over; ++b) arrive_service('x', poll_sessions + 1);
        int old_writes = writes;
        if (!over) {
            assert(editor_key(&e, 'Q') == 1 && arrival_at == 512);
            model_insert(0, 'Q'); assert(text_is_model());
            for (int b = 0; b < 512; ++b) read_expected('x');
            assert(terminal_close(0) == 0);
        } else {
            int k;
            assert(editor_key(&e, 'Q') == 1 && editor_check(&e) == 0);
            model_insert(0, 'Q'); assert(text_is_model());
            assert(terminal_overrun_pending());
            assert(terminal_read_key(&k) == 0 && k == KEY_NONE);   /* no 'x' replayed */
            terminal_overrun_ack();
            assert(editor_render(&e) == 0 && writes > old_writes);
            assert(terminal_close(0) == 0 && restores == 1 && unbinds == 1);
        }
        ++cases;
    }
    printf("PASS M2.3-RXFIX2: %u cases; gap moves service RX every %u bytes in both directions, burst order, failures keep text/cursor/caches, FIFO 512/513\n",
           cases, EDITOR_MOVE_SERVICE_BYTES);
}

#ifdef KILO_RX_DIAGNOSTICS
static void diagnostic_tests(void) {
    static struct terminal_rx_diagnostics snap, again;
    int k;
    uint32_t value = UINT32_MAX - 1U;
    uint8_t saturated = 0;
    terminal_diag_increment(&value, &saturated);
    assert(value == UINT32_MAX && saturated == 0);
    terminal_diag_increment(&value, &saturated);
    assert(value == UINT32_MAX && saturated == 1);

    reset_io(); assert(terminal_open() == 0);
    int old_writes = writes;
    unsigned int old_polls = poll_reads;
    assert(terminal_diag_reset() == 0);
    assert(writes == old_writes && poll_reads == old_polls);
    input[input_length++] = -1; /* True timeout does not count as a byte. */
    assert(terminal_read_key(&k) == 0);
    input[input_length++] = 'a'; read_expected('a');
    arrive('b', writes + 1); arrive('c', writes + 2);
    assert(terminal_write("xy", 2) == 0);
    assert(terminal_diag_reset() == -1); /* Pending FIFO cannot be reset. */
    read_expected('b'); read_expected('c');
    terminal_diag_delivered(); terminal_diag_accepted();
    terminal_diag_snapshot(&snap, 0);
    assert(snap.rx_direct == 1 && snap.rx_poll == 2 && snap.enqueued == 2);
    assert(snap.fifo_peak == 2 && snap.fifo_pending == 0 && snap.overflows == 0);
    assert(snap.delivered == 1 && snap.accepted == 1 && !snap.ctrl_t_included);
    arrive('z', writes + 1);
    model_output = 1;
    assert(terminal_diag_report(&snap) == 0); /* Polling during output. */
    model_output = 0;
    assert(!screen.error && screen.visible && !screen.wraps && !screen.scrolls);
    assert(screen.bottom_right_writes == 0);
    terminal_diag_snapshot(&again, 1);
    assert(memcmp(&snap, &again, sizeof(snap)) == 0);
    assert(terminal_close(0) == 0);

    reset_io(); assert(terminal_open() == 0); assert(terminal_diag_reset() == 0);
    for (int i = 0; i < 512; ++i) arrive('a', 0);
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.rx_poll == 512 && snap.enqueued == 512 && snap.fifo_peak == 512);
    assert(snap.fifo_pending == 512 && snap.overflows == 0);
    assert(terminal_close(0) == 0);

    reset_io(); assert(terminal_open() == 0); assert(terminal_diag_reset() == 0);
    for (int i = 0; i < 513; ++i) arrive('a', 0);
    /* FIO-SAVE I4 (delta D-I4-01): the software FIFO overflow is recoverable, not fatal. */
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.rx_poll == 513 && snap.enqueued == 512 && snap.fifo_peak == 512);
    assert(snap.overflows == 1 && snap.transport_error == 0 && snap.fifo_pending == 0);
    assert(terminal_read_key(&k) == 0 && terminal_overrun_pending());
    terminal_overrun_ack();
    assert(terminal_close(0) == 0);

    reset_io(); assert(terminal_open() == 0); assert(terminal_diag_reset() == 0);
    rx_failure = -1;
    assert(terminal_write("x", 1) == -1);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.rx_poll == 0 && snap.overflows == 0 && snap.transport_error);
    assert(terminal_close(1) == 1);

    reset_io(); assert(terminal_open() == 0); assert(terminal_diag_reset() == 0);
    input[input_length++] = 27; input[input_length++] = '[';
    input[input_length++] = 18; input[input_length++] = 20;
    for (int i = 0; i < 4; ++i) assert(terminal_read_key(&k) == 0);
    assert(terminal_diag_reset() == -1); /* No command in incomplete CSI. */
    assert(terminal_close(0) == 0);

    /* Application command integration: 100 payload bytes plus Ctrl-T.
     * The reset command was received before the measurement interval. */
    reset_io();
    input[input_length++] = 18;
    for (int i = 0; i < 100; ++i) input[input_length++] = '0' + i % 10;
    input[input_length++] = 20; input[input_length++] = 17;
    input[input_length++] = -1; input[input_length++] = 'y';   /* FIO-SAVE D-I3-01 */
    assert(kmain() == 0);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.rx_direct == 101 && snap.rx_poll == 0);
    assert(snap.delivered == 100 && snap.accepted == 100 && snap.ctrl_t_included);
    assert(strstr(output, "RX total: 0000000101"));
    assert(strstr(output, "Row length: 0000000100"));
    assert(strstr(output, "Cursor column: 0000000100"));
    assert(strstr(output, "Ctrl-T included: 0000000001"));

    reset_io(); input[input_length++] = 18;
    for (int i = 0; i < 257; ++i) input[input_length++] = 'a';
    input[input_length++] = 20; input[input_length++] = 17;
    input[input_length++] = -1; input[input_length++] = 'y';   /* FIO-SAVE D-I3-01 */
    assert(kmain() == 0);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.delivered == 257 && snap.accepted == 257 && snap.rx_direct == 258);
    assert(strstr(output, "Row length: 0000000257"));

    reset_io(); input[input_length++] = 18;
    input[input_length++] = 'a'; input[input_length++] = 13;
    input[input_length++] = 'b'; input[input_length++] = 'c';
    input[input_length++] = 20; input[input_length++] = 'z';
    input[input_length++] = 20; input[input_length++] = 17;
    input[input_length++] = -1; input[input_length++] = 'y';   /* FIO-SAVE D-I3-01 */
    assert(kmain() == 0);
    terminal_diag_snapshot(&snap, 0);
    assert(snap.delivered == 3 && snap.accepted == 3 && snap.rx_direct == 5);
    assert(strstr(output, "Row length: 0000000002"));
    assert(strstr(output, "Cursor row(0): 0000000001"));
    assert(restores == 1 && unbinds == 1);
    puts("PASS D2 diagnostics: counts, saturation, reset guards, immutable snapshot, commands, full/second-row acceptance and cleanup");
}
#endif

/* Direct API checks use one explicitly available stream in both RX modes.
 * No wall-clock model or hardware throughput claim is involved. */
#define API_NO_BYTE (-3)

static void api_begin(void) {
    reset_io();
    assert(terminal_open() == 0);
#ifdef KILO_RX_DIAGNOSTICS
    assert(terminal_diag_reset() == 0);
#endif
    shared_input = 1;
    ++api_cases;
}

static void api_offer(int byte) {
    assert(input_length < (int)(sizeof(input) / sizeof(*input)));
    input[input_length++] = byte;
    shared_available = input_length;
}

static void api_expect(int poll, int byte, enum terminal_input_result expected,
                       int expected_key) {
    int k = -12345, at = input_at, old_writes = writes;
    unsigned int reads = read_calls;
    if (byte != API_NO_BYTE) api_offer(byte);
    enum terminal_input_result result = poll ? terminal_poll_input(&k)
                                            : terminal_read_input(&k);
    assert(result == expected);
    assert(k == (expected == TERMINAL_INPUT_EVENT ? expected_key : KEY_NONE));
    assert(input_at - at >= 0 && input_at - at <= 1);
    assert(read_calls - reads <= 1); /* No bulk pump/prefetch through API. */
    assert(writes == old_writes);    /* Neither input operation transmits. */
    if (expected != TERMINAL_INPUT_ERROR) assert(!polling);
}

static void api_end(int failed) {
    assert(terminal_close(failed) == failed);
    assert(restores == 1 && unbinds == 1);
}

#ifdef KILO_RX_DIAGNOSTICS
static struct terminal_rx_diagnostics api_snapshot;
static void api_counts(unsigned int direct, unsigned int pump,
                       unsigned int enqueued, unsigned int peak,
                       unsigned int pending, unsigned int overflows,
                       unsigned int failed) {
    terminal_diag_snapshot(&api_snapshot, 0);
    assert(api_snapshot.rx_direct == direct && api_snapshot.rx_poll == pump);
    assert(api_snapshot.enqueued == enqueued && api_snapshot.fifo_peak == peak);
    assert(api_snapshot.fifo_pending == pending && api_snapshot.overflows == overflows);
    assert(api_snapshot.transport_error == failed);
    assert(api_snapshot.delivered == 0 && api_snapshot.accepted == 0);
    assert(!api_snapshot.saturated && !api_snapshot.ctrl_t_included);
}
#define API_COUNTS(...) api_counts(__VA_ARGS__)
#else
#define API_COUNTS(...) ((void)0)
#endif

struct api_step {
    int poll, byte;
    enum terminal_input_result result;
    int key;
};
#define AP(b, r, k) {1, b, TERMINAL_INPUT_##r, k}
#define AT(b, r, k) {0, b, TERMINAL_INPUT_##r, k}

static void api_sequence(const struct api_step *steps, unsigned int count) {
    unsigned int direct = 0;
    api_begin();
    for (unsigned int i = 0; i < count; ++i) {
        api_expect(steps[i].poll, steps[i].byte, steps[i].result, steps[i].key);
        if (steps[i].byte >= 0) ++direct;
    }
    /* direct is also used in non-diagnostic builds. */
    assert((unsigned int)input_at >= direct);
    API_COUNTS(direct, 0, 0, 0, 0, 0, 0);
    api_end(0);
}
#define API_SEQUENCE(a) api_sequence(a, sizeof(a) / sizeof(*(a)))

static void api_timed_and_poll_tests(void) {
    static const struct api_step timed[] = {
        AT(-1, EMPTY, KEY_NONE), AT('a', EVENT, 'a'),
        AT(27, PROGRESS, KEY_NONE), AT(-1, EMPTY, KEY_NONE),
        AT('[', EVENT, '['), AT('A', EVENT, 'A')
    };
    API_SEQUENCE(timed); /* Original late-ESC limitation is preserved. */
    static const struct api_step poll[] = {
        AP(API_NO_BYTE, EMPTY, KEY_NONE), AP('a', EVENT, 'a'),
        AP(27, PROGRESS, KEY_NONE), AP(API_NO_BYTE, EMPTY, KEY_NONE),
        AP('[', PROGRESS, KEY_NONE), AP(API_NO_BYTE, EMPTY, KEY_NONE),
        AP('A', EVENT, KEY_UP)
    };
    API_SEQUENCE(poll);

    /* More bytes may exist, but they are not available until released. */
    api_begin(); input[input_length++] = 'x';
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EMPTY, KEY_NONE);
    assert(input_at == 0 && api_poll_sets == 1 && api_timed_sets == 1);
    shared_available = input_length;
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'x');
    assert(input_at == 1 && api_poll_sets == 2 && api_timed_sets == 2);
    API_COUNTS(1, 0, 0, 0, 0, 0, 0); api_end(0);

    /* An EMPTY poll cannot consume the explicit timeout of a later timed
     * read. Only that timed read resets the pending ESC. */
    static const struct api_step timeout[] = {
        AP(27, PROGRESS, KEY_NONE), AP(-1, EMPTY, KEY_NONE),
        AT(API_NO_BYTE, EMPTY, KEY_NONE), AP('x', EVENT, 'x')
    };
    API_SEQUENCE(timeout);

    api_begin(); api_offer('a'); api_offer('b'); api_offer('c');
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'a');
    assert(input_at == 1 && read_calls == 1);
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'b');
    assert(input_at == 2 && read_calls == 2);
    api_expect(0, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'c');
    assert(input_at == 3 && read_calls == 3);
    assert(api_poll_sets == 2 && api_timed_sets == 2);
    API_COUNTS(3, 0, 0, 0, 0, 0, 0); api_end(0);

    /* Shared RX source: F3 enqueues f/g, while d remains directly available.
     * Both timed and polling APIs must prefer the queued bytes. */
    api_begin(); api_offer('f'); api_offer('g');
    assert(terminal_service_rx() == 0 && input_at == 2);
    api_offer('d');
    int old_sets = sets;
    unsigned int reads = read_calls;
    api_expect(0, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'f');
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'g');
    assert(sets == old_sets && read_calls == reads && input_at == 2);
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'd');
    assert(sets == old_sets + 2 && read_calls == reads + 1);
    API_COUNTS(1, 2, 2, 2, 0, 0, 0); api_end(0);
}

static void api_parser_tests(void) {
    for (unsigned int family = 0; family < 2; ++family) {
        int intro = family ? 'O' : '[';
        int final = family ? 'H' : 'A';
        int event = family ? KEY_HOME : KEY_UP;
        api_begin();
        api_expect(0, 27, TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EMPTY, KEY_NONE);
        api_expect(1, intro, TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EMPTY, KEY_NONE);
        api_expect(1, final, TERMINAL_INPUT_EVENT, event);
        API_COUNTS(3, 0, 0, 0, 0, 0, 0); api_end(0);

        api_begin();
        api_expect(1, 27, TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(0, intro, TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(0, -1, TERMINAL_INPUT_EMPTY, KEY_NONE);
        api_expect(1, final, TERMINAL_INPUT_PROGRESS, KEY_NONE); /* DISCARD. */
        api_expect(1, 'x', TERMINAL_INPUT_EVENT, 'x');
        API_COUNTS(4, 0, 0, 0, 0, 0, 0); api_end(0);
    }
    static const struct api_step unknown[] = {
        AP(27, PROGRESS, KEY_NONE), AP('[', PROGRESS, KEY_NONE),
        AP('9', PROGRESS, KEY_NONE), AP('~', PROGRESS, KEY_NONE),
        AP('x', EVENT, 'x')
    };
    API_SEQUENCE(unknown);
    static const struct api_step malformed[] = {
        AP(27, PROGRESS, KEY_NONE), AP('[', PROGRESS, KEY_NONE),
        AP(1, PROGRESS, KEY_NONE), AP(API_NO_BYTE, EMPTY, KEY_NONE),
        AT(-1, EMPTY, KEY_NONE), AP('A', PROGRESS, KEY_NONE),
        AP('b', EVENT, 'b')
    };
    API_SEQUENCE(malformed);
    static const struct api_step quiet[] = {
        AP(27, PROGRESS, KEY_NONE), AP(']', PROGRESS, KEY_NONE),
        AP('a', PROGRESS, KEY_NONE), AP(API_NO_BYTE, EMPTY, KEY_NONE),
        AP('b', PROGRESS, KEY_NONE), AT(-1, EMPTY, KEY_NONE), AP('x', EVENT, 'x')
    };
    API_SEQUENCE(quiet);
    static const struct api_step consecutive[] = {
        AP(27, PROGRESS, KEY_NONE), AP('[', PROGRESS, KEY_NONE), AP('A', EVENT, KEY_UP),
        AP(27, PROGRESS, KEY_NONE), AP('[', PROGRESS, KEY_NONE), AP('B', EVENT, KEY_DOWN),
        AP(27, PROGRESS, KEY_NONE), AP(27, PROGRESS, KEY_NONE),
        AP('[', PROGRESS, KEY_NONE), AP('D', EVENT, KEY_LEFT)
    };
    API_SEQUENCE(consecutive);
    static const struct api_step legacy_limit[] = {
        AP(27, PROGRESS, KEY_NONE), AP('[', PROGRESS, KEY_NONE),
        AP('[', PROGRESS, KEY_NONE), AP('A', EVENT, 'A')
    };
    API_SEQUENCE(legacy_limit);
    api_begin();
    api_expect(1, 27, TERMINAL_INPUT_PROGRESS, KEY_NONE);
    api_expect(1, '[', TERMINAL_INPUT_PROGRESS, KEY_NONE);
    for (int i = 0; i < 17; ++i)
        api_expect(1, '1', TERMINAL_INPUT_PROGRESS, KEY_NONE);
    api_expect(1, '~', TERMINAL_INPUT_PROGRESS, KEY_NONE);
    api_expect(1, 'x', TERMINAL_INPUT_EVENT, 'x');
    API_COUNTS(21, 0, 0, 0, 0, 0, 0); api_end(0);

    /* Quit in every parser state; R/T only in INPUT in diagnostic builds.
     * Quit does not reset the parser, matching the original implementation. */
    const int prefixes[][3] = {{0,0,0},{27,0,0},{27,'[',0},
                             {27,'O',0},{27,'[',1},{27,']',0}};
    const unsigned int lengths[] = {0,1,2,2,3,2};
    for (unsigned int i = 0; i < 6; ++i) {
        api_begin();
        for (unsigned int j = 0; j < lengths[i]; ++j)
            api_expect(1, prefixes[i][j], TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(1, 17, TERMINAL_INPUT_EVENT, KEY_QUIT);
        for (int c = 18; c <= 20; c += 2) {
#ifdef KILO_RX_DIAGNOSTICS
            if (i == 0) api_expect(1, c, TERMINAL_INPUT_EVENT, c);
            else
#endif
                api_expect(1, c, TERMINAL_INPUT_PROGRESS, KEY_NONE);
        }
        api_expect(0, -1, TERMINAL_INPUT_EMPTY, KEY_NONE);
        if (i >= 2 && i <= 4)
            api_expect(1, '~', TERMINAL_INPUT_PROGRESS, KEY_NONE);
        api_expect(1, 'x', TERMINAL_INPUT_EVENT, 'x');
        API_COUNTS(lengths[i] + 4U + (i >= 2 && i <= 4), 0, 0, 0, 0, 0, 0);
        api_end(0);
    }
}

static void api_latched(void) {
    unsigned int reads = read_calls;
    int old_sets = sets, at = input_at, k = -12345;
    api_expect(0, API_NO_BYTE, TERMINAL_INPUT_ERROR, KEY_NONE);
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_ERROR, KEY_NONE);
    assert(terminal_read_key(&k) == -1 && k == KEY_NONE);
    assert(read_calls == reads && sets == old_sets && input_at == at);
}

static void api_error_and_wrapper_tests(void) {
    for (int failure = 0; failure < 8; ++failure) {
        api_begin();
        if (failure == 0) api_offer(-2); /* Timed RX failure. */
        if (failure == 1 || failure == 6) fail_set = sets + 1;
        if (failure >= 3 && failure <= 5) fail_set = sets + 2;
        if (failure == 2) api_offer(-2); /* Polling RX failure. */
        if (failure == 4) api_offer('x');
        if (failure == 5) api_offer(27); /* Must not change parser on restore error. */
        if (failure == 6) fail_set_second = sets + 2;
        if (failure == 7) rx_failure = 2; /* Invalid RX count. */
        api_expect(failure != 0, API_NO_BYTE, TERMINAL_INPUT_ERROR, KEY_NONE);
        if (failure == 0) assert(api_poll_sets == 0 && api_timed_sets == 0);
        else assert(api_poll_sets == 1 && api_timed_sets == 1);
        if (failure == 1 || failure == 6) assert(read_calls == 0);
        else assert(read_calls == 1);
        api_latched();
        API_COUNTS(failure == 4 || failure == 5, 0, 0, 0, 0, 0, 1);
#ifdef KILO_RX_DIAGNOSTICS
        assert(api_snapshot.parser_state == 0); /* In particular, failed ESC restore. */
#endif
        api_end(1);
    }

    /* F1 enqueues at the exact boundary; new APIs must not double-count
     * dequeues or poll past queued data, even with fresh RX available. */
    api_begin(); shared_input = 0;
    for (int i = 0; i < 512; ++i) arrive('a', 0);
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    shared_input = 1; api_offer('z');
    int old_sets = sets;
    unsigned int reads = read_calls;
    for (int i = 0; i < 512; ++i)
        api_expect(i % 2, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'a');
    assert(sets == old_sets && read_calls == reads && input_at == 0);
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_EVENT, 'z');
    API_COUNTS(1, 512, 512, 512, 0, 0, 0); api_end(0);

    api_begin(); shared_input = 0;
    for (int i = 0; i < 513; ++i) arrive('a', 0);
    /* FIO-SAVE I4 (delta D-I4-01): the software FIFO overflow is recoverable, not fatal. */
    assert(terminal_write("abcdefghijklmnopqrstuvwxyz0123456789", 36) == 0);
    shared_input = 1;
    api_expect(0, API_NO_BYTE, TERMINAL_INPUT_OVERRUN, KEY_NONE);
    api_expect(1, API_NO_BYTE, TERMINAL_INPUT_OVERRUN, KEY_NONE);
    terminal_overrun_ack();
    api_expect(1, 'a', TERMINAL_INPUT_PROGRESS, KEY_NONE);      /* HOLD: ignored */
    API_COUNTS(1, 513, 512, 512, 0, 1, 0); api_end(0);   /* + the direct HOLD byte */

    api_begin();
    const int bytes[] = {-1,27,'[','A','x',-2};
    const int results[] = {0,0,0,1,1,-1};
    const int keys[] = {KEY_NONE,KEY_NONE,KEY_NONE,KEY_UP,'x',KEY_NONE};
    for (unsigned int i = 0; i < sizeof(bytes) / sizeof(*bytes); ++i) {
        int k = -12345;
        api_offer(bytes[i]);
        assert(terminal_read_key(&k) == results[i] && k == keys[i]);
    }
    api_latched();
    API_COUNTS(4, 0, 0, 0, 0, 0, 1); api_end(1);
}

static void input_api_tests(void) {
    api_timed_and_poll_tests();
    api_parser_tests();
    api_error_and_wrapper_tests();
    printf("PASS F2-I1a direct input API: %u cases; timed/poll/FIFO/parser, mode errors, latch, wrapper and diagnostic accounting\n", api_cases);
}

static void batch_add(int byte) {
    assert(input_length < (int)(sizeof(input) / sizeof(*input)));
    input[input_length++] = byte;
}

static void batch_arrow(int intro, int final) {
    batch_add(27); batch_add(intro); batch_add(final);
}

static void batch_before_rx(int poll) {
    if (!poll && batch_stagger && batch_kind == B_PROGRESS &&
        input_at == shared_available && shared_available < batch_first_end)
        ++shared_available; /* Next bounded progress batch starts with data. */
    if (poll && batch_stagger && !batch_reset_pending &&
        input_at >= batch_start + 1 && shared_available < batch_first_end &&
        batch_stagger_session != poll_sessions) {
        batch_stagger_session = poll_sessions;
        ++shared_available;
        ++batch_stagger_calls;
    }
    if (!poll && batch_reset_pending) {
        if (input_at == 0) shared_available = 1; /* Ctrl-R alone. */
        else {
            assert(input_at == batch_start && sets == batch_reset_sets);
            shared_available = batch_stagger ? batch_start + 1 : batch_first_end;
            batch_reset_pending = batch_release = 0;
        }
    } else if (!poll && batch_release) {
        shared_available = batch_stagger ? batch_start + 1 : batch_first_end;
        batch_release = 0;
    }
    if (!poll && !batch_reset_pending &&
        (batch_kind == B_ESC_TIMEOUT || batch_kind == B_DISCARD || batch_kind == B_QUIET) &&
        input_at == batch_first_end && shared_available == batch_first_end)
        shared_available = input_length - 3; /* Explicit timeout + continuation (FIO-SAVE D-I3-01: before Ctrl-Q, gap, y). */
    if (!poll && batch_kind == B_PROGRESS && input_at >= batch_start) {
        assert(input_at - batch_start == 64 * batch_progress_timed);
        ++batch_progress_timed;
    }
}

static void batch_after_rx(int byte, int poll) {
    if (batch_reset_pending && input_at == batch_start && byte == 18)
        batch_reset_sets = sets;
    if (!poll && input_at == batch_start + 1) {
        if (batch_kind == B_POLL_ENTRY) fail_set = sets + 1;
        if (batch_kind == B_POLL_RESTORE) fail_set = sets + 2;
        if (batch_kind == B_TX_ERROR || batch_kind == B_REPORT_ERROR)
            fail_write = writes + 1;
    }
}

static void batch_model_key(int k) {
    assert(editor_key(&e, k) >= 0);
    invariants();
}

static void batch_frame_complete(void) {
    unsigned int count = 0;
    init(); /* Independent expected editor fixture; not main's document. */
    if (batch_frames > 1) {
        switch (batch_kind) {
        case B_SINGLE: batch_model_key('a'); break;
        case B_JOIN_BS: case B_JOIN_DELETE:
            for (int c = 'a'; c <= 'e'; ++c) batch_model_key(c);
            batch_model_key(KEY_LEFT); batch_model_key(KEY_LEFT); break;
        case B_MULTI:
            batch_model_key('a'); batch_model_key('b'); batch_model_key('c'); break;
        case B_130: case B_CONTINUOUS:
            count = (unsigned int)(batch_frames - 1) * 64U;
            if (count > (batch_kind == B_130 ? 130U : 192U))
                count = batch_kind == B_130 ? 130U : 192U;
            for (unsigned int i = 0; i < count; ++i) batch_model_key('0' + i % 10);
            break;
        case B_ESC_BOUNDARY: case B_SS3_BOUNDARY:
            for (unsigned int i = 0; i < 63; ++i) batch_model_key('a');
            if (batch_frames == 3) batch_model_key(KEY_LEFT);
            break;
        case B_CSI_EMPTY: case B_SS3_EMPTY: case B_MOVES:
            batch_model_key('a'); batch_model_key('b'); batch_model_key('c');
            if (batch_kind == B_MOVES || batch_frames == 3) batch_model_key(KEY_LEFT);
            break;
        case B_MALFORMED: batch_model_key('b'); break;
        case B_LONG_LINE: /* No line limit: all 259 bytes are accepted. */
            count = (unsigned int)(batch_frames - 1) * 64U;
            if (count > 259) count = 259;
            for (unsigned int i = 0; i < count; ++i) batch_model_key(i < 256 ? 'a' : 'X');
            break;
        case B_MANY_LINES: /* 65 Enters: no 64-line limit, two batches. */
            /* This fixture is built inside the TX observer. Since M2.3-RXFIX1
             * a scrolling Enter services RX (update_offsets), which must never
             * nest inside TX, so the same state (count empty lines, cursor on
             * the last, minimal view) is built by load + goto instead; empty
             * lines need no scan service. */
            count = batch_frames == 2 ? 64U : 65U;
            {
                static char newlines[65];
                int base = poll_sessions;
                memset(newlines, '\n', count);
                assert(editor_load(&e, newlines, count) == 0);
                assert(editor_goto(&e, count, 0) == 0);
                /* FIO-SAVE (D-I1-04): the typed newlines made kmain's
                 * document dirty; the row-25 line shows it. */
                e.dirty = 1;
                assert(poll_sessions == base);
                invariants();
            }
            break;
        case B_RESET_EDIT: /* a, Backspace => empty, still dirty. */
            e.dirty = 1;    /* FIO-SAVE (D-I1-04): row 25 shows the dirty state */
            break;
        case B_RESET_DIRTY:
            batch_model_key('a');
            if (batch_frames == 3) batch_model_key('b');
            break;
        default: batch_model_key('x'); break;
        }
    }
    check_editor_screen(); /* Every cell, cursor and pending wrap checked. */
    assert(batch_frames <= batch_target_frames);
    if (batch_frames == 2 &&
        (batch_kind == B_ESC_BOUNDARY || batch_kind == B_SS3_BOUNDARY))
        shared_available = batch_start + 66;
    if (batch_frames == 2 &&
        (batch_kind == B_CSI_EMPTY || batch_kind == B_SS3_EMPTY))
        shared_available = batch_start + 6;
    if (batch_frames == 2 && batch_kind == B_RESET_DIRTY)
        shared_available = batch_start + 3;
    if (batch_frames > 1 && batch_frames == batch_target_frames)
        shared_available = input_length; /* Quit only after dirty is displayed. */
}

static void batch_observe_tx(const void *data, unsigned int count) {
    static const char begin[] = "\033[0m\033[?25l";
    static const char show[] = "\033[?25h";
    static const char report[] = "\033[0m\033[2J";
    const char *p = data;
    for (unsigned int i = 0; i < count; ++i) {
        char c = p[i];
        assert(ansi_feed(&screen, &c, 1) == 0);
        batch_prefix = c == begin[batch_prefix] ? batch_prefix + 1U : (c == 27 ? 1U : 0U);
        if (batch_prefix == sizeof(begin) - 1U) {
            batch_prefix = 0;
            assert(!batch_frame_open);
            batch_frame_open = 1;
            ++batch_started;
        }
        batch_report_prefix = c == report[batch_report_prefix] ? batch_report_prefix + 1U
                                                             : (c == 27 ? 1U : 0U);
        if (batch_report_prefix == sizeof(report) - 1U) {
            batch_report_prefix = 0;
            assert(!batch_frame_open);
            ++batch_reports;
        }
        batch_show = c == show[batch_show] ? batch_show + 1U : (c == 27 ? 1U : 0U);
        if (batch_show == sizeof(show) - 1U && batch_frame_open &&
            memcmp(screen.cells[24], "INPUT OVERRUN", 13) == 0) {
            /* FIO-SAVE I4 (D-I4-01): the recovery redraw after an overflow
             * shows the overrun message; it is checked in batch_run. */
            batch_show = 0;
            batch_frame_open = 0;
            --batch_started;
            ++batch_overrun_frames;
            shared_available = input_length;
            continue;
        }
        if (batch_show == sizeof(show) - 1U && batch_frame_open &&
            memcmp(screen.cells[24], "Unsaved changes.", 16) == 0) {
            /* FIO-SAVE (D-I3-01): Ctrl-Q on a dirty document shows the quit
             * confirmation; it is not an editor frame of the batch model.
             * Release the scripted idle gap and the explicit 'y'. */
            batch_show = 0;
            batch_frame_open = 0;
            --batch_started;
            ++batch_quit_dialogs;
            shared_available = input_length;
            continue;
        }
        if (batch_show == sizeof(show) - 1U) {
            batch_show = 0;
            if (batch_frame_open) {
                batch_frame_open = 0;
                ++batch_frames;
                batch_frame_complete();
            }
        }
    }
}

static void batch_prepare(enum batch_case kind) {
    reset_io();
    shared_input = batch_testing = 1;
    batch_kind = kind;
    batch_frames = batch_started = batch_reports = batch_frame_open = 0;
    batch_prefix = batch_show = batch_report_prefix = 0;
    batch_reset_sets = batch_generated = batch_progress_timed = 0;
    batch_stagger = batch_stagger_session = 0;
    batch_stagger_calls = 0;
    batch_quit_dialogs = 0;
    batch_overrun_frames = 0;
    batch_render_prefix = 0;
    batch_render_failed = 0;
    batch_start = batch_reset_pending = 0;
    batch_release = 1;
    batch_target_frames = 2;
    ++batch_cases;
#ifdef KILO_RX_DIAGNOSTICS
    if (kind != B_RESET_FIFO) {
        batch_add(18);
        batch_start = batch_reset_pending = 1;
    }
#endif
    switch (kind) {
    case B_SINGLE: batch_add('a'); break;
    case B_JOIN_BS: case B_JOIN_DELETE:
        batch_add('a'); batch_add('b'); batch_add('c'); batch_add(13);
        batch_add('d'); batch_add('e');
        if (kind == B_JOIN_BS) { batch_arrow('[', 'H'); batch_add(8); }
        else {
            batch_arrow('[', 'A'); batch_arrow('[', 'F');
            batch_arrow('[', '3'); batch_add('~');
        }
        break;
    case B_MULTI: batch_add('a'); batch_add('b'); batch_add('c'); break;
    case B_130: case B_CONTINUOUS:
        for (int i = 0; i < (kind == B_130 ? 130 : 192); ++i) batch_add('0' + i % 10);
        batch_target_frames = 4;
        break;
    case B_PROGRESS:
        for (int i = 0; i < 128; ++i) batch_add(10);
        batch_target_frames = 1;
        break;
    case B_ESC_BOUNDARY: case B_SS3_BOUNDARY:
        for (int i = 0; i < 63; ++i) batch_add('a');
        batch_arrow(kind == B_ESC_BOUNDARY ? '[' : 'O', 'D');
        batch_target_frames = 3;
        break;
    case B_CSI_EMPTY: case B_SS3_EMPTY:
        batch_add('a'); batch_add('b'); batch_add('c');
        batch_arrow(kind == B_CSI_EMPTY ? '[' : 'O', 'D');
        batch_target_frames = 3;
        break;
    case B_ESC_TIMEOUT: batch_add(27); batch_add(-1); batch_add('x'); break;
    case B_UNKNOWN: batch_arrow('[', '9'); batch_add('~'); batch_add('x'); break;
    case B_MALFORMED: batch_arrow('[', 1); batch_add('A'); batch_add('b'); break;
    case B_DISCARD: batch_arrow('[', -1); batch_add('A'); batch_add('x'); break;
    case B_QUIET:
        batch_add(27); batch_add(']'); batch_add('a'); batch_add('b');
        batch_add(-1); batch_add('x'); break;
    case B_NOOPS:
        batch_arrow('[', 'D'); batch_arrow('[', 'H');
        batch_arrow('[', 'A'); batch_arrow('[', 'B');
        batch_target_frames = 1; break;
    case B_MOVES:
        batch_add('a'); batch_add('b'); batch_add('c');
        batch_arrow('[', 'D'); batch_arrow('[', 'D'); batch_arrow('[', 'C'); break;
    case B_LONG_LINE:
        for (int i = 0; i < 256; ++i) batch_add('a');
        batch_add('X'); batch_add('X'); batch_add('X');
        batch_target_frames = 6; break;
    case B_MANY_LINES:
        for (int i = 0; i < 65; ++i) batch_add(13);
        batch_target_frames = 3; break;
    case B_QUIT:
        batch_add('a'); batch_add('b'); batch_add(17); batch_add('z');
        batch_add(-1); batch_add('y');      /* FIO-SAVE (D-I3-01) */
        batch_target_frames = 1; break;
    case B_RX_ERROR: batch_add('a'); batch_add(-2); batch_target_frames = 1; break;
    case B_POLL_ENTRY: case B_POLL_RESTORE:
        batch_add('a'); batch_add('b'); batch_target_frames = 1; break;
    case B_RENDER_ERROR: case B_TX_ERROR:
        batch_add('a'); batch_target_frames = 1; break;
    case B_OVERFLOW:
        for (int i = 0; i < 64; ++i) batch_add('a');
        /* FIO-SAVE I4 (D-I4-01): after the recovery an idle gap ends HOLD,
         * then the dirty quit is confirmed */
        batch_add(-1); batch_add(17); batch_add(-1); batch_add('y');
        batch_target_frames = 1; break;
    case B_RESET: batch_add('x'); batch_add(20); batch_target_frames = 1; break;
    case B_RESET_FIFO: batch_add(18); batch_add('x'); break;
    case B_RESET_EDIT: batch_add('a'); batch_add(8); batch_add(18); break;
    case B_RESET_DIRTY: batch_add('a'); batch_add(18); batch_add('b');
        batch_target_frames = 3; break;
    case B_SNAPSHOT:
        batch_add('a'); batch_add('b'); batch_add('c'); batch_add(20);
        batch_add('z'); batch_add(20); batch_target_frames = 1; break;
    case B_REPORT_ERROR:
        batch_add('a'); batch_add(20); batch_target_frames = 1; break;
    }
    int error = (kind >= B_RX_ERROR && kind < B_OVERFLOW) || kind == B_REPORT_ERROR;
    if (!error && kind != B_QUIT && kind != B_OVERFLOW) batch_add(17);
    batch_first_end = input_length - (!error && kind != B_QUIT && kind != B_OVERFLOW ? 1 : 0);
    if (kind == B_OVERFLOW) batch_first_end = input_length - 4;
    if (kind == B_QUIT) batch_first_end = input_length - 2;
    /* FIO-SAVE (D-I3-01): an explicit y after an idle gap confirms the
     * quit of a dirty document (unused when the document is clean) */
    if (!error && kind != B_QUIT && kind != B_OVERFLOW) { batch_add(-1); batch_add('y'); }
    if (kind == B_PROGRESS || kind == B_NOOPS || kind == B_SNAPSHOT || kind == B_RESET)
        batch_first_end = input_length - (error ? 0 : 2); /* Quit/report is part of this stream. */
    if (kind == B_ESC_BOUNDARY || kind == B_SS3_BOUNDARY)
        batch_first_end = batch_start + 64;
    if (kind == B_CSI_EMPTY || kind == B_SS3_EMPTY) batch_first_end = batch_start + 5;
    if (kind == B_ESC_TIMEOUT) batch_first_end = batch_start + 1;
    if (kind == B_DISCARD) batch_first_end = batch_start + 2;
    if (kind == B_QUIET) batch_first_end = batch_start + 4;
    if (kind == B_RESET_DIRTY) batch_first_end = batch_start + 2;
    if (kind == B_RESET_FIFO) {
        batch_release = 0;
        shared_available = 2; /* F3 queues R/x before main handles Ctrl-R. */
    }
}

static void batch_run(enum batch_case kind) {
    batch_prepare(kind);
    int failed = (kind >= B_RX_ERROR && kind < B_OVERFLOW) || kind == B_REPORT_ERROR;
    assert(kmain() == failed);
    assert(batch_frames == batch_target_frames && batch_started == batch_target_frames);
    assert(!batch_frame_open && !screen.error && screen.visible);
    assert(restores == 1 && unbinds == 1);
    if (kind == B_RENDER_ERROR) {
        assert(batch_render_failed && batch_render_prefix == 4);
        assert(batch_frames == 1 && batch_started == 1 && !batch_frame_open);
        puts("PASS B_RENDER_ERROR: subsequent editor frame reached TX, injected failure and cleanup verified");
    }
    if (kind == B_PROGRESS) assert(batch_progress_timed >= 1);
    /* z may be prefetched, but must not be dispatched after Ctrl-Q. */
    if (kind == B_QUIT) assert(input_at >= batch_start + 3);
    if (kind == B_OVERFLOW) {
        /* FIO-SAVE I4 (D-I4-01): one recovery frame, then a confirmed quit */
        assert(batch_generated > 0 && batch_generated <= 513);
        assert(batch_overrun_frames == 1 && batch_quit_dialogs == 1);
    } else assert(batch_overrun_frames == 0);
    if (failed && kind != B_REPORT_ERROR) assert(batch_reports == 0);
#ifdef KILO_RX_DIAGNOSTICS
    static struct terminal_rx_diagnostics result;
    terminal_diag_snapshot(&result, 0);
    if (kind == B_130) {
        assert(result.delivered == 130 && result.accepted == 130);
        /* FIO-SAVE (D-I3-01): + the 'y' that confirms the dirty quit */
        assert(result.rx_direct + result.rx_poll == 132);
        assert(result.enqueued == result.rx_poll && result.fifo_peak <= 512);
        assert(result.fifo_pending == 0 && !result.overflows && !result.transport_error);
    }
    if (kind == B_JOIN_BS || kind == B_JOIN_DELETE)
        assert(result.delivered == 5 && result.accepted == 5);
    if (kind == B_QUIT || kind == B_RX_ERROR || kind == B_POLL_ENTRY ||
        kind == B_POLL_RESTORE || kind == B_RENDER_ERROR || kind == B_TX_ERROR) {
        unsigned int n = kind == B_QUIT ? 2U : 1U;
        assert(result.delivered == n && result.accepted == n);
    }
    if (kind == B_OVERFLOW) {
        /* Services interleave enqueue and dequeue, so overflow can occur
         * before the 64-byte boundary. Check conservation, not old timing. */
        assert(result.delivered > 0 && result.delivered < 64);
        /* FIO-SAVE I4 (D-I4-01): the recovery adds timed reads (gap, Ctrl-Q, y) */
        assert(result.accepted == result.delivered && result.rx_direct >= 1);
        /* FIO-SAVE I4 (D-I4-01): recoverable; the generated stream that
         * follows the overflow lands in HOLD and is ignored */
        assert(result.overflows == 1 && !result.transport_error && result.fifo_peak == 512);
        assert(result.rx_poll >= 63U + (unsigned int)batch_generated - 1U);
    }
    if (kind == B_LONG_LINE) assert(result.delivered == 259 && result.accepted == 259);
    if (kind == B_RESET || kind == B_SNAPSHOT || kind == B_REPORT_ERROR) {
        unsigned int n = kind == B_SNAPSHOT ? 3U : 1U;
        assert(result.delivered == n && result.accepted == n);
        /* RX counts include bytes prefetched beyond Ctrl-T, while delivered
         * and accepted stop at the frozen snapshot command boundary. */
        unsigned int trailing = kind == B_SNAPSHOT ? 3U : kind == B_RESET ? 1U : 0U;
        assert(result.rx_direct + result.rx_poll == n + 1U + trailing);
        assert(result.fifo_pending == trailing && result.ctrl_t_included);
        if (kind != B_REPORT_ERROR) {
            assert(batch_reports == (kind == B_SNAPSHOT ? 2 : 1));
            assert(strstr(output, kind == B_SNAPSHOT ? "Row length: 0000000003"
                                                   : "Row length: 0000000001"));
        }
    }
    if (kind == B_RESET_FIFO || kind == B_RESET_EDIT)
        assert(result.delivered == 0 && result.accepted == 0);
    if (kind == B_RESET_DIRTY) assert(result.delivered == 2 && result.accepted == 2);
#endif
    batch_testing = 0;
}

static void batching_tests(void) {
    for (int kind = B_SINGLE; kind <= B_OVERFLOW; ++kind)
        batch_run((enum batch_case)kind);
#ifdef KILO_RX_DIAGNOSTICS
    for (int kind = B_RESET; kind <= B_REPORT_ERROR; ++kind)
        batch_run((enum batch_case)kind);
#endif
    printf("PASS F2 batching: %u scenarios; raw 64-byte boundaries, coalesced frames, ordered events/barriers, full screen, errors and FIFO\n", batch_cases);
}

static void batch_rx_tests(void) {
    static const enum batch_case cases[] = {
        B_MULTI, B_MOVES, B_NOOPS, B_130, B_CONTINUOUS, B_PROGRESS
    };
    for (unsigned int i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        batch_prepare(cases[i]);
        batch_stagger = 1;
        assert(kmain() == 0);
        assert(batch_frames == batch_target_frames && !screen.error && screen.visible);
        assert(batch_stagger_calls > 0 && restores == 1 && unbinds == 1);
        batch_testing = 0;
    }
    /* A failed service after a dirty event must never transmit that frame. */
    for (int failure = 0; failure < 3; ++failure) {
        batch_prepare(B_RX_ERROR);
        /* Entry/restore failures and a read error in the newly added service. */
        if (failure == 0) batch_kind = B_POLL_ENTRY;
        if (failure == 1) batch_kind = B_POLL_RESTORE;
        assert(kmain() == 1);
        assert(batch_frames == 1 && batch_started == 1 && !screen.error);
        assert(restores == 1 && unbinds == 1 && screen.visible);
        batch_testing = 0;
    }
#ifdef KILO_RX_DIAGNOSTICS
    /* LF leaves an empty document, then service prefetches R/x/T/Q. R must
     * reject reset because FIFO contains trailing data; never flush it. */
    batch_prepare(B_RESET);
    input_length = batch_start;
    batch_add(10); batch_add(18); batch_add('x'); batch_add(20); batch_add(17);
    batch_first_end = input_length;
    batch_add(-1); batch_add('y');      /* FIO-SAVE (D-I3-01): confirm the dirty quit */
    assert(kmain() == 0 && batch_frames == 1 && batch_reports == 1);
    static struct terminal_rx_diagnostics result;
    terminal_diag_snapshot(&result, 0);
    assert(result.rx_direct + result.rx_poll == 5);
    assert(result.delivered == 1 && result.accepted == 1);
    /* main adds document fields to its report copy, not terminal's frozen counters. */
    assert(strstr(output, "Row length: 0000000001"));
    assert(result.fifo_pending == 1 && result.ctrl_t_included);
    assert(!result.overflows && !result.transport_error);
    assert(restores == 1 && unbinds == 1 && screen.visible && !screen.error);
    batch_testing = 0;
    puts("PASS RX02 D2: prefetched Ctrl-R rejected with empty document and trailing FIFO input");
#endif
    puts("PASS RX02: 6 staged-arrival streams and 3 batch-service failures; ordered input, coalescing and cleanup");
}

int main(void) {
    reset_io(); assert(terminal_open() == 0); interpreter_tests();
    basic_tests(); split_tests(); editing_tests(); navigation_tests();
    join_tests();
    renderer_tests(); renderer_failure_tests();
    capacity_tests(); large_document_tests(); integrity_tests(); gap_stress_tests();
    parser_tests(); lifecycle_tests(); transport_tests();
    rx_service_tests();
    rxfix1_tests();
    rxfix2_tests();
#ifdef KILO_RX_DIAGNOSTICS
    diagnostic_tests();
#endif
    input_api_tests();
    batching_tests();
    batch_rx_tests();
    printf("Host sizeof(editor)=%zu, document capacity %lu bytes (not target ABI measurements)\n",
           sizeof(struct editor), (unsigned long)EDITOR_CAPACITY);
    printf("Largest complete production frame observed: %u bytes (bound %u, capacity 4096)\n", largest_frame, EDITOR_FRAME_BOUND);
    puts("All B1.1/B1.2/B1.3a/H07-F1/M2.3 host checks passed; no hardware execution.");
    return 0;
}
