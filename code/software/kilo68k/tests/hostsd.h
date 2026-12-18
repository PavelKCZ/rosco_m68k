/* FIO-SAVE I2 host SD layer (test-only). BSD-2-Clause; see ../LICENSE. */
#ifndef KILO68K_HOSTSD_H
#define KILO68K_HOSTSD_H
#include <stdint.h>
#include <sdfat.h>

#define HOSTSD_LOG 64
struct hostsd {
    unsigned char *img;
    uint32_t sectors;
    uint32_t csd_sectors;       /* SD_get_size result */
    int csd_fail, support, init_fail;
    uint32_t inits, size_calls, reads, writes;
    uint32_t max_read, out_of_range_reads, out_of_range_writes;
    uint32_t read_log[HOSTSD_LOG], read_log_count;
    uint32_t write_log[HOSTSD_LOG], write_log_count;
    /* faults (0 / 0xFFFFFFFF = off) */
    uint32_t fail_write_at, fail_write_lba;    /* SD_write_block returns false */
    uint32_t drop_write_at, drop_write_lba;    /* returns true, nothing stored */
    uint32_t l3_corrupt_at;                    /* the next read of that block is corrupted */
    uint32_t l3_readfail_at;                   /* reads of that block fail afterwards */
    uint32_t fail_read_at, fail_read_lba;
    uint32_t arm_rf_at, arm_rf_lba;            /* Stage 3D: after write N, reads of LBA fail */
    uint32_t corrupt_next_read_lba, corrupt_offset;
    int corrupt_next_read_lba_valid;
    void (*on_init)(uint32_t init_number);     /* e.g. change the medium between phases */
};
extern struct hostsd hsd;
void hostsd_load(const char *path);
void hostsd_save(const char *path);
void hostsd_free(void);
void hostsd_trace_mark(const char *label);   /* Stage 6A.1-B trace boundary */
#endif
