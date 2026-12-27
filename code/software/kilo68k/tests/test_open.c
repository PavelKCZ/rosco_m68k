/* Native integration tests of the read-only Open command (stage O2).
 * BSD-2-Clause; see ../LICENSE.
 *
 * Runs the real kmain (main.c), terminal.c, editor.c, open.c and fileio.c
 * against a scripted termios mock and a mocked SD/FAT layer (contracts as
 * audited in FIO0). Every completed frame is captured from the ANSI model.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <sdfat.h>
#include "editor.h"
#include "terminal.h"
#include "fileio.h"
#include "open.h"
#include "help.h"
#include "ansi.h"

int kmain(void);

/* ---------------- scripted terminal ---------------- */
#define GAP (-1)           /* a timed read times out; polling sees no byte */
#define LATE (-3)          /* polling consumes it and sees no byte; a timed read skips it */
#define MAX_INPUT 8192
static int input[MAX_INPUT];
static unsigned int input_length, input_at, idle_reads;
static int polling;
/* Arrival-rate model: each polling session (one switch to polling mode) can
 * deliver at most one new byte, i.e. input never arrives faster than the
 * editor consumes it, as with the real 38400 baud line and 3-byte DUART FIFO.
 * Bursts that are "already there" are modelled by inject[]. */
static int poll_budget;
/* O3: 1 = no arrival-rate limit (every queued byte is available at once). */
static int unlimited;
static struct ansi_screen screen;
static unsigned long output_bytes;
static char tail[6];
struct frame {
    char rows[25][81];
    unsigned int row, col;
    int visible;
};
#define MAX_FRAMES 512
static struct frame frames[MAX_FRAMES];
static unsigned int frame_count;
/* Bytes inserted into the input stream at the first fl_fread call. */
static int inject[4096];
static unsigned int inject_length;
static int inject_done;
/* O3.1: inject at the first fl_fopen instead (Open without any fl_fread). */
static int inject_on_open;
/* Raw frame capture for direct render tests. */
static char capture[8192];
static unsigned int capture_length;

int rosco_termios_bind(int fd, uint8_t device) { (void)fd; (void)device; return 0; }
int rosco_termios_unbind(int fd) { (void)fd; return 0; }
int tcgetattr(int fd, struct termios *t) {
    (void)fd;
    memset(t, 0, sizeof(*t));
    t->c_lflag = ICANON | ECHO;
    return 0;
}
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
    if (input_at < input_length) {
        int c = input[input_at];
        if (c == GAP) {
            if (polling) return 0;
            ++input_at;
            return 0;
        }
        if (c == LATE) {
            ++input_at;
            if (polling) return 0;
            return rosco_termios_read(fd, data, count);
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
    if (!polling && ++idle_reads > 200) {
        fprintf(stderr, "test_open: script exhausted without Ctrl-Q\n");
        abort();
    }
    return 0;
}

static void snapshot(void) {
    struct frame *f;
    unsigned int r;
    assert(frame_count < MAX_FRAMES);
    f = &frames[frame_count++];
    for (r = 0; r < 25; ++r) {
        memcpy(f->rows[r], screen.cells[r], 80);
        f->rows[r][80] = '\0';
    }
    f->row = screen.row;
    f->col = screen.col;
    f->visible = screen.visible;
}

int rosco_termios_write(int fd, const void *data, unsigned int count) {
    const char *p = data;
    unsigned int i;
    (void)fd;
    for (i = 0; i < count; ++i) {
        assert(ansi_feed(&screen, p + i, 1) == 0);
        if (capture_length < sizeof(capture)) capture[capture_length++] = p[i];
        ++output_bytes;
        memmove(tail, tail + 1, 5);
        tail[5] = p[i];
        if (memcmp(tail, "\033[?25h", 6) == 0) snapshot();
    }
    return (int)count;
}

/* ---------------- mocked SD/FAT ---------------- */
static int sd_support, sd_init_status, sd_init_calls, attach_status, attach_calls, write_null;
static int attached, open_handles, opens, closes, fread_calls;
static uint32_t fail_offset;
static int fail_once;
struct entry { const char *name; const unsigned char *data; uint32_t size; int is_dir; };
static struct entry volume[6];
static int entries;
static struct entry *current;
static uint32_t position;
static int handle;

bool SD_check_support(void) { return sd_support; }
SDInitStatus SD_initialize(SDCard *sd) {
    ++sd_init_calls;
    sd->initialized = sd_init_status == SD_INIT_OK;
    return (SDInitStatus)sd_init_status;
}
bool SD_read_block(SDCard *sd, uint32_t block, void *buf) {
    (void)sd; (void)block;
    memset(buf, 0, 512);
    return 1;
}
int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr) {
    (void)rd;
    ++attach_calls;
    write_null = wr == NULL;
    attached = attach_status == FAT_INIT_OK;
    return attach_status;
}
static void do_inject(void) {
    /* Bytes that arrive while the firmware read is blocking. */
    assert(input_length + inject_length <= MAX_INPUT);
    memmove(input + input_at + inject_length, input + input_at,
            (input_length - input_at) * sizeof(int));
    memcpy(input + input_at, inject, inject_length * sizeof(int));
    input_length += inject_length;
    inject_done = 1;
}

void *fl_fopen(const char *path, const char *mode) {
    int i;
    assert(strcmp(mode, "r") == 0 && open_handles == 0);
    if (inject_on_open && !inject_done && inject_length) do_inject();
    if (!attached) return NULL;
    for (i = 0; i < entries; ++i)
        if (!volume[i].is_dir && strcmp(volume[i].name, path) == 0) {
            current = &volume[i];
            position = 0;
            ++open_handles;
            ++opens;
            return &handle;
        }
    return NULL;
}
/* FIO-SAVE I1: Open classifies with fl_lookup (LEGACY_READ) before fl_fopen;
 * fl_is_dir is no longer used. */
