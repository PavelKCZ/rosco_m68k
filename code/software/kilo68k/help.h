/* Kilo68k built-in keyboard help (Stage 2 UI-HELP). BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_HELP_H
#define KILO68K_HELP_H

#include "editor.h"   /* EDITOR_MESSAGE_MAX */

#define HELP_ROWS 25U
/* Help text rows: at most EDITOR_MESSAGE_MAX (79) printable characters each,
 * so column 80 of row 25 is never written and the terminal never scrolls. */
extern const char *const help_text[HELP_ROWS];
/* Exact upper bound of the help frame (see help.c). */
#define HELP_FRAME_BOUND 2265U

/* Modal help screen (F1 or Ctrl-G). Discards queued input (hold until an
 * idle gap), draws the help, waits for Esc (everything else, F1, Ctrl-G and
 * Ctrl-Q included, is ignored; an input overrun is acknowledged and ignored),
 * discards queued input again and returns. The document and the editor
 * state are not touched; the caller redraws the editor. 0 success, -1 fatal
 * terminal error. */
int help_command(void);

#endif
