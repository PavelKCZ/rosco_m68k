#ifndef __FAT_FILELIB_H__
#define __FAT_FILELIB_H__

#include "fat_opts.h"
#include "fat_access.h"
#include "fat_list.h"

//-----------------------------------------------------------------------------
// Defines
//-----------------------------------------------------------------------------
#ifndef SEEK_CUR
    #define SEEK_CUR    1
#endif

#ifndef SEEK_END
    #define SEEK_END    2
#endif

#ifndef SEEK_SET
    #define SEEK_SET    0
#endif

#ifndef EOF
    #define EOF         (-1)
#endif

//-----------------------------------------------------------------------------
// Structures
//-----------------------------------------------------------------------------
struct sFL_FILE;

struct cluster_lookup
{
    uint32 ClusterIdx;
    uint32 CurrentCluster;
};

typedef struct sFL_FILE
{
    uint32                  parentcluster;
    uint32                  startcluster;
    uint32                  bytenum;
    uint32                  filelength;
    int                     filelength_changed;
    char                    path[FATFS_MAX_LONG_FILENAME];
    char                    filename[FATFS_MAX_LONG_FILENAME];
    uint8                   shortfilename[11];

#ifdef FAT_CLUSTER_CACHE_ENTRIES
    uint32                  cluster_cache_idx[FAT_CLUSTER_CACHE_ENTRIES];
    uint32                  cluster_cache_data[FAT_CLUSTER_CACHE_ENTRIES];
#endif

    // Cluster Lookup
    struct cluster_lookup   last_fat_lookup;

    // Read/Write sector buffer
    uint8                   file_data_sector[FAT_SECTOR_SIZE];
    uint32                  file_data_address;
    int                     file_data_dirty;

    // File fopen flags
    uint8                   flags;
#define FILE_READ           (1 << 0)
#define FILE_WRITE          (1 << 1)
#define FILE_APPEND         (1 << 2)
#define FILE_BINARY         (1 << 3)
#define FILE_ERASE          (1 << 4)
#define FILE_CREATE         (1 << 5)

    struct fat_node         list_node;
} FL_FILE;

//-----------------------------------------------------------------------------
// FIO-S1.3-A: error reporting (see ERROR_CONTRACT.md)
//-----------------------------------------------------------------------------
// fl_last_error() returns the code of the most recent failed API call. A call
// that can fail resets it to FL_OK on entry; it is meaningful directly after a
// call that reported failure (NULL, -1, a short count, or 0 from
// fl_createdirectory).
#define FATFS_ERROR_API         1

#define FL_OK                   0
#define FL_ERR_NOT_FOUND        1   // file or path component does not exist
#define FL_ERR_EXISTS           2   // create: the name already exists
#define FL_ERR_ARG              3   // invalid argument or path
#define FL_ERR_BUSY             4   // the file is already open; or (fl_attach_media) files are
                                    // open / FAT changes are unwritten (FIO-S1.3-B); or
                                    // (fl_fcreate, fl_lookup) FAT changes are unwritten
#define FL_ERR_NO_HANDLE        5   // no free file handle
#define FL_ERR_NOT_FILE         6   // the entry exists but is not a regular file
#define FL_ERR_ACCESS           7   // not permitted by the mount or open mode
#define FL_ERR_NOT_MOUNTED      8   // no volume attached
#define FL_ERR_MOUNT            9   // fl_attach_media could not load the volume
#define FL_ERR_READ             10  // media read failure
#define FL_ERR_WRITE            11  // media write failure
#define FL_ERR_NO_SPACE         12  // no free cluster could be allocated
#define FL_ERR_DIR_FULL         13  // no directory entry space
#define FL_ERR_CHAIN            14  // the cluster chain ends before the file size;
                                    // FIO-SAVE-L1: also a corrupt directory chain
                                    // (free/reserved/bad/out-of-range link, cycle,
                                    // more than 65536 directory slots)
// FIO-SAVE-L1 additions
#define FL_ERR_AMBIGUOUS        15  // more than one directory entry matches the name,
                                    // or the matched short name is not unique
