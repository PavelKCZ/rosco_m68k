/* Kilo68k shared row-25 prompts (FIO-SAVE I3; moved from open.c O2).
 * BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_PROMPT_H
#define KILO68K_PROMPT_H

#include <stdint.h>
#include "editor.h"

/* Prompt decisions; -1 is a fatal terminal error. */
enum prompt_decision { PR_NONE = 0, PR_ACCEPT, PR_CANCEL, PR_QUIT, PR_OVERRUN,
                       /* Stage 5C: prompt_choice only */
                       PR_NO, PR_ALL };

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
/* Stage 5C: prompt_confirm after an input boundary (terminal_discard_input:
 * queued bytes dropped, nothing accepted before an idle gap), so a
 * typed-ahead y can never confirm. */
int prompt_confirm_fresh(struct editor *e, const char *question);
/* Stage 5C: text prompt "<label><text>" over buffer (capacity + 1 bytes),
 * prefilled, with the path-prompt keys (lineedit). With flag != NULL the
 * label is labels[*flag != 0] and Tab flips *flag and the label (the
 * horizontal view adapts); otherwise labels[0] and Tab is ignored. The text
 * is in buffer on PR_ACCEPT. */
int prompt_text(struct editor *e, const char *const labels[2], char *buffer,
                unsigned int capacity, const char *prefill, int *flag);
/* Stage 5C: Replace dialog after an input boundary as prompt_confirm_fresh:
 * y/Y PR_ACCEPT, n/N PR_NO, a/A PR_ALL, Esc PR_CANCEL, Ctrl-Q PR_QUIT,
 * PR_OVERRUN; -1 fatal. */
int prompt_choice(struct editor *e, const char *question);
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
