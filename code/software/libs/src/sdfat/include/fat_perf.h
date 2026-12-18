//-----------------------------------------------------------------------------
// Kilo68k Stage 6A.1-B: optional performance counters of the library.
//
// Compiled in only with -DKILO_PERF. Without it every macro expands to
// ((void)0) and the library is unchanged. The counters never cause media
// access and never influence control flow.
//
// Media request counters (rd_*/wr_*) count the LOGICAL requests the library
// passes to the user media callbacks (calls, sectors, failed calls). They are
// classified by purpose into mutually exclusive classes whose sector sums
// equal rd_sectors / wr_sectors:
//   ATTACH  requests made inside fatfs_init (MBR, BPB) during fl_attach_media
//   RSVD    other requests below the active FAT (FAT32 FSInfo)
//   FAT     the FAT region
//   DIR     FAT16 fixed root, and every data-region request not tagged as
//           file data (directory sectors, directory entry updates, new
//           directory clusters, fl_exchange entry writes and re-reads)
//   DATA    file content read by _read_sectors / written by _write_sectors
// Other counters are event counts (see the Stage 6A.1-B report).
//-----------------------------------------------------------------------------
#ifndef __FAT_PERF_H__
#define __FAT_PERF_H__

#ifdef KILO_PERF

#define FATFS_PERF_ATTACH   0
#define FATFS_PERF_RSVD     1
#define FATFS_PERF_FAT      2
#define FATFS_PERF_DIR      3
#define FATFS_PERF_DATA     4
#define FATFS_PERF_CLASSES  5

// Request tags (fatfs_perf_tag): 0 = classify by region, 1 = attach, 2 = file data
#define FATFS_PERF_TAG_REGION 0
#define FATFS_PERF_TAG_ATTACH 1
#define FATFS_PERF_TAG_DATA   2

struct fatfs_perf
{
    unsigned long rd_calls, rd_sectors, rd_fail;        // logical read requests
    unsigned long wr_calls, wr_sectors, wr_fail;        // logical write requests
    unsigned long rd_class[FATFS_PERF_CLASSES];         // read sectors by class
    unsigned long wr_class[FATFS_PERF_CLASSES];         // write sectors by class
    unsigned long attach;                               // fl_attach_media calls
    unsigned long dir_reads, dir_hits;                  // fatfs_dir_sector: read requested / buffer reused
    unsigned long lookups, lookup_passes;               // fatfs_lookup_entry calls / directory passes
    unsigned long path_res;                             // _open_directory calls
    unsigned long fat_hits, fat_loads, fat_load_sectors;// FAT window cache
    unsigned long fat_wb, fat_wb_sectors;               // FAT window write-backs (sectors incl. copies)
    unsigned long alloc_entries;                        // FAT entries examined by free-cluster searches
    unsigned long freecnt_entries;                      // FAT entries examined by fl_free_clusters_at_least
    unsigned long next_cluster, fat_raw;                // chain steps: fatfs_find_next_cluster / fatfs_fat_get_raw
    unsigned long xchg, xchg_check, remove;             // fl_exchange / fl_exchange_check / fl_remove calls
};

extern struct fatfs_perf fatfs_perf;
extern unsigned char fatfs_perf_tag;

#define FATFS_PERF_INC(f)       (fatfs_perf.f++)
#define FATFS_PERF_ADD(f, n)    (fatfs_perf.f += (unsigned long)(n))
#define FATFS_PERF_TAG(t)       (fatfs_perf_tag = (unsigned char)(t))

#else

#define FATFS_PERF_INC(f)       ((void)0)
#define FATFS_PERF_ADD(f, n)    ((void)0)
#define FATFS_PERF_TAG(t)       ((void)0)

#endif

#endif
