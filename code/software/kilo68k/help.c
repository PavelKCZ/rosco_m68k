/* Kilo68k built-in keyboard help (Stage 2 UI-HELP). BSD-2-Clause; see LICENSE. */
#include "help.h"
#include "prompt.h"
#include "terminal.h"

/* 25 rows of at most 79 characters (checked by the host tests). Only
 * implemented commands are listed. */
const char *const help_text[HELP_ROWS] = {
    "Kilo68k - keyboard help",
    "FILES",
    "  Ctrl-O     Open a text file from the SD card (replaces the document)",
    "  Ctrl-W     Save As: write a NEW file (existing files are refused)",
    "  Ctrl-S     Save: replace the named file after verifying it (KILOSAVE.TMP)",
    "             Unnamed document: Save As. Not power-loss safe.",
    "  Ctrl-Q     Quit (asks before discarding unsaved changes)",
    "EDITING AND NAVIGATION",
    "  Arrows     Move the cursor             Home / End   Start / end of line",
    "  PgUp/PgDn  One screen up / down        Enter        Split the line",
    "  Backspace  Delete left (joins lines)   Delete       Delete right (joins)",
    "  Typing     Insert ASCII 32-126         PC paste     Inserted like typing",
    "BLOCK (internal clipboard in RAM; kept until exit, also across Open)",
    "  Ctrl-B     Start selection, move the cursor to extend   Ctrl-A  Select all",
    "  Ctrl-C     Copy    Ctrl-X  Cut    Ctrl-V  Paste the internal clipboard",
    "  Delete or Backspace  Delete the selection    Esc  Cancel the selection",
    "FIND AND REPLACE (ASCII; Tab in the Find/Replace prompt: match case)",
    "  Ctrl-F Find   Ctrl-N or F3 Next   Ctrl-P Previous   Esc stops a search",
    "  Ctrl-E Replace from the cursor, or in the selected block: y/n/a(ll)/Esc",
    "PROMPTS  Left/Right/Home/End  Backspace/Delete  Ctrl-U clear  Enter  Esc",
    "HELP",
    "  F1 or Ctrl-G   Show this help          Esc          Return to the editor",
    "",
    "Text: printable ASCII and line breaks, up to 131072 bytes. No undo.",
    "Press Esc to return to the editor."
};

static char frame[HELP_FRAME_BOUND + 1U];
static unsigned int frame_length;

static void add(const char *s) {
    while (*s && frame_length <= HELP_FRAME_BOUND) frame[frame_length++] = *s++;
}

static void number(unsigned int n) {
    if (n >= 10U) {
        char d[2] = { (char)('0' + n / 10U), '\0' };
        add(d);
    }
    {
        char d[2] = { (char)('0' + n % 10U), '\0' };
        add(d);
    }
}

static void cup(unsigned int row, unsigned int column) {
    add("\033[");
    number(row);
    add(";");
    number(column);
    add("H");
}

/* 10 + 25 rows x (CUP <= 7 + EL 4 + text <= 79) + CUP 8 + 6 = 2265 bytes at
 * most; one write, like an editor frame. */
static int render(void) {
    unsigned int row, n = 0;
    frame_length = 0;
    add("\033[0m\033[?25l");
    for (row = 1; row <= HELP_ROWS; ++row) {
        const char *t = help_text[row - 1U];
        for (n = 0; t[n]; ++n)
            if (n >= EDITOR_MESSAGE_MAX || t[n] < 32 || t[n] > 126) return -1;
        cup(row, 1);
        add("\033[2K");
        add(t);
    }
    cup(HELP_ROWS, n + 1U);         /* after the last row's text */
    add("\033[?25h");
    if (frame_length > HELP_FRAME_BOUND) return -1;    /* never truncated */
    return terminal_write(frame, frame_length);
}

int help_command(void) {
    /* Input boundary: queued keys (F1 autorepeat, typed-ahead text) are
     * dropped and nothing is accepted before an idle gap. */
    if (terminal_discard_input() < 0 || render() < 0) return -1;
    if (prompt_wait_dismiss() < 0) return -1;
    /* The same boundary on the way back: keys still arriving (Esc
     * autorepeat, keys typed during help) never reach the document. */
    return terminal_discard_input();
}
