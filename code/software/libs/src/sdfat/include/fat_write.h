#ifndef __FAT_WRITE_H__
#define __FAT_WRITE_H__

#include "fat_defs.h"
#include "fat_opts.h"

//-----------------------------------------------------------------------------
// Prototypes
//-----------------------------------------------------------------------------
// FIO-S1.3-E / FAT-DIRGROW: read-only directory-space preflight; extra_clusters
// = clusters the caller allocates in the same operation (1 for mkdir, 0 for a
// new empty file)
int fatfs_dir_entry_space(struct fatfs *fs, uint32 dirCluster, char *filename, uint32 extra_clusters);
// FAT-DIRGROW (F-DG-07): primary error of the last failed fatfs_add_file_entry
// (0 = refused before any write; then use fatfs_dir_space_reason() or the I/O
// error count)
int fatfs_dir_primary_error(void);
int fatfs_add_file_entry(struct fatfs *fs, uint32 dirCluster, char *filename, char *shortfilename, uint32 startCluster, uint32 size, int dir);
int fatfs_add_free_space(struct fatfs *fs, uint32 *startCluster, uint32 clusters);
int fatfs_allocate_free_space(struct fatfs *fs, int newFile, uint32 *startCluster, uint32 size);

#endif
