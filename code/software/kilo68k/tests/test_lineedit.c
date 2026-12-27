/* Host tests of the single-line input editor (Stage 1 UI-LINEEDIT).
 * BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lineedit.h"
#include "terminal.h"

static unsigned int checks;

/* View invariants for any state. */
static void check_view(const struct lineedit *l) {
    char out[128];
    unsigned int n, cell, i;
    assert(l->width < sizeof(out));
    assert(l->length <= l->capacity && l->cursor <= l->length);
    assert(strlen(l->text) == l->length);
    n = lineedit_view(l, out);
    cell = lineedit_cursor_cell(l);
    assert(n == strlen(out) && n <= l->width);
    assert(l->offset <= l->cursor && cell < l->width);
    for (i = 0; i < n; ++i) {
        int left = i == 0 && l->offset;
        int right = i == l->width - 1U && l->length - l->offset > l->width;
        if (left) assert(out[i] == '<');
        else if (right) assert(out[i] == '>');
        else assert(out[i] == l->text[l->offset + i]);
    }
    if (l->offset) assert(cell >= 1U);                               /* never on '<' */
    if (l->length - l->offset > l->width) assert(cell <= l->width - 2U); /* never on '>' */
    /* a filled view: no wasted blank cells while text is hidden on the left */
    if (l->offset) assert(l->length - l->offset >= l->width - 1U);
    if (l->length + 1U <= l->width) assert(l->offset == 0);
    ++checks;
}

static void keys(struct lineedit *l, const int *k) {
    while (*k) { (void)lineedit_key(l, *k++); check_view(l); }
}

static void type(struct lineedit *l, const char *s) {
    while (*s) { assert(lineedit_key(l, (unsigned char)*s++) == 1); check_view(l); }
}

static void test_basic(void) {
    char buf[33];
    struct lineedit l;
    lineedit_init(&l, buf, 32, 20, NULL);
    check_view(&l);
    assert(l.length == 0 && l.cursor == 0 && buf[0] == '\0');
    /* no-ops on empty input */
    assert(lineedit_key(&l, KEY_LEFT) == 0 && lineedit_key(&l, KEY_RIGHT) == 0);
    assert(lineedit_key(&l, KEY_HOME) == 0 && lineedit_key(&l, KEY_END) == 0);
    assert(lineedit_key(&l, KEY_BACKSPACE) == 0 && lineedit_key(&l, KEY_DELETE) == 0);
    assert(lineedit_key(&l, KEY_CLEAR) == 0);
    /* unhandled keys */
    assert(lineedit_key(&l, KEY_UP) == 0 && lineedit_key(&l, KEY_DOWN) == 0);
    assert(lineedit_key(&l, 9) == 0 && lineedit_key(&l, 127) == 0 && lineedit_key(&l, KEY_ENTER) == 0);
    type(&l, "/DIR/FILE.TXT");
    assert(strcmp(buf, "/DIR/FILE.TXT") == 0 && l.cursor == 13);
    /* insert in the middle */
    { static const int k[] = { KEY_HOME, KEY_RIGHT, KEY_RIGHT, KEY_RIGHT, KEY_RIGHT, 0 }; keys(&l, k); }
    assert(l.cursor == 4);
    type(&l, "X");
    assert(strcmp(buf, "/DIRX/FILE.TXT") == 0 && l.cursor == 5);
    /* Backspace and Delete in the middle */
    assert(lineedit_key(&l, KEY_BACKSPACE) == 1 && strcmp(buf, "/DIR/FILE.TXT") == 0 && l.cursor == 4);
    assert(lineedit_key(&l, KEY_DELETE) == 1 && strcmp(buf, "/DIRFILE.TXT") == 0 && l.cursor == 4);
    /* Home / End / boundaries */
    assert(lineedit_key(&l, KEY_HOME) == 1 && l.cursor == 0);
    assert(lineedit_key(&l, KEY_BACKSPACE) == 0 && lineedit_key(&l, KEY_LEFT) == 0);
    assert(lineedit_key(&l, KEY_DELETE) == 1 && strcmp(buf, "DIRFILE.TXT") == 0);
    assert(lineedit_key(&l, KEY_END) == 1 && l.cursor == 11);
    assert(lineedit_key(&l, KEY_DELETE) == 0 && lineedit_key(&l, KEY_RIGHT) == 0);
    /* Ctrl-U clears */
    assert(lineedit_key(&l, KEY_CLEAR) == 1 && l.length == 0 && l.cursor == 0 && buf[0] == '\0');
    check_view(&l);
}