static int lookup_error;
int fl_lookup(const char *path, int policy, struct fl_lookup_result *out) {
    int i;
    assert(policy == FL_LOOKUP_LEGACY_READ);
    memset(out, 0, sizeof(*out));
    if (!attached) { lookup_error = FL_ERR_NOT_MOUNTED; return -1; }
    lookup_error = FL_OK;
    for (i = 0; i < entries; ++i)
        if (strcmp(volume[i].name, path) == 0) {
            out->kind = volume[i].is_dir ? FL_LOOKUP_DIR : FL_LOOKUP_FILE;
            out->size = volume[i].size;
            return 0;
        }
    out->kind = FL_LOOKUP_NONE;
    return 0;
}
int fl_last_error(void) { return lookup_error; }
/* FIO-SAVE: the Save path is linked but not used by these Open tests */
bool SD_write_block(SDCard *sd, uint32_t block, void *buf) { (void)sd; (void)block; (void)buf; abort(); }
uint32_t SD_get_size(SDCard *sd) { (void)sd; abort(); }
void *fl_fcreate(const char *path) { (void)path; abort(); }
int fl_fwrite(const void *d, int s, int c, void *f) { (void)d; (void)s; (void)c; (void)f; abort(); }
void fl_shutdown(void) { abort(); }
int fl_get_geometry(struct fl_geometry *out) { (void)out; abort(); }
/* Stage 3D: replacement entry points (not used by these tests) */
int fl_exchange(const char *a, const char *b, int *o) { (void)a; (void)b; (void)o; abort(); }
int fl_exchange_check(const char *a, const char *b) { (void)a; (void)b; abort(); }
int fl_free_clusters_at_least(uint32 need) { (void)need; abort(); }
int fl_remove(const char *p) { (void)p; abort(); }
int fl_last_rollback_error(void) { abort(); }
int fl_fclose(void *f) { assert(f == &handle && open_handles == 1); --open_handles; ++closes; return 0; }
int fl_fseek(void *f, long offset, int origin) {
    assert(f == &handle && offset == 0);
    position = origin == SEEK_END ? current->size : 0;
    return 0;
}
long fl_ftell(void *f) { assert(f == &handle); return (long)position; }
int fl_fread(void *buffer, int size, int count, void *f) {
    uint32_t n;
    assert(f == &handle && size == 1 && count > 0);
    ++fread_calls;
    if (!inject_done && inject_length) do_inject();
    if (position >= current->size) return -1;
    n = (uint32_t)count;
    if (position + n > current->size) n = current->size - position;
    if (fail_offset && position + n > fail_offset) {
        n = fail_offset - position;
        if (fail_once) fail_offset = 0;                 /* the medium recovers */
    }
    memcpy(buffer, current->data + position, n);
    position += n;
    return (int)n;
}

/* ---------------- harness ---------------- */
static unsigned int cases;

static void reset(void) {
    input_length = input_at = idle_reads = 0;
    polling = 0;
    ansi_init(&screen, ' ');
    output_bytes = 0;
    memset(tail, 0, sizeof(tail));
    frame_count = 0;
    inject_length = 0;
    inject_done = 0;
    inject_on_open = 0;
    capture_length = 0;
    unlimited = 0;
    sd_support = 1;
    sd_init_status = SD_INIT_OK;
    attach_status = FAT_INIT_OK;
    sd_init_calls = attach_calls = write_null = 0;
    attached = open_handles = opens = closes = fread_calls = 0;
    fail_offset = 0;
    fail_once = 0;
    entries = 0;
    fio_unmount();
    open_reset();
    ++cases;
}

static void add(const char *name, const char *data, uint32_t size) {
    assert(entries < 6);
    volume[entries].name = name;
    volume[entries].data = (const unsigned char *)data;
    volume[entries].size = size;
    volume[entries].is_dir = 0;
    ++entries;
}

static void push(int c) { assert(input_length < MAX_INPUT); input[input_length++] = c; }
static void type(const char *s) { while (*s) push((unsigned char)*s++); }
#define CTRL_O 15
#define CTRL_Q 17
#define CTRL_U 21
#define ESC 27
#define ENTER 13
#define BS 8

/* Run kmain over the script; the script must end the session.
 * FIO-SAVE (delta D-I3-01): a final Ctrl-Q on a dirty document now asks
 * "Unsaved changes. Discard them and quit? (y/n)"; an idle gap and an
 * explicit y confirm it (unused when the document is clean). */
static void run(void) {
    push(GAP); push('y');
    assert(kmain() == 0);
    assert(open_handles == 0 && opens == closes);
    assert(screen.wraps == 0 && screen.scrolls == 0 && screen.bottom_right_writes == 0);
    assert(screen.error == 0);
}

/* Text of row r (1-based) of frame f without trailing spaces. */
static const char *row_of(unsigned int f, unsigned int r) {
    static char text[81];
    int n;
    assert(f < frame_count && r >= 1 && r <= 25);
    memcpy(text, frames[f].rows[r - 1], 81);
    for (n = 79; n >= 0 && text[n] == ' '; --n) text[n] = '\0';
    return text;
}

/* Last editor frame. FIO-SAVE (D-I3-01): trailing quit-confirmation frames
 * of the final Ctrl-Q are skipped; they are checked by test_save.c. */
static unsigned int last(void) {
    unsigned int f;
    assert(frame_count);
    f = frame_count - 1;
    while (f > 0 && strncmp(frames[f].rows[24], "Unsaved changes.", 16) == 0) --f;
    return f;
}

/* Index of the first frame whose row 25 starts with prefix, at or after from. */
static unsigned int find25(unsigned int from, const char *prefix) {
    unsigned int f;
    for (f = from; f < frame_count; ++f)
        if (strncmp(frames[f].rows[24], prefix, strlen(prefix)) == 0) return f;
    fprintf(stderr, "no frame with row 25 '%s'\n", prefix);
    abort();
}

/* Index of the first frame whose row 25 is exactly text, at or after from. */
static unsigned int exact25(unsigned int from, const char *text) {
    unsigned int f;
    for (f = from; f < frame_count; ++f) {
        char row[81];
        int n;
        memcpy(row, frames[f].rows[24], 81);
        for (n = 79; n >= 0 && row[n] == ' '; --n) row[n] = '\0';
        if (strcmp(row, text) == 0) return f;
    }
    fprintf(stderr, "no frame with row 25 exactly '%s'\n", text);
    abort();
}

