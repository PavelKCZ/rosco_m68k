/* Kilo68k block commands (Stage 4 EDIT-BLOCK), BSD-2-Clause; see LICENSE. */
#include <stddef.h>
#include "block.h"
#include "clip.h"
#include "terminal.h"

/* Row-25 result text; owned here, valid until the next block command. */
static char text[EDITOR_MESSAGE_MAX + 1U];

/* "<word> <n> B" without division (the MC68010 has no 32-bit divide). */
static void counted(const char *word, uint32_t n) {
    static const uint32_t powers[7] = { 1000000UL, 100000UL, 10000UL, 1000UL, 100UL, 10UL, 1UL };
    unsigned int at = 0, i, started = 0;
    while (*word) text[at++] = *word++;
    text[at++] = ' ';
    if (n > 9999999UL) n = 9999999UL;       /* capacity <= 131072 */
    for (i = 0; i < 7U; ++i) {
        char digit = '0';
        while (n >= powers[i]) { n -= powers[i]; ++digit; }
        if (started || digit != '0' || i == 6U) { text[at++] = digit; started = 1; }
    }
    text[at++] = ' ';
    text[at++] = 'B';
    text[at] = '\0';
}

int block_key(int key) {
    return key == KEY_ESCAPE || key == KEY_SELECT_ALL || key == KEY_MARK ||
           key == KEY_COPY || key == KEY_CUT || key == KEY_PASTE;
}

int block_command(struct editor *e, int key) {
    enum clip_result r;
    switch (key) {
    case KEY_ESCAPE: return editor_select_cancel(e);
    case KEY_MARK: return editor_select_begin(e);
    case KEY_SELECT_ALL: return editor_select_all(e);
    case KEY_COPY:
        r = clip_copy(e);
        if (r == CLIP_OK) counted("COPIED", clip_length());
        break;
    case KEY_CUT:
        r = clip_cut(e);
        if (r == CLIP_OK) counted("CUT", clip_length());
        break;
    case KEY_PASTE:
        r = clip_paste(e);
        if (r == CLIP_OK) counted("PASTED", clip_length());
        break;
    default: return 0;
    }
    if (r == CLIP_ERROR) return -1;
    editor_set_message(e, r == CLIP_OK ? text :
                       r == CLIP_NOTHING_SELECTED ? "NOTHING SELECTED" :
                       r == CLIP_EMPTY ? "CLIPBOARD EMPTY" :
                       "PASTE REFUSED: DOCUMENT FULL", 0);
    return 1;
}
