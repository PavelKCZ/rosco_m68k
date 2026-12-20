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
#include <string.h>
#include "fat_defs.h"
#include "fat_access.h"
#include "fat_table.h"
#include "fat_write.h"
#include "fat_string.h"
#include "fat_misc.h"

#if FATFS_INC_WRITE_SUPPORT
//-----------------------------------------------------------------------------
// fatfs_add_free_space: Allocate another cluster of free space to the end
// of a files cluster chain.
// FAT-DIRGROW (F-DG-04, OD-DG-5, documented only): this function links the
// previous cluster before marking the new one and does not persist the mark
// before a link in another FAT sector (the FIO-S1.3-C order). It is
// unreachable from the current callers (fatfs_allocate_free_space with
// newFile = 1 and one cluster returns before calling it) and must not be used
// for directory growth (see fatfs_fat_link_new_run).
//-----------------------------------------------------------------------------
int fatfs_add_free_space(struct fatfs *fs, uint32 *startCluster, uint32 clusters)
{
    uint32 i;
    uint32 nextcluster;
    uint32 start = *startCluster;

    // Set the next free cluster hint if it was set to unknown
    if (fs->next_free_cluster == FAT32_LAST_CLUSTER)
        fatfs_set_fs_info_next_free_cluster(fs, fs->rootdir_first_cluster);

    for (i=0;i<clusters;i++)
    {
        // Start looking for free clusters from the beginning
        if (fatfs_find_blank_cluster(fs, fs->next_free_cluster, &nextcluster))
        {
            // Point last to this (FIO-S1.3-A: results checked)
            if (!fatfs_fat_set_cluster(fs, start, nextcluster))
                return 0;

            // Point this to end of file
            if (!fatfs_fat_set_cluster(fs, nextcluster, FAT32_LAST_CLUSTER))
                return 0;

            // Adjust argument reference
            start = nextcluster;
            if (i == 0) {
                *startCluster = nextcluster;
                fatfs_set_fs_info_next_free_cluster(fs, *startCluster);
            }
        }
        else
            return 0;
    }

    return 1;
}
//-----------------------------------------------------------------------------
// fatfs_allocate_free_space: Add an ammount of free space to a file either from
// 'startCluster' if newFile = false, or allocating a new start to the chain if
// newFile = true.
//-----------------------------------------------------------------------------
int fatfs_allocate_free_space(struct fatfs *fs, int newFile, uint32 *startCluster, uint32 size)
{
    uint32 clusterSize;
    uint32 clusterCount;
    uint32 nextcluster;

    if (size==0)
        return 0;

    // Set the next free cluster hint if it was set to unknown
    if (fs->next_free_cluster == FAT32_LAST_CLUSTER)
        fatfs_set_fs_info_next_free_cluster(fs, fs->rootdir_first_cluster);

    // Work out size and clusters
    clusterSize = fs->sectors_per_cluster * FAT_SECTOR_SIZE;
    clusterCount = (size / clusterSize);

    // If any left over
    if (size-(clusterSize*clusterCount))
        clusterCount++;

    // Allocated first link in the chain if a new file
    if (newFile)
    {
        if (!fatfs_find_blank_cluster(fs, fs->next_free_cluster, &nextcluster))
            return 0;

        // If this is all that is needed then all done
        if (clusterCount==1)
        {
            if (!fatfs_fat_set_cluster(fs, nextcluster, FAT32_LAST_CLUSTER))
                return 0;
            *startCluster = nextcluster;
            fatfs_set_fs_info_next_free_cluster(fs, *startCluster);
            return 1;
        }
    }
    // Allocate from end of current chain (startCluster is end of chain)
    else
        nextcluster = *startCluster;

    if (!fatfs_add_free_space(fs, &nextcluster, clusterCount))
            return 0;

    return 1;
}
//-----------------------------------------------------------------------------
// FAT-DIRGROW (F-I5-01): directory space planning and directory growth
//-----------------------------------------------------------------------------
// A new directory entry needs S contiguous logical slots (LFN entries + SFN).
// fatfs_dir_plan() is the single capacity calculation used by both the
// read-only preflight (fatfs_dir_entry_space) and the mutation
// (fatfs_add_file_entry). It never writes; with clean FAT windows it is
// physically read-only (it may write back FAT windows that were already
// dirty on entry, through the FAT window cache).
//
// Units: slots (32-byte entries); C = slots per cluster = 16 * spc; T = free
// run ending at the last slot of a cluster-chain directory; L = clusters in
// the chain; N = clusters to add = ceil((S - T) / C).
//
// Directory capacity (structural) and operation capacity (allocation) are
// separate: DIR_FULL = no run of S slots and the directory cannot grow (FAT16
// fixed root, or the 65536-slot bound); NO_SPACE = fewer than
// N + extra_clusters free clusters. Structural refusals come first.
//
// Precondition PC-3: the caller has completed a full-directory lookup of the
// same directory in the same call (_fl_prepare_name), which detects chain
// corruption beyond a sufficient run; the plan may stop at the first
// sufficient run.
//-----------------------------------------------------------------------------
#define FATFS_DIR_SLOTS_MAX     (MAX_LONGFILENAME_ENTRIES + 1)
#define FATFS_DIR_GROW_MAX      ((FATFS_DIR_SLOTS_MAX + FAT_DIR_ENTRIES_PER_SECTOR - 1) / FAT_DIR_ENTRIES_PER_SECTOR)
#define FATFS_DIR_MAX_SECTORS_W (FATFS_DIR_MAX_SLOTS / FAT_DIR_ENTRIES_PER_SECTOR)

