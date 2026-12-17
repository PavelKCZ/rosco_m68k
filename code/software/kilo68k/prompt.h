/* Kilo68k shared row-25 prompts (FIO-SAVE I3; moved from open.c O2).
 * BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_PROMPT_H
#define KILO68K_PROMPT_H

#include <stdint.h>
#include "editor.h"

/* Prompt decisions; -1 is a fatal terminal error. */
enum prompt_decision { PR_NONE = 0, PR_ACCEPT, PR_CANCEL, PR_QUIT, PR_OVERRUN };

/* Bounded row-25 line builder (at most EDITOR_MESSAGE_MAX characters). */
void prompt_line_reset(void);
void prompt_line_add(const char *s);
void prompt_line_decimal(uint32_t n);
void prompt_line_hex(uint32_t n, unsigned int width);
/* Path tail that fits room characters: the whole path, or "..." + its tail. */
void prompt_line_tail(const char *path, unsigned int room);
unsigned int prompt_line_length(void);
const char *prompt_line(void);
/* Show the built line as the row-25 message (document cursor). */
void prompt_show(struct editor *e);

/* Path prompt "<label><path>" prefilled with prefill; the result is in
 * prompt_path_text() on PR_ACCEPT. Keys (Stage 1, lineedit.h): printable
 * insert at the cursor, Left, Right, Home, End, Backspace, Delete, Ctrl-U
 * (clear), Enter (accept), Esc (cancel), Ctrl-Q (PR_QUIT). Long paths
 * scroll horizontally; after the first frame only row 25 is redrawn. */
int prompt_path(struct editor *e, const char *label, const char *prefill);
const char *prompt_path_text(void);
/* y/n confirmation: y/Y accept; n/N/Esc cancel; Ctrl-Q PR_QUIT. */
int prompt_confirm(struct editor *e, const char *question);
/* Quit policy (S1-R2 §12.3): 1 exit, 0 stay, -1 fatal. A clean document
 * exits at once. A dirty one asks once after an input boundary (HOLD): only
 * an explicit y/Y exits; n/N/Esc cancel; Ctrl-Q is ignored inside. */
int prompt_quit_check(struct editor *e);
/* Stage 2: block until Esc; every other key (F1, Ctrl-G and Ctrl-Q
 * included) is ignored and an input overrun is acknowledged. 0, or -1 fatal. */
int prompt_wait_dismiss(void);
/* 1 after a confirmed discard (for the exit text). */
int prompt_discard_confirmed(void);
void prompt_reset(void);

#endif
