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
#include "fat_perf.h"

#ifndef FAT_BUFFERS
    #define FAT_BUFFERS 1
#endif

#ifndef FAT_BUFFER_SECTORS
    #define FAT_BUFFER_SECTORS 1
#endif

#if FAT_BUFFERS < 1 || FAT_BUFFER_SECTORS < 1
    #error "FAT_BUFFERS & FAT_BUFFER_SECTORS must be at least 1"
#endif

//-----------------------------------------------------------------------------
//                            FAT Sector Buffer
//-----------------------------------------------------------------------------
#define FAT32_GET_32BIT_WORD(pbuf, location)        ( GET_32BIT_WORD(pbuf->ptr, location) )
#define FAT32_SET_32BIT_WORD(pbuf, location, value) { SET_32BIT_WORD(pbuf->ptr, location, value); pbuf->dirty = 1; }
#define FAT16_GET_16BIT_WORD(pbuf, location)        ( GET_16BIT_WORD(pbuf->ptr, location) )
#define FAT16_SET_16BIT_WORD(pbuf, location, value) { SET_16BIT_WORD(pbuf->ptr, location, value); pbuf->dirty = 1; }

//-----------------------------------------------------------------------------
// fatfs_fat_init:
//-----------------------------------------------------------------------------
// FIO-S1.3-E (W21): FSInfo state of the attached volume, kept outside struct
// fatfs (layout unchanged). 0 = not yet handled; 1 = the persisted FSInfo values
// are unknown (0xFFFFFFFF) or FSInfo does not apply / is not valid.
static struct fatfs * _fatfs_fsinfo_fs = 0;
static int            _fatfs_fsinfo_done = 0;

// FIO-SAVE-L1 (R28): FSInfo classification made read-only by fatfs_init
static struct fatfs * _fatfs_fsinfo_state_fs = 0;
static int            _fatfs_fsinfo_state = FATFS_FSINFO_UNCLASSIFIED;

// FIO-SAVE-L1 (R31): incremented on every change of a cached FAT entry and on
// every (re)initialisation; invalidates the directory chain-walk cache
static uint32         _fatfs_fat_generation = 1;

uint32 fatfs_fat_generation(void)
{
    return _fatfs_fat_generation;
}

// FIO-SAVE-L1-B-R1 (RV05): reserved-area layout of the attached volume
static struct fatfs * _fatfs_fsinfo_layout_fs = 0;
static uint32         _fatfs_fsinfo_rsvd_end = 0;
static uint16         _fatfs_fsinfo_bkboot = 0;

void fatfs_fsinfo_set_layout(struct fatfs *fs, uint32 rsvd_end_lba, uint16 bkboot)
{
    _fatfs_fsinfo_layout_fs = fs;
    _fatfs_fsinfo_rsvd_end = rsvd_end_lba;
    _fatfs_fsinfo_bkboot = bkboot;
}

// 1 if the BPB_FSInfo sector may hold FSInfo: a reserved-area sector other
// than the boot sector (0) and the backup boot sector, never 0xFFFF, and never
// inside any FAT copy (in particular not inside FAT 0 when a later copy is the
// active one)
int fatfs_fsinfo_location_ok(struct fatfs *fs)
{
    uint32 lba = fs->lba_begin + fs->fs_info_sector;
    int known = (_fatfs_fsinfo_layout_fs == fs && _fatfs_fsinfo_rsvd_end != 0);
    uint32 end = known ? _fatfs_fsinfo_rsvd_end : fs->fat_begin_lba;

    if (fs->fs_info_sector < 1 || fs->fs_info_sector == 0xFFFF || lba >= end)
        return 0;
    if (known && _fatfs_fsinfo_bkboot != 0 && _fatfs_fsinfo_bkboot != 0xFFFF &&
        fs->fs_info_sector == _fatfs_fsinfo_bkboot)
        return 0;
    return 1;
}

void fatfs_fsinfo_set_state(struct fatfs *fs, int state)
{
    _fatfs_fsinfo_state_fs = fs;
    _fatfs_fsinfo_state = state;
}

int fatfs_fsinfo_get_state(struct fatfs *fs)
{
    return (_fatfs_fsinfo_state_fs == fs) ? _fatfs_fsinfo_state : FATFS_FSINFO_UNCLASSIFIED;
}