struct fatfs_dir_plan
{
    uint32 start_sector;                // logical directory sector of the first slot
    uint32 start_offset;                // slot within that sector
    uint32 need;                        // N (0 = an existing run holds the entry)
    uint32 slots;                       // S
    uint32 trailing;                    // T (meaningful when need > 0)
    uint32 chain_clusters;              // L (0 for the FAT16 fixed root)
    uint32 tail;                        // last chain cluster (when need > 0)
    uint32 newc[FATFS_DIR_GROW_MAX];    // selected free clusters (select mode)
};

// FIO-SAVE-L1 (D13): logical reason of the last "no directory space" result
static int _fatfs_dir_space_reason = FATFS_ERR_DIR_FULL;

int fatfs_dir_space_reason(void)
{
    return _fatfs_dir_space_reason;
}

// FAT-DIRGROW (F-DG-07): primary failure of the current directory-entry
// operation, captured before any cleanup so that a later cleanup error cannot
// replace it. 0 = none. Reset at the start of fatfs_dir_entry_space and
// fatfs_add_file_entry; meaningful only directly after fatfs_add_file_entry
// returned 0.
static int _fatfs_dir_primary = 0;

int fatfs_dir_primary_error(void)
{
    return _fatfs_dir_primary;
}

static void _fatfs_dir_capture(uint32 io_step, int logical)
{
    if (_fatfs_dir_primary == 0)
        _fatfs_dir_primary = (fatfs_io_error_count() != io_step) ? fatfs_io_error_last() : logical;
}

