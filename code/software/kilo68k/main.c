/* Kilo68k M2.3 (128 KiB gap buffer), BSD-2-Clause; see LICENSE. */
#include <stddef.h>
#include "editor.h"
#include "open.h"
#include "docid.h"
#include "prompt.h"
#include "help.h"
#include "save.h"
#include "block.h"
#include "findcmd.h"
#include "terminal.h"
#include "perf.h"

#define INPUT_BATCH_BYTES 64U

/* Statically allocated document text (.bss); see editor.h for capacity. */
static char document_text[EDITOR_CAPACITY];
static struct editor document;
#ifdef KILO_RX_DIAGNOSTICS
static struct terminal_rx_diagnostics snapshot;
#endif

#ifdef KILO_D07_ENABLED
/* Historical D07 fixture: empty line 0, then 63 lines of 256 bytes. */
static int d07_fixture_valid(const struct editor *e) {
    uint32_t i;
    char c;
    if (e->line_count != 64 || editor_length(e) != 63U * 257U || e->cy != 1 ||
        e->cx || e->rowoff || e->coloff) return 0;
    for (i = 0; i < 63U * 257U; ++i) {
        if (editor_read(e, i, &c, 1) != 1) return 0;
        if ((c == '\n') != (i % 257U == 0)) return 0;
    }
    return 1;
}
#endif

/* FIO-SAVE I3: truthful exit texts (S1-R2 §12.7); "saved" only when the text
 * equals the last verified save. */
static const char *exit_text(const struct editor *e, int failed) {
    enum doc_origin origin = docid_get()->origin;
    if (!failed) {
        if (prompt_discard_confirmed()) return "Kilo68k: exited; unsaved changes discarded";
        if (docid_saved_and_clean(e)) return "Kilo68k: exited (text matches verified save)";
        if (origin == DOC_OPENED && !e->dirty) return "Kilo68k: exited (text unchanged since Open)";
        return "Kilo68k: exited (no text entered)";
    }
    if (e->dirty) return "Kilo68k: terminal error; unsaved changes lost";
    if (origin == DOC_SAVED) return "Kilo68k: terminal error; text matches verified save";
    if (origin == DOC_OPENED) return "Kilo68k: terminal error; text was unchanged since Open";
    return "Kilo68k: terminal error; no text was entered";
}

/* The single quit level: 1 exit, 0 stay, -1 fatal. */
static int quit_check(void) { return prompt_quit_check(&document); }

