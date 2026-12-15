/* Kilo68k Save and Save As commands (FIO-SAVE I3). BSD-2-Clause; see LICENSE. */
#ifndef KILO68K_SAVE_H
#define KILO68K_SAVE_H

#include "editor.h"

/* Ctrl-S: unnamed -> Save As; named and clean -> NO CHANGES TO SAVE; named
 * and dirty -> overwrite is not supported (no existing file is modified).
 * Ctrl-W: Save As to a new file. Both: 0 continue, 1 quit requested (Ctrl-Q
 * in a prompt; main runs the quit check), -1 fatal terminal error (the exit
 * text reflects whether a verified save was committed). A row-25 result
 * message is left; the caller redraws. */
int save_command(struct editor *e);
int save_as_command(struct editor *e);

#endif
