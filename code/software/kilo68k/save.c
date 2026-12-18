/* Kilo68k Save and Save As commands (FIO-SAVE I3). BSD-2-Clause; see LICENSE.
 * Specification: FIO-SAVE-S1-R2 §8 (S0-S5, S16-S18), §12 and S1-R2-R1 A8.
 * The document identity and the dirty flag change only at the commit point,
 * after fsave_save_as returned FSAVE_OK (verified and cleaned up). */
#include <stddef.h>
#include "save.h"
#include "docid.h"
#include "fsave.h"
#include "prompt.h"
#include "terminal.h"
#include "perf.h"

#define BLOCKED_TEXT "WRITES BLOCKED AFTER A CARD ERROR; CHECK THE CARD ON A PC"
#define MIXED_TEXT "Mixed line endings will be saved as LF only. Continue? (y/n) "

static struct fsave_report report;
static struct fsave_replace_report rreport;     /* Stage 3D */
static char doc_path[FIO_PATH_MAX + 1U];
static char progress_text[EDITOR_MESSAGE_MAX + 1U];

static int message(struct editor *e, const char *text) {
    prompt_line_reset();
    prompt_line_add(text);
    prompt_show(e);
    return 0;
}

static unsigned int length_of(const char *s) {
    unsigned int n = 0;
    while (s[n]) ++n;
    return n;
}

/* "<pre><t><post>" with the path tail fitted into the remaining room. */
static void with_tail(const char *pre, const char *p, const char *post) {
    prompt_line_reset();
    prompt_line_add(pre);
    prompt_line_tail(p, EDITOR_MESSAGE_MAX - length_of(pre) - length_of(post));
    prompt_line_add(post);
}

static void with_code(const char *pre, int code, const char *post) {
    prompt_line_reset();
    prompt_line_add(pre);
    prompt_line_decimal((uint32_t)code);
    prompt_line_add(post);
}

/* Row-25-only progress (S1-R2 §12.4): never a full frame during storage. */
static void progress(void *context, int verifying, uint32_t done, uint32_t total) {
    struct editor *e = context;
    unsigned int n = 0;
    const char *s;
    char digits[8];
    uint32_t parts[2], k;
    parts[0] = (done + 1023U) / 1024U;
    parts[1] = (total + 1023U) / 1024U;
    for (s = verifying ? "VERIFYING " : "WRITING "; *s; ++s) progress_text[n++] = *s;
    for (k = 0; k < 2; ++k) {
        unsigned int c = 0;
        uint32_t v = parts[k];
        do { digits[c++] = (char)('0' + v % 10U); v /= 10U; } while (v);
        while (c) progress_text[n++] = digits[--c];
        if (k == 0) progress_text[n++] = '/';
    }
    for (s = " KB - DO NOT REMOVE THE CARD"; *s; ++s) progress_text[n++] = *s;
    progress_text[n] = '\0';
    (void)editor_render_status_row(e, progress_text);   /* a TX failure surfaces at the next service */
}

static const char *verify_word(uint8_t v) {
    switch (v) {
    case V_MOUNT: return "MOUNT";
    case V_LOOKUP: return "LOOKUP";
    case V_ID: return "ID";
    case V_SIZE: return "SIZE";
    case V_OPEN: return "OPEN";
    case V_READ: return "READ";
    case V_EOF_EARLY: case V_EOF: return "EOF";
    case V_CLOSE: case V_SHUTDOWN: return "CLOSE";
    default: return "INTERNAL";
    }
}

