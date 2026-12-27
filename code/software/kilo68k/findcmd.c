/* Kilo68k Find/Replace commands (Stage 5C EDIT-FIND/REPLACE), BSD-2-Clause;
 * see LICENSE.
 *
 * Input policy (Stage 5A-R1 R2/R3, Stage 5B B-R1): every search runs inside
 * the operation input mode in scan mode, so bytes queued or typed meanwhile
 * are dropped (never queued, the FIFO cannot grow) and a lone Esc cancels.
 * Searches end without an input boundary (a held Ctrl-N keeps working). The
 * Replace dialog question and the Replace All confirmation start after an
 * input boundary (prompt_choice, prompt_confirm_fresh), so typed-ahead bytes
 * never answer them. The Replace All mutation runs in discard mode (not
 * cancellable) and is followed by an input boundary. Prompts and output only
 * ever run with the operation mode ended. Any -1 is fatal for the editor. */
#include <stddef.h>
#include "findcmd.h"
#include "find.h"
#include "prompt.h"
#include "terminal.h"
#ifdef KILO_PERF
#include "perf.h"
#endif

static char search[FIND_MAX + 1U], replacement[FIND_MAX + 1U];
static char entry[FIND_MAX + 1U];
static uint32_t search_len, replacement_len;
/* case_sensitive: 0 = ASCII case-insensitive (the default, D2) */
static int case_sensitive, have_search, have_replacement;
static struct find_pattern pattern;

#ifdef KILO_PERF
/* Stage 5C instrumentation (diagnostic build only): elapsed ticks and work
 * of the last operation, shown as a prefix of its row-25 result. Nothing is
 * written while the operation mode is active. */
static uint32_t pf_search, pf_goto, pf_count, pf_mutate, pf_steps, pf_svc, pf_empty;
static uint32_t pf_t0, pf_steps0, pf_svc0, pf_empty0;
static void perf_reset(void) {
    pf_search = pf_goto = pf_count = pf_mutate = 0;
    pf_steps0 = find_steps;
    pf_svc0 = terminal_op_services;
    pf_empty0 = terminal_op_empty;
}
#define PF_START() (pf_t0 = perf_now())
#define PF_STOP(acc) ((acc) += perf_now() - pf_t0)
static void perf_prefix(void) {
    pf_steps = find_steps - pf_steps0;
    pf_svc = terminal_op_services - pf_svc0;
    pf_empty = terminal_op_empty - pf_empty0;
    prompt_line_add("[T"); prompt_line_decimal(pf_search);
    prompt_line_add(" G"); prompt_line_decimal(pf_goto);
    if (pf_count || pf_mutate) {
        prompt_line_add(" C"); prompt_line_decimal(pf_count);
        prompt_line_add(" M"); prompt_line_decimal(pf_mutate);
    }
    prompt_line_add(" S"); prompt_line_decimal(pf_steps);
    prompt_line_add(" V"); prompt_line_decimal(pf_svc);
    prompt_line_add(" E"); prompt_line_decimal(pf_empty);
    prompt_line_add("] ");
}
#else
#define perf_reset() ((void)0)
#define PF_START() ((void)0)
#define PF_STOP(acc) ((void)0)
#define perf_prefix() ((void)0)
#endif

void findcmd_reset(void) {
    search[0] = replacement[0] = '\0';
    search_len = replacement_len = 0;
    case_sensitive = have_search = have_replacement = 0;
}

int findcmd_key(int key) {
    return key == KEY_FIND || key == KEY_FIND_NEXT || key == KEY_FIND_PREV || key == KEY_REPLACE;
}

