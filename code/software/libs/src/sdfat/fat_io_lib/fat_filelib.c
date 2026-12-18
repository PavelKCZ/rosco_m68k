//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
//                            FAT16/32 File IO Library
//                                    V2.6
//                              Ultra-Embedded.com
//                            Copyright 2003 - 2012
//
//                         Email: admin@ultra-embedded.com
//
//                                License: GPL
//   If you would like a version with a more permissive license for use in
//   closed source commercial applications please contact me for details.
//-----------------------------------------------------------------------------
//
// This file is part of FAT File IO Library.
//
// FAT File IO Library is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// FAT File IO Library is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with FAT File IO Library; if not, write to the Free Software
// Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
#include <stdlib.h>
#include <string.h>
#include "fat_defs.h"
#include "fat_access.h"
#include "fat_table.h"
#include "fat_write.h"
#include "fat_misc.h"
#include "fat_string.h"
#include "fat_filelib.h"
#include "fat_cache.h"
#include "fat_format.h"
#include "fat_perf.h"

//-----------------------------------------------------------------------------
// Locals
//-----------------------------------------------------------------------------
static FL_FILE            _files[FATFS_MAX_OPEN_FILES];
static int                _filelib_init = 0;
static int                _filelib_valid = 0;
static struct fatfs       _fs;
static struct fat_list    _open_file_list;
static struct fat_list    _free_file_list;

//-----------------------------------------------------------------------------
// FIO-S1.3-A: error state (see ERROR_CONTRACT.md)
//-----------------------------------------------------------------------------
static int                _fl_last_error = FL_OK;
static uint32             _fl_attach_generation = 0;   // FIO-SAVE-L1 (R27)
static fn_diskio_read     _user_read_media;
static fn_diskio_write    _user_write_media;

#define FL_SET_ERROR(code)  do { _fl_last_error = (code); } while (0)

// FIO-S1.3-D: every public call that can fail starts with both error states
// cleared: fl_last_error and fl_last_rollback_error (see ERROR_CONTRACT.md)
#define FL_RESET_ERRORS()   do { _fl_last_error = FL_OK; fatfs_cleanup_failure_reset(); } while (0)

// Error code for a failure detected after snapshot 'io': the media error if a
// media access failed since the snapshot, otherwise the logical code.
static int _fl_error_since(uint32 io, int logical)
{
    return (fatfs_io_error_count() != io) ? fatfs_io_error_last() : logical;
}

#ifdef KILO_PERF
// Kilo68k Stage 6A.1-B: logical media requests by purpose (fat_perf.h)
struct fatfs_perf fatfs_perf;
unsigned char fatfs_perf_tag;

static void _fl_perf_request(int write, uint32 sector, uint32 count)
{
    int cls;

    if (fatfs_perf_tag == FATFS_PERF_TAG_ATTACH)
        cls = FATFS_PERF_ATTACH;
    else if (sector < _fs.fat_begin_lba)
        cls = FATFS_PERF_RSVD;
    else if (sector < _fs.cluster_begin_lba)
        cls = FATFS_PERF_FAT;
    else if (fatfs_perf_tag == FATFS_PERF_TAG_DATA &&
             !(_fs.fat_type == FAT_TYPE_16 && sector < _fs.cluster_begin_lba + _fs.rootdir_sectors))
        cls = FATFS_PERF_DATA;
    else
        cls = FATFS_PERF_DIR;

    if (write)
    {
        fatfs_perf.wr_calls++;
        fatfs_perf.wr_sectors += count;
        fatfs_perf.wr_class[cls] += count;
    }
    else
    {
        fatfs_perf.rd_calls++;
        fatfs_perf.rd_sectors += count;
        fatfs_perf.rd_class[cls] += count;
    }
}
#endif

// Media callbacks installed by fl_attach_media: they record every failure.
static int _fl_media_read(uint32 sector, uint8 *buffer, uint32 sector_count)
{
#ifdef KILO_PERF
    _fl_perf_request(0, sector, sector_count);
#endif
    if (_user_read_media(sector, buffer, sector_count))
        return 1;
    FATFS_PERF_INC(rd_fail);
    fatfs_io_error_note(FL_ERR_READ);
    return 0;
}

static int _fl_media_write(uint32 sector, uint8 *buffer, uint32 sector_count)
{
#ifdef KILO_PERF
    _fl_perf_request(1, sector, sector_count);
#endif
    if (_user_write_media(sector, buffer, sector_count))
        return 1;
    FATFS_PERF_INC(wr_fail);
    fatfs_io_error_note(FL_ERR_WRITE);
    return 0;
}

//-----------------------------------------------------------------------------
// fl_last_error: error code of the most recent failed API call
//-----------------------------------------------------------------------------
int fl_last_error(void)
{
    return _fl_last_error;
}

//-----------------------------------------------------------------------------
// FIO-S1.3-C/D: fl_last_rollback_error: FL_OK, or the error of the first
// cleanup step (undoing a cluster allocation, in a file or a directory) that
// failed since the start of the most recent public call that resets the
// errors (FL_RESET_ERRORS). The primary error stays in fl_last_error.
//-----------------------------------------------------------------------------
int fl_last_rollback_error(void)
{
    int code;

    if (!fatfs_cleanup_failure_count())
        return FL_OK;

    code = fatfs_cleanup_failure_first();
    return code ? code : FL_ERR_CHAIN;
}

//-----------------------------------------------------------------------------
// Macros
//-----------------------------------------------------------------------------

// Macro for checking if file lib is initialised
#define CHECK_FL_INIT()     { if (_filelib_init==0) fl_init(); }

#define FL_LOCK(a)          do { if ((a)->fl_lock) (a)->fl_lock(); } while (0)
#define FL_UNLOCK(a)        do { if ((a)->fl_unlock) (a)->fl_unlock(); } while (0)

//-----------------------------------------------------------------------------
// Local Functions
//-----------------------------------------------------------------------------
static void                _fl_init();
static int                 _flush_data(FL_FILE *file);
static int                 _close_file(FL_FILE *file);
static int                 _commit_file(FL_FILE *file, int *perr);
#if FATFS_INC_WRITE_SUPPORT
static int                 _truncate_to_zero(FL_FILE *file);
static int                 _fl_prepare_name(uint32 parent, const char *name, char *sfn_out);
#endif

//-----------------------------------------------------------------------------
// _allocate_file: Find a slot in the open files buffer for a new file
//-----------------------------------------------------------------------------
static FL_FILE* _allocate_file(void)
{
    // Allocate free file
    struct fat_node *node = fat_list_pop_head(&_free_file_list);

    // Add to open list
    if (node)
        fat_list_insert_last(&_open_file_list, node);

    return fat_list_entry(node, FL_FILE, list_node);
}
//-----------------------------------------------------------------------------
// _check_file_open: Returns true if the file is already open
//-----------------------------------------------------------------------------
static int _check_file_open(FL_FILE* file)
{
    struct fat_node *node;

    // Compare open files
    fat_list_for_each(&_open_file_list, node)
    {
        FL_FILE* openFile = fat_list_entry(node, FL_FILE, list_node);

        // If not the current file
        if (openFile != file)
        {
            // Compare path and name
            if ( (fatfs_compare_names(openFile->path,file->path)) && (fatfs_compare_names(openFile->filename,file->filename)) )
                return 1;
        }
    }

    return 0;
}
//-----------------------------------------------------------------------------
// FIO-S1.3-E: _check_entry_open: 1 if another open handle refers to the same
// directory entry (same parent directory, same 8.3 name). A file can be reached
// by its long and by its short name, so the name comparison above is not enough.
//-----------------------------------------------------------------------------
static int _check_entry_open(FL_FILE* file)
{
    struct fat_node *node;

    fat_list_for_each(&_open_file_list, node)
    {
        FL_FILE* openFile = fat_list_entry(node, FL_FILE, list_node);

        if (openFile != file && openFile->parentcluster == file->parentcluster)
        {
            int i = 0;

            while (i < FAT_SFN_SIZE_FULL && openFile->shortfilename[i] == file->shortfilename[i])
                i++;
            if (i == FAT_SFN_SIZE_FULL)
                return 1;
        }
    }

    return 0;
}
//-----------------------------------------------------------------------------
// _free_file: Free open file handle
//-----------------------------------------------------------------------------
static void _free_file(FL_FILE* file)
{
    // Remove from open list
    fat_list_remove(&_open_file_list, &file->list_node);

    // Add to free list
    fat_list_insert_last(&_free_file_list, &file->list_node);
}