static int has25(const char *prefix) {
    unsigned int f;
    for (f = 0; f < frame_count; ++f)
        if (strncmp(frames[f].rows[24], prefix, strlen(prefix)) == 0) return 1;
    return 0;
}

static int same_document_view(unsigned int a, unsigned int b) {
    unsigned int r;
    for (r = 0; r < 24; ++r)
        if (memcmp(frames[a].rows[r], frames[b].rows[r], 80) != 0) return 0;
    return frames[a].row == frames[b].row && frames[a].col == frames[b].col;
}

static const char *crc_message(uint32_t size, const char *raw, uint32_t raw_len,
                               const char *doc, uint32_t doc_len) {
    static char text[80];
    snprintf(text, sizeof(text), "OPENED %u B RAW=%08X DOC=%08X", (unsigned)size,
             (unsigned)fio_crc32(0, raw, raw_len), (unsigned)fio_crc32(0, doc, doc_len));
    return text;
}

/* FIO-SAVE (delta D-I1-04): the RAM-only warning became the unnamed file line. */
static const char warning[] = "NEW TEXT - ^W save as  ^O open  ^Q quit";
static const char warning_dirty[] = "NEW TEXT (NOT SAVED) - ^W save as  ^O open  ^Q quit";

/* ---------------- tests ---------------- */
static void test_decoding(void) {
    int k;
    reset();
    push(CTRL_O); push(CTRL_U); push(0x0B); push(0x0E); push(0x16); push(CTRL_Q);
    assert(terminal_open() == 0);
    assert(terminal_read_key(&k) == 1 && k == KEY_OPEN);
    assert(terminal_read_key(&k) == 1 && k == KEY_CLEAR);
    assert(terminal_read_key(&k) == 0);                 /* other controls stay ignored */
    assert(terminal_read_key(&k) == 1 && k == KEY_FIND_NEXT); /* Stage 5C: Ctrl-N */
    assert(terminal_read_key(&k) == 1 && k == KEY_PASTE); /* Stage 4C: Ctrl-V */
    assert(terminal_read_key(&k) == 1 && k == KEY_QUIT);
    assert(terminal_close(0) == 0);
    /* Escape pending: only after a lone ESC, cleared by the timeout. */
    reset();
    push(ESC); push(GAP); push('[');
    assert(terminal_open() == 0);
    assert(!terminal_escape_pending());
    assert(terminal_read_key(&k) == 0 && terminal_escape_pending());
    assert(terminal_read_key(&k) == 0 && !terminal_escape_pending());
    assert(terminal_close(0) == 0);
    /* Historical QUIET (unknown ESC family) outside Open: Ctrl-Q keeps its
     * priority and the state ends at the idle gap. */
    reset();
    push(ESC); push(']'); push(CTRL_Q); push(ESC); push(']'); push('a'); push(GAP); push('c');
    assert(terminal_open() == 0);
    assert(terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0);
    assert(terminal_read_key(&k) == 1 && k == KEY_QUIT);
    assert(terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0);
    assert(terminal_read_key(&k) == 0);                 /* idle gap */
    assert(terminal_read_key(&k) == 1 && k == 'c');
    assert(terminal_close(0) == 0);
    /* The editor ignores the new keys outside Open. */
    {
        static char storage[64];
        struct editor e;
        assert(editor_init(&e, storage, sizeof(storage)) == 0);
        assert(editor_key(&e, KEY_OPEN) == 0 && editor_key(&e, KEY_CLEAR) == 0 && !e.dirty);
    }
}

static void test_ram_only_rendering(void) {
    /* Without Open the frames keep the RAM-only warning and no file line. */
    reset();
    type("ab"); push(GAP); push(CTRL_Q);
    run();
    assert(strcmp(row_of(0, 25), warning) == 0 && strcmp(row_of(last(), 25), warning_dirty) == 0);
    assert(strcmp(row_of(last(), 1), "ab") == 0);
}

static void test_prompt_editing(void) {
    unsigned int f;
    reset();
    type("xy"); push(GAP);
    push(CTRL_O); push(GAP);                            /* dirty: confirmation first */
    type("y"); push(GAP);
    type("/ab"); push(GAP);
    push(BS); push(GAP);
    push(CTRL_U); push(GAP);
    type("zz"); push(GAP);
    push(ESC); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "Discard changes? (y/n)");
    assert(frames[f].row == 25 && frames[f].col == 24);
    f = exact25(f, "Open file: /ab");
    assert(frames[f].col == 15);
    f = exact25(f, "Open file: /a");
    assert(frames[f].col == 14);
    f = exact25(f, "Open file:");                       /* cleared by Ctrl-U */
    assert(frames[f].col == 12);
    f = find25(f, "Open file: zz");
    f = find25(f, "OPEN CANCELLED");
    /* Prompt input never reached the document; it is still dirty. */
    assert(strcmp(row_of(f, 1), "xy") == 0);
    assert(sd_init_calls == 0 && opens == 0);
}

static void test_confirmation(void) {
    unsigned int f;
    /* 'n' and Esc cancel; Ctrl-Q in the confirmation exits. */
    reset();
    type("k"); push(GAP);
    push(CTRL_O); push(GAP); type("n"); push(GAP);
    push(CTRL_O); push(GAP); push(ESC); push(GAP);
    push(CTRL_O); push(GAP); type("Y"); push(GAP); push(ESC); push(GAP);
    push(CTRL_O); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "Discard changes?");
    f = find25(f, "OPEN CANCELLED");
    f = find25(f, "Discard changes?");
    f = find25(f, "OPEN CANCELLED");
    f = find25(f, "Discard changes?");
    f = find25(f, "Open file:");                        /* Y accepted */
    f = find25(f, "OPEN CANCELLED");
    f = find25(f, "Discard changes?");
    assert(strncmp(frames[last()].rows[24], "Discard", 7) == 0);
    assert(strcmp(row_of(last(), 1), "k") == 0 && opens == 0);

    /* Ctrl-Q in the path prompt exits normally. */
    reset();
    push(CTRL_O); push(GAP); type("/A"); push(GAP); push(CTRL_Q);
    run();
    assert(strncmp(frames[last()].rows[24], "Open file: /A", 13) == 0);
}

