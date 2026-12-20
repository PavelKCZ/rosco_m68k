#ifndef __FAT_ACCESS_H__
#define __FAT_ACCESS_H__

#include "fat_defs.h"
#include "fat_opts.h"

//-----------------------------------------------------------------------------
// Defines
//-----------------------------------------------------------------------------
#define FAT_INIT_OK                         0
#define FAT_INIT_MEDIA_ACCESS_ERROR         (-1)
#define FAT_INIT_INVALID_SECTOR_SIZE        (-2)
#define FAT_INIT_INVALID_SIGNATURE          (-3)
#define FAT_INIT_ENDIAN_ERROR               (-4)
#define FAT_INIT_WRONG_FILESYS_TYPE         (-5)
#define FAT_INIT_WRONG_PARTITION_TYPE       (-6)
#define FAT_INIT_STRUCT_PACKING             (-7)
#define FAT_INIT_BUSY                       (-8)    // FIO-S1.3-B: attach refused (open handles / unwritten FAT)

#define FAT_DIR_ENTRIES_PER_SECTOR          (FAT_SECTOR_SIZE / FAT_DIR_ENTRY_SIZE)

//-----------------------------------------------------------------------------
// Function Pointers
//-----------------------------------------------------------------------------
typedef int (*fn_diskio_read) (uint32 sector, uint8 *buffer, uint32 sector_count);
typedef int (*fn_diskio_write)(uint32 sector, uint8 *buffer, uint32 sector_count);

//-----------------------------------------------------------------------------
// Structures
//-----------------------------------------------------------------------------
struct disk_if
{
    // User supplied function pointers for disk IO
    fn_diskio_read          read_media;
    fn_diskio_write         write_media;
};

// Forward declaration
struct fat_buffer;

struct fat_buffer
{
    uint8                   sector[FAT_SECTOR_SIZE * FAT_BUFFER_SECTORS];
    uint32                  address;
    int                     dirty;
    uint8 *                 ptr;

    // Next in chain of sector buffers
    struct fat_buffer       *next;
};

typedef enum eFatType
{
    FAT_TYPE_16,
    FAT_TYPE_32
} tFatType;

struct fatfs
{
    // Filesystem globals
    uint8                   sectors_per_cluster;
    uint32                  cluster_begin_lba;
    uint32                  rootdir_first_cluster;
    uint32                  rootdir_first_sector;
    uint32                  rootdir_sectors;
    uint32                  fat_begin_lba;
    uint16                  fs_info_sector;
    uint32                  lba_begin;
    uint32                  fat_sectors;
    uint32                  next_free_cluster;
    uint16                  root_entry_count;
    uint16                  reserved_sectors;
    uint8                   num_of_fats;
    tFatType                fat_type;

    // Disk/Media API
    struct disk_if          disk_io;

    // [Optional] Thread Safety
    void                    (*fl_lock)(void);
    void                    (*fl_unlock)(void);

    // Working buffer
    struct fat_buffer        currentsector;

    // FAT Buffer
    struct fat_buffer        *fat_buffer_head;
    struct fat_buffer        fat_buffers[FAT_BUFFERS];
};

struct fs_dir_list_status
{
    uint32                  sector;
    uint32                  cluster;
    uint8                   offset;
};

struct fs_dir_ent
{
    char                    filename[FATFS_MAX_LONG_FILENAME];
    uint8                   is_dir;
    uint32                  cluster;
    uint32                  size;

#if FATFS_INC_TIME_DATE_SUPPORT
    uint16                  access_date;
    uint16                  write_time;
    uint16                  write_date;
    uint16                  create_date;
    uint16                  create_time;
#endif
};

