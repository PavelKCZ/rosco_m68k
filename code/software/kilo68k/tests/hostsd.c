/* FIO-SAVE I2 host SD layer: the rosco_m68k SD TRAP API over an in-memory
 * disk image, with deterministic fault injection. Test-only; never linked
 * into the target. BSD-2-Clause; see ../LICENSE. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hostsd.h"

struct hostsd hsd;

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
    sd->initialized = !hsd.init_fail;
    sd->type = SD_CARD_TYPE_SDHC;
    return hsd.init_fail ? SD_INIT_IDLE_FAILED : SD_INIT_OK;
}

uint32_t SD_get_size(SDCard *sd) {
    (void)sd;
    ++hsd.size_calls;
    return hsd.csd_fail ? 0 : hsd.csd_sectors;
}

bool SD_read_block(SDCard *sd, uint32_t block, void *buf) {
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

bool SD_write_block(SDCard *sd, uint32_t block, void *buf) {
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