static void test_success_and_dirty(void) {
    static const char text[] = "hello\r\nworld";
    unsigned int f;
    reset();
    add("/A.TXT", text, 12);
    push(CTRL_O); push(GAP);                            /* clean: no confirmation */
    type("/A.TXT"); push(ENTER); push(GAP);
    type("Z"); push(GAP);                               /* first key clears the message */
    push(CTRL_Q);
    run();
    assert(!has25("Discard"));
    f = find25(0, "OPENING... PLEASE WAIT");
    f = find25(f, "OPENED");
    assert(strcmp(row_of(f, 25), crc_message(11, text, 12, "hello\nworld", 11)) == 0);
    assert(strcmp(row_of(f, 1), "hello") == 0 && strcmp(row_of(f, 2), "world") == 0);
    assert(strcmp(row_of(f, 24), "Row 1/2 Col 0/5 Used 11/131072 | READY") == 0);
    assert(frames[f].row == 1 && frames[f].col == 1);
    /* After the next key: file line, then (MODIFIED) once the text changed. */
    assert(strcmp(row_of(last(), 1), "Zhello") == 0);
    assert(strcmp(row_of(last(), 25), "FILE /A.TXT (MODIFIED) - ^W save as  ^O open  ^Q quit") == 0);
    assert(sd_init_calls == 1 && write_null);

    /* Navigation only keeps the document clean: no confirmation on reopen. */
    reset();
    add("/A.TXT", text, 12);
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER); push(GAP);
    push(ESC); push('['); push('B'); push(GAP);         /* Down */
    push(ESC); push('['); push('C'); push(GAP);         /* Right */
    push(CTRL_O); push(GAP);
    push(ENTER); push(GAP);                             /* prefilled /A.TXT */
    push(GAP); push(CTRL_Q);
    run();
    assert(!has25("Discard"));
    f = find25(0, "FILE /A.TXT - ^W save as  ^O open  ^Q quit");
    f = find25(f, "Open file: /A.TXT");
    f = find25(f, "OPENED");
    assert(opens == 2 && sd_init_calls == 1);           /* mount cached */
}

static void test_failures_preserve_state(void) {
    static const char good[] = "abc\ndef";
    static const char tab[] = "ok\tno";
    unsigned int before, f;
    reset();
    add("/G.TXT", good, 7);
    add("/T.TXT", tab, 5);
    push(CTRL_O); push(GAP); type("/G.TXT"); push(ENTER); push(GAP);
    push(ESC); push('['); push('B'); push(GAP);         /* Down: cursor row 2 */
    push(ESC); push('['); push('C'); push(GAP);         /* Right: col 1 */
    push(CTRL_O); push(GAP); push(CTRL_U); type("/T.TXT"); push(ENTER); push(GAP);
    type("q"); push(GAP);                               /* clear the message, now dirty */
    push(CTRL_O); push(GAP); type("y"); push(GAP);
    push(CTRL_U); type("/MISSING.TXT"); push(ENTER); push(GAP);
    push(GAP); push(CTRL_O); push(GAP); type("y"); push(GAP);   /* prefill check */
    push(ESC); push(GAP);
    push(CTRL_Q);
    run();
    before = find25(0, "FILE /G.TXT");
    while (frames[before + 1].rows[24][0] == 'F') ++before;       /* view before Ctrl-O */
    f = find25(before, "OPEN FAILED: UNSUPPORTED BYTE 0x09 AT OFFSET 2; TEXT UNCHANGED");
    assert(same_document_view(before, f));
    /* The failed name is not stored; row 25 returns to the old file line. */
    f = find25(f, "FILE /G.TXT (MODIFIED)");            /* 'q' was typed */
    f = find25(f, "OPEN FAILED: CANNOT OPEN FILE; TEXT UNCHANGED");
    f = find25(f, "Discard changes?");
    f = find25(f, "Open file: /G.TXT");                 /* the failed name was not stored */
    assert(strcmp(row_of(f, 25), "Open file: /G.TXT") == 0);
    assert(sd_init_calls == 1 && !fio_mounted());       /* a possible media error drops the mount */
}

static void test_confirmed_failure_keeps_dirty(void) {
    unsigned int f;
    reset();
    add("/G.TXT", "one", 3);
    type("x"); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP); type("/NONE.TXT"); push(ENTER); push(GAP);
    type("w"); push(GAP);
    push(CTRL_O); push(GAP);                            /* still dirty: asks again */
    push(ESC); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "OPEN FAILED: CANNOT OPEN FILE");
    assert(strcmp(row_of(f, 1), "x") == 0);
    f = find25(f, "Discard changes?");
    assert(strcmp(row_of(f, 1), "xw") == 0);
}

static void test_empty_and_messages(void) {
    static char big[EDITOR_CAPACITY + 2];
    unsigned int f;
    reset();
    memset(big, 'a', sizeof(big));
    add("/E.TXT", "", 0);
    add("/BIG.TXT", big, EDITOR_CAPACITY + 1U);
    type("abc"); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP); type("/E.TXT"); push(ENTER); push(GAP);
    push(GAP); push(CTRL_O); push(GAP); push(CTRL_U); type("/BIG.TXT"); push(ENTER); push(GAP);
    push(GAP); push(CTRL_O); push(GAP); push(CTRL_U); push(ENTER); push(GAP);
    push(GAP); push(CTRL_O); push(GAP); push(CTRL_U); type("rel.txt"); push(ENTER); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "OPENED 0 B RAW=00000000 DOC=00000000");
    assert(strcmp(row_of(f, 1), "") == 0);
    assert(strcmp(row_of(f, 24), "Row 1/1 Col 0/0 Used 0/131072 | READY") == 0);
    f = find25(f, "OPEN FAILED: FILE TOO LARGE (LIMIT 131072 B); TEXT UNCHANGED");
    f = find25(f, "OPEN FAILED: INVALID PATH; TEXT UNCHANGED");
    f = find25(f + 1, "OPEN FAILED: INVALID PATH; TEXT UNCHANGED");
    assert(opens == 2);                                 /* invalid paths never reach the card */
}

