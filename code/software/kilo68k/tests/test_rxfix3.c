/* M2.3-RXFIX3 white-box host tests (BSD-2-Clause; see ../LICENSE).
 * Includes the production editor.c so the static decimal() and the frame
 * buffer are visible; terminal_service_rx/terminal_write are stubs that
 * record where the renderer services RX. No serial device is used. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../editor.c"

/* ---- terminal stubs -------------------------------------------------- */
#define MAX_SERVICES 4096
static unsigned int service_frame_length[MAX_SERVICES];
static char service_tail[MAX_SERVICES][32];
static unsigned int services, fail_at, writes_seen;

int terminal_service_rx(void) {
    unsigned int n = frame_length < 31U ? frame_length : 31U;
    /* editor_goto on large documents also services RX (line scans); only
     * the first MAX_SERVICES are recorded. Renders stay far below it. */
    if (services < MAX_SERVICES) {
        service_frame_length[services] = frame_length;
        memcpy(service_tail[services], frame + frame_length - n, n);
        service_tail[services][n] = '\0';
    }
    ++services;
    return services == fail_at ? -1 : 0;
}

int terminal_write(const char *data, unsigned int count) {
    (void)data; (void)count;
    ++writes_seen;
    return 0;
}

/* ---- decimal() ------------------------------------------------------- */
static void decimal_case(uint32_t n) {
    char expected[16];
    int length = snprintf(expected, sizeof(expected), "%lu", (unsigned long)n);
    frame_length = 0;
    if (length > 7) {
        assert(decimal(n) == -1 && frame_length == 0);
        return;
    }
    assert(decimal(n) == 0);
    assert(frame_length == (unsigned int)length);
    assert(memcmp(frame, expected, (size_t)length) == 0);
}

static void decimal_tests(void) {
    uint32_t n, p = 1;
    unsigned int boundary = 0;
    for (n = 0; n <= 9999999UL; ++n) decimal_case(n); /* exhaustive 1..7 digits */
    for (int k = 0; k <= 9; ++k, p *= 10U) {           /* around 10^0 .. 10^9 */
        const uint32_t around[] = {p - 1U, p, p + 1U, 2U * p - 1U, 9U * p, 9U * p + (p - 1U)};
        for (unsigned int i = 0; i < sizeof(around) / sizeof(*around); ++i) {
            decimal_case(around[i]);
            ++boundary;
        }
    }
    const uint32_t rejected[] = {10000000UL, 10000001UL, 99999999UL, 2147483648UL, 4294967295UL};
    for (unsigned int i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        frame_length = 0;
        assert(decimal(rejected[i]) == -1 && frame_length == 0);
    }
    /* A value that does not fit the frame is still refused atomically. */
    frame_length = sizeof(frame) - 3U;
    assert(decimal(1234567UL) == -1 && frame_length == sizeof(frame) - 3U);
    frame_length = 0;
    printf("PASS RXFIX3 decimal: exhaustive 0..9999999 vs snprintf, %u boundary values around 10^0..10^9, "
           "5 values > 7 digits rejected, frame overflow refused\n", boundary);
}

/* ---- renderer service placement ------------------------------------- */
static struct editor ed, saved;
static char storage[EDITOR_CAPACITY];
static char saved_text[EDITOR_CAPACITY];
static char doc[EDITOR_CAPACITY];

static void make_doc(unsigned int lines, const unsigned int *lengths, unsigned int nlengths,
                     uint32_t cy, uint32_t cx) {
    uint32_t len = 0;
    assert(editor_init(&ed, storage, EDITOR_CAPACITY) == 0);
    for (unsigned int r = 0; r < lines; ++r) {
        unsigned int n = lengths[r % nlengths];
        if (r) doc[len++] = '\n';
        for (unsigned int x = 0; x < n; ++x) doc[len++] = (char)('A' + (r * 3U + x) % 26U);
    }
    services = 0;
    assert(editor_load(&ed, doc, len) == 0);
    assert(editor_goto(&ed, cy, cx) == 0);
}

