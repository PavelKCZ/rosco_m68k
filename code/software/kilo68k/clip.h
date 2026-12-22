/* Kilo68k internal clipboard (Stage 4 EDIT-BLOCK), BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_CLIP_H
#define KILO68K_CLIP_H

#include <stdint.h>
#include "editor.h"

/* A static RAM clipboard of EDITOR_CAPACITY bytes for the current session
 * only: no SD card, no persistence across restarts, independent of the
 * document identity. It survives Open (editor_load) because it is not part
 * of struct editor. Its text always comes from the document, so it holds
 * only 0x20..0x7E and '\n'.
 *
 * Results of the commands below. CLIP_ERROR (-1) is an invalid editor
 * state or an RX service failure (fatal, as for editor_key). Every other
 * result leaves the clipboard either fully updated (CLIP_OK) or unchanged. */
enum clip_result {
    CLIP_ERROR = -1,
    CLIP_OK = 0,
    /* Copy/Cut: no selection, or an empty one (the selection, document and
     * clipboard stay unchanged). */
    CLIP_NOTHING_SELECTED,
    /* Paste: the clipboard is empty (nothing changes). */
    CLIP_EMPTY,
    /* Paste: the clipboard does not fit in the free document capacity.
     * Only the editor diagnostic changes (DOCUMENT FULL). */
    CLIP_DOCUMENT_FULL
};

/* Copy the selection into the clipboard, then cancel the selection (D5).
 * The document, cursor, view and dirty flag are not changed. */
enum clip_result clip_copy(struct editor *e);
/* Copy the whole selection into the clipboard, then delete it; the cursor
 * moves to the start of the range and dirty is set. */
enum clip_result clip_cut(struct editor *e);
/* Insert the whole clipboard at the cursor (D3: an active selection is
 * cancelled, never replaced). All or nothing: a refusal keeps the
 * document, cursor, view, selection, dirty flag and clipboard. */
enum clip_result clip_paste(struct editor *e);

/* Clipboard metadata: length, number of '\n' and the offset of the last
 * '\n' (meaningful only when the count is non-zero). */
uint32_t clip_length(void);
uint32_t clip_lf_count(void);
uint32_t clip_last_lf(void);
/* Read-only view of the clipboard text (clip_length() bytes). */
const char *clip_data(void);

#endif
