/* Kilo68k read-only Open command (M3 Open, stage O2). BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_OPEN_H
#define KILO68K_OPEN_H

#include "editor.h"

/* Run the interactive Open command (Ctrl-O): optional "discard changes"
 * confirmation, the path prompt on row 25, the blocking read through
 * fio_open_document and the input discard boundary. Leaves a result message
 * on row 25; the caller redraws.
 * Returns 0 to continue editing, 1 if the user requested exit (Ctrl-Q in a
 * prompt) and -1 on a fatal terminal error (after a successful replacement
 * the document has already changed). */
int open_command(struct editor *e);

/* Last successfully opened path, or "" if none. */
const char *open_current_name(void);
/* Forget the last path (a new editor session; used by host tests). */
void open_reset(void);

#endif