//-----------------------------------------------------------------------------
//                                Low Level
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// _open_directory: Cycle through path string to find the start cluster
// address of the highest subdir.
//-----------------------------------------------------------------------------
static int _open_directory(char *path, uint32 *pathCluster, int policy, int *legacy_parent)
{
    int levels;
    int sublevel;
    static char currentfolder[FATFS_MAX_LONG_FILENAME];
    struct fat_dir_entry sfEntry;
    uint32 startcluster;

    FATFS_PERF_INC(path_res);

    if (legacy_parent)
        *legacy_parent = 0;

    // Set starting cluster to root cluster
    startcluster = fatfs_get_root_cluster(&_fs);

    // Find number of levels
    levels = fatfs_total_path_levels(path);

    // Cycle through each level and get the start sector
    for (sublevel=0;sublevel<(levels+1);sublevel++)
    {
        int legacy = 0, err = 0, r;

        // FIO-SAVE-L1 (D10): an over-long component is an error, never truncated
        if (fatfs_get_substring(path, sublevel, currentfolder, sizeof(currentfolder)) == -1)
        {
            FL_SET_ERROR(FL_ERR_ARG);
            return 0;
        }

        // FIO-SAVE-L1 (R25): STRICT syntax for STRICT and MUTATE components;
        // LEGACY_READ keeps only the padded compatibility form beyond STRICT
        if (policy == FATFS_LOOKUP_LEGACY_READ ? !fatfs_component_valid_legacy(currentfolder)
                                               : !fatfs_component_valid(currentfolder))
        {
            FL_SET_ERROR(FL_ERR_ARG);
            return 0;
        }

        // Find clusteraddress for folder (currentfolder): complete-directory lookup
        r = fatfs_lookup_entry(&_fs, startcluster, currentfolder, policy, &sfEntry, &legacy, &err);
        if (r < 0)
        {
            // FIO-S1.3-A / FIO-SAVE-L1: read, chain and ambiguity errors are not "not found"
            FL_SET_ERROR(err);
            return 0;
        }
        if (r == 0)
        {
            FL_SET_ERROR(FL_ERR_NOT_FOUND);
            return 0;
        }

        // Check entry is folder
        if (!fatfs_entry_is_dir(&sfEntry))
        {
            // FIO-SAVE-L1: a file used as a directory component
            FL_SET_ERROR(FL_ERR_NOT_DIR);
            return 0;
        }

        if (legacy && legacy_parent)
            *legacy_parent = 1;
        startcluster = ((FAT_HTONS((uint32)sfEntry.FstClusHI))<<16) + FAT_HTONS(sfEntry.FstClusLO);

        // FIO-SAVE-L1 (R31): a subdirectory never starts at cluster 0 or 1
        // (0 would silently alias the FAT16 fixed root)
        if (startcluster < 2)
        {
            FL_SET_ERROR(FL_ERR_CHAIN);
            return 0;
        }
    }

    *pathCluster = startcluster;
    return 1;
}
//-----------------------------------------------------------------------------
// _create_directory: Cycle through path string and create the end directory
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
static int _create_directory(char *path)
{
    FL_FILE* file;
    int i;
    int err;
    uint32 io;

    // No write access?
    if (!_fs.disk_io.write_media)
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return 0;
    }

    // Allocate a new file handle
    file = _allocate_file();
    if (!file)
    {
        FL_SET_ERROR(FL_ERR_NO_HANDLE);
        return 0;
    }

    // Clear filename
    memset(file->path, '\0', sizeof(file->path));
    memset(file->filename, '\0', sizeof(file->filename));

    // Split full path into filename and directory path
    if (fatfs_split_path((char*)path, file->path, sizeof(file->path), file->filename, sizeof(file->filename)) == -1)
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_ARG);
        return 0;
    }

    // Check if file already open
    if (_check_file_open(file))
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_BUSY);
        return 0;
    }

    // If file is in the root dir
    if (file->path[0] == 0)
        file->parentcluster = fatfs_get_root_cluster(&_fs);
    else
    {
        // Find parent directory start cluster (sets the error code);
        // FIO-SAVE-L1-B-R1 (RV03): components resolved for a mutation
        if (!_open_directory(file->path, &file->parentcluster, FATFS_LOOKUP_MUTATE, NULL))
        {
            _free_file(file);
            return 0;
        }
    }

    // FIO-SAVE-L1 (R25/D-dir): STRICT name, existence and short-name selection
    // BEFORE any cluster is allocated or written
    if (!fatfs_component_valid(file->filename) ||
        !_fl_prepare_name(file->parentcluster, file->filename, (char *)file->shortfilename))
    {
        err = fatfs_component_valid(file->filename) ? _fl_last_error : FL_ERR_ARG;
        _free_file(file);
        FL_SET_ERROR(err);
        return 0;
    }

    // FIO-S1.3-E (W20): a full FAT16 fixed root is detected before any cluster
    // is allocated for the new directory. FAT-DIRGROW (OD-DG-3): the preflight
    // also requires the parent's growth clusters plus the child's cluster
    // (extra_clusters = 1), also when the parent needs no growth (N = 0)
    io = fatfs_io_error_count();
    if (!fatfs_dir_entry_space(&_fs, file->parentcluster, (char*)file->filename, 1))
    {
        _free_file(file);
        FL_SET_ERROR(_fl_error_since(io, fatfs_dir_space_reason()));
        return 0;
    }

    file->startcluster = 0;

    // Create the file space for the folder (at least one clusters worth!)
    io = fatfs_io_error_count();
    if (!fatfs_allocate_free_space(&_fs, 1, &file->startcluster, 1))
    {
        _free_file(file);
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_NO_SPACE));
        return 0;
    }

    // Erase new directory cluster
    memset(file->file_data_sector, 0x00, FAT_SECTOR_SIZE);
    for (i=0;i<_fs.sectors_per_cluster;i++)
    {
        io = fatfs_io_error_count();
        if (!fatfs_write_sector(&_fs, file->startcluster, i, file->file_data_sector))
        {
            err = _fl_error_since(io, FL_ERR_WRITE);
            goto fail_free_chain;
        }
    }

    // FIO-SAVE-L1: the short name was chosen by _fl_prepare_name above

    // FIO-S1.3-C (W18): the directory cluster must be in the FAT on the medium
    // before an entry references it
    io = fatfs_io_error_count();
    if (!fatfs_fat_purge(&_fs))
    {
        err = _fl_error_since(io, FL_ERR_WRITE);
        goto fail_free_chain;
    }

    // Add file to disk
    io = fatfs_io_error_count();
    if (!fatfs_add_file_entry(&_fs, file->parentcluster, (char*)file->filename, (char*)file->shortfilename, file->startcluster, 0, 1))
    {
        // FAT-DIRGROW (F-DG-03/F-DG-07): the primary error captured before any
        // cleanup; otherwise the media error or the logical space reason
        err = fatfs_dir_primary_error() ? fatfs_dir_primary_error()
                                        : _fl_error_since(io, fatfs_dir_space_reason());

        // FIO-S1.3-D: after a media failure the entry may still have reached
        // the medium (uncertain write completion). The directory cluster is
        // already allocated on the medium; keep it rather than free a cluster
        // that a persisted entry may reference (a lost cluster at worst).
        if (fatfs_io_error_count() != io)
        {
            _free_file(file);
            FL_SET_ERROR(err);
            return 0;
        }
        goto fail_free_chain;
    }

    // General
    file->filelength = 0;
    file->bytenum = 0;
    file->file_data_address = 0xFFFFFFFF;
    file->file_data_dirty = 0;
    file->filelength_changed = 0;

    // Quick lookup for next link in the chain
    file->last_fat_lookup.ClusterIdx = 0xFFFFFFFF;
    file->last_fat_lookup.CurrentCluster = 0xFFFFFFFF;

    io = fatfs_io_error_count();
    if (!fatfs_fat_purge(&_fs))
    {
        _free_file(file);
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_WRITE));
        return 0;
    }

    _free_file(file);
    return 1;

fail_free_chain:
    // Release the allocated cluster in the cached FAT; keep the original error
    // (FIO-S1.3-D: a failed release is reported via fl_last_rollback_error)
    io = fatfs_io_error_count();
    if (!fatfs_free_cluster_chain(&_fs, file->startcluster))
        fatfs_cleanup_failure_note(io);
    _free_file(file);
    FL_SET_ERROR(err);
    return 0;
}
#endif
//-----------------------------------------------------------------------------
// _open_file: Open a file for reading
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R26): attributes of the entry opened by the last _open_file
static uint8 _fl_open_attr = 0;

static FL_FILE* _open_file(const char *path, int policy)
{
    FL_FILE* file;
    struct fat_dir_entry sfEntry;
    int legacy = 0, err = 0, r;

    _fl_open_attr = 0;

    // Allocate a new file handle
    file = _allocate_file();
    if (!file)
    {
        FL_SET_ERROR(FL_ERR_NO_HANDLE);
        return NULL;
    }

    // Clear filename
    memset(file->path, '\0', sizeof(file->path));
    memset(file->filename, '\0', sizeof(file->filename));

    // Split full path into filename and directory path
    if (fatfs_split_path((char*)path, file->path, sizeof(file->path), file->filename, sizeof(file->filename)) == -1)
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    // FIO-SAVE-L1 (R25): final component syntax per policy
    if (policy == FATFS_LOOKUP_LEGACY_READ ? !fatfs_component_valid_legacy(file->filename)
                                           : !fatfs_component_valid(file->filename))
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    // Check if file already open
    if (_check_file_open(file))
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_BUSY);
        return NULL;
    }

    // If file is in the root dir
    if (file->path[0]==0)
        file->parentcluster = fatfs_get_root_cluster(&_fs);
    else
    {
        // Find parent directory start cluster (sets the error code)
        if (!_open_directory(file->path, &file->parentcluster, policy, NULL))
        {
            _free_file(file);
            return NULL;
        }
    }

    // Using dir cluster address search for filename (complete directory)
    r = fatfs_lookup_entry(&_fs, file->parentcluster, file->filename, policy, &sfEntry, &legacy, &err);
    if (r == 1)
    {
        // Make sure entry is file not dir!
        if (fatfs_entry_is_file(&sfEntry))
        {
            // Initialise file details
            memcpy(file->shortfilename, sfEntry.Name, FAT_SFN_SIZE_FULL);

            // FIO-S1.3-E: the same entry may already be open under its other name
            if (_check_entry_open(file))
            {
                _free_file(file);
                FL_SET_ERROR(FL_ERR_BUSY);
                return NULL;
            }

            _fl_open_attr = sfEntry.Attr;

            file->filelength = FAT_HTONL(sfEntry.FileSize);
            file->bytenum = 0;
            file->startcluster = ((FAT_HTONS((uint32)sfEntry.FstClusHI))<<16) + FAT_HTONS(sfEntry.FstClusLO);
            file->file_data_address = 0xFFFFFFFF;
            file->file_data_dirty = 0;
            file->filelength_changed = 0;

            // Quick lookup for next link in the chain
            file->last_fat_lookup.ClusterIdx = 0xFFFFFFFF;
            file->last_fat_lookup.CurrentCluster = 0xFFFFFFFF;

            fatfs_cache_init(&_fs, file);

            fatfs_fat_purge(&_fs);

            return file;
        }
        FL_SET_ERROR(FL_ERR_NOT_FILE);
    }
    else if (r == 0)
        FL_SET_ERROR(FL_ERR_NOT_FOUND);
    else
        // FIO-S1.3-A / FIO-SAVE-L1: read, chain and ambiguity errors are not "not found"
        FL_SET_ERROR(err);

    _free_file(file);
    return NULL;
}
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R13/R30): _fl_prepare_name: validate a new name and choose its
// short name. Reads only (no FAT change, no write). Returns 1 with sfn_out, or
// 0 with the error set: FL_ERR_NAME, FL_ERR_EXISTS, FL_ERR_AMBIGUOUS,
// FL_ERR_READ, FL_ERR_CHAIN.
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
static uint8 _fl_tail_used[FATFS_SFN_TAIL_MAX + 1];

