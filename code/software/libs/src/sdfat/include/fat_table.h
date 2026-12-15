#ifndef __FAT_TABLE_H__
#define __FAT_TABLE_H__

#include "fat_opts.h"
#include "fat_misc.h"

//-----------------------------------------------------------------------------
// Prototypes
//-----------------------------------------------------------------------------
void    fatfs_fat_init(struct fatfs *fs);
int     fatfs_fat_purge(struct fatfs *fs);
int     fatfs_fat_dirty(struct fatfs *fs);      // FIO-S1.3-B
int     fatfs_fat_persist_before_link(struct fatfs *fs, uint32 from, uint32 to);  // FIO-S1.3-C
void    fatfs_fat_discard(struct fatfs *fs);    // FIO-S1.3-B
uint32  fatfs_find_next_cluster(struct fatfs *fs, uint32 current_cluster);
void    fatfs_set_fs_info_next_free_cluster(struct fatfs *fs, uint32 newValue);
int     fatfs_fsinfo_invalidate(struct fatfs *fs);      // FIO-S1.3-E
int     fatfs_find_blank_cluster(struct fatfs *fs, uint32 start_cluster, uint32 *free_cluster);
int     fatfs_fat_set_cluster(struct fatfs *fs, uint32 cluster, uint32 next_cluster);
int     fatfs_fat_add_cluster_to_chain(struct fatfs *fs, uint32 start_cluster, uint32 newEntry);
// FAT-DIRGROW: up to 'want' free clusters in one bounded pass (count, or -1)
int     fatfs_find_blank_clusters(struct fatfs *fs, uint32 start_cluster, uint32 want, uint32 *out, uint32 out_len);
// FAT-DIRGROW: attach initialised free clusters c[0..n-1] after 'tail';
// on failure the run is not attached, *primary holds the primary error and
// the clusters already set are released head-first
int     fatfs_fat_link_new_run(struct fatfs *fs, uint32 tail, const uint32 *c, uint32 n, int *primary);
int     fatfs_free_cluster_chain(struct fatfs *fs, uint32 start_cluster);
uint32  fatfs_count_free_clusters(struct fatfs *fs);

// FIO-SAVE-L1 (R28): FSInfo classification (made read-only at attach)
#define FATFS_FSINFO_NOT_APPLICABLE     0
#define FATFS_FSINFO_INVALID            1
#define FATFS_FSINFO_UNAVAILABLE        2
#define FATFS_FSINFO_VALID              3
#define FATFS_FSINFO_UNCLASSIFIED       4
// Error code recorded when a FAT change is refused because FSInfo is
// unavailable or failed its runtime revalidation (= FL_ERR_FSINFO)
#define FATFS_ERR_FSINFO                18
void    fatfs_fsinfo_set_state(struct fatfs *fs, int state);
int     fatfs_fsinfo_get_state(struct fatfs *fs);
// FIO-SAVE-L1-B-R1 (RV05): FSInfo location rule shared by the attach-time
// classification and the runtime revalidation. The layout is recorded by
// fatfs_init: rsvd_end_lba = first sector after the reserved area (the start
// of FAT 0, whichever FAT copy is active); bkboot = BPB_BkBootSec (0 or 0xFFFF
// = none). Without a recorded layout (e.g. after formatting) the start of the
// active FAT bounds the location.
void    fatfs_fsinfo_set_layout(struct fatfs *fs, uint32 rsvd_end_lba, uint16 bkboot);
int     fatfs_fsinfo_location_ok(struct fatfs *fs);
// FIO-SAVE-L1 (R31)
int     fatfs_fat_get_raw(struct fatfs *fs, uint32 cluster, uint32 *value);
uint32  fatfs_fat_generation(void);

#endif
