/* Kilo68k read-only Open command (M3 Open, stage O2). BSD-2-Clause; see LICENSE.
 *
 * Flow: [dirty document: "Discard changes? (y/n)"] -> path prompt on row 25
 * -> "OPENING... PLEASE WAIT" -> fio_open_document (blocking; RX bytes are
 * drained and dropped through terminal_service_discard) -> input discard
 * boundary (terminal_discard_input) -> result message on row 25.
 * The document, cursor, view, dirty flag and document identity change only
 * when fio_open_document has replaced the document successfully.
 * FIO-SAVE I3: the prompts live in prompt.c; Ctrl-Q in a prompt returns 1
 * and main runs the single quit check. I4: an input overrun cancels.
 */
#include <stddef.h>
#include "open.h"
#include "fileio.h"
#include "terminal.h"
#include "docid.h"
#include "prompt.h"
#include "perf.h"

#define CONFIRM "Discard changes? (y/n) "

const char *open_current_name(void) { return docid_get()->name; }

void open_reset(void) { docid_reset(NULL); prompt_reset(); }

static int finish(struct editor *e, const char *text) {
    prompt_line_reset();
    prompt_line_add(text);
    prompt_show(e);
    return 0;
}

static void failure_message(const struct fio_result *r) {
    prompt_line_reset();
    prompt_line_add("OPEN FAILED: ");
    prompt_line_add(fio_error_text(r->error));
    if (r->error == FIO_ERR_BAD_BYTE) {
        prompt_line_add(" 0x");
        prompt_line_hex(r->error_byte, 2U);
        prompt_line_add(" AT OFFSET ");
        prompt_line_decimal(r->error_offset);
    } else if (r->error == FIO_ERR_TOO_LARGE) {
        prompt_line_add(" (LIMIT ");
        prompt_line_decimal(EDITOR_CAPACITY);
        prompt_line_add(" B)");
    }
    prompt_line_add("; TEXT UNCHANGED");
}

int open_command(struct editor *e) {
    struct fio_result result;
    enum fio_error error;
    const char *path;
    unsigned int n;
    int decision;

    if (e->dirty) {
        decision = prompt_confirm(e, CONFIRM);
        if (decision < 0) return -1;
        if (decision == PR_QUIT) return 1;
        if (decision == PR_OVERRUN) return finish(e, "OPEN CANCELLED: INPUT OVERRUN, KEYS LOST");
        if (decision == PR_CANCEL) return finish(e, "OPEN CANCELLED");
    }

    decision = prompt_path(e, "Open file: ", docid_get()->name);
    if (decision < 0) return -1;
    if (decision == PR_QUIT) return 1;
    if (decision == PR_OVERRUN) return finish(e, "OPEN CANCELLED: INPUT OVERRUN, KEYS LOST");
    if (decision == PR_CANCEL) return finish(e, "OPEN CANCELLED");
    path = prompt_path_text();
    for (n = 0; path[n]; ++n) {}
    /* Reject what fio would reject anyway before touching the card. */
    if (!n || path[0] != '/' || path[n - 1U] == '/')
        return finish(e, "OPEN FAILED: INVALID PATH; TEXT UNCHANGED");

    if (finish(e, "OPENING... PLEASE WAIT") < 0 || editor_render(e) < 0) return -1;
    /* I4: an overrun during the progress render cancels before card access */
    if (terminal_overrun_pending()) {
        terminal_overrun_ack();
        return finish(e, "OPEN CANCELLED: INPUT OVERRUN, KEYS LOST");
    }
#ifdef KILO_PERF
    perf_op_begin(PO_OPEN, path, 0);
#endif
    error = fio_open_document(e, path, terminal_service_discard, NULL, &result);
#ifdef KILO_PERF
    perf_op_end((int)error, 0, result.raw_size);
#endif
    /* A service failure has latched a transport error: nothing can be shown. */
    if (error == FIO_ERR_SERVICE) return -1;
    /* After success the document is already replaced; a failure here is a
     * fatal terminal error, not a preserved document. */
    if (terminal_discard_input() < 0) return -1;
    /* nothing typed during the blocking read is kept (HOLD follows) */
    if (terminal_overrun_pending()) terminal_overrun_ack();
    if (error != FIO_OK) {
        failure_message(&result);
        prompt_show(e);
        return 0;
    }
    {
        struct doc_disk disk;
        fio_disk_identity(&result, &disk);              /* Stage 3C baseline */
        docid_commit_open(e, path, result.eol, &disk);
    }
    prompt_line_reset();
    prompt_line_add("OPENED ");
    prompt_line_decimal(result.doc_size);
    prompt_line_add(" B RAW=");
    prompt_line_hex(result.raw_crc32, 8U);
    prompt_line_add(" DOC=");
    prompt_line_hex(result.doc_crc32, 8U);
    prompt_show(e);
    return 0;
}