void fatfs_fat_init(struct fatfs *fs)
{
    int i;

    // FIO-S1.3-E (W21): a (re)initialised volume has not been handled yet
    _fatfs_fsinfo_fs = fs;
    _fatfs_fsinfo_done = 0;

    // FIO-SAVE-L1 (R28/R31): not classified yet; chain-walk cache invalid
    fatfs_fsinfo_set_state(fs, FATFS_FSINFO_UNCLASSIFIED);
    fatfs_fsinfo_set_layout(fs, 0, 0);
    _fatfs_fat_generation++;

    // FIO-S1.3-B: a (re)initialised or reformatted volume has no recorded
    // cluster range until fatfs_init validates it
    fatfs_clear_cluster_limit(fs);

    // FAT buffer chain head
    fs->fat_buffer_head = NULL;

    for (i=0;i<FAT_BUFFERS;i++)
    {
        // Initialise buffers to invalid
        fs->fat_buffers[i].address = FAT32_INVALID_CLUSTER;
        fs->fat_buffers[i].dirty = 0;
        memset(fs->fat_buffers[i].sector, 0x00, sizeof(fs->fat_buffers[i].sector));
        fs->fat_buffers[i].ptr = NULL;

        // Add to head of queue
        fs->fat_buffers[i].next = fs->fat_buffer_head;
        fs->fat_buffer_head = &fs->fat_buffers[i];
    }
}
//-----------------------------------------------------------------------------
// fatfs_fat_writeback: Writeback 'dirty' FAT sectors to disk
//-----------------------------------------------------------------------------
static int fatfs_fat_writeback(struct fatfs *fs, struct fat_buffer *pcur)
{
    if (pcur)
    {
        // Writeback sector if changed
        if (pcur->dirty)
        {
            if (fs->disk_io.write_media)
            {
                uint32 sectors = FAT_BUFFER_SECTORS;
                uint32 offset = pcur->address - fs->fat_begin_lba;
                uint32 copies = fs->num_of_fats ? fs->num_of_fats : 1;
                uint32 k;

                // FIO-S1.3-B: only FAT windows are ever dirty; refuse anything else
                if (pcur->address < fs->fat_begin_lba || offset >= fs->fat_sectors)
                    return 0;

                // Limit to sectors used for the FAT
                if ((offset + FAT_BUFFER_SECTORS) <= fs->fat_sectors)
                    sectors = FAT_BUFFER_SECTORS;
                else
                    sectors = fs->fat_sectors - offset;

                // FIO-S1.3-B: write the window to every FAT copy the library
                // maintains (all copies when mirrored, the active one otherwise).
                // On failure the window stays dirty; a retry rewrites all copies.
                FATFS_PERF_INC(fat_wb);
                for (k = 0; k < copies; k++)
                {
                    FATFS_PERF_ADD(fat_wb_sectors, sectors);
                    if (!fs->disk_io.write_media(pcur->address + k * fs->fat_sectors, pcur->sector, sectors))
                        return 0;
                }
            }

            pcur->dirty = 0;
        }

        return 1;
    }
    else
        return 0;
}
//-----------------------------------------------------------------------------
// fatfs_fat_read_sector: Read a FAT sector
//-----------------------------------------------------------------------------
static struct fat_buffer *fatfs_fat_read_sector(struct fatfs *fs, uint32 sector)
{
    struct fat_buffer *last = NULL;
    struct fat_buffer *pcur = fs->fat_buffer_head;
    uint32 start = sector;
    uint32 count = FAT_BUFFER_SECTORS;

    // FIO-S1.3-B: FAT windows are aligned to FAT_BUFFER_SECTORS from the start
    // of the (active) FAT, so two windows never overlap. The last window is
    // limited to the FAT. The only other sector read through this cache is the
    // FAT32 FSInfo sector (below the FAT); anything else is refused.
    if (sector >= fs->fat_begin_lba && sector - fs->fat_begin_lba < fs->fat_sectors)
    {
        uint32 offset = sector - fs->fat_begin_lba;

        start = fs->fat_begin_lba + (offset / FAT_BUFFER_SECTORS) * FAT_BUFFER_SECTORS;
        if (start - fs->fat_begin_lba + FAT_BUFFER_SECTORS > fs->fat_sectors)
            count = fs->fat_sectors - (start - fs->fat_begin_lba);
    }
    else if (!(fs->fat_type == FAT_TYPE_32 && sector == fs->lba_begin + fs->fs_info_sector))
        return NULL;