static int _fl_prepare_name(uint32 parent, const char *name, char *sfn_out)
{
    struct fat_dir_entry e;
    char basis[FAT_SFN_SIZE_FULL];
    int legacy = 0, err = 0, lossy = 0, used = 0, r;
    uint32 n;

    if (!fatfs_lfn_name_valid(name))
    {
        FL_SET_ERROR(FL_ERR_NAME);
        return 0;
    }

    // The requested name must not exist in any form (long name, short name,
    // any attributes); a complete STRICT lookup also detects ambiguity and
    // traversal errors
    r = fatfs_lookup_entry(&_fs, parent, name, FATFS_LOOKUP_CREATE, &e, &legacy, &err);
    if (r < 0)
    {
        // FL_ERR_AMBIGUOUS here means: the name exists more than once
        FL_SET_ERROR(err);
        return 0;
    }
    if (r == 1)
    {
        FL_SET_ERROR(FL_ERR_EXISTS);
        return 0;
    }

    if (!fatfs_lfn_create_sfn_ex(basis, name, &lossy))
    {
        FL_SET_ERROR(FL_ERR_NAME);
        return 0;
    }

    // One pass: is the basis occupied, and which tails are occupied
    memset(_fl_tail_used, 0, sizeof(_fl_tail_used));
    if (!fatfs_sfn_occupancy(&_fs, parent, basis, &used, _fl_tail_used))
    {
        FL_SET_ERROR(fatfs_io_error_last());
        return 0;
    }

    if (!lossy && !used)
    {
        memcpy(sfn_out, basis, FAT_SFN_SIZE_FULL);
        return 1;
    }

    for (n = 1; n <= FATFS_SFN_TAIL_MAX; n++)
        if (!_fl_tail_used[n])
            break;
    if (n > FATFS_SFN_TAIL_MAX || !fatfs_lfn_generate_tail(sfn_out, basis, n))
    {
        FL_SET_ERROR(FL_ERR_NAME);
        return 0;
    }

    // Confirmation pass: the candidate is free in both namespaces
    if (!fatfs_sfn_occupancy(&_fs, parent, sfn_out, &used, NULL))
    {
        FL_SET_ERROR(fatfs_io_error_last());
        return 0;
    }
    if (used)
    {
        FL_SET_ERROR(FL_ERR_NAME);
        return 0;
    }
    return 1;
}
#endif
//-----------------------------------------------------------------------------
// _create_file: Create a new file
// FIO-SAVE-L1: STRICT parent resolution, name preparation (_fl_prepare_name)
// and a read-only directory-space preflight happen before the first write.
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
static FL_FILE* _create_file(const char *filename)
{
    FL_FILE* file;
    int err;
    uint32 io;

    // No write access?
    if (!_fs.disk_io.write_media)
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return NULL;
    }

    // Allocate a new file handle (reserved before any mutation)
    file = _allocate_file();
    if (!file)
    {
        FL_SET_ERROR(FL_ERR_NO_HANDLE);
        return NULL;
    }

    // Clear filename
    memset(file->path, '\0', sizeof(file->path));
    memset(file->filename, '\0', sizeof(file->filename));

    // Split full path into filename and directory path
    if (fatfs_split_path((char*)filename, file->path, sizeof(file->path), file->filename, sizeof(file->filename)) == -1)
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    // FIO-SAVE-L1 (R25): STRICT final component
    if (!fatfs_component_valid(file->filename))
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    // Check if file already open
    if (_check_file_open(file))
    {
        _free_file(file);
        FL_SET_ERROR(FL_ERR_BUSY);
        return NULL;
    }

    // If file is in the root dir
    if (file->path[0] == 0)
        file->parentcluster = fatfs_get_root_cluster(&_fs);
    else
    {
        // Find parent directory start cluster (sets the error code);
        // FIO-SAVE-L1-B-R1 (RV03): components resolved for a mutation
        if (!_open_directory(file->path, &file->parentcluster, FATFS_LOOKUP_MUTATE, NULL))
        {
            _free_file(file);
            return NULL;
        }
    }

    // FIO-SAVE-L1: name validation, existence (FL_ERR_EXISTS keeps the S1.3
    // meaning used by fl_fopen's fallback), short name selection
    if (!_fl_prepare_name(file->parentcluster, file->filename, (char *)file->shortfilename))
    {
        err = _fl_last_error;
        _free_file(file);
        FL_SET_ERROR(err);
        return NULL;
    }

    // FIO-S1.3-C (W18): a new file is created empty, with start cluster 0 and
    // size 0 (a valid FAT entry). Its first cluster is allocated by the first
    // write and published by fl_fclose after the FAT chain is on the medium,
    // so a directory entry never references a cluster the FAT does not hold.
    file->startcluster = 0;

    // FIO-SAVE-L1 (R33/D13): read-only directory-space preflight
    io = fatfs_io_error_count();
    // FAT-DIRGROW: a new empty file allocates no cluster in this operation
    // (extra_clusters = 0); the parent's growth clusters are counted
    if (!fatfs_dir_entry_space(&_fs, file->parentcluster, (char*)file->filename, 0))
    {
        _free_file(file);
        FL_SET_ERROR(_fl_error_since(io, fatfs_dir_space_reason()));
        return NULL;
    }

    // Add file to disk (first write)
    io = fatfs_io_error_count();
    if (!fatfs_add_file_entry(&_fs, file->parentcluster, (char*)file->filename, (char*)file->shortfilename, file->startcluster, 0, 0))
    {
        // FAT-DIRGROW (F-DG-07): the primary error captured before any cleanup
        err = fatfs_dir_primary_error() ? fatfs_dir_primary_error()
                                        : _fl_error_since(io, fatfs_dir_space_reason());
        _free_file(file);
        FL_SET_ERROR(err);
        return NULL;
    }

    // General
    file->filelength = 0;
    file->bytenum = 0;
    file->file_data_address = 0xFFFFFFFF;
    file->file_data_dirty = 0;
    file->filelength_changed = 0;

    // Quick lookup for next link in the chain
    file->last_fat_lookup.ClusterIdx = 0xFFFFFFFF;
    file->last_fat_lookup.CurrentCluster = 0xFFFFFFFF;

    fatfs_cache_init(&_fs, file);

    // FIO-S1.3-A: the new start cluster must reach the FAT; otherwise fail
    io = fatfs_io_error_count();
    if (!fatfs_fat_purge(&_fs))
    {
        _free_file(file);
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_WRITE));
        return NULL;
    }

    return file;
}
#endif
//-----------------------------------------------------------------------------
// _read_sectors: Read sector(s) from disk to file
//-----------------------------------------------------------------------------
// FIO-S1.3-A: returns the number of sectors read (> 0), 0 at the end of the
// cluster chain, or -1 on a media read failure (FAT or data).
static int _read_sectors(FL_FILE* file, uint32 offset, uint8 *buffer, uint32 count)
{
    uint32 Sector = 0;
    uint32 ClusterIdx = 0;
    uint32 Cluster = 0;
    uint32 i;
    uint32 lba;
    uint32 io = fatfs_io_error_count();

    // Find cluster index within file & sector with cluster
    ClusterIdx = offset / _fs.sectors_per_cluster;
    Sector = offset - (ClusterIdx * _fs.sectors_per_cluster);

    // Limit number of sectors read to the number remaining in this cluster
    if ((Sector + count) > _fs.sectors_per_cluster)
        count = _fs.sectors_per_cluster - Sector;

    // FIO-S1.3-C: a file without a cluster (empty) has no chain at all
    if (file->startcluster == 0)
        return 0;

    // Quick lookup for next link in the chain
    if (ClusterIdx == file->last_fat_lookup.ClusterIdx)
        Cluster = file->last_fat_lookup.CurrentCluster;
    // Else walk the chain
    else
    {
        // Starting from last recorded cluster?
        if (ClusterIdx && ClusterIdx == file->last_fat_lookup.ClusterIdx + 1)
        {
            i = file->last_fat_lookup.ClusterIdx;
            Cluster = file->last_fat_lookup.CurrentCluster;
        }
        // Start searching from the beginning..
        else
        {
            // Set start of cluster chain to initial value
            i = 0;
            Cluster = file->startcluster;
        }

        // Follow chain to find cluster to read
        for ( ;i<ClusterIdx; i++)
        {
            uint32 nextCluster;

            // Does the entry exist in the cache?
            if (!fatfs_cache_get_next_cluster(&_fs, file, i, &nextCluster))
            {
                // Scan file linked list to find next entry
                nextCluster = fatfs_find_next_cluster(&_fs, Cluster);

                // FIO-S1.3-A: a FAT read failure is not the end of the chain
                if (fatfs_io_error_count() != io)
                    return -1;

                // FIO-S1.3-C (W15): cache real links only, never an
                // end-of-chain mark (it becomes stale when the chain grows)
                if (nextCluster != FAT32_LAST_CLUSTER)
                    fatfs_cache_set_next_cluster(&_fs, file, i, nextCluster);
            }

            Cluster = nextCluster;

            // FIO-S1.3-A: stop at the end of the chain (do not look up the
            // "next" cluster of the end-of-chain marker)
            if (Cluster == FAT32_LAST_CLUSTER)
                break;
        }

        // Record current cluster lookup details (if valid)
        if (Cluster != FAT32_LAST_CLUSTER)
        {
            file->last_fat_lookup.CurrentCluster = Cluster;
            file->last_fat_lookup.ClusterIdx = ClusterIdx;
        }
    }

    // If end of cluster chain then return false
    if (Cluster == FAT32_LAST_CLUSTER)
        return 0;

    // Calculate sector address
    lba = fatfs_lba_of_cluster(&_fs, Cluster) + Sector;

    // Read sector of file
    FATFS_PERF_TAG(FATFS_PERF_TAG_DATA);
    if (fatfs_sector_read(&_fs, lba, buffer, count))
    {
        FATFS_PERF_TAG(FATFS_PERF_TAG_REGION);
        return (int)count;
    }
    FATFS_PERF_TAG(FATFS_PERF_TAG_REGION);
    return -1;
}

//-----------------------------------------------------------------------------
//                                External API
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// fl_init: Initialise library
//-----------------------------------------------------------------------------
void fl_init(void)
{
    int i;

    fat_list_init(&_free_file_list);
    fat_list_init(&_open_file_list);

    // Add all file objects to free list
    for (i=0;i<FATFS_MAX_OPEN_FILES;i++)
        fat_list_insert_last(&_free_file_list, &_files[i].list_node);

    _filelib_init = 1;
}
//-----------------------------------------------------------------------------
// fl_attach_locks:
//-----------------------------------------------------------------------------
void fl_attach_locks(void (*lock)(void), void (*unlock)(void))
{
    _fs.fl_lock = lock;
    _fs.fl_unlock = unlock;
}
//-----------------------------------------------------------------------------
// fl_attach_media:
//-----------------------------------------------------------------------------
int fl_attach_media(fn_diskio_read rd, fn_diskio_write wr)
{
    int res;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    // FIO-S1.3-B: never re-initialise the volume state under live handles: they
    // would continue on a reset cache, possibly on a different medium. The
    // current volume stays attached and the handles stay usable.
    if (fat_list_first(&_open_file_list))
    {
        FL_SET_ERROR(FL_ERR_BUSY);
        return FAT_INIT_BUSY;
    }

    // FIO-S1.3-B: unwritten FAT changes belong to the current volume; they are
    // neither written to a new medium nor dropped silently. fl_shutdown()
    // writes them back (or explicitly abandons them) first.
    if (_filelib_valid && fatfs_fat_dirty(&_fs))
    {
        FL_SET_ERROR(FL_ERR_BUSY);
        return FAT_INIT_BUSY;
    }

    // FIO-S1.3-A: media access goes through wrappers that record failures.
    // A NULL write callback still means a read-only mount.
    _user_read_media = rd;
    _user_write_media = wr;
    _fs.disk_io.read_media = rd ? _fl_media_read : NULL;
    _fs.disk_io.write_media = wr ? _fl_media_write : NULL;

    FATFS_PERF_INC(attach);

    // Initialise FAT parameters
    FATFS_PERF_TAG(FATFS_PERF_TAG_ATTACH);
    res = fatfs_init(&_fs);
    FATFS_PERF_TAG(FATFS_PERF_TAG_REGION);
    if (res != FAT_INIT_OK)
    {
        FAT_PRINTF(("FAT_FS: Error could not load FAT details (%d)!\r\n", res));
        FL_SET_ERROR(FL_ERR_MOUNT);

        // FIO-S1.3-B: the volume state was reset; no volume is attached now
        _filelib_valid = 0;
        return res;
    }

    _filelib_valid = 1;

    // FIO-SAVE-L1 (R27): a new attach event (not a media identity)
    _fl_attach_generation++;
    if (_fl_attach_generation == 0)
        _fl_attach_generation = 1;
    fatfs_geometry_set_attach(_fl_attach_generation, wr != NULL);
    return FAT_INIT_OK;
}
//-----------------------------------------------------------------------------
// fl_shutdown: Call before shutting down system
//-----------------------------------------------------------------------------
// FIO-S1.3-B: writes back the FAT cache. If that fails and no file is open,
// the unwritten FAT changes are abandoned (reported as FL_ERR_WRITE) so that a
// volume can be attached again; with open files they are kept for a retry.
void fl_shutdown(void)
{
    uint32 io;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    FL_LOCK(&_fs);
    io = fatfs_io_error_count();
    if (!fatfs_fat_purge(&_fs))
    {
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_WRITE));
        if (!fat_list_first(&_open_file_list))
            fatfs_fat_discard(&_fs);
    }
    // FIO-SAVE-L1 (R27): the volume stays attached; the snapshot stays valid
    fatfs_geometry_note_shutdown();
    FL_UNLOCK(&_fs);
}
//-----------------------------------------------------------------------------
// fopen: Open or Create a file for reading or writing
//-----------------------------------------------------------------------------
void* fl_fopen(const char *path, const char *mode)
{
    int i;
    FL_FILE* file;
    uint8 flags = 0;
    int policy;
    int created = 0;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return NULL;
    }

    if (!path || !mode)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    // Supported Modes:
    // "r" Open a file for reading.
    //        The file must exist.
    // "w" Create an empty file for writing.
    //        If a file with the same name already exists its content is erased and the file is treated as a new empty file.
    // "a" Append to a file.
    //        Writing operations append data at the end of the file.
    //        The file is created if it does not exist.
    // "r+" Open a file for update both reading and writing.
    //        The file must exist.
    // "w+" Create an empty file for both reading and writing.
    //        If a file with the same name already exists its content is erased and the file is treated as a new empty file.
    // "a+" Open a file for reading and appending.
    //        All writing operations are performed at the end of the file, protecting the previous content to be overwritten.
    //        You can reposition (fseek, rewind) the internal pointer to anywhere in the file for reading, but writing operations
    //        will move it back to the end of file.
    //        The file is created if it does not exist.

    for (i=0;i<(int)strlen(mode);i++)
    {
        switch (mode[i])
        {
        case 'r':
        case 'R':
            flags |= FILE_READ;
            break;
        case 'w':
        case 'W':
            flags |= FILE_WRITE;
            flags |= FILE_ERASE;
            flags |= FILE_CREATE;
            break;
        case 'a':
        case 'A':
            flags |= FILE_WRITE;
            flags |= FILE_APPEND;
            flags |= FILE_CREATE;
            break;
        case '+':
            if (flags & FILE_READ)
                flags |= FILE_WRITE;
            else if (flags & FILE_WRITE)
            {
                flags |= FILE_READ;
                flags |= FILE_ERASE;
                flags |= FILE_CREATE;
            }
            else if (flags & FILE_APPEND)
            {
                flags |= FILE_READ;
                flags |= FILE_WRITE;
                flags |= FILE_APPEND;
                flags |= FILE_CREATE;
            }
            break;
        case 'b':
        case 'B':
            flags |= FILE_BINARY;
            break;
        }
    }

    file = NULL;

    // FIO-SAVE-L1 (R25): any write intent resolves every component STRICTly
    // (FIO-SAVE-L1-B-R1 RV03: with fold-equivalent foreign names treated as
    // ambiguous); read-only opens keep the legacy padded short-extension
    // compatibility
    policy = (flags & (FILE_WRITE | FILE_APPEND | FILE_CREATE | FILE_ERASE)) ?
             FATFS_LOOKUP_MUTATE : FATFS_LOOKUP_LEGACY_READ;