static int tail_is(unsigned int i, const char *suffix) {
    size_t a = strlen(service_tail[i]), b = strlen(suffix);
    return a >= b && memcmp(service_tail[i] + a - b, suffix, b) == 0;
}

/* Per visible row, derived by independent scanning: visible bytes and the
 * find_eol scan services (floor((examined-1)/16), never after the last
 * examined byte; non-cursor rows only). */
struct row_info { int document, cursor; unsigned int visible, scans; };

static void row_infos(struct row_info *info) {
    uint32_t pos = ed.top_start, length = editor_length(&ed);
    for (uint32_t y = 0; y < EDITOR_TEXT_ROWS; ++y) {
        uint32_t row = ed.rowoff + y, n = 0;
        memset(&info[y], 0, sizeof(info[y]));
        if (row >= ed.line_count) continue;
        while (pos + n < length && byte_at(&ed, pos + n) != '\n') ++n;
        info[y].document = 1;
        info[y].cursor = row == ed.cy;
        info[y].visible = n > ed.coloff ? n - ed.coloff : 0U;
        if (info[y].visible > EDITOR_COLS) info[y].visible = EDITOR_COLS;
        if (!info[y].cursor) {
            uint32_t examined = n + (pos + n < length ? 1U : 0U);
            info[y].scans = examined ? (examined - 1U) / 16U : 0U;
        }
        pos += n + 1U;
    }
}

/* Independent count: 29 fixed, per document row 1 (B1) + chunks, per
 * non-cursor row 1 (B2) + scan services. */
static unsigned int expected_services(void) {
    struct row_info info[EDITOR_TEXT_ROWS];
    unsigned int total = 29;
    row_infos(info);
    for (unsigned int y = 0; y < EDITOR_TEXT_ROWS; ++y)
        if (info[y].document)
            total += 1U + (info[y].visible + 15U) / 16U + (info[y].cursor ? 0U : 1U + info[y].scans);
    return total;
}

static void placement_case(unsigned int lines, const unsigned int *lengths, unsigned int n,
                           uint32_t cy, uint32_t cx, unsigned int *b1, unsigned int *b2) {
    struct row_info info[EDITOR_TEXT_ROWS];
    char prefix[32], status[48];
    make_doc(lines, lengths, n, cy, cx);
    row_infos(info);
    services = 0; writes_seen = 0; fail_at = 0;
    assert(editor_render(&ed) == 0 && writes_seen == 1);
    assert(services == expected_services());
    /* Services whose frame tail is the bare row prefix "\033[<s>;1H\033[2K":
     * B1, every find_eol scan service and B2 (non-cursor rows; find_eol
     * appends nothing), plus the next step's first service if the row has
     * no visible bytes. Rows below the document only the latter (exactly 1). */
    for (unsigned int y = 0; y < EDITOR_TEXT_ROWS; ++y) {
        unsigned int hits = 0, expected;
        snprintf(prefix, sizeof(prefix), "\033[%u;1H\033[2K", y + 1U);
        for (unsigned int i = 0; i < services; ++i) hits += tail_is(i, prefix);
        if (!info[y].document) expected = 1;
        else expected = 1U + (info[y].cursor ? 0U : info[y].scans + 1U) + (info[y].visible ? 0U : 1U);
        assert(hits == expected);
        if (info[y].document) { ++*b1; if (!info[y].cursor) ++*b2; }
    }
    snprintf(status, sizeof(status), " Col %lu/%lu", (unsigned long)ed.cx, (unsigned long)ed.line_length);
    {
        unsigned int hits = 0;
        for (unsigned int i = 0; i < services; ++i) hits += tail_is(i, status);
        assert(hits == 1); /* RXFIX3 (A): the only service inside the status line */
    }
}

static void snapshot_editor(void) {
    saved = ed;
    assert(editor_read(&ed, 0, saved_text, EDITOR_CAPACITY) == editor_length(&ed));
}