    // Itterate through sector buffer list
    while (pcur)
    {
        // Sector within this buffer?
        if ((sector >= pcur->address) && (sector < (pcur->address + FAT_BUFFER_SECTORS)))
            break;

        // End of list?
        if (pcur->next == NULL)
        {
            // Remove buffer from list
            if (last)
                last->next = NULL;
            // We the first and last buffer in the chain?
            else
                fs->fat_buffer_head = NULL;
        }

        last = pcur;
        pcur = pcur->next;
    }

    // We found the sector already in FAT buffer chain
    if (pcur)
    {
        FATFS_PERF_INC(fat_hits);
        pcur->ptr = (uint8 *)(pcur->sector + ((sector - pcur->address) * FAT_SECTOR_SIZE));
        return pcur;
    }

    // Else, we removed the last item from the list
    pcur = last;

    // Add to start of sector buffer list (now newest sector)
    pcur->next = fs->fat_buffer_head;
    fs->fat_buffer_head = pcur;

    // Writeback sector if changed
    if (pcur->dirty)
        if (!fatfs_fat_writeback(fs, pcur))
            return 0;

    // Address is now new sector (FIO-S1.3-B: the aligned window start)
    pcur->address = start;

    // Read next sector
    FATFS_PERF_INC(fat_loads);
    FATFS_PERF_ADD(fat_load_sectors, count);
    if (!fs->disk_io.read_media(pcur->address, pcur->sector, count))
    {
        // Read failed, invalidate buffer address
        pcur->address = FAT32_INVALID_CLUSTER;
        return NULL;
    }

    pcur->ptr = (uint8 *)(pcur->sector + ((sector - start) * FAT_SECTOR_SIZE));
    return pcur;
}
//-----------------------------------------------------------------------------
// fatfs_fat_purge: Purge 'dirty' FAT sectors to disk
//-----------------------------------------------------------------------------
int fatfs_fat_purge(struct fatfs *fs)
{
    struct fat_buffer *pcur = fs->fat_buffer_head;

    // Itterate through sector buffer list
    while (pcur)
    {
        // Writeback sector if changed
        if (pcur->dirty)
            if (!fatfs_fat_writeback(fs, pcur))
                return 0;

        pcur = pcur->next;
    }

    return 1;
}

//-----------------------------------------------------------------------------
// FIO-S1.3-B: fatfs_fat_dirty: 1 if any FAT window holds unwritten changes
//-----------------------------------------------------------------------------
int fatfs_fat_dirty(struct fatfs *fs)
{
    int i;

    for (i=0;i<FAT_BUFFERS;i++)
        if (fs->fat_buffers[i].dirty)
            return 1;

    return 0;
}
//-----------------------------------------------------------------------------
// FIO-S1.3-B: fatfs_fat_discard: drop all FAT windows, including unwritten
// changes (used only when the caller explicitly abandons the volume)
//-----------------------------------------------------------------------------
void fatfs_fat_discard(struct fatfs *fs)
{
    int i;

    for (i=0;i<FAT_BUFFERS;i++)
    {
        fs->fat_buffers[i].address = FAT32_INVALID_CLUSTER;
        fs->fat_buffers[i].dirty = 0;
    }
}