#if FATFS_INC_WRITE_SUPPORT == 0
    // No write support!
    flags &= ~(FILE_CREATE | FILE_WRITE | FILE_APPEND);
#endif

    // No write access - remove write/modify flags
    if (!_fs.disk_io.write_media)
        flags &= ~(FILE_CREATE | FILE_WRITE | FILE_APPEND);

    FL_LOCK(&_fs);

    // Read
    if (flags & FILE_READ)
    {
        file = _open_file(path, policy);

        // FIO-S1.3-A: only a genuine "not found" may lead to creation
        if (!file && _fl_last_error != FL_ERR_NOT_FOUND)
            goto done;
    }

#if FATFS_INC_WRITE_SUPPORT
    // Create New
    if (!file && (flags & FILE_CREATE))
    {
        file = _create_file(path);
        created = (file != NULL);

        // Write Existing (and not open due to read or create).
        // FIO-S1.3-A: only when creation failed because the file exists;
        // never after a failed creation attempt.
        if (!file && !(flags & FILE_READ) && _fl_last_error == FL_ERR_EXISTS)
            if (flags & (FILE_WRITE | FILE_APPEND))
                file = _open_file(path, policy);
    }

    // FIO-SAVE-L1 (R26): an existing READ_ONLY file is never opened for
    // writing, appending or truncation (before any write). HIDDEN and SYSTEM
    // alone do not prevent mutation (owner decision).
    if (file && !created && (flags & (FILE_WRITE | FILE_APPEND | FILE_ERASE)) &&
        (_fl_open_attr & FILE_ATTR_READ_ONLY))
    {
        _free_file(file);
        file = NULL;
        FL_SET_ERROR(FL_ERR_ACCESS);
        goto done;
    }

    // FIO-S1.3-E (W01): "w" / "w+" truncate an existing file to zero length.
    // The request and the handle are already validated (exists, not open, not
    // a directory, writable volume); a newly created file is already empty.
    if (file && (flags & FILE_ERASE) && (flags & FILE_WRITE))
    {
        if (!_truncate_to_zero(file))
        {
            int err = _fl_last_error;

            _free_file(file);
            file = NULL;
            FL_SET_ERROR(err);
        }
    }
#endif

done:
    if (file)
    {
        file->flags = flags;
        FL_SET_ERROR(FL_OK);
    }
    else if (_fl_last_error == FL_OK || _fl_last_error == FL_ERR_EXISTS)
        // nothing applicable was attempted (e.g. write mode on a read-only mount)
        FL_SET_ERROR(FL_ERR_ACCESS);

    FL_UNLOCK(&_fs);
    return file;
}
//-----------------------------------------------------------------------------
// _write_sectors: Write sector(s) to disk
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
//-----------------------------------------------------------------------------
// FIO-S1.3-E (W01): _truncate_to_zero: immediate truncation of an existing file
// opened with "w" / "w+" (see OPEN_TRUNCATION_CONTRACT.md). Order:
//   1. keep the original chain identity;
//   2. publish the entry with start cluster 0 and size 0 (one sector write);
//   3. only then release the original chain in the cached FAT;
//   4. write the FAT back (all maintained copies).
// Returns 1 with the handle describing an empty file, or 0 with the error set.
// If step 2 reports a failure the chain is not released, even though the write
// may have reached the medium (at worst the chain becomes lost clusters). A
// failure in steps 3-4 happens after the destructive publication: the file is
// empty on the medium, the original content is gone, and the failure is
// reported as both the primary and the rollback (cleanup) error.
//-----------------------------------------------------------------------------
static int _truncate_to_zero(FL_FILE *file)
{
    uint32 old = file->startcluster;
    uint32 io;

    // Nothing to change (empty file without a cluster)
    if (old == 0 && file->filelength == 0)
        return 1;

    // 2. Publish the empty entry; the original chain is untouched
    io = fatfs_io_error_count();
    if (!fatfs_update_file_entry(&_fs, file->parentcluster, (char*)file->shortfilename, 0, 0))
    {
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_NOT_FOUND));
        return 0;
    }

    // The handle now describes the empty file
    file->startcluster = 0;
    file->filelength = 0;
    file->bytenum = 0;
    file->file_data_address = 0xFFFFFFFF;
    file->file_data_dirty = 0;
    file->filelength_changed = 0;
    file->last_fat_lookup.ClusterIdx = 0xFFFFFFFF;
    file->last_fat_lookup.CurrentCluster = 0xFFFFFFFF;
    fatfs_cache_init(&_fs, file);

    if (old == 0)
        return 1;

    // 3. Release the original chain (cached FAT)
    io = fatfs_io_error_count();
    if (!fatfs_free_cluster_chain(&_fs, old))
    {
        fatfs_cleanup_failure_note(io);
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_CHAIN));
        return 0;
    }

    // 4. Write the FAT back
    io = fatfs_io_error_count();
    if (!fatfs_fat_purge(&_fs))
    {
        fatfs_cleanup_failure_note(io);
        FL_SET_ERROR(_fl_error_since(io, FL_ERR_WRITE));
        return 0;
    }

    return 1;
}
//-----------------------------------------------------------------------------
// FIO-S1.3-C: chain extension by exactly one cluster, and its undo
//-----------------------------------------------------------------------------
// Logical reason of the last _write_sectors failure when no media error was
// recorded (no free cluster, or a chain shorter than the file position).
static int _fl_write_logical = FL_ERR_NO_SPACE;

// Primary error of the last _write_sectors failure, fixed before any cleanup
// I/O, so that a failed rollback cannot replace it (FL_OK = not yet fixed; the
// caller then derives the error from the media error counter as usual).
static int _fl_write_primary = FL_OK;

static int _fl_write_error(uint32 io)
{
    return (_fl_write_primary != FL_OK) ? _fl_write_primary : _fl_error_since(io, _fl_write_logical);
}

// Append one free cluster to the chain ending at 'tail' (FAT32_LAST_CLUSTER =
// the file has no cluster yet). Order in the cached FAT: the new cluster is
// first marked end-of-chain, then linked, so the chain never points to a free
// entry; if the two entries are in different FAT sectors, the FAT is written
// back between the two steps (fatfs_fat_persist_before_link). Otherwise
// nothing is written to the medium here except by an implicit FAT window
// eviction. Returns 1 with the new cluster; returns 0 with nothing
// linked. If the end-of-chain mark of a cluster that could not be linked
// cannot be undone, that cluster stays unreferenced (lost) and the failure is
// reported through fl_last_rollback_error().
static int _extend_chain(uint32 tail, uint32 *new_cluster)
{
    uint32 c;
    uint32 io = fatfs_io_error_count();

    if (!fatfs_find_blank_cluster(&_fs, _fs.next_free_cluster, &c))
        return 0;

    if (!fatfs_fat_set_cluster(&_fs, c, FAT32_LAST_CLUSTER))
        return 0;

    // The mark must reach the medium before a link in another FAT sector
    if (tail != FAT32_LAST_CLUSTER &&
        (!fatfs_fat_persist_before_link(&_fs, tail, c) || !fatfs_fat_set_cluster(&_fs, tail, c)))
    {
        _fl_write_primary = _fl_error_since(io, FL_ERR_CHAIN);
        io = fatfs_io_error_count();
        if (!fatfs_fat_set_cluster(&_fs, c, 0x00000000))
            fatfs_cleanup_failure_note(io);
        return 0;
    }

    // Allocation hint (memory only; FSInfo is not rewritten per cluster)
    _fs.next_free_cluster = c;

    *new_cluster = c;
    return 1;
}

// Undo an extension made by the current _write_sectors call after its data
// write failed. No FAT operation happened between _extend_chain and this
// call, so the new link can only exist in the cache, never on the medium. The
// old end of chain is restored before the cluster is released; if a step fails
// the result is still safe (a chain longer than the file, or an unreferenced
// cluster) and the failure is reported through fl_last_rollback_error().
static void _undo_extension(FL_FILE *file, uint32 tail, uint32 c)
{
    uint32 io = fatfs_io_error_count();

    // The handle must not keep a reference to the released cluster (W15)
    file->last_fat_lookup.ClusterIdx = 0xFFFFFFFF;
    file->last_fat_lookup.CurrentCluster = 0xFFFFFFFF;

    if (tail == FAT32_LAST_CLUSTER)
        // c was the first cluster of an empty file: the file is empty again
        file->startcluster = 0;
    else if (!fatfs_fat_set_cluster(&_fs, tail, FAT32_LAST_CLUSTER))
    {
        fatfs_cleanup_failure_note(io);
        return;
    }

    io = fatfs_io_error_count();
    if (!fatfs_fat_set_cluster(&_fs, c, 0x00000000))
        fatfs_cleanup_failure_note(io);
}

