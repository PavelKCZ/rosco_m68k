/* Kilo68k Find/Replace commands (Stage 5C EDIT-FIND/REPLACE), BSD-2-Clause;
 * see LICENSE. */
#ifndef KILO68K_FINDCMD_H
#define KILO68K_FINDCMD_H

#include <stdint.h>
#include "editor.h"

/* Free-running tick counter for the operation input mode (Esc detection):
 * _TIMER_100HZ on the target (kclock.c), a stand-in in the host tests. */
uint32_t kilo_clock(void);

/* 1 for KEY_FIND, KEY_FIND_NEXT, KEY_FIND_PREV and KEY_REPLACE. */
int findcmd_key(int key);
/* Run the command. 0 done (row-25 message set, redraw needed), 1 Ctrl-Q in
 * a prompt (the caller applies the quit policy), -1 fatal (transport error
 * or an invariant violation; the editor must exit, never continue).
 *
 * Find (Ctrl-F) prompts for the text (Tab toggles match case), searches
 * forwards from the cursor with wraparound, moves the cursor to the match and
 * highlights it. Next/Previous repeat the last search. Replace (Ctrl-E)
 * prompts for the text and the replacement and asks y/n/a/Esc per match from
 * the cursor to the end, or inside an active selection. Every path that ends
 * without an edit restores the selection, cursor and view of the start. */
int findcmd_run(struct editor *e, int key);
/* Forget the retained strings and options (tests). */
void findcmd_reset(void);

#endif