static void test_capacity_and_prefill(void) {
    char buf[9], small[4];
    struct lineedit l;
    unsigned int i;
    /* prefill: cursor at the end; longer prefill and non-printables end it */
    lineedit_init(&l, buf, 8, 20, "/ABC");
    check_view(&l);
    assert(strcmp(buf, "/ABC") == 0 && l.cursor == 4);
    lineedit_init(&l, buf, 8, 20, "/ABCDEFGHIJ");
    assert(strcmp(buf, "/ABCDEFG") == 0 && l.length == 8 && l.cursor == 8);
    lineedit_init(&l, buf, 8, 20, "/A\tB");
    assert(strcmp(buf, "/A") == 0);
    /* full: insertion is refused at any position, nothing is overwritten */
    lineedit_init(&l, buf, 8, 20, "12345678");
    assert(lineedit_key(&l, 'x') == 0 && strcmp(buf, "12345678") == 0);
    assert(lineedit_key(&l, KEY_HOME) == 1 && lineedit_key(&l, 'x') == 0 && strcmp(buf, "12345678") == 0);
    assert(lineedit_key(&l, KEY_DELETE) == 1 && lineedit_key(&l, 'x') == 1 && strcmp(buf, "x2345678") == 0);
    /* capacity 3 in a 4-byte buffer, guarded by canaries */
    memset(small, '#', sizeof(small));
    lineedit_init(&l, small, 3, 10, NULL);
    for (i = 0; i < 10; ++i) (void)lineedit_key(&l, 'a' + (int)i);
    assert(strcmp(small, "abc") == 0 && l.length == 3);
    /* width below the minimum is raised */
    lineedit_init(&l, buf, 8, 1, NULL);
    assert(l.width == LINEEDIT_MIN_WIDTH);
}

static void test_view(void) {
    char buf[256], out[16];
    struct lineedit l;
    unsigned int i;
    /* width 10: typing beyond the view keeps the cursor in the last cell */
    lineedit_init(&l, buf, 255, 10, NULL);
    type(&l, "abcdefghi");                       /* 9 chars + cursor cell fit */
    assert(l.offset == 0 && lineedit_view(&l, out) == 9 && strcmp(out, "abcdefghi") == 0);
    type(&l, "j");
    assert(l.offset == 1 && lineedit_cursor_cell(&l) == 9);
    lineedit_view(&l, out);
    assert(strcmp(out, "<cdefghij") == 0);
    /* all 10 characters fit once the cursor leaves the end cell */
    assert(lineedit_key(&l, KEY_HOME) == 1 && l.offset == 0);
    lineedit_view(&l, out);
    assert(strcmp(out, "abcdefghij") == 0);
    /* 11 characters: Home shows the start with a right marker */
    type(&l, "k");                               /* "kabcdefghij", cursor 1 */
    assert(lineedit_key(&l, KEY_HOME) == 1 && l.offset == 0 && lineedit_cursor_cell(&l) == 0);
    lineedit_view(&l, out);
    assert(strcmp(out, "kabcdefgh>") == 0);
    /* walking right scrolls when the cursor would reach the '>' cell */
    for (i = 0; i < 8; ++i) (void)lineedit_key(&l, KEY_RIGHT);
    assert(l.cursor == 8 && l.offset == 0 && lineedit_cursor_cell(&l) == 8);
    assert(lineedit_key(&l, KEY_RIGHT) == 1 && l.cursor == 9 && l.offset == 1);
    lineedit_view(&l, out);
    assert(strcmp(out, "<bcdefghij") == 0 && lineedit_cursor_cell(&l) == 8);
    /* walking left scrolls when the cursor would reach the '<' cell */
    type(&l, "0123456789");
    for (i = 0; i < 30 && l.offset; ++i) {
        (void)lineedit_key(&l, KEY_LEFT);
        check_view(&l);
    }
    assert(l.offset == 0 && l.cursor == 1);
    /* deleting text pulls the view back (no blank cells while scrolled) */
    lineedit_init(&l, buf, 255, 10, "0123456789ABCDEFGHIJ");
    assert(l.offset == 11);
    for (i = 0; i < 15; ++i) { (void)lineedit_key(&l, KEY_BACKSPACE); check_view(&l); }
    assert(l.length == 5 && l.offset == 0);
    lineedit_view(&l, out);
    assert(strcmp(out, "01234") == 0);
    /* Ctrl-U while scrolled */
    lineedit_init(&l, buf, 255, 10, "0123456789ABCDEFGHIJ");
    assert(lineedit_key(&l, KEY_CLEAR) == 1 && l.offset == 0 && lineedit_view(&l, out) == 0);
}