static uint32 _write_sectors(FL_FILE* file, uint32 offset, uint8 *buf, uint32 count)
{
    uint32 SectorNumber = 0;
    uint32 ClusterIdx = 0;
    uint32 Cluster = 0;
    uint32 LastCluster = FAT32_LAST_CLUSTER;
    uint32 NewCluster = 0;
    uint32 i;
    uint32 lba;
    uint32 io = fatfs_io_error_count();

    _fl_write_logical = FL_ERR_NO_SPACE;
    _fl_write_primary = FL_OK;

    // Find values for Cluster index & sector within cluster
    ClusterIdx = offset / _fs.sectors_per_cluster;
    SectorNumber = offset - (ClusterIdx * _fs.sectors_per_cluster);

    // Limit number of sectors written to the number remaining in this cluster
    if ((SectorNumber + count) > _fs.sectors_per_cluster)
        count = _fs.sectors_per_cluster - SectorNumber;

    // FIO-S1.3-C: an empty file has no cluster yet (W18); allocate the first one
    if (file->startcluster == 0)
    {
        if (ClusterIdx != 0)
        {
            _fl_write_logical = FL_ERR_CHAIN;
            return 0;
        }

        if (!_extend_chain(FAT32_LAST_CLUSTER, &NewCluster))
            return 0;

        file->startcluster = NewCluster;
        Cluster = NewCluster;

        // Record current cluster lookup details
        file->last_fat_lookup.CurrentCluster = Cluster;
        file->last_fat_lookup.ClusterIdx = 0;
    }
    // Quick lookup for next link in the chain
    else if (ClusterIdx == file->last_fat_lookup.ClusterIdx)
        Cluster = file->last_fat_lookup.CurrentCluster;
    // Else walk the chain
    else
    {
        // Starting from last recorded cluster?
        if (ClusterIdx && ClusterIdx == file->last_fat_lookup.ClusterIdx + 1)
        {
            i = file->last_fat_lookup.ClusterIdx;
            Cluster = file->last_fat_lookup.CurrentCluster;
        }
        // Start searching from the beginning..
        else
        {
            // Set start of cluster chain to initial value
            i = 0;
            Cluster = file->startcluster;
        }

        // Follow chain to find cluster to read
        for ( ;i<ClusterIdx; i++)
        {
            uint32 nextCluster;

            // Does the entry exist in the cache?
            if (!fatfs_cache_get_next_cluster(&_fs, file, i, &nextCluster))
            {
                // Scan file linked list to find next entry
                nextCluster = fatfs_find_next_cluster(&_fs, Cluster);

                // FIO-S1.3-A: a FAT read failure is not the end of the chain;
                // never allocate (and relink the chain) because of it
                if (fatfs_io_error_count() != io)
                    return 0;

                // FIO-S1.3-C (W15): cache real links only; an end-of-chain
                // mark becomes stale as soon as the chain is extended
                if (nextCluster != FAT32_LAST_CLUSTER)
                    fatfs_cache_set_next_cluster(&_fs, file, i, nextCluster);
            }

            LastCluster = Cluster;
            Cluster = nextCluster;

            // Dont keep following a dead end
            if (Cluster == FAT32_LAST_CLUSTER)
                break;
        }

        // If we have reached the end of the chain, allocate more!
        if (Cluster == FAT32_LAST_CLUSTER)
        {
            // FIO-S1.3-C (W17): extend by exactly the one missing cluster.
            // The loop stopped at index i; the missing cluster is i + 1.
            if (i + 1 != ClusterIdx)
            {
                _fl_write_logical = FL_ERR_CHAIN;
                return 0;
            }

            if (!_extend_chain(LastCluster, &NewCluster))
                return 0;

            Cluster = NewCluster;
        }

        // Record current cluster lookup details
        file->last_fat_lookup.CurrentCluster = Cluster;
        file->last_fat_lookup.ClusterIdx = ClusterIdx;
    }

    // Calculate write address
    lba = fatfs_lba_of_cluster(&_fs, Cluster) + SectorNumber;

    FATFS_PERF_TAG(FATFS_PERF_TAG_DATA);
    if (fatfs_sector_write(&_fs, lba, buf, count))
    {
        FATFS_PERF_TAG(FATFS_PERF_TAG_REGION);
        return count;
    }
    FATFS_PERF_TAG(FATFS_PERF_TAG_REGION);

    // FIO-S1.3-C (W17): the data did not reach the medium; undo the extension
    // made by this call (the cluster holds no file data)
    if (NewCluster)
    {
        _fl_write_primary = _fl_error_since(io, FL_ERR_WRITE);
        _undo_extension(file, LastCluster, NewCluster);
    }

    return 0;
}
#endif
//-----------------------------------------------------------------------------
// fl_fflush: Flush un-written data to the file
//-----------------------------------------------------------------------------
// FIO-S1.3-A: write back the handle's dirty sector. Returns 0 on success, -1 on
// failure; on failure the data stays dirty in the handle so the caller may
// retry (fl_fflush) or give up (fl_fclose reports the loss).
static int _flush_data(FL_FILE *file)
{
#if FATFS_INC_WRITE_SUPPORT
    if (file->file_data_dirty)
    {
        uint32 io = fatfs_io_error_count();

        if (_write_sectors(file, file->file_data_address, file->file_data_sector, 1))
            file->file_data_dirty = 0;
        else
        {
            FL_SET_ERROR(_fl_write_error(io));
            return -1;
        }
    }
#endif
    return 0;
}

int fl_fflush(void *f)
{
    FL_FILE *file = (FL_FILE *)f;
    int res = 0;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (file)
    {
        int err = FL_OK;

        FL_LOCK(&_fs);

        // FIO-S1.3-C: commit data, FAT and directory entry (checked). On failure
        // the handle keeps its unwritten data and unpublished size: retry later
        // or close (which reports the loss).
        res = _commit_file(file, &err);
        FL_SET_ERROR(err);

        FL_UNLOCK(&_fs);
    }

    return res;
}
//-----------------------------------------------------------------------------
// fl_fclose: Close an open file
//-----------------------------------------------------------------------------
// FIO-S1.3-C (W19/W18): commit order data -> FAT -> directory entry. The
// directory entry (start cluster and size, one sector write) is published
// only after the buffered data and the FAT chain have been written
// successfully; otherwise the previous persisted entry stays as it was and
// the handle keeps its unpublished state, so fl_fflush can be retried (see
// ROLLBACK_AND_RECOVERY_CONTRACT.md). Returns 0 or -1 with the first error.
static int _commit_file(FL_FILE *file, int *perr)
{
    int res = 0;
    int err = FL_OK;
    int data_ok;
    int fat_ok;
    uint32 io;

    // 1. Data: flush the handle's buffered sector
    data_ok = (_flush_data(file) == 0);
    if (!data_ok)
    {
        res = -1;
        err = _fl_last_error;
    }

    // 2. FAT: write back the cached FAT (all maintained copies)
    io = fatfs_io_error_count();
    fat_ok = fatfs_fat_purge(&_fs);
    if (!fat_ok && res == 0)
    {
        res = -1;
        err = _fl_error_since(io, FL_ERR_WRITE);
    }

    // 3. Directory: publish start cluster and size
    if (file->filelength_changed)
    {
#if FATFS_INC_WRITE_SUPPORT
        if (data_ok && fat_ok)
        {
            io = fatfs_io_error_count();
            if (fatfs_update_file_entry(&_fs, file->parentcluster, (char*)file->shortfilename, file->startcluster, file->filelength))
                file->filelength_changed = 0;
            else if (res == 0)
            {
                res = -1;
                err = _fl_error_since(io, FL_ERR_NOT_FOUND);
            }
        }
        // else: the larger size is not published; the persisted entry keeps the
        // previous start cluster and size (any newer clusters stay allocated
        // beyond the published size, or unreferenced)
#endif
    }

    *perr = err;
    return res;
}

// Close: commit (above), then release the handle in every case. After a
// failed close the unpublished state is gone; use fl_fflush to retry first.
static int _close_file(FL_FILE *file)
{
    int err = FL_OK;
    int res = _commit_file(file, &err);

    file->bytenum = 0;
    file->filelength = 0;
    file->startcluster = 0;
    file->file_data_address = 0xFFFFFFFF;
    file->file_data_dirty = 0;
    file->filelength_changed = 0;

    // Free file handle
    _free_file(file);

    FL_SET_ERROR(err);
    return res;
}