//-----------------------------------------------------------------------------
//                        General FAT Table Operations
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
// fatfs_find_next_cluster: Return cluster number of next cluster in chain by
// reading FAT table and traversing it. Return 0xffffffff for end of chain.
//-----------------------------------------------------------------------------
uint32 fatfs_find_next_cluster(struct fatfs *fs, uint32 current_cluster)
{
    uint32 fat_sector_offset, position;
    uint32 nextcluster;
    struct fat_buffer *pbuf;

    FATFS_PERF_INC(next_cluster);

    // Why is '..' labelled with cluster 0 when it should be 2 ??
    if (current_cluster == 0)
        current_cluster = 2;

    // FIO-S1.3-B: no FAT entry exists for an invalid cluster number
    if (current_cluster < 2 || current_cluster > fatfs_max_cluster(fs))
        return (FAT32_LAST_CLUSTER);

    // Find which sector of FAT table to read
    if (fs->fat_type == FAT_TYPE_16)
        fat_sector_offset = current_cluster / 256;
    else
        fat_sector_offset = current_cluster / 128;

    // Read FAT sector into buffer
    pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba+fat_sector_offset);
    if (!pbuf)
        return (FAT32_LAST_CLUSTER);

    if (fs->fat_type == FAT_TYPE_16)
    {
        // Find 32 bit entry of current sector relating to cluster number
        position = (current_cluster - (fat_sector_offset * 256)) * 2;

        // Read Next Clusters value from Sector Buffer
        nextcluster = FAT16_GET_16BIT_WORD(pbuf, (uint16)position);

        // If end of chain found
        if (nextcluster >= 0xFFF8 && nextcluster <= 0xFFFF)
            return (FAT32_LAST_CLUSTER);
    }
    else
    {
        // Find 32 bit entry of current sector relating to cluster number
        position = (current_cluster - (fat_sector_offset * 128)) * 4;

        // Read Next Clusters value from Sector Buffer
        nextcluster = FAT32_GET_32BIT_WORD(pbuf, (uint16)position);

        // Mask out MS 4 bits (its 28bit addressing)
        nextcluster = nextcluster & 0x0FFFFFFF;

        // If end of chain found
        if (nextcluster >= 0x0FFFFFF8 && nextcluster <= 0x0FFFFFFF)
            return (FAT32_LAST_CLUSTER);
    }

    // Else return next cluster
    return (nextcluster);
}
//-----------------------------------------------------------------------------
// fatfs_set_fs_info_next_free_cluster: Write the next free cluster to the FSINFO table
//-----------------------------------------------------------------------------
// FIO-S1.3-E (W21): the hint is kept in memory only; the persisted FSInfo
// values are invalidated instead (fatfs_fsinfo_invalidate)
void fatfs_set_fs_info_next_free_cluster(struct fatfs *fs, uint32 newValue)
{
    fs->next_free_cluster = newValue;
}
//-----------------------------------------------------------------------------
// FIO-S1.3-E (W21): fatfs_fsinfo_invalidate: before the first FAT change of an
// attached FAT32 volume, set FSI_Free_Count and FSI_Nxt_Free of a valid FSInfo
// sector to 0xFFFFFFFF ("unknown") and write it, so that the medium never holds
// a stale count or hint once FAT changes start to reach it. Nothing is written
// if FSInfo does not apply (FAT16, no write access), is not valid (location
// rule fatfs_fsinfo_location_ok, wrong signatures) or already holds unknown
// values. The sector is read and written directly (not through the FAT window
// cache) and only bytes 488..495 change. Returns 0 on a media failure (the
// caller's FAT change is then refused and can be retried).
//-----------------------------------------------------------------------------
int fatfs_fsinfo_invalidate(struct fatfs *fs)
{
    uint8 sector[FAT_SECTOR_SIZE];
    uint32 lba;
    int state;
    int location_ok;

    if (_fatfs_fsinfo_fs == fs && _fatfs_fsinfo_done)
        return 1;

    _fatfs_fsinfo_fs = fs;

    if (fs->fat_type != FAT_TYPE_32 || !fs->disk_io.write_media || !fs->disk_io.read_media)
    {
        _fatfs_fsinfo_done = 1;
        return 1;
    }

    // FIO-SAVE-L1 (R28): the attach-time classification decides first
    state = fatfs_fsinfo_get_state(fs);
    if (state == FATFS_FSINFO_INVALID || state == FATFS_FSINFO_NOT_APPLICABLE)
    {
        // never written
        _fatfs_fsinfo_done = 1;
        return 1;
    }
    if (state == FATFS_FSINFO_UNAVAILABLE)
    {
        // The FSInfo sector could not be classified: refuse the FAT change
        // (no FSInfo write without a successful classification)
        fatfs_io_error_note(FATFS_ERR_FSINFO);
        return 0;
    }

    // FSInfo must lie in the reserved area (FIO-SAVE-L1-B-R1 RV05: the same
    // rule as the attach-time classification)
    lba = fs->lba_begin + fs->fs_info_sector;
    location_ok = fatfs_fsinfo_location_ok(fs);
    if (!location_ok)
    {
        if (state == FATFS_FSINFO_VALID)
        {
            // FIO-SAVE-L1 (R28): runtime revalidation failed
            fatfs_io_error_note(FATFS_ERR_FSINFO);
            return 0;
        }
        _fatfs_fsinfo_done = 1;
        return 1;
    }

    // Revalidate with the current sector contents (never trust attach time alone)
    if (!fs->disk_io.read_media(lba, sector, 1))
        return 0;

    if (GET_32BIT_WORD(sector, 0) != 0x41615252 || GET_32BIT_WORD(sector, 484) != 0x61417272 ||
        GET_32BIT_WORD(sector, 508) != 0xAA550000)
    {
        if (state == FATFS_FSINFO_VALID)
        {
            fatfs_io_error_note(FATFS_ERR_FSINFO);
            return 0;
        }
        _fatfs_fsinfo_done = 1;
        return 1;
    }

    if (GET_32BIT_WORD(sector, 488) == 0xFFFFFFFF && GET_32BIT_WORD(sector, 492) == 0xFFFFFFFF)
    {
        _fatfs_fsinfo_done = 1;
        return 1;
    }

    SET_32BIT_WORD(sector, 488, 0xFFFFFFFF);
    SET_32BIT_WORD(sector, 492, 0xFFFFFFFF);

    if (!fs->disk_io.write_media(lba, sector, 1))
        return 0;

    _fatfs_fsinfo_done = 1;
    return 1;
}
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R31): fatfs_fat_get_raw: the raw FAT entry of a valid cluster
// (FAT32 masked to 28 bits). Returns 1, or 0 on an invalid cluster number or a
// FAT read failure (the latter is recorded in the I/O error count).
//-----------------------------------------------------------------------------
int fatfs_fat_get_raw(struct fatfs *fs, uint32 cluster, uint32 *value)
{
    uint32 fat_sector_offset, position;
    struct fat_buffer *pbuf;

    FATFS_PERF_INC(fat_raw);

    if (cluster < 2 || cluster > fatfs_max_cluster(fs))
        return 0;

    if (fs->fat_type == FAT_TYPE_16)
        fat_sector_offset = cluster / 256;
    else
        fat_sector_offset = cluster / 128;

    pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba + fat_sector_offset);
    if (!pbuf)
        return 0;

    if (fs->fat_type == FAT_TYPE_16)
    {
        position = (cluster - (fat_sector_offset * 256)) * 2;
        *value = FAT16_GET_16BIT_WORD(pbuf, (uint16)position);
    }
    else
    {
        position = (cluster - (fat_sector_offset * 128)) * 4;
        *value = FAT32_GET_32BIT_WORD(pbuf, (uint16)position) & 0x0FFFFFFF;
    }
    return 1;
}
//-----------------------------------------------------------------------------
// fatfs_find_blank_cluster: Find a free cluster entry by reading the FAT
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
// FIO-S1.3-B: searches only the valid cluster range 2 .. fatfs_max_cluster()
// (never reserved entries or FAT padding), from start_cluster to the end and
// then from 2 up to start_cluster (the hint is only a hint). Returns 0 when
// no free cluster exists, or on a FAT read failure (the caller tells the two
// apart with the I/O error count).
int fatfs_find_blank_cluster(struct fatfs *fs, uint32 start_cluster, uint32 *free_cluster)
{
    uint32 fat_sector_offset, position;
    uint32 nextcluster;
    uint32 max = fatfs_max_cluster(fs);
    uint32 first = (start_cluster < 2 || start_cluster > max) ? 2 : start_cluster;
    uint32 current_cluster = first;
    uint32 scanned;
    struct fat_buffer *pbuf;

    if (max < 2)
        return 0;

    for (scanned = 0; scanned <= max - 2; scanned++)
    {
        FATFS_PERF_INC(alloc_entries);

        // Find which sector of FAT table to read
        if (fs->fat_type == FAT_TYPE_16)
            fat_sector_offset = current_cluster / 256;
        else
            fat_sector_offset = current_cluster / 128;

        // Read FAT sector into buffer
        pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba+fat_sector_offset);
        if (!pbuf)
            return 0;

        if (fs->fat_type == FAT_TYPE_16)
        {
            // Find 32 bit entry of current sector relating to cluster number
            position = (current_cluster - (fat_sector_offset * 256)) * 2;

            // Read Next Clusters value from Sector Buffer
            nextcluster = FAT16_GET_16BIT_WORD(pbuf, (uint16)position);
        }
        else
        {
            // Find 32 bit entry of current sector relating to cluster number
            position = (current_cluster - (fat_sector_offset * 128)) * 4;

            // Read Next Clusters value from Sector Buffer
            nextcluster = FAT32_GET_32BIT_WORD(pbuf, (uint16)position);

            // Mask out MS 4 bits (its 28bit addressing)
            nextcluster = nextcluster & 0x0FFFFFFF;
        }

        if (nextcluster == 0x0)
        {
            // Found blank entry
            *free_cluster = current_cluster;
            return 1;
        }

        // Next cluster, wrapping from the last valid cluster to 2
        current_cluster = (current_cluster >= max) ? 2 : current_cluster + 1;
    }

    // No free cluster in the valid range
    return 0;
}
#endif
//-----------------------------------------------------------------------------
// FAT-DIRGROW: fatfs_find_blank_clusters: one bounded pass over the valid
// cluster range 2 .. fatfs_max_cluster(), starting at start_cluster and
// wrapping (the order of fatfs_find_blank_cluster). Counts free entries up to
// 'want' and stores the first 'out_len' of them in 'out' (distinct by
// construction: every cluster number is visited once). Returns the count
// (0 .. want), or -1 on a FAT read failure (recorded in the I/O error count).
// Reads only (a FAT window load may write back a window that was already
// dirty).
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fatfs_find_blank_clusters(struct fatfs *fs, uint32 start_cluster, uint32 want, uint32 *out, uint32 out_len)
{
    uint32 fat_sector_offset, position;
    uint32 nextcluster;
    uint32 max = fatfs_max_cluster(fs);
    uint32 first = (start_cluster < 2 || start_cluster > max) ? 2 : start_cluster;
    uint32 current_cluster = first;
    uint32 scanned;
    uint32 found = 0;
    struct fat_buffer *pbuf;

    if (want == 0)
        return 0;
    if (max < 2)
        return 0;

    for (scanned = 0; scanned <= max - 2 && found < want; scanned++)
    {
        FATFS_PERF_INC(alloc_entries);

        if (fs->fat_type == FAT_TYPE_16)
            fat_sector_offset = current_cluster / 256;
        else
            fat_sector_offset = current_cluster / 128;

        pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba+fat_sector_offset);
        if (!pbuf)
            return -1;

        if (fs->fat_type == FAT_TYPE_16)
        {
            position = (current_cluster - (fat_sector_offset * 256)) * 2;
            nextcluster = FAT16_GET_16BIT_WORD(pbuf, (uint16)position);
        }
        else
        {
            position = (current_cluster - (fat_sector_offset * 128)) * 4;
            nextcluster = FAT32_GET_32BIT_WORD(pbuf, (uint16)position) & 0x0FFFFFFF;
        }

        if (nextcluster == 0x0)
        {
            if (out && found < out_len)
                out[found] = current_cluster;
            found++;
        }

        current_cluster = (current_cluster >= max) ? 2 : current_cluster + 1;
    }

    return (int)found;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_fat_set_cluster: Set a cluster link in the chain. NOTE: Immediate
