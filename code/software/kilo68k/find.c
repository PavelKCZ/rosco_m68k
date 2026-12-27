/* Kilo68k find/replace core (Stage 5B EDIT-FIND/REPLACE), BSD-2-Clause; see
 * LICENSE. See find.h for the contract. */
#include "find.h"
#include "terminal.h"

#if defined(FIND_TEST_STATS) || defined(KILO_PERF)
uint32_t find_steps;
#define COUNT_STEPS(n) (find_steps += (n))
#else
#define COUNT_STEPS(n) ((void)0)
#endif
#ifdef FIND_TEST_STATS
/* Host tests only: elementary work units counted independently of the step
 * accounting (every examined byte, including the one completing a match,
 * every fallback, every compared byte, every counted match), to verify the
 * bound of work between RX services. */
uint32_t find_work;
#define WORK(n) (find_work += (n))
#else
#define WORK(n) ((void)0)
#endif

/* Case tables: identity and ASCII A-Z -> a-z (built once). */
static unsigned char table_ident[256], table_fold[256];
static int tables_ready;

static void build_tables(void) {
    unsigned int c;
    for (c = 0; c < 256U; ++c) {
        table_ident[c] = (unsigned char)c;
        table_fold[c] = (unsigned char)(c >= 'A' && c <= 'Z' ? c + 32U : c);
    }
    tables_ready = 1;
}

/* Work since the last RX service; always < FIND_SERVICE_STEPS between the
 * statements below. */
static uint32_t steps;

static int service(int cancellable) {
    steps = 0;
    if (terminal_service_rx() < 0) return FIND_ERROR;
    if (cancellable && terminal_op_cancelled()) return FIND_CANCELLED;
    return 0;
}

#define SERVICE() do { int s_ = service(cancellable); if (s_) return s_; } while (0)
#define STEP() do { COUNT_STEPS(1); if (++steps >= FIND_SERVICE_STEPS) SERVICE(); } while (0)

static void kmp_table(const unsigned char *p, unsigned int m, unsigned char *fail) {
    unsigned int i, k = 0;
    fail[0] = 0;
    for (i = 1; i < m; ++i) {
        while (k && p[i] != p[k]) k = fail[k - 1U];
        if (p[i] == p[k]) ++k;
        fail[i] = (unsigned char)k;
    }
}

int find_prepare(struct find_pattern *p, const char *text, uint32_t length, int fold) {
    uint32_t i;
    if (!p || !text || !length || length > FIND_MAX) return -1;
    if (!tables_ready) build_tables();
    for (i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < 32U || c > 126U) return -1;
        p->lit[i] = c;
        p->fwd[i] = fold ? table_fold[c] : c;
    }
    for (i = 0; i < length; ++i) p->rev[i] = p->fwd[length - 1U - i];
    p->m = (uint8_t)length;
    p->fold = (uint8_t)(fold != 0);
    kmp_table(p->fwd, length, p->ffail);
    kmp_table(p->rev, length, p->rfail);
    return 0;
}

static uint32_t gap(const struct editor *e) { return e->gap_end - e->gap_start; }

/* First match starting in [from, limit - m]: scans [from, limit) once. */
static int scan_forward(const struct editor *e, const struct find_pattern *p,
                        uint32_t from, uint32_t limit, int cancellable, uint32_t *at) {
    const unsigned char *t = p->fold ? table_fold : table_ident;
    const unsigned char first = p->fwd[0];
    uint32_t j = 0, pos = from, m = p->m;
    while (pos < limit) {
        const unsigned char *s;
        uint32_t i = 0, n;
        /* s[i] is the logical byte pos + i of the current segment */
        if (pos < e->gap_start) {
            s = (const unsigned char *)e->text + pos;
            n = (limit < e->gap_start ? limit : e->gap_start) - pos;
        } else {
            s = (const unsigned char *)e->text + gap(e) + pos;
            n = limit - pos;
        }
        while (i < n) {
            unsigned char c;
            if (!j) {
                /* Fast path: no prefix matched, skip to the first byte,
                 * in runs that end at the service budget. */
                for (;;) {
                    uint32_t start = i, stop = n - i;
                    if (stop > FIND_SERVICE_STEPS - steps) stop = FIND_SERVICE_STEPS - steps;
                    stop += i;
                    while (i < stop && t[s[i]] != first) ++i;
                    WORK(i - start);
                    steps += i - start;
                    COUNT_STEPS(i - start);
                    if (steps >= FIND_SERVICE_STEPS) SERVICE();
                    if (i < stop || i == n) break;
                }
                if (i == n) break;
            }
            c = t[s[i]];
            WORK(1);
            while (j && c != p->fwd[j]) { j = p->ffail[j - 1U]; WORK(1); STEP(); }
            if (c == p->fwd[j] && ++j == m) {
                *at = pos + i + 1U - m;
                return FIND_FOUND;
            }
            ++i;
            STEP();
        }
        pos += n;
    }
    return FIND_NONE;
}