static void test_mount_retry(void) {
    unsigned int f;
    reset();
    add("/A.TXT", "abcdef", 6);
    sd_init_status = SD_INIT_IDLE_FAILED;
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER); push(GAP);
    push(CTRL_Q);
    run();
    find25(0, "OPEN FAILED: SD INIT FAILED; TEXT UNCHANGED");

    reset();
    add("/A.TXT", "abcdef", 6);
    attach_status = FAT_INIT_INVALID_SIGNATURE;
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER); push(GAP);
    push(CTRL_Q);
    run();
    find25(0, "OPEN FAILED: FAT MOUNT FAILED; TEXT UNCHANGED");
    assert(opens == 0);

    /* Read failure, then a retry with a working medium remounts and loads. */
    reset();
    add("/A.TXT", "abcdef", 6);
    fail_offset = 3;
    fail_once = 1;
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER); push(GAP);
    push(GAP); push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "OPEN FAILED: READ ERROR; TEXT UNCHANGED");
    f = find25(f, "OPENED 6 B");
    assert(strcmp(row_of(f, 1), "abcdef") == 0);
    assert(sd_init_calls == 2);                         /* remounted for the retry */
}

static void test_input_during_open(void) {
    static const char text[] = "hello";
    unsigned int f, i;
    /* Printable bytes, an incomplete ESC sequence and Ctrl-Q arrive during
     * the blocking read: none of them edits the new document or quits. */
    reset();
    add("/A.TXT", text, 5);
    inject[inject_length++] = 'z';
    inject[inject_length++] = CTRL_Q;
    inject[inject_length++] = 'z';
    inject[inject_length++] = ESC;
    inject[inject_length++] = '[';
    /* The tail 'A' of the split sequence arrives just after the discard
     * boundary, before any idle gap. */
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    inject[inject_length++] = 'A';
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP);                                          /* idle gap ends the quiet state */
    type("k"); push(GAP);
    push(CTRL_Q);
    run();
    f = find25(0, "OPENED");
    assert(strcmp(row_of(f, 1), "hello") == 0);
    assert(strcmp(row_of(last(), 1), "khello") == 0);   /* first command after the gap works */
    assert(frames[last()].row == 1 && frames[last()].col == 2);

    /* Continuous input during and after Open: bounded, never fatal. */
    reset();
    add("/A.TXT", text, 5);
    for (i = 0; i < 2000; ++i) inject[inject_length++] = 'x';
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP); type("m"); push(GAP); push(CTRL_Q);
    run();
    assert(strcmp(row_of(last(), 1), "mhello") == 0);
    for (f = 0; f < frame_count; ++f) assert(strchr(frames[f].rows[0], 'x') == NULL);
}