// FIO-S1.3-A: returns 0 on success, -1 if any close step failed (see
// ERROR_CONTRACT.md); the handle is released in either case.
int fl_fclose(void *f)
{
    FL_FILE *file = (FL_FILE *)f;
    int res;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!file)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    FL_LOCK(&_fs);
    res = _close_file(file);
    FL_UNLOCK(&_fs);

    return res;
}
//-----------------------------------------------------------------------------
// fl_fgetc: Get a character in the stream
//-----------------------------------------------------------------------------
int fl_fgetc(void *f)
{
    int res;
    uint8 data = 0;

    res = fl_fread(&data, 1, 1, f);
    if (res == 1)
        return (int)data;
    else
        return res;
}
//-----------------------------------------------------------------------------
// fl_fgets: Get a string from a stream
//-----------------------------------------------------------------------------
char *fl_fgets(char *s, int n, void *f)
{
    int idx = 0;

    // Space for null terminator?
    if (n > 0)
    {
        // While space (+space for null terminator)
        while (idx < (n-1))
        {
            int ch = fl_fgetc(f);

            // EOF / Error?
            if (ch < 0)
                break;

            // Store character read from stream
            s[idx++] = (char)ch;

            // End of line?
            if (ch == '\n')
                break;
        }

        if (idx > 0)
            s[idx] = '\0';
    }

    return (idx > 0) ? s : 0;
}
//-----------------------------------------------------------------------------
// fl_fread: Read a block of data from the file
//-----------------------------------------------------------------------------
int fl_fread(void * buffer, int size, int length, void *f )
{
    uint32 sector;
    uint32 offset;
    int copyCount;
    int count = size * length;
    int bytesRead = 0;
    uint32 io;

    FL_FILE *file = (FL_FILE *)f;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (buffer==NULL || file==NULL)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    // No read permissions
    if (!(file->flags & FILE_READ))
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return -1;
    }

    // Nothing to be done
    if (!count)
        return 0;

    // Check if read starts past end of file (EOF: -1, no error code)
    if (file->bytenum >= file->filelength)
        return -1;

    // Limit to file size
    if ( (file->bytenum + count) > file->filelength )
        count = file->filelength - file->bytenum;

    // Calculate start sector
    sector = file->bytenum / FAT_SECTOR_SIZE;

    // Offset to start copying data from first sector
    offset = file->bytenum % FAT_SECTOR_SIZE;

    io = fatfs_io_error_count();

    while (bytesRead < count)
    {
        // Read whole sector, read from media directly into target buffer
        if ((offset == 0) && ((count - bytesRead) >= FAT_SECTOR_SIZE))
        {
            int sectorsRead;

            // FIO-S1.3-D: sectors read directly from the medium must not bypass
            // accepted data that is still dirty in the handle's sector buffer
            // (possible since fl_fseek keeps it, W11); on failure keep it, stop
            if (file->file_data_dirty && _flush_data(file) != 0)
                break;

            // Read as many sectors as possible into target buffer
            sectorsRead = _read_sectors(file, sector, (uint8*)((uint8*)buffer + bytesRead), (count - bytesRead) / FAT_SECTOR_SIZE);
            if (sectorsRead > 0)
            {
                // We have upto one sector to copy
                copyCount = FAT_SECTOR_SIZE * sectorsRead;

                // Move onto next sector and reset copy offset
                sector+= sectorsRead;
                offset = 0;
            }
            else
            {
                // FIO-S1.3-A: media failure, or the chain ends before the size
                FL_SET_ERROR(_fl_error_since(io, FL_ERR_CHAIN));
                break;
            }
        }
        else
        {
            // Do we need to re-read the sector?
            if (file->file_data_address != sector)
            {
                int r;

                // Flush un-written data to file.
                // FIO-S1.3-A: if that fails, keep the data and stop.
                if (file->file_data_dirty && _flush_data(file) != 0)
                    break;

                // Get LBA of sector offset within file
                r = _read_sectors(file, sector, file->file_data_sector, 1);
                if (r <= 0)
                {
                    // FIO-S1.3-A: the buffer no longer holds valid data
                    file->file_data_address = 0xFFFFFFFF;
                    file->file_data_dirty = 0;
                    FL_SET_ERROR(_fl_error_since(io, FL_ERR_CHAIN));
                    break;
                }

                file->file_data_address = sector;
                file->file_data_dirty = 0;
            }

            // We have upto one sector to copy
            copyCount = FAT_SECTOR_SIZE - offset;

            // Only require some of this sector?
            if (copyCount > (count - bytesRead))
                copyCount = (count - bytesRead);

            // Copy to application buffer
            memcpy( (uint8*)((uint8*)buffer + bytesRead), (uint8*)(file->file_data_sector + offset), copyCount);

            // Move onto next sector and reset copy offset
            sector++;
            offset = 0;
        }

        // Increase total read count
        bytesRead += copyCount;

        // Increment file pointer
        file->bytenum += copyCount;
    }

    return bytesRead;
}
//-----------------------------------------------------------------------------
// fl_fseek: Seek to a specific place in the file
//-----------------------------------------------------------------------------
int fl_fseek( void *f, long offset, int origin )
{
    FL_FILE *file = (FL_FILE *)f;
    uint32 target = 0;
    int valid = 1;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!file)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    FL_LOCK(&_fs);

    // FIO-S1.3-D (W11): compute and validate the target first, without I/O and
    // without overflow; an invalid request changes nothing. Positions beyond
    // the end of the file are clamped to the file length (unchanged rule: no
    // seek beyond EOF); SEEK_END accepts only offset 0 (unchanged).
    if (origin == SEEK_SET)
    {
        if (offset < 0)
            valid = 0;
        else if ((unsigned long)offset > file->filelength)
            target = file->filelength;
        else
            target = (uint32)offset;
    }
    else if (origin == SEEK_CUR)
    {
        if (offset >= 0)
        {
            uint32 room = (file->bytenum < file->filelength) ? (file->filelength - file->bytenum) : 0;

            if ((unsigned long)offset > room)
                target = file->filelength;
            else
                target = file->bytenum + (uint32)offset;
        }
        else
        {
            // Magnitude of a negative offset without overflow (LONG_MIN)
            unsigned long back = (unsigned long)(-(offset + 1)) + 1UL;

            // Limit a negative shift to the start of the file
            if (back > file->bytenum)
                target = 0;
            else
                target = file->bytenum - (uint32)back;
        }
    }
    else if (origin == SEEK_END && offset == 0)
        target = file->filelength;
    else
        valid = 0;

    if (!valid)
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    // FIO-S1.3-D (W11): the buffered sector is kept when the target lies in
    // it. Otherwise accepted dirty data is written back first (data only, no
    // metadata commit); if that fails, the position and the dirty buffer stay
    // as they were, the error is reported and the seek can be retried.
    if (file->file_data_address != 0xFFFFFFFF && file->file_data_address != (target / FAT_SECTOR_SIZE))
    {
        if (file->file_data_dirty && _flush_data(file) != 0)
        {
            FL_UNLOCK(&_fs);
            return -1;
        }

        // Invalidate file buffer
        file->file_data_address = 0xFFFFFFFF;
        file->file_data_dirty = 0;
    }

    file->bytenum = target;

    FL_UNLOCK(&_fs);

    return 0;
}
//-----------------------------------------------------------------------------
// fl_fgetpos: Get the current file position
//-----------------------------------------------------------------------------
int fl_fgetpos(void *f , uint32 * position)
{
    FL_FILE *file = (FL_FILE *)f;

    if (!file)
        return -1;

    FL_LOCK(&_fs);

    // Get position
    *position = file->bytenum;

    FL_UNLOCK(&_fs);

    return 0;
}
//-----------------------------------------------------------------------------
// fl_ftell: Get the current file position
//-----------------------------------------------------------------------------
long fl_ftell(void *f)
{
    uint32 pos = 0;

    fl_fgetpos(f, &pos);

    return (long)pos;
}
//-----------------------------------------------------------------------------
// fl_feof: Is the file pointer at the end of the stream?
//-----------------------------------------------------------------------------
int fl_feof(void *f)
{
    FL_FILE *file = (FL_FILE *)f;
    int res;

    if (!file)
        return -1;

    FL_LOCK(&_fs);

    if (file->bytenum == file->filelength)
        res = EOF;
    else
        res = 0;

    FL_UNLOCK(&_fs);

    return res;
}
//-----------------------------------------------------------------------------
// fl_fputc: Write a character to the stream
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fl_fputc(int c, void *f)
{
    uint8 data = (uint8)c;
    int res;

    res = fl_fwrite(&data, 1, 1, f);
    if (res == 1)
        return c;
    else
        return -1;  // FIO-S1.3-A: EOF on any failure
}
#endif
//-----------------------------------------------------------------------------
// fl_fwrite: Write a block of data to the stream
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fl_fwrite(const void * data, int size, int count, void *f )
{
    FL_FILE *file = (FL_FILE *)f;
    uint32 sector;
    uint32 offset;
    uint32 length = (size*count);
    uint8 *buffer = (uint8 *)data;
    uint32 bytesWritten = 0;
    uint32 copyCount;
    uint32 io;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!file)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    FL_LOCK(&_fs);

    // No write permissions
    if (!(file->flags & FILE_WRITE))
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_ACCESS);
        return -1;
    }

    io = fatfs_io_error_count();

    // Append writes to end of file
    if (file->flags & FILE_APPEND)
        file->bytenum = file->filelength;
    // Else write to current position

    // Calculate start sector
    sector = file->bytenum / FAT_SECTOR_SIZE;

    // Offset to start copying data from first sector
    offset = file->bytenum % FAT_SECTOR_SIZE;

    while (bytesWritten < length)
    {
        // Whole sector or more to be written?
        if ((offset == 0) && ((length - bytesWritten) >= FAT_SECTOR_SIZE))
        {
            uint32 sectorsWrote;

            // Buffered sector, flush back to disk
            if (file->file_data_address != 0xFFFFFFFF)
            {
                // Flush un-written data to file.
                // FIO-S1.3-A: if that fails, keep the data and stop.
                if (file->file_data_dirty && _flush_data(file) != 0)
                    break;

                file->file_data_address = 0xFFFFFFFF;
                file->file_data_dirty = 0;
            }

            // Write as many sectors as possible
            sectorsWrote = _write_sectors(file, sector, (uint8*)(buffer + bytesWritten), (length - bytesWritten) / FAT_SECTOR_SIZE);

            // FIO-S1.3-A: stop at the first failure; nothing is counted for it
            if (!sectorsWrote)
            {
                FL_SET_ERROR(_fl_write_error(io));
                break;
            }

            copyCount = FAT_SECTOR_SIZE * sectorsWrote;

            // Increase total read count
            bytesWritten += copyCount;

            // Increment file pointer
            file->bytenum += copyCount;

            // Move onto next sector and reset copy offset
            sector+= sectorsWrote;
            offset = 0;
        }
        else
        {
            // We have upto one sector to copy
            copyCount = FAT_SECTOR_SIZE - offset;

            // Only require some of this sector?
            if (copyCount > (length - bytesWritten))
                copyCount = (length - bytesWritten);

            // Do we need to read a new sector?
            if (file->file_data_address != sector)
            {
                // Flush un-written data to file.
                // FIO-S1.3-A: if that fails, keep the data and stop.
                if (file->file_data_dirty && _flush_data(file) != 0)
                    break;

                // If we plan to overwrite the whole sector, we don't need to read it first!
                if (copyCount != FAT_SECTOR_SIZE)
                {
                    // NOTE: This does not have succeed; if last sector of file
                    // reached, no valid data will be read in, but write will
                    // allocate some more space for new data.

                    // Get LBA of sector offset within file
                    int r = _read_sectors(file, sector, file->file_data_sector, 1);

                    // FIO-S1.3-A: a read failure is not "beyond the end of the
                    // chain": never zero-fill and overwrite existing data
                    if (r < 0)
                    {
                        file->file_data_address = 0xFFFFFFFF;
                        file->file_data_dirty = 0;
                        FL_SET_ERROR(_fl_error_since(io, FL_ERR_READ));
                        break;
                    }
                    if (r == 0)
                        memset(file->file_data_sector, 0x00, FAT_SECTOR_SIZE);
                }

                file->file_data_address = sector;
                file->file_data_dirty = 0;
            }

            // Copy from application buffer into sector buffer
            memcpy((uint8*)(file->file_data_sector + offset), (uint8*)(buffer + bytesWritten), copyCount);

            // Mark buffer as dirty
            file->file_data_dirty = 1;

            // Increase total read count
            bytesWritten += copyCount;

            // Increment file pointer
            file->bytenum += copyCount;

            // Move onto next sector and reset copy offset
            sector++;
            offset = 0;
        }
    }

    // Write increased extent of the file?
    if (file->bytenum > file->filelength)
    {
        // Increase file size to new point
        file->filelength = file->bytenum;

        // We are changing the file length and this
        // will need to be writen back at some point
        file->filelength_changed = 1;
    }

#if FATFS_INC_TIME_DATE_SUPPORT
    // If time & date support is enabled, always force directory entry to be
    // written in-order to update file modify / access time & date.
    file->filelength_changed = 1;
