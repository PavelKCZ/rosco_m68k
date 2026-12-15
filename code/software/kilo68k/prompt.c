/* Kilo68k shared row-25 prompts (FIO-SAVE I3). BSD-2-Clause; see LICENSE.
 * The input handling is the O2 Open prompt (open.c) moved here unchanged,
 * plus the quit policy and the I4 input-overrun decision. */
#include <stddef.h>
#include "prompt.h"
#include "fileio.h"
#include "terminal.h"

#define PROMPT_BATCH 64U
#define PROMPT_ESC (-2)
#define PROMPT_OVR (-3)

static char line[EDITOR_MESSAGE_MAX + 1U];
static unsigned int line_length;
static char path[FIO_PATH_MAX + 1U];
static unsigned int path_length;
static const char *label;
static unsigned int label_length;
static int discard_confirmed;

void prompt_reset(void) { path_length = 0; path[0] = '\0'; discard_confirmed = 0; }
int prompt_discard_confirmed(void) { return discard_confirmed; }

/* ---- bounded row-25 text ---- */
void prompt_line_reset(void) { line_length = 0; line[0] = '\0'; }

void prompt_line_add(const char *s) {
    while (*s && line_length < EDITOR_MESSAGE_MAX) line[line_length++] = *s++;
    line[line_length] = '\0';
}

void prompt_line_decimal(uint32_t n) {
    char digits[10];
    unsigned int count = 0;
    do {
        digits[count++] = (char)('0' + n % 10U);
        n /= 10U;
    } while (n);
    while (count && line_length < EDITOR_MESSAGE_MAX) line[line_length++] = digits[--count];
    line[line_length] = '\0';
}

void prompt_line_hex(uint32_t n, unsigned int width) {
    static const char hex[] = "0123456789ABCDEF";
    while (width-- && line_length < EDITOR_MESSAGE_MAX)
        line[line_length++] = hex[(n >> (4U * width)) & 0xFU];
    line[line_length] = '\0';
}

void prompt_line_tail(const char *p, unsigned int room) {
    unsigned int n = 0;
    while (p[n]) ++n;
    if (n > room && room > 3U) {
        prompt_line_add("...");
        prompt_line_add(p + n - (room - 3U));
    } else prompt_line_add(p);
}

unsigned int prompt_line_length(void) { return line_length; }
const char *prompt_line(void) { return line; }
void prompt_show(struct editor *e) { editor_set_message(e, line, 0); }

/* ---- input ---- */
/* Block for the next key event; a lone ESC is reported as PROMPT_ESC once
 * the timed read has timed out; an input overrun as PROMPT_OVR (I4). */
static int wait_key(int *key) {
    for (;;) {
        int pending = terminal_escape_pending();
        enum terminal_input_result r = terminal_read_input(key);
        if (r == TERMINAL_INPUT_ERROR) return -1;
        if (r == TERMINAL_INPUT_OVERRUN) { *key = PROMPT_OVR; return 0; }
        if (r == TERMINAL_INPUT_EVENT) return 0;
        if (r == TERMINAL_INPUT_EMPTY && pending && !terminal_escape_pending()) {
            *key = PROMPT_ESC;
            return 0;
        }
    }
}

/* One input batch: the first event blocks, at most PROMPT_BATCH bytes follow
 * without waiting. Stops at the first decision so later bytes stay queued.
 * Returns a decision, PR_NONE (redraw) or -1. */
static int collect(int (*handle)(int key)) {
    unsigned int consumed = 0;
    int key, decision;
    if (wait_key(&key) < 0) return -1;
    decision = key == PROMPT_OVR ? PR_OVERRUN : handle(key);
    while (decision == PR_NONE && ++consumed < PROMPT_BATCH) {
        enum terminal_input_result r;
        if (terminal_service_rx() < 0) return -1;
        r = terminal_poll_input(&key);
        if (r == TERMINAL_INPUT_ERROR) return -1;
        if (r == TERMINAL_INPUT_OVERRUN) return PR_OVERRUN;
        if (r == TERMINAL_INPUT_EMPTY) break;
        if (r == TERMINAL_INPUT_EVENT) decision = handle(key);
    }
    return decision;
}