/* Match with the largest start in [lo, hi - m]: scans [lo, hi) downwards
 * once with the reversed pattern (the first completion is the last match). */
static int scan_backward(const struct editor *e, const struct find_pattern *p,
                         uint32_t lo, uint32_t hi, int cancellable, uint32_t *at) {
    const unsigned char *t = p->fold ? table_fold : table_ident;
    const unsigned char first = p->rev[0];
    uint32_t j = 0, pos = hi, m = p->m;
    while (pos > lo) {
        const unsigned char *s;
        uint32_t base, i = pos;
        /* s[x] is the logical byte x of the segment holding pos - 1 */
        if (pos > e->gap_start) {
            s = (const unsigned char *)e->text + gap(e);
            base = lo > e->gap_start ? lo : e->gap_start;
        } else {
            s = (const unsigned char *)e->text;
            base = lo;
        }
        while (i > base) {
            unsigned char c;
            if (!j) {
                for (;;) {
                    uint32_t start = i, room = i - base;
                    if (room > FIND_SERVICE_STEPS - steps) room = FIND_SERVICE_STEPS - steps;
                    while (i > start - room && t[s[i - 1U]] != first) --i;
                    WORK(start - i);
                    steps += start - i;
                    COUNT_STEPS(start - i);
                    if (steps >= FIND_SERVICE_STEPS) SERVICE();
                    if (i > start - room || i == base) break;
                }
                if (i == base) break;
            }
            c = t[s[i - 1U]];
            WORK(1);
            while (j && c != p->rev[j]) { j = p->rfail[j - 1U]; WORK(1); STEP(); }
            if (c == p->rev[j] && ++j == m) {
                *at = i - 1U;
                return FIND_FOUND;
            }
            --i;
            STEP();
        }
        pos = base;
    }
    return FIND_NONE;
}

static int range_valid(const struct editor *e, const struct find_pattern *p,
                       uint32_t lo, uint32_t hi) {
    return e && p && p->m && p->m <= FIND_MAX && editor_check_state(e) == 0 &&
        lo <= hi && hi <= editor_length(e);
}

int find_search(const struct editor *e, const struct find_pattern *p,
                uint32_t lo, uint32_t hi, uint32_t from, int backward, int wrap,
                int cancellable, uint32_t *at, int *wrapped) {
    int r;
    uint32_t m;
    if (!range_valid(e, p, lo, hi) || from < lo || from > hi || !at || !wrapped)
        return FIND_ERROR;
    m = p->m;
    *wrapped = 0;
    SERVICE();
    if (!backward) {
        /* starts [from, hi - m], then [lo, from - 1] */
        r = scan_forward(e, p, from, hi, cancellable, at);
        if (r != FIND_NONE || !wrap || from == lo) return r;
        r = scan_forward(e, p, lo, from - 1U + m < hi ? from - 1U + m : hi, cancellable, at);
    } else {
        /* starts [lo, from - 1] (largest first), then [from, hi - m] */
        r = FIND_NONE;
        if (from > lo)
            r = scan_backward(e, p, lo, from - 1U + m < hi ? from - 1U + m : hi, cancellable, at);
        if (r != FIND_NONE || !wrap) return r;
        r = scan_backward(e, p, from, hi, cancellable, at);
    }
    if (r == FIND_FOUND) *wrapped = 1;
    return r;
}

static unsigned char doc_byte(const struct editor *e, uint32_t i) {
    return (unsigned char)e->text[i < e->gap_start ? i : i + gap(e)];
}