/* Row-25 result text (S1-R2 §12.5 with S1-R2-R1 and RV-S1R2-R1-03). */
static void result_message(const struct fsave_report *r, const char *path, enum doc_eol eol) {
    switch (r->status) {
    case FSAVE_OK:
        prompt_line_reset();
        prompt_line_add("SAVED AND VERIFIED ");
        prompt_line_decimal(r->verified);
        prompt_line_add(" B ");
        prompt_line_add(docid_eol_text(eol));
        prompt_line_add(" CRC=");
        prompt_line_hex(r->crc32, 8U);
        return;
    case FSAVE_FAILED_CLEAN_PARTIAL:
        prompt_line_reset();
        prompt_line_add("SAVE FAILED: DISK FULL; PARTIAL FILE KEPT, ");
        prompt_line_decimal(r->published_len);
        prompt_line_add(" B VERIFIED");
        return;
    case FSAVE_FAILED_GATE:
        prompt_line_reset();
        if (r->gate_cause == GC_FENCE || r->gate_cause == GC_BOUNDS)
            prompt_line_add("SAVE FAILED: WRITE OUTSIDE VOLUME REFUSED; WRITES BLOCKED");
        else if (r->gate_cause == GC_INTERNAL)
            prompt_line_add("SAVE FAILED: INTERNAL CHECK; WRITES BLOCKED");
        else {
            prompt_line_add("SAVE FAILED: ");
            prompt_line_add(r->gate_cause == GC_FW ? "WRITE ERROR" :
                            r->gate_cause == GC_L3_READ ? "READ-BACK ERROR" : "READ-BACK MISMATCH");
            prompt_line_add(" AT LBA ");
            prompt_line_decimal(r->fail_lba);
            prompt_line_add("; WRITES BLOCKED");
        }
        return;
    case FSAVE_FAILED_VERIFY:
        prompt_line_reset();
        if (r->v_fail == V_MEDIA) prompt_line_add("SAVE FAILED: MEDIA CHECK ERROR; WRITES BLOCKED");
        else if (r->v_fail == V_DATA) {
            prompt_line_add("SAVE FAILED: VERIFY MISMATCH AT BYTE ");
            prompt_line_decimal(r->verify_offset);
            prompt_line_add("; WRITES BLOCKED");
        } else {
            prompt_line_add("SAVE FAILED: VERIFY ");
            prompt_line_add(verify_word(r->v_fail));
            prompt_line_add(" ERROR; WRITES BLOCKED");
        }
        return;
    case FSAVE_FAILED_CLEANUP: {
        /* R1 (RV-I1I4-03): no write callback ran, but releasing the card
         * failed; no claim about the medium, no "NOTHING WRITTEN" */
        int code = r->pre_shut_err != FL_OK ? r->pre_shut_err :
                   r->ro_shut_err != FL_OK ? r->ro_shut_err : r->shut_err;
        with_code("NOT SAVED: CARD RELEASE FAILED (ERR ", code, "); WRITES BLOCKED");
        return;
    }
    case FSAVE_FAILED_UNCERTAIN:
        if (r->primary == FL_ERR_NO_SPACE || r->close_err == FL_ERR_NO_SPACE) {
            prompt_line_reset();
            prompt_line_add("SAVE FAILED: DISK FULL; CARD STATE UNKNOWN; WRITES BLOCKED");
        } else if (r->v_fail == V_MEDIA) {
            prompt_line_reset();
            prompt_line_add("SAVE FAILED: MEDIA CHECK ERROR; WRITES BLOCKED");
        } else {
            const char *w = r->stage == FS_CREATE ? "CREATE" : r->stage == FS_WRITE ? "WRITE" :
                            r->stage == FS_CLOSE ? "CLOSE" : "DETACH";
            int code = r->stage == FS_CLOSE ? r->close_err :
                       r->stage == FS_RW_SHUTDOWN ? r->shut_err : r->primary;
            /* R1 (RV-I1I4-05): a full-count write with only a non-OK
             * rollback state reports the rollback code */
            if (code == FL_OK && r->stage == FS_WRITE) code = r->primary_rb;
            prompt_line_reset();
            prompt_line_add("SAVE FAILED: ");
            prompt_line_add(w);
            prompt_line_add(" ERR ");
            prompt_line_decimal((uint32_t)code);
            prompt_line_add("; WRITES BLOCKED");
        }
        return;
    default:
        break;
    }
    /* REFUSED: "NOTHING WRITTEN" only because no write callback ran */
    switch (r->reason) {
    case FR_BLOCKED: prompt_line_reset(); prompt_line_add(BLOCKED_TEXT); return;
    case FR_BADPATH: prompt_line_reset(); prompt_line_add("NOT SAVED: INVALID PATH; NOTHING WRITTEN"); return;
    case FR_BADNAME: prompt_line_reset(); prompt_line_add("NOT SAVED: INVALID FILE NAME; NOTHING WRITTEN"); return;
    case FR_TOOLONG: prompt_line_reset(); prompt_line_add("NOT SAVED: PATH TOO LONG (MAX 255); NOTHING WRITTEN"); return;
    case FR_NAMEUNSUP: with_code("NOT SAVED: NAME NOT SUPPORTED (ERR ", FL_ERR_NAME, "); NOTHING WRITTEN"); return;
    case FR_RESERVED: prompt_line_reset(); prompt_line_add("NOT SAVED: RESERVED DEVICE NAME; NOTHING WRITTEN"); return;
    case FR_NOSD: prompt_line_reset(); prompt_line_add("NOT SAVED: NO SD SUPPORT; NOTHING WRITTEN"); return;
    case FR_SDINIT: prompt_line_reset(); prompt_line_add("NOT SAVED: SD INIT FAILED; NOTHING WRITTEN"); return;
    case FR_MOUNT: prompt_line_reset(); prompt_line_add("NOT SAVED: FAT MOUNT FAILED; NOTHING WRITTEN"); return;
    case FR_GEOM:
        prompt_line_reset();
        prompt_line_add("NOT SAVED: CARD LAYOUT NOT WRITABLE (G");
        if (r->geom_code < 10) prompt_line_add("0");
        prompt_line_decimal(r->geom_code);
        prompt_line_add("); NOTHING WRITTEN");
        return;
    case FR_CHANGED: prompt_line_reset(); prompt_line_add("NOT SAVED: MEDIA CHECK FAILED; NOTHING WRITTEN"); return;
    case FR_EXISTS: with_tail("NOT SAVED: ", path, " EXISTS (NO OVERWRITE); NOTHING WRITTEN"); return;
    case FR_ISDIR: with_tail("NOT SAVED: ", path, " IS A DIRECTORY; NOTHING WRITTEN"); return;
    case FR_NOPARENT: prompt_line_reset(); prompt_line_add("NOT SAVED: NO SUCH DIRECTORY; NOTHING WRITTEN"); return;
    case FR_NOTDIR: prompt_line_reset(); prompt_line_add("NOT SAVED: A PATH PART IS A FILE; NOTHING WRITTEN"); return;
    case FR_AMBIG: prompt_line_reset(); prompt_line_add("NOT SAVED: AMBIGUOUS NAME ON CARD; NOTHING WRITTEN"); return;
    case FR_PROBE: with_code("NOT SAVED: CARD READ ERROR (ERR ", r->primary ? r->primary : FL_ERR_READ, "); NOTHING WRITTEN"); return;
    case FR_DIRFULL: prompt_line_reset(); prompt_line_add("NOT SAVED: DIRECTORY FULL; NOTHING WRITTEN"); return;
    case FR_NOSPACE: prompt_line_reset(); prompt_line_add("NOT SAVED: DISK FULL; NOTHING WRITTEN"); return;
    default: with_code("NOT SAVED: INTERNAL ERROR (ERR ", r->primary, "); NOTHING WRITTEN"); return;
    }
}