// write (slow).
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fatfs_fat_set_cluster(struct fatfs *fs, uint32 cluster, uint32 next_cluster)
{
    struct fat_buffer *pbuf;
    uint32 fat_sector_offset, position;

    // FIO-S1.3-B: never write the reserved entries 0/1 or beyond the last cluster
    if (cluster < 2 || cluster > fatfs_max_cluster(fs))
        return 0;

    // FIO-S1.3-E (W21): FSInfo is invalidated before the first FAT change
    if (!fatfs_fsinfo_invalidate(fs))
        return 0;

    // FIO-SAVE-L1 (R31): cached directory chain walks are no longer valid
    _fatfs_fat_generation++;

    // Find which sector of FAT table to read
    if (fs->fat_type == FAT_TYPE_16)
        fat_sector_offset = cluster / 256;
    else
        fat_sector_offset = cluster / 128;

    // Read FAT sector into buffer
    pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba+fat_sector_offset);
    if (!pbuf)
        return 0;

    if (fs->fat_type == FAT_TYPE_16)
    {
        // Find 16 bit entry of current sector relating to cluster number
        position = (cluster - (fat_sector_offset * 256)) * 2;

        // Write Next Clusters value to Sector Buffer
        FAT16_SET_16BIT_WORD(pbuf, (uint16)position, ((uint16)next_cluster));
    }
    else
    {
        // Find 32 bit entry of current sector relating to cluster number
        position = (cluster - (fat_sector_offset * 128)) * 4;

        // Write Next Clusters value to Sector Buffer
        FAT32_SET_32BIT_WORD(pbuf, (uint16)position, next_cluster);
    }

    return 1;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_free_cluster_chain: Follow a chain marking each element as free
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
int fatfs_free_cluster_chain(struct fatfs *fs, uint32 start_cluster)
{
    uint32 last_cluster;
    uint32 next_cluster = start_cluster;

    // Loop until end of chain
    while ( (next_cluster != FAT32_LAST_CLUSTER) && (next_cluster != 0x00000000) )
    {
        uint32 io = fatfs_io_error_count();

        last_cluster = next_cluster;

        // Find next link
        next_cluster = fatfs_find_next_cluster(fs, next_cluster);

        // FIO-S1.3-A: a FAT read failure is not the end of the chain
        if (fatfs_io_error_count() != io)
            return 0;

        // Clear last link
        if (!fatfs_fat_set_cluster(fs, last_cluster, 0x00000000))
            return 0;
    }

    return 1;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_fat_add_cluster_to_chain: Follow a chain marking and then add a new entry
// to the current tail.
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
//-----------------------------------------------------------------------------
// fatfs_fat_persist_before_link: FIO-S1.3-C. Called after the end-of-chain
// mark of cluster 'to' was set in the cache and before the link from->to is
// set. If the two FAT entries are in different FAT sectors, the cached FAT is
// written back first, so the medium can never hold the link without the mark
// (a chain pointing to a free entry), whatever the order or completeness of
// later sector writes. Entries in the same sector are written by one sector
// write. Returns 0 if the write-back failed (the link must not be made).
//-----------------------------------------------------------------------------
int fatfs_fat_persist_before_link(struct fatfs *fs, uint32 from, uint32 to)
{
    uint32 per_sector = (fs->fat_type == FAT_TYPE_16) ? 256 : 128;

    if ((from / per_sector) == (to / per_sector))
        return 1;

    return fatfs_fat_purge(fs);
}
//-----------------------------------------------------------------------------
int fatfs_fat_add_cluster_to_chain(struct fatfs *fs, uint32 start_cluster, uint32 newEntry)
{
    uint32 last_cluster = FAT32_LAST_CLUSTER;
    uint32 next_cluster = start_cluster;

    if (start_cluster == FAT32_LAST_CLUSTER)
        return 0;

    // Loop until end of chain
    while ( next_cluster != FAT32_LAST_CLUSTER )
    {
        uint32 io = fatfs_io_error_count();

        last_cluster = next_cluster;

        // Find next link
        next_cluster = fatfs_find_next_cluster(fs, next_cluster);
        if (!next_cluster)
            return 0;

        // FIO-S1.3-A: never link at a point found through a failed FAT read
        if (fatfs_io_error_count() != io)
            return 0;
    }

    // FIO-S1.3-C: mark the new cluster as end of chain first, then link it, so
    // the chain never points to an entry that is still free; undo the mark if
    // the link cannot be set (the cluster stays unreferenced otherwise)
    if (!fatfs_fat_set_cluster(fs, newEntry, FAT32_LAST_CLUSTER))
        return 0;

    // Add link in for new cluster (the mark reaches the medium first)
    if (!fatfs_fat_persist_before_link(fs, last_cluster, newEntry) ||
        !fatfs_fat_set_cluster(fs, last_cluster, newEntry))
    {
        // FIO-S1.3-D: a failed undo is reported (fl_last_rollback_error); the
        // cluster then stays marked end-of-chain and unreferenced (lost)
        uint32 cio = fatfs_io_error_count();
        if (!fatfs_fat_set_cluster(fs, newEntry, 0x00000000))
            fatfs_cleanup_failure_note(cio);
        return 0;
    }

    return 1;
}
#endif
//-----------------------------------------------------------------------------
// FAT-DIRGROW: fatfs_fat_link_new_run: attach the new clusters c[0..n-1] (free,
// already initialised) to the end of a chain whose last cluster is 'tail'.
// Order in the cached FAT (FIO-S1.3-C generalised): c[n-1] = end of chain,
// then c[k] -> c[k+1] for k = n-2 .. 0, then tail -> c[0] last. Before each
// link whose two entries are in different FAT sectors the cache is written
// back (fatfs_fat_persist_before_link), so the medium never holds a link to a
// FAT entry that is still free (single-sector ordering assumption of S1.3-C;
// no guarantee under torn sector writes or arbitrary power loss).
//
// Returns 1 when the run is attached. Returns 0 with the run NOT attached: the
// primary failure is stored in *primary (captured before any cleanup), and
// the clusters already set are released head-first (unbuild below). A failed
// fatfs_fat_set_cluster never modifies its entry, so the tail is unchanged.
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
static int _fatfs_fat_is_eoc(struct fatfs *fs, uint32 v)
{
    if (fs->fat_type == FAT_TYPE_16)
        return v >= 0xFFF8;
    return v >= 0x0FFFFFF8;
}

// Release the unattached run c[head .. n-1] (c[head] is not referenced by any
// FAT entry; c[j] references c[j+1]). Head first: an entry is released only
// after every entry that may reference it has been released, and across FAT
// sectors only after that release has been written to every maintained FAT
// copy. Stops at the first cleanup failure (recorded for
// fl_last_rollback_error):
//  - a failed set leaves c[j] unchanged (still allocated, referencing c[j+1]);
//  - a successful set followed by a failed write-back leaves c[j] free in the
//    cache, with its state on the medium uncertain (maintained copies may
//    differ); c[j+1 .. n-1] are then NOT released.
// Retained clusters stay a consistent, unreferenced chain ending in an
// end-of-chain mark (lost clusters at worst, never a link to a free entry).
static void _fatfs_unbuild_run(struct fatfs *fs, const uint32 *c, uint32 head, uint32 n)
{
    uint32 j;

    for (j = head; j < n; j++)
    {
        uint32 io = fatfs_io_error_count();

        if (!fatfs_fat_set_cluster(fs, c[j], 0x00000000))
        {
            fatfs_cleanup_failure_note(io);
            return;
        }

        if (j + 1 < n)
        {
            io = fatfs_io_error_count();
            if (!fatfs_fat_persist_before_link(fs, c[j], c[j + 1]))
            {
                fatfs_cleanup_failure_note(io);
                return;
            }
        }
    }
}

int fatfs_fat_link_new_run(struct fatfs *fs, uint32 tail, const uint32 *c, uint32 n, int *primary)
{
    uint32 io = fatfs_io_error_count();
    uint32 v;
    uint32 built = 0;
    uint32 k;
    int logical = FATFS_ERR_CHAIN;

    *primary = 0;

    if (n == 0)
        return 1;

    // Prechecks (reads only, nothing changed on failure): the tail must still
    // be the end of its chain and every new cluster must still be free
    if (!fatfs_fat_get_raw(fs, tail, &v))
        goto fail;
    if (!_fatfs_fat_is_eoc(fs, v))
    {
        fatfs_io_error_note(FATFS_ERR_CHAIN);
        goto fail;
    }
    for (k = 0; k < n; k++)
    {
        if (!fatfs_fat_get_raw(fs, c[k], &v))
            goto fail;
        if (v != 0)
        {
            fatfs_io_error_note(FATFS_ERR_CHAIN);
            goto fail;
        }
    }

    // Build the run from its end: c[n-1] = EOC, then c[k] -> c[k+1]
    for (k = n; k-- > 0; )
    {
        if (k + 1 < n && !fatfs_fat_persist_before_link(fs, c[k], c[k + 1]))
            goto fail;
        if (!fatfs_fat_set_cluster(fs, c[k], (k + 1 < n) ? c[k + 1] : FAT32_LAST_CLUSTER))
            goto fail;
        built++;
    }

    // Attach: the run must be on the medium before the tail link (other sector)
    if (!fatfs_fat_persist_before_link(fs, tail, c[0]))
        goto fail;
    if (!fatfs_fat_set_cluster(fs, tail, c[0]))
        goto fail;

    return 1;

fail:
    // Primary failure first, before any cleanup can record another error
    *primary = (fatfs_io_error_count() != io) ? fatfs_io_error_last() : logical;

    // c[n-built .. n-1] are set; c[n-built] is the head of the unattached run
    if (built > 0)
        _fatfs_unbuild_run(fs, c, n - built, n);

    return 0;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_count_free_clusters:
//-----------------------------------------------------------------------------
uint32 fatfs_count_free_clusters(struct fatfs *fs)
{
    uint32 i,j;
    uint32 count = 0;
    struct fat_buffer *pbuf;

    for (i = 0; i < fs->fat_sectors; i++)
    {
        // Read FAT sector into buffer
        pbuf = fatfs_fat_read_sector(fs, fs->fat_begin_lba + i);
        if (!pbuf)
            break;

        for (j = 0; j < FAT_SECTOR_SIZE; )
        {
            if (fs->fat_type == FAT_TYPE_16)
            {
                if (FAT16_GET_16BIT_WORD(pbuf, (uint16)j) == 0)
                    count++;

                j += 2;
            }
            else
            {
                if (FAT32_GET_32BIT_WORD(pbuf, (uint16)j) == 0)
                    count++;

                j += 4;
            }
        }
    }

    return count;
}