#define FL_ERR_NAME             16  // the name cannot be created (invalid, or no
                                    // unique short name ~1..~999 is available)
#define FL_ERR_NOT_DIR          17  // a path component that must be a directory is a file
#define FL_ERR_FSINFO           18  // FAT change refused: FSInfo unavailable or failed
                                    // its runtime revalidation

//-----------------------------------------------------------------------------
// Prototypes
//-----------------------------------------------------------------------------

// External
void                fl_init(void);
void                fl_attach_locks(void (*lock)(void), void (*unlock)(void));
int                 fl_attach_media(fn_diskio_read rd, fn_diskio_write wr);
void                fl_shutdown(void);

// Standard API
// FAT-DIRGROW (ZW-3): creation through fl_fopen uses the same directory-space
// checks as fl_fcreate, but fl_fopen has no guard against unwritten FAT
// changes of open files; its read-only steps may write those back.
void*               fl_fopen(const char *path, const char *modifiers);
int                 fl_fclose(void *file);   // FIO-S1.3-A: was void; 0 = success, -1 = failure
int                 fl_fflush(void *file);
int                 fl_fgetc(void *file);
char *              fl_fgets(char *s, int n, void *f);
int                 fl_fputc(int c, void *file);
int                 fl_fputs(const char * str, void *file);
int                 fl_fwrite(const void * data, int size, int count, void *file );
int                 fl_fread(void * data, int size, int count, void *file );
int                 fl_fseek(void *file , long offset , int origin );
int                 fl_fgetpos(void *file , uint32 * position);
long                fl_ftell(void *f);
int                 fl_feof(void *f);
int                 fl_remove(const char * filename);
int                 fl_last_error(void);     // FIO-S1.3-A
int                 fl_last_rollback_error(void);   // FIO-S1.3-C: secondary (cleanup) failure of the last call
#define FATFS_ROLLBACK_API      1

// Equivelant dirent.h
typedef struct fs_dir_list_status    FL_DIR;
typedef struct fs_dir_ent            fl_dirent;

FL_DIR*             fl_opendir(const char* path, FL_DIR *dir);
int                 fl_readdir(FL_DIR *dirls, fl_dirent *entry);
int                 fl_closedir(FL_DIR* dir);

// Extensions
void                fl_listdirectory(const char *path);
// FAT-DIRGROW (ZW-4): fl_createdirectory refuses FL_ERR_DIR_FULL (the parent
// cannot hold the entry: full FAT16 fixed root, or the 65536-slot directory
// bound) and FL_ERR_NO_SPACE (fewer free clusters than the parent's growth
// plus the new directory's cluster) before any write of its own. It has no
// guard against unwritten FAT changes of open files: its read-only steps may
// write those back (no zero-write guarantee; use fl_fcreate semantics for
// that). Long names that need several new parent clusters are supported.
int                 fl_createdirectory(const char *path);
int                 fl_is_dir(const char *path);

int                 fl_format(uint32 volume_sectors, const char *name);

//-----------------------------------------------------------------------------
// FIO-SAVE-L1: exclusive create, lookup and geometry
//-----------------------------------------------------------------------------
// Lookup policies (R25). STRICT: exact names; every component must be 1..255
// printable ASCII characters without " * / : < > ? \ |, not "." or "..", not
// ending in a space or a dot (FL_ERR_ARG otherwise). LEGACY_READ: STRICT
// matching plus a read-only compatibility rule: a 1-2 character extension
// right-padded with spaces to 3 characters matches a short name.
//
// Comparison model (FIO-SAVE-L1-B-R1 RV03): names are compared ASCII
// case-insensitively with an entry's ASCII long name or its printable short
// name. Non-ASCII long names are never matched through their low bytes; there
// is no Unicode support. Foreign long names whose non-ASCII characters are all
// in {U+0130, U+0131, U+017F, U+212A} ("fold-equivalent": i, i, s, k) are
// treated conservatively by mutations: fl_fopen with any write intent,
// fl_remove, fl_createdirectory and fl_fcreate refuse with FL_ERR_AMBIGUOUS
// when such a name equals the requested name or a parent component (no
// write); creating such a name is refused (FL_ERR_EXISTS). Reads (fl_fopen
// "r", fl_lookup, fl_opendir) ignore them. An entry stays reachable for
// mutation through its own short name when that alias is unambiguous.
#define FL_LOOKUP_STRICT        0
#define FL_LOOKUP_LEGACY_READ   1