/* O3: boundary semantics and overload, independent of the arrival model. */
static void test_boundary_and_overload(void) {
    static char doc[20000];
    unsigned int f, i;
    static const int hold_bytes[] = { ESC, '[', 'B', ESC, '[', '3', '~', 'p', BS, 0x7F,
                                      CTRL_Q, ESC, '[', ESC, '[', 'C' };
    unsigned int g;
    /* O3.1 HOLD: Ctrl-Q right after the bounded drain, before the idle gap,
     * is ignored (like the Ctrl-Q queued during Open); after the gap the
     * first command works and Ctrl-Q exits normally. */
    reset();
    add("/A.TXT", "abc", 3);
    inject[inject_length++] = CTRL_Q;                   /* during Open: dropped */
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    inject[inject_length++] = CTRL_Q;                   /* HOLD: ignored */
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP); type("w"); push(GAP); push(CTRL_Q);
    run();
    find25(0, "OPENED 3 B");
    assert(strcmp(row_of(last(), 1), "wabc") == 0 && input_at == input_length);

    /* HOLD ignores complete arrow and Delete sequences, printable bytes,
     * Backspace (BS and DEL), Ctrl-Q and incomplete sequences. The next
     * frame after the result is the first post-gap command (Down). */
    reset();
    add("/A.TXT", "one\ntwo", 7);
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    for (g = 0; g < sizeof(hold_bytes) / sizeof(*hold_bytes); ++g) inject[inject_length++] = hold_bytes[g];
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP);                                          /* idle gap ends HOLD */
    push(ESC); push('['); push('B'); push(GAP);         /* Down works */
    push(ESC); push('['); push('3'); push('~'); push(GAP);   /* Delete works */
    push(CTRL_Q);
    run();
    f = find25(0, "OPENED 7 B");
    assert(strcmp(row_of(f, 1), "one") == 0 && strcmp(row_of(f, 2), "two") == 0);
    assert(frames[f].row == 1 && frames[f].col == 1);
    /* next frame: Down only (no edit, no other move, clean document) */
    assert(strcmp(row_of(f + 1, 1), "one") == 0 && strcmp(row_of(f + 1, 2), "two") == 0);
    assert(frames[f + 1].row == 2 && frames[f + 1].col == 1);
    assert(strcmp(row_of(f + 1, 25), "FILE /A.TXT - ^W save as  ^O open  ^Q quit") == 0);
    assert(strcmp(row_of(f + 1, 24), "Row 2/2 Col 0/3 Used 7/131072 | READY") == 0);
    /* then Delete removes 't' and marks the document modified */
    assert(strcmp(row_of(f + 2, 2), "wo") == 0 && frames[f + 2].row == 2 && frames[f + 2].col == 1);
    assert(strcmp(row_of(f + 2, 25), "FILE /A.TXT (MODIFIED) - ^W save as  ^O open  ^Q quit") == 0);
    assert(f + 2 == last() - 1U || f + 2 == last());

    /* Polling EMPTY results inside HOLD (LATE markers between the bytes)
     * never release it; only the timed-read timeout does. */
    reset();
    add("/A.TXT", "one\ntwo", 7);
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    inject[inject_length++] = ESC; inject[inject_length++] = '['; inject[inject_length++] = 'B';
    inject[inject_length++] = LATE;
    inject[inject_length++] = CTRL_Q;
    inject[inject_length++] = LATE;
    inject[inject_length++] = 'z';
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP); type("k"); push(GAP); push(CTRL_Q);
    run();
    assert(strcmp(row_of(last(), 1), "kone") == 0 && frames[last()].row == 1 && frames[last()].col == 2);

    /* A continuous stream that starts during Open and crosses the boundary
     * (paced at the line rate) executes nothing before the idle gap. */
    reset();
    add("/A.TXT", "one\ntwo", 7);
    for (g = 0; g < 60; ++g) {
        static const int cycle[] = { 'x', ESC, '[', '3', '~', ESC, '[', 'B', CTRL_Q, 0x7F };
        unsigned int c;
        for (c = 0; c < 10; ++c) inject[inject_length++] = cycle[c];
    }
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP); type("k"); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "OPENED 7 B");
    assert(strcmp(row_of(last(), 1), "kone") == 0 && strcmp(row_of(last(), 2), "two") == 0);
    assert(frames[last()].row == 1 && frames[last()].col == 2);

    /* The same policy after an unsuccessful Open: the modified document,
     * cursor and dirty state survive; HOLD bytes do nothing; after the gap
     * Backspace works. */
    reset();
    inject_on_open = 1;
    inject[inject_length++] = LATE;                     /* drain ends, HOLD begins */
    inject[inject_length++] = LATE;
    {
        static const int after[] = { ESC, '[', 'D', BS, CTRL_Q, 'q', ESC, '[', '3', '~' };
        for (g = 0; g < 10; ++g) inject[inject_length++] = after[g];
    }
    type("abc"); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP); type("/NONE.TXT"); push(ENTER);
    push(GAP); push(BS); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "OPEN FAILED: CANNOT OPEN FILE; TEXT UNCHANGED");
    assert(strcmp(row_of(f, 1), "abc") == 0 && frames[f].col == 4);
    assert(strcmp(row_of(last(), 1), "ab") == 0 && frames[last()].col == 3);
    assert(strcmp(row_of(last(), 25), warning_dirty) == 0);   /* no file name yet */

    /* Unlimited burst during a 40-chunk Open: the service callback empties
     * the FIFO after every pump and the drain absorbs the rest; no overflow,
     * no edit, editing continues after the idle gap. */
    reset();
    unlimited = 1;
    memset(doc, 'd', sizeof(doc));
    add("/BIG.TXT", doc, sizeof(doc));
    for (i = 0; i < 1000; ++i) inject[inject_length++] = 'x';
    push(CTRL_O); push(GAP); type("/BIG.TXT"); push(ENTER);
    push(GAP); type("m"); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "OPENED 20000 B");
    assert(strncmp(frames[last()].rows[0], "mddd", 4) == 0);
    for (f = 0; f < frame_count; ++f) assert(strchr(frames[f].rows[0], 'x') == NULL);

    /* Overload after the boundary (input faster than the editor consumes it,
     * no idle gap). FIO-SAVE I4 (delta D-I4-01): the 512-byte FIFO overflow
     * is recoverable: the queued bytes are dropped, HOLD ignores the rest of
     * the burst, the overrun is shown, and after the idle gap Ctrl-Q exits
     * the clean document normally. The document is never edited. */
    reset();
    unlimited = 1;
    add("/A.TXT", "abc", 3);
    inject[inject_length++] = LATE;
    inject[inject_length++] = LATE;
    for (i = 0; i < 3000; ++i) inject[inject_length++] = 'x';
    push(CTRL_O); push(GAP); type("/A.TXT"); push(ENTER);
    push(GAP); push(CTRL_Q);
    assert(kmain() == 0);
    assert(open_handles == 0 && opens == closes);
    /* the overflow happens while the parser holds after Open (HOLD): the
     * dropped bytes would be ignored anyway, so it is coalesced silently */
    assert(!has25("INPUT OVERRUN"));
    assert(strncmp(screen.cells[24], "Kilo68k: exited (text unchanged since Open)", 43) == 0);
    for (f = 0; f < frame_count; ++f) assert(strchr(frames[f].rows[0], 'x') == NULL);
}

static void test_long_paths(void) {
    static char name[FIO_PATH_MAX + 1];
    static char longname[120];
    unsigned int i, f;
    /* Maximum-length path: extra characters are ignored, the view keeps the tail. */
    reset();
    push(CTRL_O); push(GAP);
    push('/');
    for (i = 1; i < FIO_PATH_MAX + 5U; ++i) push('a' + (int)(i % 26U));
    push(GAP); push(ENTER); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "OPENING") - 1U;
    assert(strncmp(frames[f].rows[24], "Open file: <", 12) == 0);
    assert(strlen(row_of(f, 25)) == 78 && frames[f].col == 79 && frames[f].row == 25);
    name[0] = '/';
    for (i = 1; i < FIO_PATH_MAX; ++i) name[i] = (char)('a' + (int)(i % 26U));
    name[FIO_PATH_MAX] = '\0';
    assert(strcmp(row_of(f, 25) + 12, name + FIO_PATH_MAX - 66U) == 0);
    find25(f, "OPEN FAILED: CANNOT OPEN FILE");

    /* A long opened name is shown by its tail within 79 columns. */
    reset();
    longname[0] = '/';
    for (i = 1; i < 99; ++i) longname[i] = (char)('A' + (int)(i % 26U));
    longname[99] = '\0';
    add(longname, "t", 1);
    push(CTRL_O); push(GAP); type(longname); push(ENTER); push(GAP);
    push(GAP); type("u"); push(GAP); push(CTRL_Q);
    run();
    {
        const char *r25 = row_of(last(), 25);
        assert(strncmp(r25, "FILE ...", 8) == 0 && strlen(r25) <= 79);
        /* FIO-SAVE (D-I1-04): the name room is 79 - 5 - 11 - 31 = 32 */
        assert(strstr(r25, longname + 99 - 29) == r25 + 8);
        assert(strstr(r25, " (MODIFIED) - ^W save as  ^O open  ^Q quit") != NULL);
    }
}

/* Occurrences of s in capture[from, to). */
static unsigned int count_in_capture(unsigned int from, unsigned int to, const char *s) {
    unsigned int n = 0, i, len = (unsigned int)strlen(s);
    for (i = from; i + len <= to; ++i)
        if (memcmp(capture + i, s, len) == 0) ++n;
    return n;
}