/* 1 when the m document bytes at q differ from the replacement. */
static int differs(const struct editor *e, uint32_t q, uint32_t m,
                   const char *replacement, uint32_t rcount, int cancellable) {
    uint32_t i;
    if (rcount != m) return 1;
    for (i = 0; i < m; ++i) {
        WORK(1);
        if (doc_byte(e, q + i) != (unsigned char)replacement[i]) return 1;
        STEP();
    }
    return 0;
}

int find_count(const struct editor *e, const struct find_pattern *p,
               uint32_t lo, uint32_t hi, const char *replacement, uint32_t rcount,
               uint32_t *matches, uint32_t *changes) {
    const int cancellable = 1;
    uint32_t pos = lo, q = 0;
    if (!range_valid(e, p, lo, hi) || (!replacement && rcount) || rcount > FIND_MAX ||
        !matches || !changes) return FIND_ERROR;
    *matches = *changes = 0;
    SERVICE();
    for (;;) {
        int r = scan_forward(e, p, pos, hi, cancellable, &q);
        if (r != FIND_FOUND) {
            if (r == FIND_NONE) return *matches ? FIND_FOUND : FIND_NONE;
            return r;
        }
        ++*matches;
        /* Stage 5D-R1: one step per match. The byte that completed the match
         * returns from scan_forward before it is counted, and the per-match
         * work (this loop, a length mismatch in differs, the restart of the
         * scan) is otherwise unaccounted: with a one-byte pattern and dense
         * matches the count ran without any RX service or cancellation check.
         * With this step every accounted step covers at most three O(1) work
         * units (the completing byte, the per-match work, one mismatching
         * compared byte), so the budget persisting in `steps` bounds the work
         * between services to 3 * FIND_SERVICE_STEPS units. */
        WORK(1);
        STEP();
        r = differs(e, q, p->m, replacement, rcount, cancellable);
        if (r == 1) ++*changes;
        else if (r) return r;
        pos = q + p->m;                 /* non-overlapping, leftmost first */
    }
}

int find_fits(uint32_t length, uint32_t capacity, uint32_t changes,
              uint32_t m, uint32_t r, uint32_t *needed) {
    uint32_t growth;
    if (length > capacity || capacity > EDITOR_MAX_CAPACITY || !m || m > FIND_MAX ||
        r > FIND_MAX || changes > EDITOR_MAX_CAPACITY || !needed) return -1;
    *needed = 0;
    if (r <= m) return 1;
    /* changes <= 2^23, r - m <= 63: the product is below 2^29 */
    growth = changes * (r - m);
    if (growth <= capacity - length) return 1;
    *needed = growth - (capacity - length);
    return 0;
}

int find_replace_all(struct editor *e, const struct find_pattern *p,
                     uint32_t lo, uint32_t hi, const char *replacement, uint32_t rcount,
                     uint32_t matches, uint32_t changes, uint32_t *done) {
    const int cancellable = 0;
    uint32_t pos = lo, seen = 0, needed, q = 0, m;
    if (!range_valid(e, p, lo, hi) || (!replacement && rcount) || rcount > FIND_MAX ||
        !done || changes > matches) return FIND_ERROR;
    m = p->m;
    *done = 0;
    if (find_fits(editor_length(e), e->capacity, changes, m, rcount, &needed) != 1)
        return FIND_ERROR;
    SERVICE();
    while (seen < matches) {
        int r = scan_forward(e, p, pos, hi, cancellable, &q);
        if (r != FIND_FOUND) return FIND_ERROR;     /* differs from the preflight */
        ++seen;
        SERVICE();                      /* the splice validates <= 2 x 64 bytes */
        r = editor_splice(e, q, m, replacement, rcount, 0);
        if (r == 1) {
            ++*done;
            pos = q + rcount;           /* never rescan the inserted text */
            hi = hi - m + rcount;
        } else if (r == 0) {
            pos = q + m;                /* identical bytes: unchanged */
        } else return FIND_ERROR;       /* -1, or DOCUMENT FULL despite the preflight */
    }
    if (*done != changes) return FIND_ERROR;
    return *done ? 1 : 0;
}