// Lookup result kinds
#define FL_LOOKUP_NONE          0   // the parent directory exists; the name does not
#define FL_LOOKUP_FILE          1
#define FL_LOOKUP_DIR           2

struct fl_lookup_result
{
    int     kind;
    uint32  start_cluster;
    uint32  size;
    uint8   attr;
    uint8   sfn[11];
    uint8   legacy_match;       // the final component matched only by the padded rule
    uint8   legacy_parent;      // a parent component matched only by the padded rule
};

// Exclusive create (R12/R33): a new empty regular file and a write handle.
// Never opens, truncates or appends to an existing entry (no fallback).
// Refused WITHOUT any media write: FL_ERR_NOT_MOUNTED, FL_ERR_ACCESS,
// FL_ERR_ARG, FL_ERR_BUSY (also: unwritten FAT changes are pending),
// FL_ERR_NO_HANDLE, FL_ERR_NOT_FOUND, FL_ERR_NOT_DIR, FL_ERR_NAME, FL_ERR_EXISTS
// (any attributes), FL_ERR_AMBIGUOUS, FL_ERR_READ, FL_ERR_CHAIN,
// FL_ERR_DIR_FULL, FL_ERR_NO_SPACE (directory cannot hold or grow to hold the
// entry; FAT-DIRGROW: the complete multi-cluster requirement of long names
// and the 65536-slot directory bound are checked before any write). Later failures
// (FL_ERR_WRITE, ...) follow the S1.3 contracts and may leave metadata changes.
// Assumes serialized access (one thread, no interrupt use, medium unchanged).
void*               fl_fcreate(const char *path);
// Lookup without a handle and without any write (0 = result valid, -1 = error
// with fl_last_error(): FL_ERR_NOT_FOUND (parent missing), FL_ERR_NOT_DIR,
// FL_ERR_AMBIGUOUS, FL_ERR_READ, FL_ERR_CHAIN, FL_ERR_ARG, FL_ERR_NOT_MOUNTED,
// FL_ERR_BUSY: unwritten FAT changes are pending (FIO-SAVE-L1-B-R1 RV01; a
// traversal could otherwise write them back). Never writes, never flushes.
int                 fl_lookup(const char *path, int policy, struct fl_lookup_result *out);
// FAT-EXCHANGE (Kilo68k Stage 3B): exchange the data of two existing, closed
// regular files in the SAME directory by swapping (start cluster, file size)
// of their short directory entries. Names, long-name entries, short aliases,
// attributes and timestamps stay; no file is created, renamed or deleted; no
// FAT entry, FSInfo or data sector is written; no cluster is allocated or
// freed. Exactly two directory-sector writes, in this order:
//   W1: replacement entry <- (original start cluster, original size)
//   W2: original entry    <- (replacement start cluster, replacement size)
// Each write re-reads its sector from the medium (a same-sector W2 keeps W1),
// rewrites only the 8 bytes of FstClusHI (entry offsets 20-21), FstClusLO
// (26-27) and FileSize (28-31), writes it and reads it back. On FAT16 the
// high cluster word is always written as 0, so its bytes never change.
// Refused before any write (outcome FL_XCHG_REJECTED, error in fl_last_error):
// FL_ERR_ARG (bad path, different directories, the same file twice, also via
// an alias), FL_ERR_NOT_MOUNTED, FL_ERR_ACCESS (read-only attach; READ_ONLY,
// HIDDEN or SYSTEM file), FL_ERR_NOT_FOUND, FL_ERR_NOT_FILE, FL_ERR_NOT_DIR,
// FL_ERR_AMBIGUOUS, FL_ERR_BUSY (either file open; unwritten FAT changes),
// FL_ERR_READ, FL_ERR_CHAIN (empty file with a cluster, non-empty file without
// one, a chain that is not exactly ceil(size / cluster) valid clusters ending
// in an end mark, or two chains that share clusters).
// Not a transaction and not power-loss safe. Disjointness is checked only
// between the two files: another entry sharing a chain is not detected.
#define FL_XCHG_REJECTED        0   // refused before any write attempt
#define FL_XCHG_UNCHANGED       1   // validated; W1 not attempted (sector re-read failed)
#define FL_XCHG_EXCHANGED       2   // W1 and W2 written and read back identical
#define FL_XCHG_INCOMPLETE      3   // W1 confirmed; W2 not attempted. Both entries
                                    // reference the original chain (cross-link) and
                                    // the replacement chain has no entry
