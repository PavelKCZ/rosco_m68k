/* FIO-SAVE I2 host SD layer: the rosco_m68k SD TRAP API over an in-memory
 * disk image, with deterministic fault injection. Test-only; never linked
 * into the target. BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hostsd.h"

struct hostsd hsd;

/* Stage 6A.1-B: optional ordered trace of every SD call (reference
 * equivalence). Enabled by the environment variable HOSTSD_TRACE (a file
 * path, appended); never changes the behaviour of the layer. */
static FILE *trace;
static int trace_checked;

static FILE *trace_file(void) {
    if (!trace_checked) {
        const char *p = getenv("HOSTSD_TRACE");
        trace_checked = 1;
        if (p && *p) trace = fopen(p, "a");
    }
    return trace;
}

static uint32_t trace_sum(const void *data) {
    const unsigned char *b = data;
    uint32_t h = 2166136261UL;
    unsigned int i;
    for (i = 0; i < 512U; ++i) h = (h ^ b[i]) * 16777619UL;
    return h;
}

/* Marks a test-case boundary in the trace (called by the test harness). */
void hostsd_trace_mark(const char *label) {
    if (trace_file()) fprintf(trace, "# %s\n", label);
}

void hostsd_load(const char *path) {
    FILE *f = fopen(path, "rb");
    long n;
    assert(f);
    assert(fseek(f, 0, SEEK_END) == 0);
    n = ftell(f);
    assert(n > 0 && n % 512 == 0);
    rewind(f);
    free(hsd.img);
    memset(&hsd, 0, sizeof(hsd));
    hsd.img = malloc((size_t)n);
    assert(hsd.img && fread(hsd.img, 1, (size_t)n, f) == (size_t)n);
    fclose(f);
    hsd.sectors = (uint32_t)(n / 512);
    hsd.csd_sectors = hsd.sectors;
    hsd.support = 1;
    hsd.fail_write_lba = hsd.fail_read_lba = hsd.drop_write_lba = 0xFFFFFFFFUL;
}

void hostsd_save(const char *path) {
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(hsd.img, 512, hsd.sectors, f) == hsd.sectors);
    fclose(f);
}

void hostsd_free(void) { free(hsd.img); memset(&hsd, 0, sizeof(hsd)); }

bool SD_check_support(void) { return hsd.support != 0; }

SDInitStatus SD_initialize(SDCard *sd) {
    ++hsd.inits;
    if (hsd.on_init) hsd.on_init(hsd.inits);
    if (trace_file()) fprintf(trace, "I %d\n", hsd.init_fail ? 0 : 1);
    sd->initialized = !hsd.init_fail;
    sd->type = SD_CARD_TYPE_SDHC;
    return hsd.init_fail ? SD_INIT_IDLE_FAILED : SD_INIT_OK;
}

uint32_t SD_get_size(SDCard *sd) {
    (void)sd;
    ++hsd.size_calls;
    if (trace_file()) fprintf(trace, "Z %lu\n", (unsigned long)(hsd.csd_fail ? 0 : hsd.csd_sectors));
    return hsd.csd_fail ? 0 : hsd.csd_sectors;
}

static bool read_block(SDCard *sd, uint32_t block, void *buf);

bool SD_read_block(SDCard *sd, uint32_t block, void *buf) {
    bool ok = read_block(sd, block, buf);
    if (trace_file())
        fprintf(trace, "R %lu %d %08lx\n", (unsigned long)block, ok ? 1 : 0,
                (unsigned long)(ok ? trace_sum(buf) : 0));
    return ok;
}

static bool read_block(SDCard *sd, uint32_t block, void *buf) {
    assert(sd && buf);
    ++hsd.reads;
    if (hsd.read_log_count < HOSTSD_LOG) hsd.read_log[hsd.read_log_count++] = block;
    if (block > hsd.max_read || hsd.reads == 1) hsd.max_read = block;
    if (block >= hsd.sectors) { ++hsd.out_of_range_reads; return false; }
    if (block == hsd.fail_read_lba) return false;
    if (hsd.fail_read_at && hsd.reads == hsd.fail_read_at) return false;
    memcpy(buf, hsd.img + (size_t)block * 512U, 512);
    if (hsd.corrupt_next_read_lba_valid && block == hsd.corrupt_next_read_lba) {
        ((unsigned char *)buf)[hsd.corrupt_offset] ^= 0x5A;
        hsd.corrupt_next_read_lba_valid = 0;
    }
    return true;
}

static bool write_block(SDCard *sd, uint32_t block, void *buf);

bool SD_write_block(SDCard *sd, uint32_t block, void *buf) {
    uint32_t sum = trace_file() ? trace_sum(buf) : 0;
    bool ok = write_block(sd, block, buf);
    if (trace) fprintf(trace, "W %lu %d %08lx\n", (unsigned long)block, ok ? 1 : 0, (unsigned long)sum);
    return ok;
}

static bool write_block(SDCard *sd, uint32_t block, void *buf) {
    assert(sd && buf);
    ++hsd.writes;
    if (hsd.write_log_count < HOSTSD_LOG) hsd.write_log[hsd.write_log_count++] = block;
    if (block >= hsd.sectors) { ++hsd.out_of_range_writes; return false; }
    if (block == hsd.fail_write_lba || (hsd.fail_write_at && hsd.writes == hsd.fail_write_at))
        return false;
    if (block == hsd.drop_write_lba || (hsd.drop_write_at && hsd.writes == hsd.drop_write_at))
        return true;                       /* reported success, nothing stored */
    memcpy(hsd.img + (size_t)block * 512U, buf, 512);
    if (hsd.l3_corrupt_at && hsd.writes == hsd.l3_corrupt_at) {
        hsd.corrupt_next_read_lba = block;
        hsd.corrupt_next_read_lba_valid = 1;
    }
    if (hsd.l3_readfail_at && hsd.writes == hsd.l3_readfail_at) hsd.fail_read_lba = block;
    if (hsd.arm_rf_at && hsd.writes == hsd.arm_rf_at) hsd.fail_read_lba = hsd.arm_rf_lba;
    return true;
}