//-----------------------------------------------------------------------------
// Prototypes
//-----------------------------------------------------------------------------
int     fatfs_init(struct fatfs *fs);
uint32  fatfs_lba_of_cluster(struct fatfs *fs, uint32 Cluster_Number);
int     fatfs_sector_reader(struct fatfs *fs, uint32 Startcluster, uint32 offset, uint8 *target);
int     fatfs_sector_read(struct fatfs *fs, uint32 lba, uint8 *target, uint32 count);
int     fatfs_sector_write(struct fatfs *fs, uint32 lba, uint8 *target, uint32 count);
int     fatfs_read_sector(struct fatfs *fs, uint32 cluster, uint32 sector, uint8 *target);
int     fatfs_write_sector(struct fatfs *fs, uint32 cluster, uint32 sector, uint8 *target);
void    fatfs_show_details(struct fatfs *fs);
uint32  fatfs_get_root_cluster(struct fatfs *fs);
uint32  fatfs_get_file_entry(struct fatfs *fs, uint32 Cluster, char *nametofind, STRUCT_PACKED_VOLATILE struct fat_dir_entry *sfEntry);
int     fatfs_sfn_exists(struct fatfs *fs, uint32 Cluster, char *shortname);
int     fatfs_update_file_length(struct fatfs *fs, uint32 Cluster, char *shortname, uint32 fileLength);
int     fatfs_update_file_entry(struct fatfs *fs, uint32 Cluster, char *shortname, uint32 startCluster, uint32 fileLength); // FIO-S1.3-C
int     fatfs_mark_file_deleted(struct fatfs *fs, uint32 Cluster, char *shortname);
void    fatfs_list_directory_start(struct fatfs *fs, struct fs_dir_list_status *dirls, uint32 StartCluster);
int     fatfs_list_directory_next(struct fatfs *fs, struct fs_dir_list_status *dirls, struct fs_dir_ent *entry);
int     fatfs_update_timestamps(STRUCT_PACKED_VOLATILE struct fat_dir_entry *directoryEntry, int create, int modify, int access);

// FIO-S1.3-A: media I/O failure record. Every failed media read or write made
// through the volume's callbacks is counted here (fat_filelib.c installs the
// recording wrappers). Callers take a snapshot of the count before an
// operation; a changed count means "I/O failure", which distinguishes it from a
// valid end-of-chain, end-of-directory or not-found result. The record is kept
// outside struct fatfs so that the structure layout is unchanged.
void    fatfs_io_error_note(int code);
uint32  fatfs_io_error_count(void);
int     fatfs_io_error_last(void);
// FIO-S1.3-D: cleanup (rollback) failure record; first failure since the reset
void    fatfs_cleanup_failure_note(uint32 io_before);
uint32  fatfs_cleanup_failure_count(void);
int     fatfs_cleanup_failure_first(void);   // media error code, or 0 = logical failure
void    fatfs_cleanup_failure_reset(void);

// FIO-SAVE-L1: library error codes used below fat_filelib (equal to FL_ERR_*)
#define FATFS_ERR_READ                  10
#define FATFS_ERR_WRITE                 11  // FAT-DIRGROW (= FL_ERR_WRITE)
#define FATFS_ERR_NO_SPACE              12
#define FATFS_ERR_DIR_FULL              13
#define FATFS_ERR_CHAIN                 14
#define FATFS_ERR_AMBIGUOUS             15

// FIO-SAVE-L1 (R25): lookup policies
#define FATFS_LOOKUP_STRICT             0   // exact names only (all mutations)
#define FATFS_LOOKUP_LEGACY_READ        1   // + padded short-extension queries (reads)
#define FATFS_LOOKUP_CREATE             2   // STRICT + conservative foreign-name collisions
// FIO-SAVE-L1-B-R1 (RV03): selection of an existing entry (or a path
// component) for a mutation: STRICT matching, and any OTHER entry whose
// foreign long name equals the name under the fold model (fat_misc.c) makes
// the name ambiguous (FATFS_ERR_AMBIGUOUS), even if no exact match exists
#define FATFS_LOOKUP_MUTATE             3

// FIO-SAVE-L1 (R31): checked directory traversal. Loads sector 'offset' of the
// directory starting at 'cluster' (0 = FAT16 fixed root) into currentsector.
// Returns 1, or 0 at the end of the directory; on a read failure, a corrupt
// chain link (free, reserved, bad or out-of-range value) or a directory larger
// than 65536 physical slots it returns 0 AND records FL_ERR_READ/FL_ERR_CHAIN in
// the I/O error count (callers distinguish the two as with S1.3-A).
#define FATFS_DIR_MAX_SLOTS             65536
int     fatfs_dir_sector(struct fatfs *fs, uint32 cluster, uint32 offset);
// Number of valid 32-byte slots in that sector (FAT16 root: declared entry count)
int     fatfs_dir_slots(struct fatfs *fs, uint32 cluster, uint32 offset);
// Stage 6A.4-D: slots of that sector (already in currentsector) that precede
// the end-of-directory marker; *end = 1 if the marker is in this sector. With
// FATFS_DIR_EOD == 0 identical to fatfs_dir_slots (and *end stays 0).
int     fatfs_dir_live_slots(struct fatfs *fs, uint32 cluster, uint32 offset, int *end);
// FAT-DIRGROW: cluster at chain index 'idx' of the directory chain starting at
// 'start' through the same checked walk (cycle and link checks): 1 = found,
// 0 = the chain ends before idx, -1 = error recorded in the I/O error count
int     fatfs_dir_chain_cluster(struct fatfs *fs, uint32 start, uint32 idx, uint32 *out);