static unsigned int find_in_capture(const char *s) {
    unsigned int i, len = (unsigned int)strlen(s);
    for (i = 0; i + len <= capture_length; ++i)
        if (memcmp(capture + i, s, len) == 0) return i;
    fprintf(stderr, "'%s' not in capture\n", s);
    abort();
}

static void esc_seq(const char *s) { push(ESC); type(s); }

/* Stage 1 UI-LINEEDIT: cursor editing in the Open prompt, row-25-only redraws. */
static void test_lineedit_prompt(void) {
    static const char text[] = "hello";
    static char longpath[101];
    unsigned int f, i, start, end;
    reset();
    add("/AB.TXT", text, 5);
    type("q"); push(GAP);
    push(CTRL_O); push(GAP); type("y"); push(GAP);
    type("/XB.TXT"); push(GAP);
    esc_seq("[H"); esc_seq("[C"); esc_seq("[3~"); type("A"); push(GAP);   /* Home Right Delete A */
    esc_seq("[D"); push(GAP);                                             /* Left */
    esc_seq("[F"); push(GAP);                                             /* End */
    push(ENTER); push(GAP); push(CTRL_Q);
    run();
    f = exact25(0, "Open file: /XB.TXT");
    assert(frames[f].row == 25 && frames[f].col == 19);
    f = exact25(f, "Open file: /AB.TXT");
    assert(frames[f].row == 25 && frames[f].col == 14);
    assert(strcmp(row_of(f, 1), "q") == 0);                 /* document rows untouched */
    assert(frames[f + 1].col == 13 && frames[f + 2].col == 19);
    f = exact25(f, crc_message(5, text, 5, text, 5));
    assert(strcmp(row_of(f, 1), "hello") == 0);
    /* Between the prompt's first frame and OPENING only row 25 is redrawn. */
    start = find_in_capture("Open file: /XB.TXT");
    end = find_in_capture("OPENING");
    while (memcmp(capture + end, "\033[0m", 4) != 0) --end;             /* OPENING frame start */
    assert(end > start);
    assert(count_in_capture(start, end, "\033[0m") == 0);
    assert(count_in_capture(start, end, "\033[25;1H\033[2K") == 3);
    assert(count_in_capture(start, end, "\033[1;1H") == 0);

    /* A long path: Home shows its start with a '>' marker; editing at the
     * start keeps the tail; Enter uses the whole path. */
    reset();
    longpath[0] = '/';
    for (i = 1; i < 100; ++i) longpath[i] = (char)('a' + (int)(i % 26U));
    longpath[100] = '\0';
    push(CTRL_O); push(GAP); type(longpath + 1); push(GAP);   /* prefill is "" */
    esc_seq("[H"); push(GAP);
    type("/"); push(GAP);
    push(ENTER); push(GAP); push(CTRL_Q);
    run();
    f = find25(0, "Open file: <");                         /* typed to the end */
    assert(frames[f].col == 79);
    f = find25(f, "Open file: bcd");                       /* after Home */
    assert(frames[f].col == 12 && frames[f].rows[24][78] == '>');
    f = find25(f, "Open file: /bcd");
    assert(frames[f].col == 13 && frames[f].rows[24][78] == '>');
    find25(f, "OPEN FAILED: CANNOT OPEN FILE");
}

/* ---------------- Stage 2 UI-HELP ---------------- */
#define CTRL_G 7
#define CTRL_S 19
#define CTRL_W 23
static int is_help(unsigned int f) { return strcmp(row_of(f, 1), help_text[0]) == 0; }
static unsigned int help_frames(void) {
    unsigned int f, n = 0;
    for (f = 0; f < frame_count; ++f) n += (unsigned int)is_help(f);
    return n;
}
static void f1(void) { esc_seq("OP"); }

static void test_help_parser(void) {
    int k;
    reset();
    esc_seq("OP"); esc_seq("[11~"); push(CTRL_G);
    esc_seq("OQ"); esc_seq("[12~"); esc_seq("[P"); push(CTRL_Q);
    assert(terminal_open() == 0);
    assert(terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0);
    assert(terminal_read_key(&k) == 1 && k == KEY_HELP);          /* ESC O P */
    assert(terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0 && terminal_read_key(&k) == 0 &&
           terminal_read_key(&k) == 0);
    assert(terminal_read_key(&k) == 1 && k == KEY_HELP);          /* ESC [ 1 1 ~ */
    assert(terminal_read_key(&k) == 1 && k == KEY_HELP);          /* Ctrl-G */
    for (;;) {                                                    /* F2, CSI 12~, CSI P: nothing */
        int r = terminal_read_key(&k);
        if (r == 1) break;
    }
    assert(k == KEY_QUIT);
    assert(terminal_close(0) == 0);
}