static int confirm_key(int key) {
    if (key == 'y' || key == 'Y') return PR_ACCEPT;
    if (key == 'n' || key == 'N' || key == PROMPT_ESC) return PR_CANCEL;
    if (key == KEY_QUIT) return PR_QUIT;
    return PR_NONE;
}

/* Quit confirmation: Ctrl-Q never confirms and never nests. */
static int quit_key(int key) {
    if (key == 'y' || key == 'Y') return PR_ACCEPT;
    if (key == 'n' || key == 'N' || key == PROMPT_ESC) return PR_CANCEL;
    return PR_NONE;
}

static int path_key(int key) {
    if (key == KEY_QUIT) return PR_QUIT;
    if (key == PROMPT_ESC) return PR_CANCEL;
    if (key == KEY_ENTER) return PR_ACCEPT;
    if (key == KEY_BACKSPACE) {
        if (path_length) path[--path_length] = '\0';
    } else if (key == KEY_CLEAR) {
        path_length = 0;
        path[0] = '\0';
    } else if (key >= 32 && key <= 126 && path_length < FIO_PATH_MAX) {
        path[path_length++] = (char)key;
        path[path_length] = '\0';
    }
    return PR_NONE;
}

/* "<label>" + the tail of the path that fits, marked with '<' when cut.
 * Line <= 78 characters, cursor column <= 79. */
static void show_path(struct editor *e) {
    unsigned int view = EDITOR_MESSAGE_MAX - label_length - 1U, shown = path_length;
    prompt_line_reset();
    prompt_line_add(label);
    if (path_length > view) {
        prompt_line_add("<");
        prompt_line_add(path + path_length - (view - 1U));
        shown = view;
    } else prompt_line_add(path);
    editor_set_message(e, line, (uint8_t)(label_length + shown + 1U));
}

/* Repeat render + one input batch until a decision is reached. */
static int ask(struct editor *e, int (*handle)(int key), int is_path) {
    for (;;) {
        int decision;
        if (is_path) show_path(e);
        if (editor_render(e) < 0) return -1;
        decision = collect(handle);
        if (decision != PR_NONE) return decision;
    }
}

int prompt_path(struct editor *e, const char *text, const char *prefill) {
    unsigned int i;
    label = text;
    for (label_length = 0; text[label_length]; ++label_length) {}
    for (i = 0; prefill && prefill[i] && i < FIO_PATH_MAX; ++i) path[i] = prefill[i];
    path[i] = '\0';
    path_length = i;
    return ask(e, path_key, 1);
}

const char *prompt_path_text(void) { return path; }

int prompt_confirm(struct editor *e, const char *question) {
    unsigned int n = 0;
    while (question[n]) ++n;
    prompt_line_reset();
    prompt_line_add(question);
    editor_set_message(e, line, (uint8_t)(n + 1U));
    return ask(e, confirm_key, 0);
}

#define QUIT_TEXT "Unsaved changes. Discard them and quit? (y/n) "
int prompt_quit_check(struct editor *e) {
    int decision;
    if (!e->dirty) return 1;
    /* input boundary: queued bytes (Ctrl-Q autorepeat, a typed-ahead y) are
     * dropped and nothing is accepted before an idle gap */
    if (terminal_discard_input() < 0) return -1;
    prompt_line_reset();
    prompt_line_add(QUIT_TEXT);
    editor_set_message(e, line, (uint8_t)(sizeof(QUIT_TEXT)));
    decision = ask(e, quit_key, 0);
    if (decision < 0) return -1;
    if (decision == PR_ACCEPT) { discard_confirmed = 1; return 1; }
    prompt_line_reset();
    prompt_line_add(decision == PR_OVERRUN ? "INPUT OVERRUN: SOME KEYS WERE LOST; TEXT KEPT"
                                           : "QUIT CANCELLED");
    prompt_show(e);
    return 0;
}