// FIO-SAVE-L1 (R14/R25): complete-directory lookup. Returns 1 for exactly one
// match (copied to sfEntry; *legacy = 1 if it matched only through the
// read-only padded rule), 0 for no match, -1 on error with *err =
// FATFS_ERR_READ, FATFS_ERR_CHAIN or FATFS_ERR_AMBIGUOUS (two or more matches,
// a matched short name that is not unique in the directory, or with
// FATFS_LOOKUP_MUTATE any fold-equivalent foreign long name).
int     fatfs_lookup_entry(struct fatfs *fs, uint32 Cluster, const char *name, int policy,
                           STRUCT_PACKED_VOLATILE struct fat_dir_entry *sfEntry, int *legacy, int *err);
// FIO-SAVE-L1 (R30): namespace occupancy for SFN generation. Scans the whole
// directory once. *raw_used = 1 if any in-use entry has this exact 11-byte SFN
// or a valid ASCII long name equal to its display form. If tails != NULL, marks
// tails[n] (1..FATFS_SFN_TAIL_MAX) for every numeric tail candidate of 'basis'
// that is occupied (by an SFN or by a long name). Returns 1, or 0 on error
// (recorded in the I/O error count).
int     fatfs_sfn_occupancy(struct fatfs *fs, uint32 Cluster, const char *basis, int *raw_used, uint8 *tails);

// FIO-SAVE-L1 (D13): logical reason (FATFS_ERR_DIR_FULL or FATFS_ERR_NO_SPACE)
// of the last directory-space failure without a media error (fat_write.c)
int     fatfs_dir_space_reason(void);

// FIO-SAVE-L1 (R15/R27/R28): read-only snapshot of the mounted geometry
struct fl_geometry
{
    uint32 generation;            // attach event counter (0 = none); not a media identity
    uint8  writable;              // attached with a write callback
    uint8  shutdown_since_attach; // fl_shutdown was called after this attach
    uint8  fat_type;              // 16 or 32
    uint8  mbr_layout;            // 1 = partition entry 1 used, 0 = volume at LBA 0
    uint8  part_type;             // sector 0 byte 450 as read
    uint32 part_lba, part_count;  // partition entry 1 (raw)
    uint32 lba_begin;             // volume start (BPB sector)
    uint32 total_sectors;         // BPB total sectors
    uint16 bytes_per_sector;      // 512
    uint8  sectors_per_cluster;
    uint16 reserved_sectors;
    uint8  num_fats_bpb;          // BPB number of FATs
    uint8  fat_copies_maintained; // copies the library writes
    uint16 ext_flags;             // FAT32 BPB_ExtFlags (0 for FAT16)
    uint8  active_fat;            // active copy (mirroring disabled), else 0
    uint8  mirrored;              // 1 = all copies maintained
    uint32 fat_sectors;           // per copy
    uint32 fat_region_lba;        // copy 0 (lba_begin + reserved)
    uint32 fat_active_lba;        // first copy the library reads and writes
    uint32 root_lba, root_sectors;// FAT16 fixed root (absolute), else 0
    uint16 root_entry_count;      // FAT16 declared root entries
    uint32 root_cluster;          // FAT32 root cluster, else 0
    uint32 data_lba;              // LBA of cluster 2
    uint32 count_of_clusters;     // from the BPB
    uint32 max_cluster;           // highest valid cluster number (below 0xFFF0 / 0x0FFFFFF0, R1 RV02)
    uint16 fsinfo_sector;         // BPB value (FAT32)
    uint8  fsinfo_state;          // FATFS_FSINFO_* (fat_table.h)
    uint16 backup_boot_sector;    // FAT32 BPB value, else 0
    uint16 raw_fatsz16, raw_rootentcnt, raw_totsec16;
};
// Snapshot handling (fat_access.c); valid only after a successful fatfs_init
void    fatfs_geometry_invalidate(void);
int     fatfs_geometry_get(struct fl_geometry *out);    // 1 valid, 0 invalid
void    fatfs_geometry_set_attach(uint32 generation, int writable);
void    fatfs_geometry_note_shutdown(void);

// FIO-S1.3-B: highest valid cluster number of the volume last initialised by
// fatfs_init (kept outside struct fatfs; falls back to the FAT capacity for a
// structure that fatfs_init did not initialise).
uint32  fatfs_max_cluster(struct fatfs *fs);
void    fatfs_clear_cluster_limit(struct fatfs *fs);

#endif
