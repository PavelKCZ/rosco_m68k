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
int     fatfs_free_cluster_chain(struct fatfs *fs, uint32 start_cluster);
uint32  fatfs_count_free_clusters(struct fatfs *fs);

#endif
