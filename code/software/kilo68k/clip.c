/* Kilo68k internal clipboard (Stage 4 EDIT-BLOCK), BSD-2-Clause; see LICENSE. */
#include "clip.h"

/* Full document capacity (D11): any selection can be copied, so Copy and
 * Cut never fail for size reasons. A single buffer suffices: every
 * recoverable refusal is decided before the first byte is written, and the
 * only failure during the copy is a latched (fatal) transport error. */
static char clip_text[EDITOR_CAPACITY];
static uint32_t clip_len, clip_lf, clip_lf_last;

uint32_t clip_length(void) { return clip_len; }
uint32_t clip_lf_count(void) { return clip_lf; }
uint32_t clip_last_lf(void) { return clip_lf_last; }
const char *clip_data(void) { return clip_text; }

/* Copy the active, non-empty selection; the selection stays active. */
static enum clip_result take(struct editor *e) {
    uint32_t start, count;
    if (editor_check_state(e) < 0) return CLIP_ERROR;
    if (!editor_selection(e, &start, &count) || !count) return CLIP_NOTHING_SELECTED;
    if (count > sizeof(clip_text)) return CLIP_ERROR;   /* cannot happen */
    if (editor_copy_range(e, start, count, clip_text) < 0) {
        /* Fatal for the caller; never leave stale metadata over new bytes. */
        clip_len = clip_lf = clip_lf_last = 0;
        return CLIP_ERROR;
    }
    clip_len = count;
    clip_lf = editor_selection_lf_count(e);
    clip_lf_last = editor_selection_last_lf(e);
    return CLIP_OK;
}

enum clip_result clip_copy(struct editor *e) {
    enum clip_result r = take(e);
    if (r != CLIP_OK) return r;
    return editor_select_cancel(e) < 0 ? CLIP_ERROR : CLIP_OK;
}

enum clip_result clip_cut(struct editor *e) {
    enum clip_result r = take(e);
    if (r != CLIP_OK) return r;
    return editor_delete_selection(e) < 0 ? CLIP_ERROR : CLIP_OK;
}

enum clip_result clip_paste(struct editor *e) {
    int r;
    if (editor_check_state(e) < 0) return CLIP_ERROR;
    if (!clip_len) return CLIP_EMPTY;
    r = editor_insert_block(e, clip_text, clip_len);
    if (r == EDITOR_INSERT_FULL) return CLIP_DOCUMENT_FULL;
    return r < 0 ? CLIP_ERROR : CLIP_OK;
}
