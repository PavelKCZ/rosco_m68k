/* Kilo68k read-only Open command (M3 Open, stage O2). BSD-2-Clause; see LICENSE.
 *
 * Flow: [dirty document: "Discard changes? (y/n)"] -> path prompt on row 25
 * -> "OPENING... PLEASE WAIT" -> fio_open_document (blocking; RX bytes are
 * drained and dropped through terminal_service_discard) -> input discard
 * boundary (terminal_discard_input) -> result message on row 25.
 * The document, cursor, view, dirty flag and current filename change only
 * when fio_open_document has replaced the document successfully.
 */
#include <stddef.h>
#include "open.h"
#include "fileio.h"
#include "terminal.h"

#define OPEN_BATCH 64U
#define OPEN_ESC (-2)
#define LABEL "Open file: "
#define LABEL_LENGTH 11U
/* Visible path characters: label + view + cursor cell stay within 79 + 1. */
#define VIEW (EDITOR_MESSAGE_MAX - LABEL_LENGTH - 1U)
#define CONFIRM "Discard changes? (y/n) "

enum decision { D_NONE = 0, D_ACCEPT, D_CANCEL, D_QUIT };

static char current_name[FIO_PATH_MAX + 1U];
static char path[FIO_PATH_MAX + 1U];
static unsigned int path_length;
static char line[EDITOR_MESSAGE_MAX + 1U];
static unsigned int line_length;

const char *open_current_name(void) { return current_name; }

void open_reset(void) { current_name[0] = '\0'; path_length = 0; path[0] = '\0'; }

/* ---- bounded row-25 text ---- */
static void line_reset(void) { line_length = 0; line[0] = '\0'; }

static void line_add(const char *s) {
    while (*s && line_length < EDITOR_MESSAGE_MAX) line[line_length++] = *s++;
    line[line_length] = '\0';
}

static void line_decimal(uint32_t n) {
    char digits[10];
    unsigned int count = 0;
    do {
        digits[count++] = (char)('0' + n % 10U);
        n /= 10U;
    } while (n);
    while (count && line_length < EDITOR_MESSAGE_MAX) line[line_length++] = digits[--count];
    line[line_length] = '\0';
}

static void line_hex(uint32_t n, unsigned int width) {
    static const char hex[] = "0123456789ABCDEF";
    while (width-- && line_length < EDITOR_MESSAGE_MAX)
        line[line_length++] = hex[(n >> (4U * width)) & 0xFU];
    line[line_length] = '\0';
}

/* ---- input ---- */
/* Block for the next key event; a lone ESC is reported as OPEN_ESC once the
 * timed read has timed out. -1 on transport error. */
static int wait_key(int *key) {
    for (;;) {
        int pending = terminal_escape_pending();
        enum terminal_input_result r = terminal_read_input(key);
        if (r == TERMINAL_INPUT_ERROR) return -1;
        if (r == TERMINAL_INPUT_EVENT) return 0;
        if (r == TERMINAL_INPUT_EMPTY && pending && !terminal_escape_pending()) {
            *key = OPEN_ESC;
            return 0;
        }
    }
}

/* One input batch: the first event blocks, at most OPEN_BATCH bytes follow
 * without waiting. Stops at the first decision so later bytes stay queued
 * for the next stage. Returns a decision, D_NONE (redraw) or -1. */
static int collect(int (*handle)(int key)) {
    unsigned int consumed = 0;
    int key, decision;
    if (wait_key(&key) < 0) return -1;
    decision = handle(key);
    while (decision == D_NONE && ++consumed < OPEN_BATCH) {
        enum terminal_input_result r;
        if (terminal_service_rx() < 0) return -1;
        r = terminal_poll_input(&key);
        if (r == TERMINAL_INPUT_ERROR) return -1;
        if (r == TERMINAL_INPUT_EMPTY) break;
        if (r == TERMINAL_INPUT_EVENT) decision = handle(key);
    }
    return decision;
}

static int confirm_key(int key) {
    if (key == 'y' || key == 'Y') return D_ACCEPT;
    if (key == 'n' || key == 'N' || key == OPEN_ESC) return D_CANCEL;
    if (key == KEY_QUIT) return D_QUIT;
    return D_NONE;
}