// 1 = feasible (plan filled), 0 = refused (_fatfs_dir_space_reason, no media
// error recorded) or failed (media or chain error recorded in the I/O error
// count). Reads only.
static int fatfs_dir_plan(struct fatfs *fs, uint32 dirCluster, uint32 slots,
                          uint32 extra_clusters, int select, struct fatfs_dir_plan *p)
{
    STRUCT_PACKED_VOLATILE struct fat_dir_entry *directoryEntry;
    uint32 spc = fs->sectors_per_cluster;
    uint32 C = FAT_DIR_ENTRIES_PER_SECTOR * spc;
    int fixed = (fs->fat_type == FAT_TYPE_16 && dirCluster == 0);
    uint32 run = 0;
    uint32 run_sector = 0, run_offset = 0;
    uint32 x = 0;
    uint32 want;
    int item, nslots, found_run = 0;
    int i;
#if FATFS_DIR_EOD
    int eod = 0;
#endif

    // Every field is defined on every return path
    p->start_sector = 0;
    p->start_offset = 0;
    p->need = 0;
    p->slots = slots;
    p->trailing = 0;
    p->chain_clusters = 0;
    p->tail = 0;
    for (i = 0; i < FATFS_DIR_GROW_MAX; i++)
        p->newc[i] = 0;

    _fatfs_dir_space_reason = FATFS_ERR_DIR_FULL;

    // Guards (unreachable through the name validation of fat_filelib.c)
    if (slots < 1 || slots > FATFS_DIR_SLOTS_MAX || spc == 0)
        return 0;

    // Scan: the run rule of the original fatfs_find_free_dir_offset (LFN text,
    // deleted and blank slots extend a run; any other slot resets it; a run
    // is sufficient when it reaches S at a deleted or blank slot)
    while (1)
    {
        uint32 io = fatfs_io_error_count();

        if (!fatfs_dir_sector(fs, dirCluster, x))
        {
            // A read or chain failure is never the end of the directory
            if (fatfs_io_error_count() != io)
                return 0;
            break;
        }

        // FAT-DIRGROW (OD-DG-4): every visited slot of a cluster-chain
        // directory lies below the 65536-slot bound (fatfs_dir_sector refuses
        // sectors beyond it with FATFS_ERR_CHAIN); checked here explicitly so
        // that the run path can never use a slot beyond the bound
        if (!fixed && x >= FATFS_DIR_MAX_SECTORS_W)
        {
            fatfs_io_error_note(FATFS_ERR_CHAIN);
            return 0;
        }

        nslots = fatfs_dir_slots(fs, dirCluster, x);
        for (item = 0; item < nslots; item++)
        {
            directoryEntry = (struct fat_dir_entry*)(fs->currentsector.sector + FAT_DIR_ENTRY_SIZE * item);

#if FATFS_DIR_EOD
            // Stage 6A.4-D: every slot from the end-of-directory marker on must
            // be blank. A used, deleted or LFN slot beyond it is not a live
            // entry; writing the new entry would move the marker over it and
            // expose it, so the placement fails closed (no write)
            if (fs->currentsector.sector[FAT_DIR_ENTRY_SIZE * item] == FILE_HEADER_BLANK)
                eod = 1;
            else if (eod)
            {
                fatfs_io_error_note(FATFS_ERR_CHAIN);
                return 0;
            }
#endif

            if (fatfs_entry_lfn_text(directoryEntry))
            {
                if (run == 0)
                {
                    run_sector = x;
                    run_offset = (uint32)item;
                }
                run++;
            }
            else if (fs->currentsector.sector[FAT_DIR_ENTRY_SIZE * item] == FILE_HEADER_DELETED ||
                     fs->currentsector.sector[FAT_DIR_ENTRY_SIZE * item] == FILE_HEADER_BLANK)
            {
                if (run == 0)
                {
                    run_sector = x;
                    run_offset = (uint32)item;
                }
                run++;

                if (run >= slots)
                {
                    found_run = 1;
                    break;
                }
            }
            else
                run = 0;
        }

        if (found_run)
        {
#if FATFS_DIR_EOD
            // Stage 6A.4-D: a run that reaches the marker moves it to the slot
            // after the run, which must therefore be blank too (or the end of
            // the directory); otherwise the write would expose that slot
            if (eod)
            {
                uint32 io = fatfs_io_error_count();
                int next_blank;

                if (item + 1 < nslots)
                    next_blank = fs->currentsector.sector[FAT_DIR_ENTRY_SIZE * (item + 1)] == FILE_HEADER_BLANK;
                else if (!fixed && x + 1 >= FATFS_DIR_MAX_SECTORS_W)
                    next_blank = 1;     // the slot bound ends the directory
                else if (fatfs_dir_sector(fs, dirCluster, x + 1))
                    next_blank = fatfs_dir_slots(fs, dirCluster, x + 1) == 0 ||
                                 fs->currentsector.sector[0] == FILE_HEADER_BLANK;
                else if (fatfs_io_error_count() != io)
                    return 0;           // read or chain failure (recorded)
                else
                    next_blank = 1;     // end of the directory

                if (!next_blank)
                {
                    fatfs_io_error_note(FATFS_ERR_CHAIN);
                    return 0;
                }
            }
#endif
            break;
        }

        x++;
    }

    // FAT-DIRGROW (IF-B-01): the sufficiency test of the run rule fires only at
    // deleted or blank slots, so a trailing run that ends in orphan LFN slots
    // can reach S without it. Such a run at the end of the directory holds the
    // entry without growth (the original code grew the directory by one
    // unneeded cluster and still wrote into this run); also guards the
    // unsigned S - T below.
    if (!found_run && !fixed && run >= slots)
        found_run = 1;

    if (found_run)
    {
        p->start_sector = run_sector;
        p->start_offset = run_offset;
        p->need = 0;
    }
    else
    {
        uint32 L, T, N, max_clusters;
        int r;

        // FIO-S1.3-E (W20): the FAT16 fixed root is never extended
        if (fixed)
            return 0;

        // A cluster-chain directory ends at a cluster boundary
        if (x == 0 || (x % spc) != 0)
        {
            fatfs_io_error_note(FATFS_ERR_CHAIN);
            return 0;
        }

        L = x / spc;
        T = run;                                // < slots here
        N = (slots - T + C - 1) / C;            // slots <= 21, C <= 2048: no overflow

        // FAT-DIRGROW (OD-DG-4): growth must keep (L + N) * C <= 65536
        max_clusters = FATFS_DIR_MAX_SLOTS / C;
        if (N > FATFS_DIR_GROW_MAX || L > max_clusters || N > max_clusters - L)
            return 0;

        if (T == 0)
        {
            p->start_sector = L * spc;
            p->start_offset = 0;
        }
        else
        {
            p->start_sector = run_sector;
            p->start_offset = run_offset;
        }

        // Tail through the checked traversal (cycle and link checks)
        r = fatfs_dir_chain_cluster(fs, dirCluster, L - 1, &p->tail);
        if (r <= 0)
        {
            if (r == 0)
                fatfs_io_error_note(FATFS_ERR_CHAIN);
            return 0;
        }

        p->need = N;
        p->trailing = T;
        p->chain_clusters = L;
    }

    // Operation capacity, also when N = 0 (RV-DG-A-01)
    want = p->need + extra_clusters;
    if (want > 0)
    {
        int found = fatfs_find_blank_clusters(fs, fs->rootdir_first_cluster, want,
                                              select ? p->newc : 0,
                                              select ? p->need : 0);
        if (found < 0)
            return 0;               // FAT read failure (recorded)
        if ((uint32)found < want)
        {
            _fatfs_dir_space_reason = FATFS_ERR_NO_SPACE;
            return 0;
        }
    }

    return 1;
}
//-----------------------------------------------------------------------------
// fatfs_dir_entry_space: read-only preflight. 1 if an entry for 'filename'
// can be created: an existing run holds it or the directory can grow, and at
// least N + extra_clusters free clusters exist (extra_clusters = clusters the
// caller allocates in the same operation before publishing the entry: 1 for
// mkdir, 0 for a new empty file). 0 with fatfs_dir_space_reason() =
// DIR_FULL / NO_SPACE, or with a media/chain error recorded.
//-----------------------------------------------------------------------------
int fatfs_dir_entry_space(struct fatfs *fs, uint32 dirCluster, char *filename, uint32 extra_clusters)
{
    struct fatfs_dir_plan plan;
    int entryCount;

    _fatfs_dir_primary = 0;

#if FATFS_INC_LFN_SUPPORT
    entryCount = fatfs_lfn_entries_required(filename);
    if (!entryCount)
        return 0;
#else
    (void)filename;
    entryCount = 0;
#endif

    return fatfs_dir_plan(fs, dirCluster, (uint32)(entryCount + 1), extra_clusters, 0, &plan);
}
//-----------------------------------------------------------------------------
// fatfs_add_file_entry: add a directory entry (LFN entries + SFN)
// FAT-DIRGROW: re-plans with the shared plan; when the directory must grow,
// all N new clusters are erased before any FAT change and then attached as
// one run (fatfs_fat_link_new_run). After the attachment no rollback takes
// place (Policy A): an entry-write failure keeps the extension. The SFN is
// written last, in the final sector of the sequence. On failure the primary
// error is available through fatfs_dir_primary_error() (0 = a refusal before
// any write; use fatfs_dir_space_reason() / the I/O error count then).
//-----------------------------------------------------------------------------
int fatfs_add_file_entry(struct fatfs *fs, uint32 dirCluster, char *filename, char *shortfilename, uint32 startCluster, uint32 size, int dir)
{
    struct fatfs_dir_plan plan;
    uint8 item=0;
    uint16 recordoffset = 0;
    uint8 i=0;
    uint32 x=0;
    uint32 k, s;
    uint32 io;
    int entryCount;
    struct fat_dir_entry shortEntry;
    int dirtySector = 0;
    int foundEnd = 0;
    int primary = 0;

    uint8 checksum;
    uint8 *pSname;

    _fatfs_dir_primary = 0;

    // No write access?
    if (!fs->disk_io.write_media)
        return 0;

#if FATFS_INC_LFN_SUPPORT
    // How many LFN entries are required?
    // NOTE: We always request one LFN even if it would fit in a SFN!
    entryCount = fatfs_lfn_entries_required(filename);
    if (!entryCount)
        return 0;
#else
    entryCount = 0;
#endif

    // Plan (reads only); a refusal here has written nothing
    if (!fatfs_dir_plan(fs, dirCluster, (uint32)(entryCount + 1), 0, 1, &plan))
        return 0;

    if (plan.need > 0)
    {
        // (A) Initialise every new cluster before any FAT change (FIO-S1.3-C):
        // only data sectors of clusters that are free in the FAT are written
        for (k = 0; k < plan.need; k++)
        {
            memset(fs->currentsector.sector, 0x00, FAT_SECTOR_SIZE);
            for (s = 0; s < fs->sectors_per_cluster; s++)
            {
                io = fatfs_io_error_count();
                if (!fatfs_write_sector(fs, plan.newc[k], s, 0))
                {
                    _fatfs_dir_capture(io, FATFS_ERR_WRITE);
                    return 0;
                }
            }
        }

        // (B) Attach the run: marks first, the tail link last; an unattached
        // run is rolled back head-first inside fatfs_fat_link_new_run
        if (!fatfs_fat_link_new_run(fs, plan.tail, plan.newc, plan.need, &primary))
        {
            if (_fatfs_dir_primary == 0)
                _fatfs_dir_primary = primary ? primary : FATFS_ERR_CHAIN;
            return 0;
        }
    }

    // Generate checksum of short filename
    pSname = (uint8*)shortfilename;
    checksum = 0;
    for (i=11; i!=0; i--) checksum = ((checksum & 1) ? 0x80 : 0) + (checksum >> 1) + *pSname++;

    // (C) Write the entries from the planned start (logical sectors; the chain
    // may be physically non-contiguous)
    x = plan.start_sector;

    // Main cluster following loop
    while (1)
    {
        io = fatfs_io_error_count();

        // Read sector
        if (fatfs_dir_sector(fs, dirCluster, x++))
        {
            // Analyse Sector
            for (item = 0; item < fatfs_dir_slots(fs, dirCluster, x - 1); item++)
            {
                // Create the multiplier for sector access
                recordoffset = FAT_DIR_ENTRY_SIZE * item;

                // If the start position for the entry has been found
                if (foundEnd==0)
                    if ( (plan.start_sector==(x-1)) && (plan.start_offset==item) )
                        foundEnd = 1;

                // Start adding filename
                if (foundEnd)
                {
                    if (entryCount==0)
                    {
                        // Short filename
                        fatfs_sfn_create_entry(shortfilename, size, startCluster, &shortEntry, dir);

#if FATFS_INC_TIME_DATE_SUPPORT
                        // Update create, access & modify time & date
                        fatfs_update_timestamps(&shortEntry, 1, 1, 1);
#endif

                        memcpy(&fs->currentsector.sector[recordoffset], &shortEntry, sizeof(shortEntry));

                        // Writeback (the SFN is published last)
                        io = fatfs_io_error_count();
                        if (fs->disk_io.write_media(fs->currentsector.address, fs->currentsector.sector, 1))
                            return 1;
                        // FIO-S1.3-A: the modified buffer is not on disk; drop it
                        fs->currentsector.address = FAT32_INVALID_CLUSTER;
                        _fatfs_dir_capture(io, FATFS_ERR_WRITE);
                        return 0;
                    }
#if FATFS_INC_LFN_SUPPORT
                    else
                    {
                        entryCount--;

                        // Copy entry to directory buffer
                        fatfs_filename_to_lfn(filename, &fs->currentsector.sector[recordoffset], entryCount, checksum);
                        dirtySector = 1;
                    }
#endif
                }
            } // End of if

            // Write back to disk before loading another sector
            if (dirtySector)
            {
                io = fatfs_io_error_count();
                if (!fs->disk_io.write_media(fs->currentsector.address, fs->currentsector.sector, 1))
                {
                    // FIO-S1.3-A: the modified buffer is not on disk; drop it
                    fs->currentsector.address = FAT32_INVALID_CLUSTER;
                    _fatfs_dir_capture(io, FATFS_ERR_WRITE);
                    return 0;
                }

                dirtySector = 0;
            }
        }
        else
        {
            // A read or chain failure, or (FAT-DIRGROW, OD-DG-2) the end of the
            // directory before the SFN although the plan guaranteed the space:
            // an internal inconsistency after writes may have begun, reported
            // as a chain error (never as the zero-write DIR_FULL)
            if (fatfs_io_error_count() == io)
                fatfs_io_error_note(FATFS_ERR_CHAIN);
            _fatfs_dir_capture(io, FATFS_ERR_CHAIN);
            return 0;
        }
    } // End of while loop

    return 0;
}
#endif