#endif

    FL_UNLOCK(&_fs);

    // FIO-S1.3-A: bytes accepted (written to the medium or held in the handle's
    // sector buffer); fewer than requested means an error (see fl_last_error)
    return (int)bytesWritten;
}
#endif
//-----------------------------------------------------------------------------
// fl_fputs: Write a character string to the stream
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fl_fputs(const char * str, void *f)
{
    int len = (int)strlen(str);
    int res = fl_fwrite(str, 1, len, f);

    if (res == len)
        return len;
    else
        return -1;  // FIO-S1.3-A: EOF on any failure
}
#endif
//-----------------------------------------------------------------------------
// fl_remove: Remove a file from the filesystem
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fl_remove( const char * filename )
{
    FL_FILE* file;
    int res = -1;
    int err;
    uint32 io;

    FATFS_PERF_INC(remove);

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return -1;
    }

    if (!filename)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    // No write access?
    if (!_fs.disk_io.write_media)
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return -1;
    }

    FL_LOCK(&_fs);

    // Use _open_file as this will check if the file is already open!
    // FIO-SAVE-L1 (R25): a mutation resolves every component STRICTly
    // (FIO-SAVE-L1-B-R1 RV03: MUTATE)
    file = _open_file(filename, FATFS_LOOKUP_MUTATE);

    // FIO-SAVE-L1 (R26): a READ_ONLY file is never removed (before any write)
    if (file && (_fl_open_attr & FILE_ATTR_READ_ONLY))
    {
        _free_file(file);
        file = NULL;
        FL_SET_ERROR(FL_ERR_ACCESS);
    }

    if (file)
    {
        file->flags = FILE_READ;

        // FIO-S1.3-A: remove the directory entry first. If that fails, nothing
        // is freed (the file still exists) and the handle is released.
        io = fatfs_io_error_count();
        if (!fatfs_mark_file_deleted(&_fs, file->parentcluster, (char*)file->shortfilename))
        {
            err = _fl_error_since(io, FL_ERR_NOT_FOUND);
            _close_file(file);
            FL_SET_ERROR(err);
        }
        else
        {
            // Delete allocated space
            io = fatfs_io_error_count();
            if (!fatfs_free_cluster_chain(&_fs, file->startcluster))
            {
                // The entry is gone; clusters not freed remain allocated (lost).
                // FIO-S1.3-B: without a media error the chain itself was invalid.
                err = _fl_error_since(io, FL_ERR_CHAIN);
                _close_file(file);
                FL_SET_ERROR(err);
            }
            // Close the handle: writes back the freed FAT entries
            else if (_close_file(file) == 0)
                res = 0;
        }
    }

    FL_UNLOCK(&_fs);

    return res;
}
#endif
//-----------------------------------------------------------------------------
// fl_createdirectory: Create a directory based on a path
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fl_createdirectory(const char *path)
{
    int res;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!_filelib_valid || !path)
    {
        FL_SET_ERROR(!path ? FL_ERR_ARG : FL_ERR_NOT_MOUNTED);
        return 0;
    }

    FL_LOCK(&_fs);
    res =_create_directory((char*)path);
    FL_UNLOCK(&_fs);

    return res;
}
#endif
//-----------------------------------------------------------------------------
// fl_listdirectory: List a directory based on a path
//-----------------------------------------------------------------------------
#if FATFS_DIR_LIST_SUPPORT
void fl_listdirectory(const char *path)
{
    FL_DIR dirstat;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_LOCK(&_fs);

    FAT_PRINTF(("\r\nDirectory %s\r\n", path));

    if (fl_opendir(path, &dirstat))
    {
        struct fs_dir_ent dirent;

        while (fl_readdir(&dirstat, &dirent) == 0)
        {
#if FATFS_INC_TIME_DATE_SUPPORT
            int d,m,y,h,mn,s;
            fatfs_convert_from_fat_time(dirent.write_time, &h,&m,&s);
            fatfs_convert_from_fat_date(dirent.write_date, &d,&mn,&y);
            FAT_PRINTF(("%02d/%02d/%04d  %02d:%02d      ", d,mn,y,h,m));
#endif

            if (dirent.is_dir)
            {
                FAT_PRINTF(("%s <DIR>\r\n", dirent.filename));
            }
            else
            {
                FAT_PRINTF(("%s [%ld bytes]\r\n", dirent.filename, dirent.size));
            }
        }

        fl_closedir(&dirstat);
    }

    FL_UNLOCK(&_fs);
}
#endif
//-----------------------------------------------------------------------------
// fl_opendir: Opens a directory for listing
//-----------------------------------------------------------------------------
#if FATFS_DIR_LIST_SUPPORT
FL_DIR* fl_opendir(const char* path, FL_DIR *dir)
{
    int levels;
    int res = 1;
    uint32 cluster = FAT32_INVALID_CLUSTER;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_LOCK(&_fs);

    levels = fatfs_total_path_levels((char*)path) + 1;

    // If path is in the root dir
    if (levels == 0)
        cluster = fatfs_get_root_cluster(&_fs);
    // Find parent directory start cluster
    else
        res = _open_directory((char*)path, &cluster, FATFS_LOOKUP_LEGACY_READ, NULL);

    if (res)
        fatfs_list_directory_start(&_fs, dir, cluster);

    FL_UNLOCK(&_fs);

    return cluster != FAT32_INVALID_CLUSTER ? dir : 0;
}
#endif
//-----------------------------------------------------------------------------
// fl_readdir: Get next item in directory
//-----------------------------------------------------------------------------
#if FATFS_DIR_LIST_SUPPORT
int fl_readdir(FL_DIR *dirls, fl_dirent *entry)
{
    int res = 0;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_LOCK(&_fs);

    // FIO-SAVE-L1 (R31): -1 at the end of the directory (fl_last_error() ==
    // FL_OK) and on a traversal error (fl_last_error() = FL_ERR_READ/CHAIN)
    {
        uint32 io;

        FL_RESET_ERRORS();
        io = fatfs_io_error_count();
        res = fatfs_list_directory_next(&_fs, dirls, entry);
        if (!res && fatfs_io_error_count() != io)
            FL_SET_ERROR(fatfs_io_error_last());
    }

    FL_UNLOCK(&_fs);

    return res ? 0 : -1;
}
#endif
//-----------------------------------------------------------------------------
// fl_closedir: Close directory after listing
//-----------------------------------------------------------------------------
#if FATFS_DIR_LIST_SUPPORT
int fl_closedir(FL_DIR* dir)
{
    // Not used
    return 0;
}
#endif
//-----------------------------------------------------------------------------
// fl_is_dir: Is this a directory?
//-----------------------------------------------------------------------------
#if FATFS_DIR_LIST_SUPPORT
int fl_is_dir(const char *path)
{
    int res = 0;
    FL_DIR dir;

    if (fl_opendir(path, &dir))
    {
        res = 1;
        fl_closedir(&dir);
    }

    return res;
}
#endif
//-----------------------------------------------------------------------------
// fl_format: Format a partition with either FAT16 or FAT32 based on size
//-----------------------------------------------------------------------------
#if FATFS_INC_FORMAT_SUPPORT
int fl_format(uint32 volume_sectors, const char *name)
{
    // FIO-SAVE-L1 (R27): the geometry changes; no snapshot until a new attach
    fatfs_geometry_invalidate();
    return fatfs_format(&_fs, volume_sectors, name);
}
#endif /*FATFS_INC_FORMAT_SUPPORT*/
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R12/R33): fl_fcreate: exclusive create (see fat_filelib.h)
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
void* fl_fcreate(const char *path)
{
    FL_FILE *file;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return NULL;
    }

    if (!_fs.disk_io.write_media)
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return NULL;
    }

    if (!path || strlen(path) >= FATFS_MAX_LONG_FILENAME)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return NULL;
    }

    FL_LOCK(&_fs);

    // Unwritten FAT changes (for example of another open file) could be
    // written back by a FAT window eviction during the read-only preflight;
    // refuse instead of writing them (the zero-write guarantee)
    if (fatfs_fat_dirty(&_fs))
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_BUSY);
        return NULL;
    }

    // Shared creation path without any existing-file fallback
    file = _create_file(path);
    if (file)
    {
        file->flags = FILE_WRITE;
        FL_SET_ERROR(FL_OK);
    }

    FL_UNLOCK(&_fs);
    return file;
}
#endif
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R14/R25): fl_lookup: lookup without a handle and without writes
//-----------------------------------------------------------------------------
int fl_lookup(const char *path, int policy, struct fl_lookup_result *out)
{
    static char lpath[FATFS_MAX_LONG_FILENAME];
    static char lname[FATFS_MAX_LONG_FILENAME];
    struct fat_dir_entry e;
    uint32 parent;
    int legacy = 0, legacy_parent = 0, err = 0, r;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!path || !out || (policy != FL_LOOKUP_STRICT && policy != FL_LOOKUP_LEGACY_READ))
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    memset(out, 0, sizeof(*out));

    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return -1;
    }

    FL_LOCK(&_fs);

    // FIO-SAVE-L1-B-R1 (RV01): a traversal may need FAT windows that the cache
    // does not hold; evicting a window with unwritten changes (for example of
    // an open write handle) would write it back. Refuse instead: no write, no
    // flush of unrelated pending state, handles and pending data unchanged.
    if (fatfs_fat_dirty(&_fs))
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_BUSY);
        return -1;
    }

    memset(lpath, 0, sizeof(lpath));
    memset(lname, 0, sizeof(lname));
    if (fatfs_split_path((char*)path, lpath, sizeof(lpath), lname, sizeof(lname)) == -1 ||
        (policy == FL_LOOKUP_STRICT ? !fatfs_component_valid(lname) : !fatfs_component_valid_legacy(lname)))
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    if (lpath[0] == 0)
        parent = fatfs_get_root_cluster(&_fs);
    else if (!_open_directory(lpath, &parent, policy, &legacy_parent))
    {
        FL_UNLOCK(&_fs);
        return -1;          // error set by _open_directory
    }

    r = fatfs_lookup_entry(&_fs, parent, lname, policy, &e, &legacy, &err);
    FL_UNLOCK(&_fs);

    if (r < 0)
    {
        FL_SET_ERROR(err);
        return -1;
    }

    out->legacy_parent = (uint8)legacy_parent;
    if (r == 0)
    {
        out->kind = FL_LOOKUP_NONE;
        return 0;
    }

    out->kind = fatfs_entry_is_dir(&e) ? FL_LOOKUP_DIR : FL_LOOKUP_FILE;
    out->start_cluster = ((FAT_HTONS((uint32)e.FstClusHI))<<16) + FAT_HTONS(e.FstClusLO);
    out->size = FAT_HTONL(e.FileSize);
    out->attr = e.Attr;
    memcpy(out->sfn, e.Name, FAT_SFN_SIZE_FULL);
    out->legacy_match = (uint8)legacy;
    return 0;
}
//-----------------------------------------------------------------------------
// FAT-EXCHANGE (Kilo68k Stage 3B): fl_exchange
//-----------------------------------------------------------------------------
// One resolved operand: its directory entry (copy), the location of its short
// entry (directory sector index and slot) and the last cluster of its chain.
struct _xchg_entry
{
    struct fat_dir_entry e;
    uint32 start;
    uint32 size;
    uint32 sector;          // index of the directory sector (fatfs_dir_sector)
    int item;               // slot within that sector
    uint32 last;            // last cluster of the chain (0 = empty file)
};

static uint8 _xchg_wbuf[FAT_SECTOR_SIZE];
static uint8 _xchg_rbuf[FAT_SECTOR_SIZE];

// Byte comparison without a C library dependency: 1 if equal
static int _xchg_equal(const volatile void *a, const void *b, uint32 n)
{
    const volatile uint8 *p = (const volatile uint8 *)a;
    const uint8 *q = (const uint8 *)b;

    while (n--)
        if (*p++ != *q++)
            return 0;
    return 1;
}

// Resolve one path in the already resolved parent directory 'dir' (the
// caller checked that the parent of both paths is the same directory).
static int _xchg_resolve(uint32 dir, const char *name, struct _xchg_entry *x)
{
    uint32 io = fatfs_io_error_count();
    uint32 s;
    int item, slots, legacy = 0, err = 0, r;

    r = fatfs_lookup_entry(&_fs, dir, name, FATFS_LOOKUP_MUTATE, &x->e, &legacy, &err);
    if (r < 0)
    {
        FL_SET_ERROR(err);
        return 0;
    }
    if (r == 0)
    {
        FL_SET_ERROR(FL_ERR_NOT_FOUND);
        return 0;
    }
    if (fatfs_entry_is_dir(&x->e) || (x->e.Attr & (FILE_ATTR_VOLUME_ID | FILE_ATTR_DIRECTORY)))
    {
        FL_SET_ERROR(FL_ERR_NOT_FILE);
        return 0;
    }
    // Only plain files (no READ_ONLY, HIDDEN or SYSTEM)
    if (x->e.Attr & (FILE_ATTR_READ_ONLY | FILE_ATTR_HIDDEN | FILE_ATTR_SYSTEM))
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return 0;
    }
    x->start = ((uint32)FAT_HTONS(x->e.FstClusHI) << 16) | FAT_HTONS(x->e.FstClusLO);
    x->size = FAT_HTONL(x->e.FileSize);

    // Location of the (unique, checked by the lookup) short entry
    for (s = 0; ; s++)
    {
        if (!fatfs_dir_sector(&_fs, dir, s))
            break;
        slots = fatfs_dir_slots(&_fs, dir, s);
        for (item = 0; item < slots; item++)
        {
            STRUCT_PACKED_VOLATILE struct fat_dir_entry *d =
                (struct fat_dir_entry *)(_fs.currentsector.sector + FAT_DIR_ENTRY_SIZE * item);
            if (fatfs_entry_sfn_only(d) && _xchg_equal(d->Name, x->e.Name, FAT_SFN_SIZE_FULL))
            {
                x->sector = s;
                x->item = item;
                return 1;
            }
        }
    }
    FL_SET_ERROR(_fl_error_since(io, FL_ERR_NOT_FOUND));
    return 0;
}

