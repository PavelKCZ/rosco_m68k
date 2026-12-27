/* Kilo68k shared row-25 prompts (FIO-SAVE I3). BSD-2-Clause; see LICENSE.
 * The input handling is the O2 Open prompt (open.c), plus the quit policy
 * and the I4 input-overrun decision. Stage 1: path editing uses lineedit.c. */
#include <stddef.h>
#include "prompt.h"
#include "fileio.h"
#include "terminal.h"
#include "lineedit.h"

#define PROMPT_BATCH 64U
#define PROMPT_ESC (-2)
#define PROMPT_OVR (-3)

static char line[EDITOR_MESSAGE_MAX + 1U];
static unsigned int line_length;
static char path[FIO_PATH_MAX + 1U];
static struct lineedit edit;
static const char *label;
static unsigned int label_length;
/* Stage 5C: text prompts may switch between two labels with Tab. */
static const char *const *labels;
static int *toggle;
static int discard_confirmed;

void prompt_reset(void) { path[0] = '\0'; discard_confirmed = 0; }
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

/* Stage 5C: y/n/a/Esc for the interactive Replace dialog. */
static int choice_key(int key) {
    if (key == 'y' || key == 'Y') return PR_ACCEPT;
    if (key == 'n' || key == 'N') return PR_NO;
    if (key == 'a' || key == 'A') return PR_ALL;
    if (key == PROMPT_ESC) return PR_CANCEL;
    if (key == KEY_QUIT) return PR_QUIT;
    return PR_NONE;
}

/* Quit confirmation: Ctrl-Q never confirms and never nests. */
static int quit_key(int key) {
    if (key == 'y' || key == 'Y') return PR_ACCEPT;
    if (key == 'n' || key == 'N' || key == PROMPT_ESC) return PR_CANCEL;
    return PR_NONE;
}

/* Stage 1: path editing is delegated to lineedit; only the decisions stay. */
/* Stage 2 R1: Esc only; a held F1 / Ctrl-G (autorepeat) never dismisses. */
static int dismiss_key(int key) { return key == PROMPT_ESC ? PR_CANCEL : PR_NONE; }

int prompt_wait_dismiss(void) {
    for (;;) {
        int decision = collect(dismiss_key);
        if (decision < 0) return -1;
        if (decision == PR_OVERRUN) terminal_overrun_ack();
        else if (decision != PR_NONE) return 0;
    }
}

static void set_label(const char *text) {
    label = text;
    for (label_length = 0; text[label_length]; ++label_length) {}
}

static int path_key(int key) {
    if (key == KEY_QUIT) return PR_QUIT;
    if (key == PROMPT_ESC) return PR_CANCEL;
    if (key == KEY_ENTER) return PR_ACCEPT;
    /* Stage 5C: Tab flips the caller's flag and the label (row 25 only). */
    if (key == KEY_TAB && toggle) {
        *toggle = !*toggle;
        set_label(labels[*toggle]);
        lineedit_set_width(&edit, EDITOR_MESSAGE_MAX - label_length);
        return PR_NONE;
    }
    (void)lineedit_key(&edit, key);
    return PR_NONE;
}

/* "<label>" + the lineedit view (markers '<' and '>' when text is hidden).
 * Line <= 79 characters, cursor column <= 79. */
static void show_path(struct editor *e) {
    char view[EDITOR_MESSAGE_MAX + 1U];
    lineedit_view(&edit, view);
    prompt_line_reset();
    prompt_line_add(label);
    prompt_line_add(view);
    editor_set_message(e, line, (uint8_t)(label_length + lineedit_cursor_cell(&edit) + 1U));
}

/* Repeat render + one input batch until a decision is reached. Path prompts
 * draw one full frame, then only row 25 when the line or cursor changed
 * (Stage 1: no full-screen redraw per edit batch). */
static int ask(struct editor *e, int (*handle)(int key), int is_path) {
    static char shown[EDITOR_MESSAGE_MAX + 1U];
    uint8_t shown_cursor = 0;
    int first = 1;
    for (;;) {
        int decision;
        if (is_path) {
            unsigned int i;
            show_path(e);
            if (first) {
                if (editor_render(e) < 0) return -1;
            } else {
                for (i = 0; line[i] && line[i] == shown[i]; ++i) {}
                if ((line[i] != shown[i] || e->message_cursor != shown_cursor) &&
                    editor_render_row25(e) < 0) return -1;
            }
            for (i = 0; line[i]; ++i) shown[i] = line[i];
            shown[i] = '\0';
            shown_cursor = e->message_cursor;
            first = 0;
        } else if (editor_render(e) < 0) return -1;
        decision = collect(handle);
        if (decision != PR_NONE) return decision;
    }
}

int prompt_path(struct editor *e, const char *text, const char *prefill) {
    set_label(text);
    toggle = NULL;
    lineedit_init(&edit, path, FIO_PATH_MAX, EDITOR_MESSAGE_MAX - label_length, prefill);
    return ask(e, path_key, 1);
}

int prompt_text(struct editor *e, const char *const text_labels[2], char *buffer,
                unsigned int capacity, const char *prefill, int *flag) {
    labels = text_labels;
    toggle = flag;
    set_label(text_labels[flag ? *flag != 0 : 0]);
    lineedit_init(&edit, buffer, capacity, EDITOR_MESSAGE_MAX - label_length, prefill);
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

int prompt_choice(struct editor *e, const char *question) {
    unsigned int n = 0;
    while (question[n]) ++n;
    /* input boundary: a typed-ahead or autorepeated answer never counts */
    if (terminal_discard_input() < 0) return -1;
    prompt_line_reset();
    prompt_line_add(question);
    editor_set_message(e, line, (uint8_t)(n + 1U));
    return ask(e, choice_key, 0);
}

int prompt_confirm_fresh(struct editor *e, const char *question) {
    if (terminal_discard_input() < 0) return -1;
    return prompt_confirm(e, question);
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