static void unchanged_editor(void) {
    static char now[EDITOR_CAPACITY];
    assert(memcmp(&ed, &saved, sizeof(ed)) == 0);
    assert(editor_read(&ed, 0, now, EDITOR_CAPACITY) == editor_length(&ed));
    assert(memcmp(now, saved_text, editor_length(&ed)) == 0);
    assert(editor_check(&ed) == 0);
}

static void failure_case(unsigned int lines, const unsigned int *lengths, unsigned int n,
                         uint32_t cy, uint32_t cx, unsigned int *failures) {
    unsigned int total;
    make_doc(lines, lengths, n, cy, cx);
    services = 0; fail_at = 0; writes_seen = 0;
    assert(editor_render(&ed) == 0);
    total = services;
    for (unsigned int k = 1; k <= total; ++k) {
        snapshot_editor();
        services = 0; fail_at = k; writes_seen = 0;
        assert(editor_render(&ed) == -1);
        assert(services == k && writes_seen == 0); /* stops at the failing service, no TX */
        unchanged_editor();
        ++*failures;
    }
    fail_at = 0;
}

static void renderer_tests(void) {
    static const unsigned int h3c[] = {63};              /* H3-C lines */
    static const unsigned int mixed[] = {0, 1, 15, 16, 17, 79, 80, 81, 256, 300};
    static const unsigned int empty[] = {0};
    unsigned int b1 = 0, b2 = 0, cases = 0, failures = 0;
    struct { unsigned int lines; const unsigned int *len; unsigned int n; uint32_t cy, cx; } c[] = {
        {1, empty, 1, 0, 0},       /* empty document */
        {17, h3c, 1, 16, 0},       /* H3-C1 end state */
        {97, h3c, 1, 96, 0},       /* H3-C6 end state, rolled view */
        {23, h3c, 1, 22, 0},       /* exactly one full screen */
        {100, mixed, 10, 50, 0},   /* mixed lengths, middle of the document */
        {100, mixed, 10, 98, 255}, /* long cursor row, coloff > 0 */
        {64, mixed, 10, 0, 0},     /* top of the document */
    };
    for (unsigned int i = 0; i < sizeof(c) / sizeof(*c); ++i) {
        if (c[i].cx > c[i].len[c[i].cy % c[i].n]) c[i].cx = c[i].len[c[i].cy % c[i].n];
        placement_case(c[i].lines, c[i].len, c[i].n, c[i].cy, c[i].cx, &b1, &b2);
        failure_case(c[i].lines, c[i].len, c[i].n, c[i].cy, c[i].cx, &failures);
        ++cases;
    }
    /* DOCUMENT FULL with 7-digit-capable numbers: capacity-full document. */
    {
        uint32_t len = 0;
        assert(editor_init(&ed, storage, EDITOR_CAPACITY) == 0);
        while (len < EDITOR_CAPACITY) doc[len] = (len % 64U == 63U) ? '\n' : 'q', ++len;
        assert(editor_load(&ed, doc, len) == 0);
        assert(editor_goto(&ed, ed.line_count - 1U, 0) == 0);
        ed.diagnostic = EDITOR_DIAG_DOCUMENT_FULL;
        services = 0; writes_seen = 0;
        assert(editor_render(&ed) == 0 && services == expected_services() && services < MAX_SERVICES);
        {
            static const char want[] = "Used 131072/131072 | DOCUMENT FULL";
            int found = 0;
            for (unsigned int i = 0; i + sizeof(want) - 1U <= frame_length; ++i)
                if (memcmp(frame + i, want, sizeof(want) - 1U) == 0) found = 1;
            assert(found);
        }
        ++cases;
    }
    printf("PASS RXFIX3 renderer: %u documents, service count = independent formula, "
           "B1 at %u row prefixes, B2 after %u row scans, status split after Col; "
           "failure at each of %u services -> -1, no TX, document unchanged\n",
           cases, b1, b2, failures);
}

int main(void) {
    decimal_tests();
    renderer_tests();
    puts("All M2.3-RXFIX3 white-box host checks passed; no hardware execution.");
    return 0;
}