#define FL_XCHG_UNCERTAIN_W1    4   // W1 attempted, not confirmed: the replacement
                                    // entry is unknown; the original entry is untouched
#define FL_XCHG_UNCERTAIN_W2    5   // W1 confirmed, W2 attempted, not confirmed: the
                                    // original entry is unknown
// Returns 0 only for FL_XCHG_EXCHANGED, else -1; *outcome is always set.
// After INCOMPLETE or UNCERTAIN_* the caller must stop writing to the volume
// (no remove, no retry, no rollback) and have the card checked; the library
// itself keeps no write inhibit. A caller whose write callback can prove that
// it refused a call before any device write may treat UNCERTAIN_W1 as
// UNCHANGED and UNCERTAIN_W2 as INCOMPLETE; nothing else may be inferred from
// a failed write.
int                 fl_exchange(const char *original, const char *replacement, int *outcome);
// FIO-REPLACE (Stage 3D): the complete fl_exchange validation (paths, same
// directory, distinct closed regular files without READ_ONLY/HIDDEN/SYSTEM,
// exact chains, disjoint chains, no unwritten FAT changes) without any write.
// 0 = an exchange of these two files would be attempted; -1 = refused, error
// in fl_last_error (same codes as fl_exchange).
int                 fl_exchange_check(const char *a, const char *b);
// FIO-REPLACE (Stage 3D): 1 if the volume has at least 'need' free clusters,
// 0 if fewer, -1 on error (FL_ERR_NOT_MOUNTED, FL_ERR_BUSY: unwritten FAT
// changes, FL_ERR_READ). Scans the FAT from cluster 2 and stops as soon as
// 'need' free clusters are found (the whole FAT only when space is short).
// Never writes; FSInfo is not used (its count may be invalid).
int                 fl_free_clusters_at_least(uint32 need);
// Copy of the geometry of the attached volume (struct fl_geometry in
// fat_access.h). 0, or -1 with FL_ERR_ARG / FL_ERR_NOT_MOUNTED. No I/O.
int                 fl_get_geometry(struct fl_geometry *out);

// Test hooks
#ifdef FATFS_INC_TEST_HOOKS
struct fatfs*       fl_get_fs(void);
#endif

//-----------------------------------------------------------------------------
// Stdio file I/O names
//-----------------------------------------------------------------------------
#ifdef USE_FILELIB_STDIO_COMPAT_NAMES

#define FILE            FL_FILE

#define fopen(a,b)      fl_fopen(a, b)
#define fclose(a)       fl_fclose(a)
#define fflush(a)       fl_fflush(a)
#define fgetc(a)        fl_fgetc(a)
#define fgets(a,b,c)    fl_fgets(a, b, c)
#define fputc(a,b)      fl_fputc(a, b)
#define fputs(a,b)      fl_fputs(a, b)
#define fwrite(a,b,c,d) fl_fwrite(a, b, c, d)
#define fread(a,b,c,d)  fl_fread(a, b, c, d)
#define fseek(a,b,c)    fl_fseek(a, b, c)
#define fgetpos(a,b)    fl_fgetpos(a, b)
#define ftell(a)        fl_ftell(a)
#define feof(a)         fl_feof(a)
#define remove(a)       fl_remove(a)
#define mkdir(a)        fl_createdirectory(a)
#define rmdir(a)        0

#endif

#endif