static int prompt_key(int key) {
    if (key == KEY_QUIT) return D_QUIT;
    if (key == OPEN_ESC) return D_CANCEL;
    if (key == KEY_ENTER) return D_ACCEPT;
    if (key == KEY_BACKSPACE) {
        if (path_length) path[--path_length] = '\0';
    } else if (key == KEY_CLEAR) {
        path_length = 0;
        path[0] = '\0';
    } else if (key >= 32 && key <= 126 && path_length < FIO_PATH_MAX) {
        path[path_length++] = (char)key;
        path[path_length] = '\0';
    }
    return D_NONE;
}

/* "Open file: " + the tail of the path that fits, marked with '<' when cut.
 * Line <= 78 characters, cursor column <= 79. */
static void show_prompt(struct editor *e) {
    unsigned int shown = path_length;
    line_reset();
    line_add(LABEL);
    if (path_length > VIEW) {
        line_add("<");
        line_add(path + path_length - (VIEW - 1U));
        shown = VIEW;
    } else line_add(path);
    editor_set_message(e, line, (uint8_t)(LABEL_LENGTH + shown + 1U));
}

/* Repeat render + one input batch until a decision is reached. */
static int ask(struct editor *e, int (*handle)(int key), int prompt) {
    for (;;) {
        int decision;
        if (prompt) show_prompt(e);
        if (editor_render(e) < 0) return -1;
        decision = collect(handle);
        if (decision != D_NONE) return decision;
    }
}

static int finish(struct editor *e, const char *text) {
    line_reset();
    line_add(text);
    editor_set_message(e, line, 0);
    return 0;
}

static void failure_message(const struct fio_result *r) {
    line_reset();
    line_add("OPEN FAILED: ");
    line_add(fio_error_text(r->error));
    if (r->error == FIO_ERR_BAD_BYTE) {
        line_add(" 0x");
        line_hex(r->error_byte, 2U);
        line_add(" AT OFFSET ");
        line_decimal(r->error_offset);
    } else if (r->error == FIO_ERR_TOO_LARGE) {
        line_add(" (LIMIT ");
        line_decimal(EDITOR_CAPACITY);
        line_add(" B)");
    }
    line_add("; TEXT UNCHANGED");
}

int open_command(struct editor *e) {
    struct fio_result result;
    enum fio_error error;
    unsigned int i;
    int decision;

    if (e->dirty) {
        line_reset();
        line_add(CONFIRM);
        editor_set_message(e, line, (uint8_t)(sizeof(CONFIRM)));
        decision = ask(e, confirm_key, 0);
        if (decision < 0) return -1;
        if (decision == D_QUIT) return 1;
        if (decision == D_CANCEL) return finish(e, "OPEN CANCELLED");
    }

    for (i = 0; current_name[i]; ++i) path[i] = current_name[i];
    path[i] = '\0';
    path_length = i;
    decision = ask(e, prompt_key, 1);
    if (decision < 0) return -1;
    if (decision == D_QUIT) return 1;
    if (decision == D_CANCEL) return finish(e, "OPEN CANCELLED");
    /* Reject what fio would reject anyway before touching the card. */
    if (!path_length || path[0] != '/' || path[path_length - 1U] == '/')
        return finish(e, "OPEN FAILED: INVALID PATH; TEXT UNCHANGED");

    if (finish(e, "OPENING... PLEASE WAIT") < 0 || editor_render(e) < 0) return -1;
    error = fio_open_document(e, path, terminal_service_discard, NULL, &result);
    /* A service failure has latched a transport error: nothing can be shown. */
    if (error == FIO_ERR_SERVICE) return -1;
    /* After success the document is already replaced; a failure here is a
     * fatal terminal error, not a preserved document. */
    if (terminal_discard_input() < 0) return -1;
    if (error != FIO_OK) {
        failure_message(&result);
        editor_set_message(e, line, 0);
        return 0;
    }
    for (i = 0; i <= path_length; ++i) current_name[i] = path[i];
    editor_set_filename(e, current_name);
    line_reset();
    line_add("OPENED ");
    line_decimal(result.doc_size);
    line_add(" B RAW=");
    line_hex(result.raw_crc32, 8U);
    line_add(" DOC=");
    line_hex(result.doc_crc32, 8U);
    editor_set_message(e, line, 0);
    return 0;
}