int kmain(void) {
    int failed = 1;
#ifdef KILO_RX_DIAGNOSTICS
    int showing_snapshot = 0;
#endif
    if (editor_init(&document, document_text, EDITOR_CAPACITY) < 0) goto cleanup;
    docid_reset(&document);
    prompt_reset();
    if (terminal_open() < 0) goto cleanup;
    if (editor_render(&document) < 0) goto cleanup;
    for (;;) {
        int key;
        int dirty = 0;
        unsigned int consumed = 0;
        /* Stage 4C: a lone Esc arrives as KEY_ESCAPE after the timeout. */
        enum terminal_input_result input = terminal_read_input_esc(&key);
        if (input == TERMINAL_INPUT_ERROR) goto cleanup;
        if (input == TERMINAL_INPUT_EMPTY) continue;
        if (input == TERMINAL_INPUT_OVERRUN) {
            /* FIO-SAVE I4: recover; no queued command survives (FIFO emptied) */
            terminal_overrun_ack();
            editor_set_message(&document, "INPUT OVERRUN: SOME KEYS WERE LOST; TEXT KEPT", 0);
            editor_clear_match(&document);  /* Stage 5C */
            editor_render_invalidate();
            if (editor_render(&document) < 0) goto cleanup;
            continue;
        }
        for (;;) {
            /* Both PROGRESS and EVENT consume exactly one parser byte. */
            ++consumed;
            if (input == TERMINAL_INPUT_EVENT) {
                int result;
                /* Stage 4C: Esc without a selection does nothing (no
                 * message change), as before Stage 4. Stage 5C: unless it
                 * clears a match highlight; Tab outside the Find/Replace
                 * prompts is ignored like before (no message change). */
                if (key == KEY_TAB) goto next;
                if (key == KEY_ESCAPE && !document.sel_active && !document.match_active) goto next;
                /* Stage 5C: every key event other than Find Next/Previous
                 * and Help ends a match highlight before it acts. */
                if (document.match_active && key != KEY_FIND_NEXT &&
                    key != KEY_FIND_PREV && key != KEY_HELP) {
                    editor_clear_match(&document);
                    dirty = 1;
                    if (key == KEY_ESCAPE) goto next;
                }
                if (key == KEY_QUIT) {
                    int q;
                    editor_render_invalidate();
                    if (document.message) editor_set_message(&document, NULL, 0);
                    q = quit_check();
                    if (q < 0) goto cleanup;
                    if (q > 0) { failed = 0; goto cleanup; }
                    dirty = 1;
                    break;
                }
                /* Stage 2: modal help; a barrier like Open. The document,
                 * cursor, view and row-25 message are kept; full redraw. */
                if (key == KEY_HELP) {
                    editor_render_invalidate();
                    if (help_command() < 0) goto cleanup;
                    dirty = 1;
                    break;
                }
#ifdef KILO_PERF
                /* Stage 6A.1-B diagnostic keys: Ctrl-Y (Stage 4C; was
                 * Ctrl-B) read-only microbenchmarks, Ctrl-L the last
                 * operation report again. Both are modal like help; the
                 * document is untouched. */
                if (key == 25 || key == 12) {
                    editor_render_invalidate();
                    if ((key == 25 ? perf_microbench() : perf_show_last()) < 0) goto cleanup;
                    dirty = 1;
                    break;
                }
#endif
                /* O2: a row-25 message stays until the next key event. */
                if (document.message) {
                    editor_set_message(&document, NULL, 0);
                    dirty = 1;
                }
                /* Stage 5C: Find/Replace commands are barriers; their
                 * operations consume the input that arrives meanwhile. A
                 * failure (-1) is fatal: the editor never continues. */
                if (findcmd_key(key)) {
                    int status = findcmd_run(&document, key);
                    if (status < 0) goto cleanup;
                    if (status > 0) {               /* Ctrl-Q in a prompt */
                        int q = quit_check();
                        if (q < 0) goto cleanup;
                        if (q > 0) { failed = 0; goto cleanup; }
                    }
                    dirty = 1;
                    break;
                }
                /* O2: Open is a barrier; it ends the batch, consumes its own
                 * input and discards what arrived during the blocking read. */
                if (key == KEY_OPEN || key == KEY_SAVE || key == KEY_SAVE_AS) {
                    int status;
                    editor_render_invalidate();
                    status = key == KEY_OPEN ? open_command(&document) :
                                 key == KEY_SAVE ? save_command(&document) :
                                 save_as_command(&document);
                    if (status < 0) goto cleanup;
#ifdef KILO_PERF
                    /* the report of the operation just finished (if any) */
                    if (perf_report_pending() && perf_show_report(document.message) < 0)
                        goto cleanup;
#endif
                    if (status > 0) {               /* Ctrl-Q in a prompt */
                        int q = quit_check();
                        if (q < 0) goto cleanup;
                        if (q > 0) { failed = 0; goto cleanup; }
                    }
                    dirty = 1;
                    break;
                }
#ifdef KILO_RX_DIAGNOSTICS
                /* Commands are ordered barriers, with no prefetch before
                 * reset eligibility or diagnostic snapshot evaluation. */
                if (key == 18) {
                    editor_render_invalidate();
#ifdef KILO_D07_ENABLED
                    d07_request_cancel();
#endif
                    if (editor_length(&document) == 0 &&
                        terminal_diag_reset() == 0) {
                        showing_snapshot = 0;
                    }
                    break; /* Preserve any earlier dirty editor state. */
                }
                if (key == 20) {
                    editor_render_invalidate();
#ifdef KILO_D07_ENABLED
                    d07_request_cancel();
                    terminal_d07_freeze();
#endif
                    if (!showing_snapshot) {
                        terminal_diag_snapshot(&snapshot, 1);
                        snapshot.row_length = document.line_length;
                        snapshot.cx = document.cx; snapshot.cy = document.cy;
                        showing_snapshot = 1;
                    }
                    if (terminal_diag_report(&snapshot) < 0) goto cleanup;
                    dirty = 0; /* Never overwrite the frozen report. */
                    break;
                }
#ifdef KILO_D07_ENABLED
                if (key == 21) {
                    int armed;
                    editor_render_invalidate();
                    d07_request_cancel();
                    armed = terminal_d07_arm(d07_fixture_valid(&document));
                    if (armed < 0) goto cleanup;
                    if (armed > 0) dirty = 0; /* Keep the ARM acknowledgement. */
                    break;
                }
                {
                    int request = d07_request_key(key);
                    if (request < 0) goto cleanup;
                    if (request) {
                        editor_render_invalidate();
                        dirty = 0;
                        break;
                    }
                }
#endif
                if (showing_snapshot) result = 0;
                else if (block_key(key)) result = block_command(&document, key);
                else if (key >= 32 && key <= 126) {
                    uint32_t length = editor_length(&document);
                    terminal_diag_delivered();
                    result = editor_key(&document, key);
                    if (result >= 0 && editor_length(&document) == length + 1U)
                        terminal_diag_accepted();
                } else result = editor_key(&document, key);
#else
                /* Stage 4C: block commands (selection, clipboard, Esc). */
                result = block_key(key) ? block_command(&document, key) :
                                          editor_key(&document, key);
#endif
                if (result < 0) goto cleanup;
                dirty = dirty || (result > 0);
            }
        next:
            if (consumed == INPUT_BATCH_BYTES) break;
            /* Keep draining hardware RX while consuming the software FIFO.
             * Commands above are barriers: never prefetch after recognition.
             * The renderer services RX itself at a dirty batch boundary. */
            if (terminal_service_rx() < 0) goto cleanup;
            input = terminal_poll_input(&key);
            if (input == TERMINAL_INPUT_ERROR) goto cleanup;
            if (input == TERMINAL_INPUT_EMPTY) break;
            if (input == TERMINAL_INPUT_OVERRUN) {
                /* FIO-SAVE I4: abort the batch; recover with a full redraw */
                terminal_overrun_ack();
                editor_set_message(&document, "INPUT OVERRUN: SOME KEYS WERE LOST; TEXT KEPT", 0);
                editor_clear_match(&document);  /* Stage 5C */
                editor_render_invalidate();
                dirty = 1;
                break;
            }
        }
        if (dirty) {
            if (editor_render(&document) < 0) goto cleanup;
            dirty = 0;
        }
    }
cleanup:
    return terminal_close_text(failed, exit_text(&document, failed));
}
