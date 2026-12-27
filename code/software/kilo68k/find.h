/* Kilo68k find/replace core (Stage 5B EDIT-FIND/REPLACE), BSD-2-Clause; see
 * LICENSE.
 *
 * Literal search over the gap buffer with KMP (linear worst case) and a fast
 * path while no prefix is matched, optional ASCII case folding, forward and
 * backward, with or without wraparound, restricted to a logical range. The
 * text is read in place: the gap never moves and nothing is copied while
 * searching. Patterns and replacements are 1..FIND_MAX (replacement 0..)
 * printable ASCII bytes, never '\n', so a match never spans a line break and
 * a replacement never changes the line structure.
 *
 * Every search step (a scanned byte, a KMP fallback, a literal comparison of
 * one byte) counts towards FIND_SERVICE_STEPS; after that many steps RX is
 * serviced (terminal_service_rx, which in the operation input mode only
 * pumps) and a cancellation request (terminal_op_cancelled) ends a
 * cancellable search with FIND_CANCELLED. */
#ifndef KILO68K_FIND_H
#define KILO68K_FIND_H

#include <stdint.h>
#include "editor.h"

#define FIND_MAX EDITOR_SPLICE_MAX
#ifndef FIND_SERVICE_STEPS
#define FIND_SERVICE_STEPS 16U
#endif

/* Results; FIND_ERROR (-1) is an invalid argument/state or an RX failure. */
#define FIND_ERROR (-1)
#define FIND_NONE 0
#define FIND_FOUND 1
#define FIND_CANCELLED 2

struct find_pattern {
    unsigned char fwd[FIND_MAX];     /* folded pattern */
    unsigned char rev[FIND_MAX];     /* folded pattern, reversed */
    unsigned char ffail[FIND_MAX];   /* KMP failure tables */
    unsigned char rfail[FIND_MAX];
    unsigned char lit[FIND_MAX];     /* the pattern as typed */
    uint8_t m;
    uint8_t fold;                    /* 1: ASCII case-insensitive */
};

/* 0, or -1 for an empty, too long or non-printable pattern. */
int find_prepare(struct find_pattern *p, const char *text, uint32_t length, int fold);

/* One search in the range [lo, hi) of the document (lo <= hi <= length).
 * Forward: the match with the smallest start >= from; with wrap, if none,
 * the smallest start >= lo (and < from). Backward: the largest start < from;
 * with wrap, if none, the largest start >= from. from must lie in [lo, hi].
 * Every candidate start is examined at most once per call. *wrapped is set
 * when the match came from the wrap pass. cancellable: a cancellation request
 * ends the search with FIND_CANCELLED. */
int find_search(const struct editor *e, const struct find_pattern *p,
                uint32_t lo, uint32_t hi, uint32_t from, int backward, int wrap,
                int cancellable, uint32_t *at, int *wrapped);

/* Replace All preflight over [lo, hi): leftmost non-overlapping matches
 * (*matches) and how many of them differ from the replacement bytes
 * (*changes; literal comparison). Read-only and cancellable. */
int find_count(const struct editor *e, const struct find_pattern *p,
               uint32_t lo, uint32_t hi, const char *replacement, uint32_t rcount,
               uint32_t *matches, uint32_t *changes);

/* Capacity check for changes replacements of m by r bytes in a document of
 * length bytes: 1 fits, 0 does not (*needed = missing bytes), -1 invalid. */
int find_fits(uint32_t length, uint32_t capacity, uint32_t changes,
              uint32_t m, uint32_t r, uint32_t *needed);

/* Replace All over [lo, hi) with the result of find_count (matches,
 * changes); the caller has checked find_fits. One forward pass: the same
 * leftmost non-overlapping matches, each replaced through editor_splice
 * (identical ones skipped), the inserted text never rescanned. Not
 * cancellable. *done = replacements made. Returns 1 when at least one
 * replacement was made, 0 for none, -1 for an error, including a match
 * sequence that differs from the preflight (an internal inconsistency). */
int find_replace_all(struct editor *e, const struct find_pattern *p,
                     uint32_t lo, uint32_t hi, const char *replacement, uint32_t rcount,
                     uint32_t matches, uint32_t changes, uint32_t *done);

#if defined(FIND_TEST_STATS) || defined(KILO_PERF)
/* Host tests and KILO_PERF: search steps since start-up. */
extern uint32_t find_steps;
#endif
#ifdef FIND_TEST_STATS
/* Host tests: elementary work units (see find.c), counted independently. */
extern uint32_t find_work;
#endif

#endif