/* Random key sequences against a plain string model; every state checked. */
static void test_random(void) {
    static const int special[] = { KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
                                   KEY_BACKSPACE, KEY_DELETE, KEY_CLEAR, KEY_UP };
    char buf[41], model[41];
    unsigned int cap, width, round, step, mlen, mcur;
    struct lineedit l;
    srand(12345);
    for (round = 0; round < 2000; ++round) {
        cap = 1U + (unsigned int)rand() % 40U;
        width = 4U + (unsigned int)rand() % 20U;
        lineedit_init(&l, buf, cap, width, NULL);
        mlen = mcur = 0;
        model[0] = '\0';
        for (step = 0; step < 200; ++step) {
            int key = rand() % 3 ? 'a' + rand() % 26 : special[rand() % 8];
            int changed = lineedit_key(&l, key), expect = 0;
            switch (key) {
            case KEY_LEFT: if (mcur) { --mcur; expect = 1; } break;
            case KEY_RIGHT: if (mcur < mlen) { ++mcur; expect = 1; } break;
            case KEY_HOME: if (mcur) { mcur = 0; expect = 1; } break;
            case KEY_END: if (mcur < mlen) { mcur = mlen; expect = 1; } break;
            case KEY_BACKSPACE:
                if (mcur) { memmove(model + mcur - 1, model + mcur, mlen - mcur + 1); --mcur; --mlen; expect = 1; }
                break;
            case KEY_DELETE:
                if (mcur < mlen) { memmove(model + mcur, model + mcur + 1, mlen - mcur); --mlen; expect = 1; }
                break;
            case KEY_CLEAR: if (mlen) { mlen = mcur = 0; model[0] = '\0'; expect = 1; } break;
            case KEY_UP: break;
            default:
                if (mlen < cap) {
                    memmove(model + mcur + 1, model + mcur, mlen - mcur + 1);
                    model[mcur++] = (char)key;
                    ++mlen;
                    expect = 1;
                }
            }
            assert(changed == expect);
            assert(strcmp(buf, model) == 0 && l.cursor == mcur && l.length == mlen);
            check_view(&l);
        }
    }
}

/* Stage 5C: a width change keeps the text and cursor and re-establishes the
 * view rules (used when Tab changes the Find/Replace prompt label). */
static void test_set_width(void) {
    struct lineedit l;
    char text[65], view[80];
    unsigned int i, w;
    for (w = LINEEDIT_MIN_WIDTH; w <= 70U; ++w) {
        lineedit_init(&l, text, 64, 66, NULL);
        for (i = 0; i < 64; ++i) assert(lineedit_key(&l, 'a' + (int)(i % 26U)) == 1);
        for (i = 0; i < w % 40U; ++i) (void)lineedit_key(&l, KEY_LEFT);
        lineedit_set_width(&l, w);
        assert(l.width == w && l.length == 64 && l.cursor == 64U - w % 40U);
        check_view(&l);
        assert(lineedit_view(&l, view) <= w);
        lineedit_set_width(&l, 66);
        check_view(&l);
        ++checks;
    }
    lineedit_set_width(&l, 1);
    assert(l.width == LINEEDIT_MIN_WIDTH);
}

int main(void) {
    test_set_width();
    test_basic();
    test_capacity_and_prefill();
    test_view();
    test_random();
    printf("lineedit tests passed: %u state checks\n", checks);
    return 0;
}