/* S1-S18: the Save As flow (S1-R2 §8.2) */
int save_as_command(struct editor *e) {
    const char *path;
    enum doc_eol eol;
    enum fsave_reason pre;
    enum fsave_status status;
    int decision;

#ifdef KILO_PERF
    if (fsave_writes_blocked()) {
        perf_op_noio(PO_SAVE_REFUSED, docid_get()->name, 0, -1);
        return message(e, BLOCKED_TEXT);
    }
#else
    if (fsave_writes_blocked()) return message(e, BLOCKED_TEXT);                 /* S1 */
#endif
    decision = prompt_path(e, "Save as: ",
                           docid_get()->name[0] ? docid_get()->name : "/");     /* S2 */
    if (decision < 0) return -1;
    if (decision == PR_QUIT) return 1;
    if (decision == PR_OVERRUN) return message(e, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
    if (decision == PR_CANCEL) return message(e, "SAVE CANCELLED");
    path = prompt_path_text();
    pre = fsave_check_path(path);                                               /* S3 */
    if (pre != FR_NONE) {
        struct fsave_report r0;
#ifdef KILO_PERF
        perf_op_noio(PO_SAVE_REFUSED, path, 0, (int)pre);
#endif
        r0.status = FSAVE_REFUSED;
        r0.reason = pre;
        r0.primary = 0;
        result_message(&r0, path, DOC_EOL_LF);
        prompt_show(e);
        return 0;
    }
    eol = docid_get()->eol;                                                     /* S4 */
    if (eol == DOC_EOL_MIXED) {
        decision = prompt_confirm(e, MIXED_TEXT);
        if (decision < 0) return -1;
        if (decision == PR_QUIT) return 1;
        if (decision == PR_OVERRUN) return message(e, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
        if (decision == PR_CANCEL) return message(e, "SAVE CANCELLED");
        eol = DOC_EOL_LF;
    }
    eol = docid_save_format(eol);
    with_tail("SAVING ", path, " - DO NOT REMOVE THE CARD");                    /* S5 */
    prompt_show(e);
    if (editor_render(e) < 0) return -1;
    if (terminal_overrun_pending()) {
        terminal_overrun_ack();
        return message(e, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
    }
#ifdef KILO_PERF
    perf_op_begin(perf_unnamed() ? PO_SAVE_UNNAMED : PO_SAVE_AS, path, docser_length(e, eol));
#endif
    status = fsave_save_as(e, path, eol, terminal_service_discard, NULL,
                           progress, e, &report);                               /* S6-S15 */
#ifdef KILO_PERF
    perf_op_end((int)status, (int)report.reason, 0);
#endif
    if (status == FSAVE_OK) {                                                   /* C */
        struct doc_disk disk;
        fsave_disk_identity(&report, &disk);    /* Stage 3C: verified baseline */
        docid_commit_save(e, path, eol, &disk);
    }
    docid_set_writes_blocked(fsave_writes_blocked());
    fio_unmount();                                                              /* no cached mount */
    if (report.service_failed) return -1;     /* A8.3: fatal exit; text per the committed state */
    if (terminal_discard_input() < 0) return -1;                                /* S16 */
    /* storage-phase input is discarded by design: an overrun observed now
     * loses nothing more and never changes the outcome (A8.2) */
    if (terminal_overrun_pending()) terminal_overrun_ack();
    result_message(&report, path, eol);
    prompt_show(e);
    return 0;
}

/* Stage 3D: row-25 text of a replacement (at most 79 characters). */
static void replace_message(const struct fsave_replace_report *r, enum doc_eol eol) {
    prompt_line_reset();
    switch (r->status) {
    case FREP_OK:
        prompt_line_add("SAVED AND VERIFIED ");
        prompt_line_decimal(r->final.size);
        prompt_line_add(" B ");
        prompt_line_add(docid_eol_text(eol));
        prompt_line_add(" CRC=");
        prompt_line_hex(r->final.crc32, 8U);
        return;
    case FREP_OK_CLEANUP:
        prompt_line_add("SAVED AND VERIFIED; CLEANUP FAILED; WRITES BLOCKED; CHECK CARD ON PC");
        return;
    case FREP_TMP_FAILED:
        if (r->tmp.status == FSAVE_REFUSED) break;       /* nothing written: refusal text */
        if (r->tmp.status == FSAVE_FAILED_CLEAN_PARTIAL) {
            prompt_line_add("NOT SAVED: DISK FULL; ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT");
            return;
        }
        prompt_line_add("NOT SAVED: KILOSAVE.TMP WRITE FAILED; WRITES BLOCKED; CHECK ON A PC");
        return;
    case FREP_NOT_EXCHANGED:
        /* no exchange write reached the firmware; ownership of KILOSAVE.TMP is
         * not re-established here, so no deletion advice (Stage 3E review) */
        prompt_line_add(fsave_writes_blocked() ?
                        "NOT SAVED: ORIGINAL NOT REPLACED; WRITES BLOCKED; CHECK ON A PC" :
                        "NOT SAVED: ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT; CHECK ON A PC");
        return;
    case FREP_INCOMPLETE:
        prompt_line_add("SAVE INCOMPLETE: CARD INCONSISTENT; WRITES BLOCKED; CHECK ON A PC");
        return;
    case FREP_UNCERTAIN_W1:
    case FREP_UNCERTAIN_W2:
        prompt_line_add(r->status == FREP_UNCERTAIN_W1 ? "SAVE UNCERTAIN (STEP 1)" : "SAVE UNCERTAIN (STEP 2)");
        prompt_line_add("; WRITES BLOCKED; CHECK THE CARD ON A PC");
        return;
    case FREP_VERIFY_FAILED:
        prompt_line_add("SAVE NOT VERIFIED; WRITES BLOCKED; DELETE NOTHING; CHECK CARD ON PC");
        return;
    case FREP_FINAL_UNCERTAIN:
        prompt_line_add("SAVE STATE UNCERTAIN AFTER CLEANUP; WRITES BLOCKED; CHECK ON A PC");
        return;
    default:
        break;
    }
    /* refusals: nothing was written */
    switch (r->reason) {
    case FR_NOBASE: prompt_line_add("NOT SAVED: NO VERIFIED FILE IDENTITY; USE Ctrl-W"); return;
    case FR_LEGACY: prompt_line_add("NOT SAVED: NAME MATCHED ONLY LOOSELY; USE Ctrl-W"); return;
    case FR_TMPNAME: prompt_line_add("NOT SAVED: KILOSAVE.TMP IS A RESERVED NAME; USE Ctrl-W"); return;
    case FR_TMPPATH: prompt_line_add("NOT SAVED: PATH TOO LONG FOR KILOSAVE.TMP; USE Ctrl-W"); return;
    case FR_MISSING: prompt_line_add("NOT SAVED: FILE NO LONGER ON CARD; USE Ctrl-W"); return;
    case FR_FILECHANGED: prompt_line_add("NOT SAVED: FILE CHANGED ON CARD; USE Ctrl-W"); return;
    case FR_ATTR: prompt_line_add("NOT SAVED: FILE IS READ-ONLY, HIDDEN OR SYSTEM; USE Ctrl-W"); return;
    case FR_TMPEXISTS: prompt_line_add("NOT SAVED: KILOSAVE.TMP EXISTS IN THAT FOLDER"); return;
    case FR_NOSPACE: prompt_line_add("NOT SAVED: NOT ENOUGH FREE SPACE; NOTHING WRITTEN"); return;
    default: {
        /* the shared Save As refusal texts (no write callback ran) */
        struct fsave_report t = r->status == FREP_TMP_FAILED ? r->tmp : r->pre;
        t.status = FSAVE_REFUSED;
        if (r->status != FREP_TMP_FAILED) t.reason = r->reason;
        result_message(&t, doc_path, eol);
        return;
    }
    }
}

/* Stage 3D: Ctrl-S on a named, modified document: verified replacement. */
static int replace_command(struct editor *e) {
    enum doc_eol eol;
    enum fsave_rstatus status;
    unsigned int i;
    int decision;

    for (i = 0; docid_get()->name[i]; ++i) doc_path[i] = docid_get()->name[i];
    doc_path[i] = '\0';
    eol = docid_get()->eol;
    if (eol == DOC_EOL_MIXED) {
        decision = prompt_confirm(e, MIXED_TEXT);
        if (decision < 0) return -1;
        if (decision == PR_QUIT) return 1;
        if (decision == PR_OVERRUN) return message(e, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
        if (decision == PR_CANCEL) return message(e, "SAVE CANCELLED");
        eol = DOC_EOL_LF;
    }
    eol = docid_save_format(eol);
    with_tail("SAVING ", doc_path, " - DO NOT REMOVE THE CARD");
    prompt_show(e);
    if (editor_render(e) < 0) return -1;
    if (terminal_overrun_pending()) {
        terminal_overrun_ack();
        return message(e, "SAVE CANCELLED: INPUT OVERRUN, KEYS LOST");
    }
#ifdef KILO_PERF
    perf_op_begin(PO_REPLACE, doc_path, docser_length(e, eol));
#endif
    status = fsave_replace(e, doc_path, eol, &docid_get()->disk, terminal_service_discard, NULL,
                           progress, e, &rreport);
#ifdef KILO_PERF
    perf_op_end((int)status, (int)rreport.reason, 0);
#endif
    if (status == FREP_OK || status == FREP_OK_CLEANUP)
        docid_commit_save(e, doc_path, eol, &rreport.final);           /* verified final file */
    docid_set_writes_blocked(fsave_writes_blocked());
    fio_unmount();
    if (rreport.service_failed) return -1;
    if (terminal_discard_input() < 0) return -1;
    if (terminal_overrun_pending()) terminal_overrun_ack();
    replace_message(&rreport, eol);
    prompt_show(e);
    return 0;
}

#ifdef KILO_FSAVE_TEST_HOOKS
const struct fsave_replace_report *save_test_replace_report(void) { return &rreport; }
#endif

#ifdef KILO_PERF
/* Stage 6A.1-B: the same decisions, with the outcomes that never reach the
 * card recorded as operations without I/O. */
int save_command(struct editor *e) {
    if (fsave_writes_blocked()) {
        perf_op_noio(PO_SAVE_REFUSED, docid_get()->name, 0, -1);
        return message(e, BLOCKED_TEXT);
    }
    if (!docid_get()->name[0]) {
        int r;
        perf_set_unnamed(1);
        r = save_as_command(e);
        perf_set_unnamed(0);
        return r;
    }
    if (!e->dirty) {
        perf_op_noio(PO_SAVE_CLEAN, docid_get()->name, 0, 0);
        return message(e, "NO CHANGES TO SAVE");
    }
    return replace_command(e);
}
#else
int save_command(struct editor *e) {
    if (fsave_writes_blocked()) return message(e, BLOCKED_TEXT);
    if (!docid_get()->name[0]) return save_as_command(e);
    if (!e->dirty) return message(e, "NO CHANGES TO SAVE");
    return replace_command(e);
}
#endif
