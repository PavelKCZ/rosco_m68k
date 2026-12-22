/* Kilo68k block commands (Stage 4 EDIT-BLOCK), BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_BLOCK_H
#define KILO68K_BLOCK_H

#include "editor.h"

/* 1 for the Stage 4 command keys handled by block_command: KEY_ESCAPE,
 * KEY_SELECT_ALL, KEY_MARK, KEY_COPY, KEY_CUT, KEY_PASTE. */
int block_key(int key);
/* Execute one block command on the editor; results appear as row-25
 * messages (editor_set_message):
 *   COPIED <n> B, CUT <n> B, PASTED <n> B, NOTHING SELECTED,
 *   CLIPBOARD EMPTY, PASTE REFUSED: DOCUMENT FULL.
 * Ctrl-B while a selection is active and Esc without one do nothing.
 * 1 display changed, 0 nothing changed, -1 fatal (invalid editor state or
 * RX failure, as for editor_key). */
int block_command(struct editor *e, int key);

#endif