// Chain check without any write: a non-empty file must have a chain of
// exactly ceil(size / cluster bytes) valid data clusters ending in an
// end-of-chain mark; an empty file must have start cluster 0. The walk is
// bounded by that length (a loop can never reach the end mark at the
// required position, so it is rejected). On success x->last is the last
// cluster (0 for an empty file).
static int _xchg_chain(struct _xchg_entry *x)
{
    uint32 cluster_bytes = (uint32)_fs.sectors_per_cluster * FAT_SECTOR_SIZE;
    uint32 max = fatfs_max_cluster(&_fs);
    uint32 n, i, c, next;

    x->last = 0;
    if (x->size == 0)
    {
        if (x->start != 0)
        {
            FL_SET_ERROR(FL_ERR_CHAIN);
            return 0;
        }
        return 1;
    }
    n = (x->size - 1) / cluster_bytes + 1;
    if (x->start < 2 || x->start > max || n > max - 1)
    {
        FL_SET_ERROR(FL_ERR_CHAIN);
        return 0;
    }
    c = x->start;
    for (i = 1; ; i++)
    {
        uint32 io = fatfs_io_error_count();

        next = fatfs_find_next_cluster(&_fs, c);
        if (fatfs_io_error_count() != io)
        {
            FL_SET_ERROR(fatfs_io_error_last());
            return 0;
        }
        if (i == n)
        {
            if (next != FAT32_LAST_CLUSTER)
            {
                FL_SET_ERROR(FL_ERR_CHAIN);     // longer than the size (or a loop)
                return 0;
            }
            x->last = c;
            return 1;
        }
        // free (0), reserved (1), bad, end mark or out of range: too short/corrupt
        if (next < 2 || next > max)
        {
            FL_SET_ERROR(FL_ERR_CHAIN);
            return 0;
        }
        c = next;
    }
}

// 1 if an open handle refers to the short entry 'sfn' of directory 'dir'
// (compared by entry, not by the path text, so aliases are covered)
static int _xchg_entry_open(uint32 dir, const uint8 *sfn)
{
    struct fat_node *node;

    fat_list_for_each(&_open_file_list, node)
    {
        FL_FILE *f = fat_list_entry(node, FL_FILE, list_node);
        if (f->parentcluster == dir && _xchg_equal(f->shortfilename, sfn, FAT_SFN_SIZE_FULL))
            return 1;
    }
    return 0;
}

// One exchange write: entry 'x' in directory 'dir' gets (start, size). The
// sector is read afresh (never from the cache, so a same-sector W2 keeps W1),
// the entry must still hold its validated values, only the cluster and size
// fields change, then the sector is written and read back.
// Returns 1 = confirmed; 0 = not attempted (nothing written, error set);
// -1 = attempted, not confirmed (error set).
static int _xchg_write(uint32 dir, const struct _xchg_entry *x, uint32 start, uint32 size)
{
    STRUCT_PACKED_VOLATILE struct fat_dir_entry *d;
    uint32 lba;

    _fs.currentsector.address = FAT32_INVALID_CLUSTER;
    if (!fatfs_dir_sector(&_fs, dir, x->sector) || x->item >= fatfs_dir_slots(&_fs, dir, x->sector))
    {
        _fs.currentsector.address = FAT32_INVALID_CLUSTER;
        FL_SET_ERROR(FL_ERR_READ);
        return 0;
    }
    lba = _fs.currentsector.address;
    memcpy(_xchg_wbuf, _fs.currentsector.sector, FAT_SECTOR_SIZE);
    _fs.currentsector.address = FAT32_INVALID_CLUSTER;

    d = (struct fat_dir_entry *)(_xchg_wbuf + FAT_DIR_ENTRY_SIZE * x->item);
    if (!_xchg_equal(d, &x->e, sizeof(struct fat_dir_entry)))
    {
        FL_SET_ERROR(FL_ERR_READ);      // the entry changed since validation
        return 0;
    }
    d->FstClusHI = FAT_HTONS((uint16)((start >> 16) & 0xFFFF));
    d->FstClusLO = FAT_HTONS((uint16)(start & 0xFFFF));
    d->FileSize = FAT_HTONL(size);

    if (!_fs.disk_io.write_media(lba, _xchg_wbuf, 1))
    {
        FL_SET_ERROR(FL_ERR_WRITE);
        return -1;
    }
    if (!_fs.disk_io.read_media(lba, _xchg_rbuf, 1))
    {
        FL_SET_ERROR(FL_ERR_READ);
        return -1;
    }
    if (!_xchg_equal(_xchg_rbuf, _xchg_wbuf, FAT_SECTOR_SIZE))
    {
        FL_SET_ERROR(FL_ERR_WRITE);
        return -1;
    }
    return 1;
}

// Validation shared by fl_exchange and fl_exchange_check; with dry != 0 it
// stops after the last check (no write) and reports success as EXCHANGED.
static int _xchg_run(const char *original, const char *replacement, int *outcome, int dry)
{
    static char opath[FATFS_MAX_LONG_FILENAME], oname[FATFS_MAX_LONG_FILENAME];
    static char rpath[FATFS_MAX_LONG_FILENAME], rname[FATFS_MAX_LONG_FILENAME];
    static struct _xchg_entry o, r;
    uint32 odir, rdir;
    int w;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!outcome)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }
    *outcome = FL_XCHG_REJECTED;

    if (!original || !replacement)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }
    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return -1;
    }
    if (!_fs.disk_io.write_media)
    {
        FL_SET_ERROR(FL_ERR_ACCESS);
        return -1;
    }

    FL_LOCK(&_fs);

    // Unwritten FAT changes: a traversal could write them back (RV01)
    if (fatfs_fat_dirty(&_fs))
    {
        FL_SET_ERROR(FL_ERR_BUSY);
        goto out;
    }

    memset(opath, 0, sizeof(opath)); memset(oname, 0, sizeof(oname));
    memset(rpath, 0, sizeof(rpath)); memset(rname, 0, sizeof(rname));
    if (fatfs_split_path((char*)original, opath, sizeof(opath), oname, sizeof(oname)) == -1 ||
        fatfs_split_path((char*)replacement, rpath, sizeof(rpath), rname, sizeof(rname)) == -1 ||
        !fatfs_component_valid(oname) || !fatfs_component_valid(rname))
    {
        FL_SET_ERROR(FL_ERR_ARG);
        goto out;
    }

    // Parent directories, resolved STRICTly for a mutation; compared by cluster
    if (opath[0] == 0)
        odir = fatfs_get_root_cluster(&_fs);
    else if (!_open_directory(opath, &odir, FATFS_LOOKUP_MUTATE, NULL))
        goto out;
    if (rpath[0] == 0)
        rdir = fatfs_get_root_cluster(&_fs);
    else if (!_open_directory(rpath, &rdir, FATFS_LOOKUP_MUTATE, NULL))
        goto out;
    if (odir != rdir)
    {
        FL_SET_ERROR(FL_ERR_ARG);           // different directories
        goto out;
    }

    if (!_xchg_resolve(odir, oname, &o) || !_xchg_resolve(odir, rname, &r))
        goto out;

    // Distinct physical entries (short names are unique in a directory, so
    // equal short names mean the same file reached through two aliases)
    if (_xchg_equal(o.e.Name, r.e.Name, FAT_SFN_SIZE_FULL))
    {
        FL_SET_ERROR(FL_ERR_ARG);
        goto out;
    }
    if (_xchg_entry_open(odir, o.e.Name) || _xchg_entry_open(odir, r.e.Name))
    {
        FL_SET_ERROR(FL_ERR_BUSY);
        goto out;
    }

    // Chains: valid, exact length, and disjoint. Two valid chains that share
    // any cluster share every later cluster up to the common end mark (each
    // FAT entry has one successor), so they are disjoint exactly when their
    // last clusters differ. Empty files own no cluster.
    if (!_xchg_chain(&o) || !_xchg_chain(&r))
        goto out;
    if (o.last != 0 && o.last == r.last)
    {
        FL_SET_ERROR(FL_ERR_CHAIN);
        goto out;
    }
    // The chain walk may have replaced the FAT window; it must still be clean
    if (fatfs_fat_dirty(&_fs))
    {
        FL_SET_ERROR(FL_ERR_BUSY);
        goto out;
    }

    if (dry)
    {
        *outcome = FL_XCHG_EXCHANGED;   // all preconditions hold; nothing written
        goto out;
    }

    // W1: the replacement entry takes the original's chain and size
    w = _xchg_write(odir, &r, o.start, o.size);
    if (w == 0)
    {
        *outcome = FL_XCHG_UNCHANGED;
        goto out;
    }
    if (w < 0)
    {
        *outcome = FL_XCHG_UNCERTAIN_W1;
        goto out;
    }

    // W2: the original entry takes the replacement's chain and size
    w = _xchg_write(odir, &o, r.start, r.size);
    if (w == 0)
    {
        *outcome = FL_XCHG_INCOMPLETE;
        goto out;
    }
    if (w < 0)
    {
        *outcome = FL_XCHG_UNCERTAIN_W2;
        goto out;
    }

    *outcome = FL_XCHG_EXCHANGED;

out:
    FL_UNLOCK(&_fs);
    return *outcome == FL_XCHG_EXCHANGED ? 0 : -1;
}

int fl_exchange(const char *original, const char *replacement, int *outcome)
{
    FATFS_PERF_INC(xchg);
    return _xchg_run(original, replacement, outcome, 0);
}

int fl_exchange_check(const char *a, const char *b)
{
    int outcome;

    FATFS_PERF_INC(xchg_check);
    return _xchg_run(a, b, &outcome, 1);
}

//-----------------------------------------------------------------------------
// FIO-REPLACE (Kilo68k Stage 3D): fl_free_clusters_at_least
//-----------------------------------------------------------------------------
int fl_free_clusters_at_least(uint32 need)
{
    uint32 c, max, found = 0;
    int res = 1;

    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!_filelib_valid)
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return -1;
    }
    if (need == 0)
        return 1;

    FL_LOCK(&_fs);

    // A FAT window with unwritten changes could be written back while the
    // scan replaces windows (RV01): refuse instead
    if (fatfs_fat_dirty(&_fs))
    {
        FL_UNLOCK(&_fs);
        FL_SET_ERROR(FL_ERR_BUSY);
        return -1;
    }

    max = fatfs_max_cluster(&_fs);
    res = 0;
    for (c = 2; c <= max && c >= 2; c++)
    {
        uint32 io = fatfs_io_error_count();
        uint32 v;

        FATFS_PERF_INC(freecnt_entries);
        v = fatfs_find_next_cluster(&_fs, c);

        if (fatfs_io_error_count() != io)
        {
            FL_SET_ERROR(fatfs_io_error_last());
            res = -1;
            break;
        }
        if (v == 0 && ++found >= need)
        {
            res = 1;
            break;
        }
    }

    FL_UNLOCK(&_fs);
    return res;
}
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R15/R27): fl_get_geometry: copy of the attached geometry
//-----------------------------------------------------------------------------
int fl_get_geometry(struct fl_geometry *out)
{
    // If first call to library, initialise
    CHECK_FL_INIT();

    FL_RESET_ERRORS();

    if (!out)
    {
        FL_SET_ERROR(FL_ERR_ARG);
        return -1;
    }

    if (!_filelib_valid || !fatfs_geometry_get(out))
    {
        FL_SET_ERROR(FL_ERR_NOT_MOUNTED);
        return -1;
    }
    return 0;
}
//-----------------------------------------------------------------------------
// fl_get_fs:
//-----------------------------------------------------------------------------
#ifdef FATFS_INC_TEST_HOOKS
struct fatfs* fl_get_fs(void)
{
    return &_fs;
}
#endif