static void test_help_screen(void) {
    unsigned int r, f, before, after;
    /* R1: the help text names Esc as the only way back */
    assert(strstr(help_text[21], "Esc          Return to the editor") != NULL);
    assert(strstr(help_text[21], "F1    Return") == NULL);
    /* static text bounds: 25 rows, each <= 79 printable characters */
    for (r = 0; r < HELP_ROWS; ++r) {
        unsigned int i;
        assert(strlen(help_text[r]) <= EDITOR_MESSAGE_MAX);
        for (i = 0; help_text[r][i]; ++i) assert(help_text[r][i] >= 32 && help_text[r][i] <= 126);
    }
    /* Help preserves the document, cursor, view, dirty state and the row-25
     * message; editing, file and quit keys inside help do nothing. */
    reset();
    type("abc"); push(ENTER); type("de"); push(GAP);
    esc_seq("[A"); esc_seq("[D"); push(GAP);                      /* cursor row 1, cx 1 */
    push(CTRL_O); push(GAP); type("n"); push(GAP);                /* dirty: Discard? n -> message */
    f1(); push(GAP);
    type("xyz"); push(BS); push(ENTER); push(CTRL_U); push(GAP);
    push(CTRL_O); push(CTRL_W); push(CTRL_S); push(CTRL_Q); push(GAP);
    esc_seq("[3~"); esc_seq("[A"); esc_seq("[B"); push(GAP);
    push(ESC); push(GAP);                                         /* dismiss */
    push(GAP);                                                    /* idle: hold ends */
    type("Z"); push(GAP); push(CTRL_Q);
    run();
    assert(help_frames() == 1 && sd_init_calls == 0 && opens == 0);
    for (f = 0; !is_help(f); ++f) {}
    before = f - 1U;
    after = f + 1U;
    assert(f + 1U < frame_count && !is_help(after));
    /* help frame: all 25 rows, cursor after the last row's text */
    for (r = 0; r < HELP_ROWS; ++r) assert(strcmp(row_of(f, r + 1U), help_text[r]) == 0);
    assert(frames[f].row == 25 && frames[f].col == strlen(help_text[24]) + 1U);
    /* the editor frame after help equals the one before it, message included */
    assert(strcmp(row_of(before, 25), "OPEN CANCELLED") == 0);
    for (r = 0; r < 25; ++r) assert(memcmp(frames[before].rows[r], frames[after].rows[r], 80) == 0);
    assert(frames[after].row == 1 && frames[after].col == 2 && frames[before].col == 2);
    /* editing continues at the same cursor; the message clears as usual */
    assert(strcmp(row_of(last(), 1), "aZbc") == 0 && strcmp(row_of(last(), 2), "de") == 0);
    assert(strcmp(row_of(last(), 25), warning_dirty) == 0);

    /* R1: a held F1 / Ctrl-G (repeats separated by idle gaps longer than the
     * hold) never dismisses help; only Esc does. Repeated help sessions. */
    reset();
    f1(); push(GAP);
    for (r = 0; r < 5; ++r) { f1(); push(GAP); }                  /* F1 autorepeat */
    for (r = 0; r < 5; ++r) { push(CTRL_G); push(GAP); }          /* Ctrl-G autorepeat */
    esc_seq("[11~"); push(GAP);
    push(ESC); push(GAP); push(GAP);
    push(CTRL_G); push(GAP);
    for (r = 0; r < 3; ++r) { push(CTRL_G); push(GAP); f1(); push(GAP); }
    push(ESC); push(GAP); push(GAP);
    push(CTRL_Q);
    run();
    assert(help_frames() == 2 && strcmp(row_of(last(), 25), warning) == 0);
    assert(strcmp(row_of(last(), 1), "") == 0);
    for (f = 0; f < frame_count && !is_help(f); ++f) {}
    assert(is_help(f) && !is_help(f + 1U));                       /* no redraw while held */
    assert(frame_count == 6U);   /* start, help, editor, help, editor, exit cursor restore */

    /* Transitions: F1 autorepeat and keys typed right after F1 are dropped by
     * the hold; keys right after the dismissing Esc are dropped until idle. */
    reset();
    f1(); f1(); f1(); type("qq"); push(GAP);                      /* one help, nothing typed */
    push(ESC); push(GAP); type("qq"); f1(); push(GAP);            /* dropped after dismissal */
    type("ok"); push(GAP); push(CTRL_Q);
    run();
    assert(help_frames() == 1);
    assert(strcmp(row_of(last(), 1), "ok") == 0);
    /* Help with a lone Esc inside an arrow sequence: ESC [ A is not a dismissal. */
    reset();
    f1(); push(GAP); esc_seq("[A"); push(GAP); type("x"); push(GAP); push(ESC); push(GAP); push(GAP);
    type("y"); push(GAP); push(CTRL_Q);
    run();
    assert(help_frames() == 1 && strcmp(row_of(last(), 1), "y") == 0);
}

static void test_frame_bound(void) {
    static char doc[EDITOR_CAPACITY];
    static char line_buf[2048];
    static char long_message[100];
    struct editor e;
    unsigned int base, with, i;
    reset();
    assert(editor_init(&e, doc, EDITOR_CAPACITY) == 0);
    /* 23 full rows of 80 characters, cursor at the end of the last row. */
    for (i = 0; i < 23U * 81U; ++i) line_buf[i] = (i % 81U == 80U) ? '\n' : 'r';
    assert(editor_load(&e, line_buf, 23U * 81U - 1U) == 0);
    assert(terminal_open() == 0);                       /* line scans service RX */
    assert(editor_goto(&e, 22, 80) == 0);
    capture_length = 0;
    assert(editor_render(&e) == 0);
    base = capture_length;
    memset(long_message, 'M', sizeof(long_message) - 1U);
    long_message[sizeof(long_message) - 1U] = '\0';
    editor_set_message(&e, long_message, 80);           /* truncated to 79, cursor 25:80 */
    capture_length = 0;
    assert(editor_render(&e) == 0);
    with = capture_length;
    /* Row 25 text grows from the unnamed file line (FIO-SAVE D-I1-04: 39
     * characters, was 58) to 79 characters; the cursor CUP keeps its size. */
    assert(with == base + (79U - (unsigned int)strlen(warning)) && with <= EDITOR_FRAME_BOUND);
    assert(strncmp(frames[last()].rows[24], long_message, 79) == 0 && frames[last()].rows[24][79] == ' ');
    assert(frames[last()].row == 25 && frames[last()].col == 80 && screen.bottom_right_writes == 0);
    /* A non-printable message is a render error, never output. */
    long_message[5] = '\t';
    assert(editor_render(&e) == -1);
    (void)terminal_close(1);
    printf("frame sizes: RAM-only %u B, 79-char row 25 %u B (bound %u)\n", base, with, EDITOR_FRAME_BOUND);
}

int main(void) {
    test_decoding();
    test_ram_only_rendering();
    test_prompt_editing();
    test_confirmation();
    test_success_and_dirty();
    test_failures_preserve_state();
    test_confirmed_failure_keeps_dirty();
    test_empty_and_messages();
    test_mount_retry();
    test_input_during_open();
    test_boundary_and_overload();
    test_long_paths();
    test_lineedit_prompt();
    test_help_parser();
    test_help_screen();
    test_frame_bound();
    printf("open integration tests passed: %u runs\n", cases);
    return 0;
}