static uint32_t text_length(const char *s) {
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

/* Row-25 result: the optional instrumentation prefix, then the texts. */
static int say(struct editor *e, const char *a, const char *b) {
    prompt_line_reset();
    perf_prefix();
    prompt_line_add(a);
    if (b) prompt_line_add(b);
    prompt_show(e);
    return 0;
}

static void say_count(const char *a, uint32_t n, const char *b) {
    prompt_line_add(a);
    prompt_line_decimal(n);
    if (b) prompt_line_add(b);
}

/* Search inside the operation mode; on a match cancel a selection, move the
 * cursor (minimal scrolling) and highlight it. A lone Esc that completes
 * while the cursor is positioned also cancels: the caller restores the
 * start state. FIND_FOUND/NONE/CANCELLED, or -1 (fatal; the mode is left). */
static int locate(struct editor *e, uint32_t lo, uint32_t hi, uint32_t from,
                  int backward, int wrap, uint32_t *at, int *wrapped) {
    int r, failed = 0;
    if (terminal_op_begin(TERMINAL_OP_SCAN, kilo_clock) < 0) return -1;
    PF_START();
    r = find_search(e, &pattern, lo, hi, from, backward, wrap, 1, at, wrapped);
    PF_STOP(pf_search);
    if (r == FIND_FOUND) {
        PF_START();
        if ((e->sel_active && editor_select_cancel(e) < 0) || editor_goto_offset(e, *at) < 0)
            failed = 1;
        else if (terminal_op_cancelled()) r = FIND_CANCELLED;
        else if (editor_set_match(e, *at, pattern.m) < 0) failed = 1;
        PF_STOP(pf_goto);
    }
    if (terminal_op_end() < 0 || r < 0 || failed) return -1;
    return r;
}

static int restore(struct editor *e, const struct editor_mark *mk) {
    return editor_mark_restore(e, mk);
}

/* Commit an accepted search text and the case mode. */
static void accept_search(int cs) {
    uint32_t i;
    search_len = text_length(entry);
    for (i = 0; i <= search_len; ++i) search[i] = entry[i];
    case_sensitive = cs;
    have_search = 1;
}

/* One search from the cursor with wraparound; the result message. */
static int search_step(struct editor *e, const struct editor_mark *mk, int backward) {
    uint32_t cur = e->line_start + e->cx, at = 0, from = cur;
    int wrapped = 0, r;
    if (find_prepare(&pattern, search, search_len, !case_sensitive) < 0) return -1;
    /* A match shown at the cursor is the current one: Next starts after it
     * (overlapping occurrences are visited); Previous finds starts < cursor. */
    if (!backward && e->match_active && e->match_off == cur) ++from;
    r = locate(e, 0, editor_length(e), from, backward, 1, &at, &wrapped);
    if (r < 0) return -1;
    if (r == FIND_FOUND) {
        if (wrapped) return say(e, "FOUND (WRAPPED)", NULL);
        prompt_line_reset();
        perf_prefix();
        if (prompt_line_length()) prompt_show(e);
        else editor_set_message(e, NULL, 0);
        return 0;
    }
    if (restore(e, mk) < 0) return -1;
    if (r == FIND_CANCELLED) return say(e, "SEARCH CANCELLED", NULL);
    return say(e, "NOT FOUND: ", search);
}

static int find_command(struct editor *e) {
    static const char *const labels[2] = { "Find: ", "Find [Case]: " };
    struct editor_mark mk;
    int cs = case_sensitive, d;
    editor_mark_save(e, &mk);
    d = prompt_text(e, labels, entry, FIND_MAX, have_search ? search : "", &cs);
    if (d < 0) return -1;
    if (d == PR_QUIT) return 1;
    if (restore(e, &mk) < 0) return -1;
    if (d == PR_OVERRUN) {
        terminal_overrun_ack();
        return say(e, "FIND CANCELLED: INPUT OVERRUN, KEYS LOST", NULL);
    }
    if (d != PR_ACCEPT) return say(e, "FIND CANCELLED", NULL);
    if (!entry[0]) return say(e, "NOTHING TO FIND", NULL);
    accept_search(cs);
    return search_step(e, &mk, 0);
}

static int next_command(struct editor *e, int backward) {
    struct editor_mark mk;
    if (!have_search) return say(e, "NO SEARCH TEXT: USE Ctrl-F", NULL);
    editor_mark_save(e, &mk);
    return search_step(e, &mk, backward);
}

/* Replace All over [from, hi): count, capacity, fresh confirmation, then the
 * mutation. *stop gets the row-25 reason when it did not run (NULL after a
 * completed mutation). -1 fatal, 1 Ctrl-Q, 0 otherwise. */
static int replace_all(struct editor *e, uint32_t from, uint32_t hi, uint32_t *done,
                       const char **stop, uint32_t *needed) {
    uint32_t matches = 0, changes = 0;
    int r, d;
    *done = 0;
    *needed = 0;
    if (terminal_op_begin(TERMINAL_OP_SCAN, kilo_clock) < 0) return -1;
    PF_START();
    r = find_count(e, &pattern, from, hi, replacement, replacement_len, &matches, &changes);
    PF_STOP(pf_count);
    if (terminal_op_end() < 0 || r < 0) return -1;
    if (r == FIND_CANCELLED) { *stop = "REPLACE ALL CANCELLED"; return 0; }
    if (!changes) { *stop = "NO CHANGE NEEDED"; return 0; }
    r = find_fits(editor_length(e), e->capacity, changes, pattern.m, replacement_len, needed);
    if (r < 0) return -1;
    if (!r) { *stop = "REPLACE REFUSED: DOCUMENT FULL (NEEDS "; return 0; }
    prompt_line_reset();
    if (changes == matches) say_count("Replace ", changes, " occurrences? (y/n) ");
    else {
        say_count("Replace ", changes, NULL);
        say_count(" of ", matches, " matches? (y/n) ");
    }
    {
        /* prompt_confirm_fresh rebuilds the line from its argument */
        static char question[EDITOR_MESSAGE_MAX + 1U];
        const char *q = prompt_line();
        unsigned int i = 0;
        while (q[i] && i < EDITOR_MESSAGE_MAX) { question[i] = q[i]; ++i; }
        question[i] = '\0';
        d = prompt_confirm_fresh(e, question);
    }
    if (d < 0) return -1;
    if (d == PR_QUIT) return 1;
    if (d == PR_OVERRUN) {
        terminal_overrun_ack();
        *stop = "REPLACE ALL CANCELLED: INPUT OVERRUN, KEYS LOST";
        return 0;
    }
    if (d != PR_ACCEPT) { *stop = "REPLACE ALL CANCELLED"; return 0; }
    editor_clear_match(e);
    if (terminal_op_begin(TERMINAL_OP_DISCARD, kilo_clock) < 0) return -1;
    PF_START();
    r = find_replace_all(e, &pattern, from, hi, replacement, replacement_len, matches,
                         changes, done);
    PF_STOP(pf_mutate);
    /* A failed mutation is fatal: the editor never continues with it. */
    if (terminal_op_end() < 0 || r < 0) return -1;
    if (terminal_discard_input() < 0) return -1;
    *stop = NULL;
    return 0;
}

static int replace_command(struct editor *e) {
    static const char *const labels[2] = { "Replace: ", "Replace [Case]: " };
    static const char *const block_labels[2] = { "Block replace: ", "Block replace [Case]: " };
    static const char *const with_labels[2] = { "With: ", "With: " };
    static char with[FIND_MAX + 1U];
    struct editor_mark mk;
    uint32_t lo, hi, pos, at = 0, done = 0, unchanged = 0, all = 0, needed = 0, i;
    int cs = case_sensitive, d, r, wrapped, block, found = 0, cancelled = 0, quit = 0;
    const char *stop = NULL;
    editor_mark_save(e, &mk);
    block = editor_selection(e, &lo, &hi) && hi;
    if (block) hi += lo;
    else { lo = e->line_start + e->cx; hi = editor_length(e); }
    d = prompt_text(e, block ? block_labels : labels, entry, FIND_MAX,
                    have_search ? search : "", &cs);
    if (d < 0) return -1;
    if (d == PR_QUIT) return 1;
    if (d == PR_ACCEPT && entry[0]) {
        d = prompt_text(e, with_labels, with, FIND_MAX,
                        have_replacement ? replacement : "", NULL);
        if (d < 0) return -1;
        if (d == PR_QUIT) return 1;
    }
    if (restore(e, &mk) < 0) return -1;
    if (d == PR_OVERRUN) {
        terminal_overrun_ack();
        return say(e, "REPLACE CANCELLED: INPUT OVERRUN, KEYS LOST", NULL);
    }
    if (d != PR_ACCEPT) return say(e, "REPLACE CANCELLED", NULL);
    if (!entry[0]) return say(e, "NOTHING TO FIND", NULL);
    accept_search(cs);
    replacement_len = text_length(with);
    for (i = 0; i <= replacement_len; ++i) replacement[i] = with[i];
    have_replacement = 1;
    if (find_prepare(&pattern, search, search_len, !case_sensitive) < 0) return -1;
    /* The block becomes the scope; the selection ends (never both shown). */
    if (e->sel_active && editor_select_cancel(e) < 0) return -1;
    for (pos = lo;;) {
        r = locate(e, lo, hi, pos, 0, 0, &at, &wrapped);
        if (r < 0) return -1;
        if (r == FIND_CANCELLED) { cancelled = 1; break; }
        if (r == FIND_NONE) break;
        found = 1;
        d = prompt_choice(e, "Replace? (y)es (n)o (a)ll  Esc=stop");
        if (d < 0) return -1;
        if (d == PR_QUIT) { quit = 1; break; }
        if (d == PR_OVERRUN) { terminal_overrun_ack(); stop = "STOPPED: INPUT OVERRUN, KEYS LOST"; break; }
        if (d == PR_CANCEL) break;
        if (d == PR_NO) { pos = at + 1U; continue; }
        if (d == PR_ALL) {
            r = replace_all(e, at, hi, &all, &stop, &needed);
            if (r < 0) return -1;
            if (r > 0) quit = 1;
            done += all;
            break;
        }
        editor_clear_match(e);
        r = editor_splice(e, at, pattern.m, replacement, replacement_len, 1);
        if (r < 0) return -1;
        if (r == EDITOR_INSERT_FULL) { stop = "STOPPED: DOCUMENT FULL"; break; }
        if (r == 1) {
            ++done;
            pos = at + replacement_len;
            hi = hi - pattern.m + replacement_len;
        } else {
            ++unchanged;                /* identical bytes: nothing changed */
            pos = at + pattern.m;
        }
    }
    editor_clear_match(e);
    if (e->edits == mk.edits) {
        /* No edit at all: back to the selection, cursor and view of the start. */
        if (restore(e, &mk) < 0) return -1;
    }
    prompt_line_reset();
    perf_prefix();
    if (stop) {
        prompt_line_add(stop);
        if (needed) { prompt_line_decimal(needed); prompt_line_add(" B)"); }
        if (done) say_count("; ", done, " REPLACED");
    } else if (cancelled && !done) {
        prompt_line_add("SEARCH CANCELLED");
    } else if (!found) {
        prompt_line_add("NOT FOUND: ");
        prompt_line_add(search);
    } else if (!done) {
        prompt_line_add("NOTHING REPLACED");
    } else {
        say_count("REPLACED ", done, NULL);
        if (cancelled) prompt_line_add("; SEARCH CANCELLED");
    }
    if (unchanged) say_count(", ", unchanged, " UNCHANGED");
    prompt_show(e);
    return quit;
}

int findcmd_run(struct editor *e, int key) {
    perf_reset();
    if (key == KEY_FIND) return find_command(e);
    if (key == KEY_FIND_NEXT) return next_command(e, 0);
    if (key == KEY_FIND_PREV) return next_command(e, 1);
    if (key == KEY_REPLACE) return replace_command(e);
    return 0;
}
