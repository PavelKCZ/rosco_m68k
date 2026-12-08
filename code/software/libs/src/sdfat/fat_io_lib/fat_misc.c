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
#include "fat_misc.h"

// FIO-SAVE-L1: byte comparison (the project's cstdlib has no memcmp)
static int _fatfs_bytes_equal(const void *a, const void *b, int n)
{
    const uint8 *x = (const uint8 *)a, *y = (const uint8 *)b;

    while (n-- > 0)
        if (*x++ != *y++)
            return 0;
    return 1;
}

//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R24): long-name run collection and validation
//
// A run is accepted only if all of the following hold:
//  - every slot has Attr == 0x0F exactly, type byte 0, cluster 0, ordinal bits
//    5 and 7 clear and an ordinal of 1..20;
//  - the first physical slot carries LAST (0x40) with ordinal N; the following
//    slots carry N-1 .. 1, contiguous, without LAST, all with the same checksum;
//  - the characters of logical slots 1..N-1 contain neither 0x0000 nor 0xFFFF;
//    in logical slot N, a 0x0000 terminator may follow at least one character
//    and is then followed only by 0xFFFF; without a terminator slot N holds 13
//    characters and no 0xFFFF; the logical length is 1..255;
//  - the run is bound only to the immediately following SFN entry whose
//    checksum matches.
// Any other slot (deleted, blank, volume label, SFN, malformed) discards the run.
//-----------------------------------------------------------------------------
static const uint8 _lfn_idx[MAX_LFN_ENTRY_LENGTH] = {1,3,5,7,9,0x0E,0x10,0x12,0x14,0x16,0x18,0x1C,0x1E};

//-----------------------------------------------------------------------------
// fatfs_lfn_cache_init: Clear long file name cache (discards any open run)
//-----------------------------------------------------------------------------
void fatfs_lfn_cache_init(struct lfn_cache *lfn, int wipeTable)
{
    int i = 0;

    lfn->no_of_strings = 0;
    lfn->open = 0;
    lfn->first = 0;
    lfn->expect = 0;
    lfn->chk = 0;
    lfn->nonascii = 0;
    lfn->unfoldable = 0;
    lfn->length = 0;

#if FATFS_INC_LFN_SUPPORT

    // Zero out buffer also
    if (wipeTable)
        for (i=0;i<MAX_LONGFILENAME_ENTRIES;i++)
            memset(lfn->String[i], 0x00, MAX_LFN_ENTRY_LENGTH);
#endif
}
//-----------------------------------------------------------------------------
// fatfs_lfn_cache_entry - add one LFN slot (32 raw bytes) to the open run
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
static void _lfn_discard(struct lfn_cache *lfn)
{
    lfn->open = 0;
    lfn->expect = 0;
    lfn->no_of_strings = 0;
}

void fatfs_lfn_cache_entry(struct lfn_cache *lfn, uint8 *entryBuffer)
{
    uint8 ord = entryBuffer[0];
    uint8 n = (uint8)(ord & 0x1F);
    int last = (ord & 0x40) != 0;
    int i;
    int term = -1;

    // A new slot always invalidates a previously bound name
    lfn->no_of_strings = 0;

    // Slot shape: Attr exactly 0x0F, type 0, cluster 0, ordinal bits 5/7 clear
    if (entryBuffer[11] != FILE_ATTR_LFN_TEXT || entryBuffer[12] != 0 ||
        entryBuffer[26] != 0 || entryBuffer[27] != 0 || (ord & 0xA0) != 0 ||
        n == 0 || n > MAX_LONGFILENAME_ENTRIES)
    {
        _lfn_discard(lfn);
        return;
    }

    if (last)
    {
        // A LAST slot always starts a new run (an open run is discarded)
        lfn->open = 1;
        lfn->first = n;
        lfn->expect = n;
        lfn->chk = entryBuffer[13];
        lfn->nonascii = 0;
        lfn->unfoldable = 0;
        lfn->length = 0;
    }
    else if (!lfn->open || n != lfn->expect || entryBuffer[13] != lfn->chk)
    {
        _lfn_discard(lfn);
        return;
    }

    // Characters of this slot (logical slot n)
    for (i = 0; i < MAX_LFN_ENTRY_LENGTH; i++)
    {
        uint16 u = (uint16)(entryBuffer[_lfn_idx[i]] | ((uint16)entryBuffer[_lfn_idx[i] + 1] << 8));

        if (term >= 0)
        {
            // After the terminator only 0xFFFF padding is permitted
            if (u != 0xFFFF)
            {
                _lfn_discard(lfn);
                return;
            }
            lfn->String[n-1][i] = 0x00;
            continue;
        }

        if (u == 0x0000)
        {
            // A terminator is permitted only in the final logical slot, after
            // at least one character of that slot
            if (!last || i == 0)
            {
                _lfn_discard(lfn);
                return;
            }
            term = i;
            lfn->String[n-1][i] = 0x00;
            continue;
        }

        // 0xFFFF is padding only; it is never a character of the name
        if (u == 0xFFFF)
        {
            _lfn_discard(lfn);
            return;
        }

        if (u > 0x7E || u < 0x20)
        {
            uint8 fold = 0;

            // FIO-SAVE-L1 (R32): characters that case-insensitive Unicode
            // comparison (as used by other systems) can equate with an ASCII
            // letter. A name containing only ASCII and these is "folded":
            // never matched for reading, but treated as a possible collision
            // when a name is created (fail closed).
            if (u == 0x0130 || u == 0x0131)
                fold = 'i';
            else if (u == 0x017F)
                fold = 's';
            else if (u == 0x212A)
                fold = 'k';

            lfn->nonascii = 1;
            if (fold)
                lfn->String[n-1][i] = fold;
            else
            {
                lfn->unfoldable = 1;
                lfn->String[n-1][i] = (uint8)0x01;   // never equal to a printable character
            }
            continue;
        }
        lfn->String[n-1][i] = (uint8)(u & 0xFF);
    }

    if (last)
    {
        uint32 len = (uint32)(n - 1) * MAX_LFN_ENTRY_LENGTH + (uint32)(term >= 0 ? term : MAX_LFN_ENTRY_LENGTH);

        if (len < 1 || len > 255)
        {
            _lfn_discard(lfn);
            return;
        }
        lfn->length = (uint16)len;
    }

    lfn->expect = (uint8)(n - 1);
}
#endif
//-----------------------------------------------------------------------------
// fatfs_lfn_checksum: checksum of an 11-byte SFN (FAT specification)
//-----------------------------------------------------------------------------
uint8 fatfs_lfn_checksum(const uint8 *sfn11)
{
    uint8 checksum = 0;
    int i;

    for (i = FAT_SFN_LEN; i != 0; i--)
        checksum = (uint8)(((checksum & 1) ? 0x80 : 0) + (checksum >> 1) + *sfn11++);
    return checksum;
}
//-----------------------------------------------------------------------------
// fatfs_lfn_cache_bind: called for an in-use SFN entry; binds a complete run
// with a matching checksum (returns 1) and always closes the open run.
//-----------------------------------------------------------------------------
int fatfs_lfn_cache_bind(struct lfn_cache *lfn, const uint8 *sfn11)
{
#if FATFS_INC_LFN_SUPPORT
    int ok = lfn->open && lfn->expect == 0 && fatfs_lfn_checksum(sfn11) == lfn->chk;

    lfn->open = 0;
    lfn->expect = 0;
    lfn->no_of_strings = ok ? lfn->first : 0;
    if (ok)
        ((uint8 *)lfn->String)[lfn->length] = 0x00;
    return ok;
#else
    (void)lfn;
    (void)sfn11;
    return 0;
#endif
}
//-----------------------------------------------------------------------------
// fatfs_lfn_cache_get: Get a reference to the long filename (bound run only)
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
char* fatfs_lfn_cache_get(struct lfn_cache *lfn)
{
    if (!lfn->no_of_strings)
        lfn->String[0][0] = '\0';

    return (char*)&lfn->String[0][0];
}
#endif
//-----------------------------------------------------------------------------
// fatfs_entry_lfn_text: If LFN text entry found
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
int fatfs_entry_lfn_text(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    // FIO-S1.3-E (W05): a deleted (0xE5) or blank (0x00) slot is free space, not
    // long-name text; otherwise deleted LFN entries would mask the SFN entry
    // that follows them (a file left reachable only by its short name)
    if ((entry->Attr & FILE_ATTR_LFN_TEXT) == FILE_ATTR_LFN_TEXT &&
        entry->Name[0] != FILE_HEADER_DELETED && entry->Name[0] != FILE_HEADER_BLANK)
        return 1;
    else
        return 0;
}
#endif
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (D5): fatfs_entry_is_volume: an in-use volume-label entry
//-----------------------------------------------------------------------------
int fatfs_entry_is_volume(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    return (entry->Attr & FILE_ATTR_LFN_TEXT) != FILE_ATTR_LFN_TEXT &&
           (entry->Attr & FILE_ATTR_VOLUME_ID) != 0;
}
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (R26): fatfs_entry_is_dot: the "." or ".." entry of a directory
//-----------------------------------------------------------------------------
int fatfs_entry_is_dot(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    return entry->Name[0] == '.' &&
           (_fatfs_bytes_equal((const void *)entry->Name, ".          ", FAT_SFN_LEN) ||
            _fatfs_bytes_equal((const void *)entry->Name, "..         ", FAT_SFN_LEN));
}
//-----------------------------------------------------------------------------
// fatfs_entry_lfn_invalid: a slot that discards any collected long name
// FIO-SAVE-L1 (D5): hidden and system entries are ordinary entries
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
int fatfs_entry_lfn_invalid(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    if ( (entry->Name[0]==FILE_HEADER_BLANK)  ||
         (entry->Name[0]==FILE_HEADER_DELETED)||
         fatfs_entry_is_volume(entry) )
        return 1;
    else
        return 0;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_entry_lfn_exists: an in-use SFN entry to which a validated long-name
// run binds (FIO-SAVE-L1, R24). Closes the open run in every case.
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
int fatfs_entry_lfn_exists(struct lfn_cache *lfn, STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    if (!fatfs_entry_sfn_only(entry))
        return 0;

    return fatfs_lfn_cache_bind(lfn, (const uint8 *)entry->Name);
}
#endif
//-----------------------------------------------------------------------------
// fatfs_entry_sfn_only: an in-use SFN entry (not free, not deleted, not an LFN
// slot, not a volume label). FIO-SAVE-L1 (D5): hidden and system entries are
// included.
//-----------------------------------------------------------------------------
int fatfs_entry_sfn_only(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    if ( ((entry->Attr & FILE_ATTR_LFN_TEXT) != FILE_ATTR_LFN_TEXT) &&
         (entry->Name[0]!=FILE_HEADER_BLANK) &&
         (entry->Name[0]!=FILE_HEADER_DELETED) &&
         !fatfs_entry_is_volume(entry) )
        return 1;
    else
        return 0;
}
//-----------------------------------------------------------------------------
// fatfs_entry_is_dir: Returns 1 if a directory
//-----------------------------------------------------------------------------
int fatfs_entry_is_dir(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    if (entry->Attr & FILE_TYPE_DIR)
        return 1;
    else
        return 0;
}
//-----------------------------------------------------------------------------
// fatfs_entry_is_file: Returns 1 is a file entry
// FIO-SAVE-L1 (D6): a regular file is an entry that is neither a directory nor
// a volume label; the ARCHIVE bit is irrelevant
//-----------------------------------------------------------------------------
int fatfs_entry_is_file(STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry)
{
    if (!(entry->Attr & FILE_TYPE_DIR) && !fatfs_entry_is_volume(entry))
        return 1;
    else
        return 0;
}
//-----------------------------------------------------------------------------
// fatfs_lfn_entries_required: Calculate number of 13 characters entries
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
int fatfs_lfn_entries_required(char *filename)
{
    int length = (int)strlen(filename);

    if (length)
        return (length + MAX_LFN_ENTRY_LENGTH - 1) / MAX_LFN_ENTRY_LENGTH;
    else
        return 0;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_filename_to_lfn:
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
void fatfs_filename_to_lfn(char *filename, uint8 *buffer, int entry, uint8 sfnChk)
{
    int i;
    int nameIndexes[MAX_LFN_ENTRY_LENGTH] = {1,3,5,7,9,0x0E,0x10,0x12,0x14,0x16,0x18,0x1C,0x1E};

    // 13 characters entries
    int length = (int)strlen(filename);
    int entriesRequired = fatfs_lfn_entries_required(filename);

    // Filename offset
    int start = entry * MAX_LFN_ENTRY_LENGTH;

    // Initialise to zeros
    memset(buffer, 0x00, FAT_DIR_ENTRY_SIZE);

    // LFN entry number
    buffer[0] = (uint8)(((entriesRequired-1)==entry)?(0x40|(entry+1)):(entry+1));

    // LFN flag
    buffer[11] = 0x0F;

    // Checksum of short filename
    buffer[13] = sfnChk;

    // Copy to buffer
    for (i=0;i<MAX_LFN_ENTRY_LENGTH;i++)
    {
        if ( (start+i) < length )
            buffer[nameIndexes[i]] = filename[start+i];
        else if ( (start+i) == length )
            buffer[nameIndexes[i]] = 0x00;
        else
        {
            buffer[nameIndexes[i]] = 0xFF;
            buffer[nameIndexes[i]+1] = 0xFF;
        }
    }
}
#endif
//-----------------------------------------------------------------------------
// fatfs_sfn_create_entry: Create the short filename directory entry
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
void fatfs_sfn_create_entry(char *shortfilename, uint32 size, uint32 startCluster, STRUCT_PACKED_VOLATILE struct fat_dir_entry *entry, int dir)
{
    int i;

    // Copy short filename
    for (i=0;i<FAT_SFN_SIZE_FULL;i++)
        entry->Name[i] = shortfilename[i];

    // Unless we have a RTC we might as well set these to 1980
    entry->CrtTimeTenth = 0x00;
    entry->CrtTime[1] = entry->CrtTime[0] = 0x00;
    entry->CrtDate[1] = 0x00;
    entry->CrtDate[0] = 0x20;
    entry->LstAccDate[1] = 0x00;
    entry->LstAccDate[0] = 0x20;
    entry->WrtTime[1] = entry->WrtTime[0] = 0x00;
    entry->WrtDate[1] = 0x00;
    entry->WrtDate[0] = 0x20;

    if (!dir)
        entry->Attr = FILE_TYPE_FILE;
    else
        entry->Attr = FILE_TYPE_DIR;

    entry->NTRes = 0x00;

    entry->FstClusHI = FAT_HTONS((uint16)((startCluster>>16) & 0xFFFF));
    entry->FstClusLO = FAT_HTONS((uint16)((startCluster>>0) & 0xFFFF));
    entry->FileSize = FAT_HTONL(size);
}
#endif
//-----------------------------------------------------------------------------
// FIO-SAVE-L1 (D1-D4, R13): SFN basis generation
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
// Characters that are legal in a long name but not in a short name
static int _sfn_illegal(char c)
{
    return c == '+' || c == ',' || c == ';' || c == '=' || c == '[' || c == ']';
}

static char _sfn_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

//-----------------------------------------------------------------------------
// fatfs_lfn_create_sfn_ex: basis name of a (validated) long name.
// The output is ALWAYS initialised to 11 spaces first. Returns 1 with the
// basis, or 0 if no basis exists (nothing but spaces and dots before the
// extension). *lossy is set if the 8.3 form does not represent the long name
// exactly (case aside); a numeric tail is then mandatory.
//-----------------------------------------------------------------------------
int fatfs_lfn_create_sfn_ex(char *sfn_output, const char *filename, int *lossy)
{
    int len = (int)strlen(filename);
    int lead = 0;
    int dotPos = -1;
    int i, pos, end;
    int lossy_flag = 0;
    int dots = 0;

    memset(sfn_output, ' ', FAT_SFN_LEN);

    // Leading dots are not part of the basis (and make the name lossy)
    while (lead < len && filename[lead] == '.')
        lead++;
    if (lead)
        lossy_flag = 1;

    // The extension starts after the last dot that is not a leading dot
    for (i = lead; i < len; i++)
        if (filename[i] == '.')
        {
            dotPos = i;
            dots++;
        }
    if (dots > 1)
        lossy_flag = 1;

    // Base part
    end = (dotPos >= 0) ? dotPos : len;
    pos = 0;
    for (i = lead; i < end; i++)
    {
        char c = filename[i];

        if (c == ' ' || c == '.')
        {
            lossy_flag = 1;
            continue;
        }
        if (_sfn_illegal(c))
        {
            c = '_';
            lossy_flag = 1;
        }
        if (pos == FAT_SFN_SIZE_PARTIAL)
        {
            lossy_flag = 1;
            break;
        }
        sfn_output[pos++] = _sfn_upper(c);
    }

    // Extension part
    if (dotPos >= 0)
    {
        int epos = 0;

        for (i = dotPos + 1; i < len; i++)
        {
            char c = filename[i];

            if (c == ' ')
            {
                lossy_flag = 1;
                continue;
            }
            if (_sfn_illegal(c))
            {
                c = '_';
                lossy_flag = 1;
            }
            if (epos == 3)
            {
                lossy_flag = 1;
                break;
            }
            sfn_output[FAT_SFN_SIZE_PARTIAL + epos++] = _sfn_upper(c);
        }
    }

    if (lossy)
        *lossy = lossy_flag;

    return pos > 0;
}

// Backward-compatible entry point (FIO-SAVE-L1: the output is always
// initialised; the return value must be checked by every caller)
int fatfs_lfn_create_sfn(char *sfn_output, char *filename)
{
    return fatfs_lfn_create_sfn_ex(sfn_output, filename, NULL);
}

//-----------------------------------------------------------------------------
// FIO-SAVE-L1: fatfs_lfn_name_valid: a printable-ASCII name that the library
// may create: 1..255 characters 0x20..0x7E, none of  " * / : < > ? \ |  , not
// "." or "..", not ending in a space or a dot, and with an SFN basis.
//-----------------------------------------------------------------------------
int fatfs_lfn_name_valid(const char *name)
{
    int len = (int)strlen(name);
    int i;
    char sfn[FAT_SFN_LEN];

    if (len < 1 || len > 255)
        return 0;
    for (i = 0; i < len; i++)
    {
        unsigned char c = (unsigned char)name[i];

        if (c < 0x20 || c > 0x7E)
            return 0;
        if (c == '"' || c == '*' || c == '/' || c == ':' || c == '<' ||
            c == '>' || c == '?' || c == '\\' || c == '|')
            return 0;
    }
    if (name[len-1] == ' ' || name[len-1] == '.')
        return 0;
    return fatfs_lfn_create_sfn_ex(sfn, name, NULL);
}

//-----------------------------------------------------------------------------
// fatfs_sfn_base_length: number of base characters before the space padding
//-----------------------------------------------------------------------------
int fatfs_sfn_base_length(const char *sfn11)
{
    int n = FAT_SFN_SIZE_PARTIAL;

    while (n > 0 && sfn11[n-1] == ' ')
        n--;
    return n;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_itoa:
//-----------------------------------------------------------------------------
#if FATFS_INC_WRITE_SUPPORT
static void fatfs_itoa(uint32 num, char *s)
{
    char* cp;
    char outbuf[12];
    const char digits[] = "0123456789ABCDEF";

    // Build string backwards
    cp = outbuf;
    do
    {
        *cp++ = digits[(int)(num % 10)];
    }
    while ((num /= 10) > 0);

    *cp-- = 0;

    // Copy in forwards
    while (cp >= outbuf)
        *s++ = *cp--;

    *s = 0;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_lfn_generate_tail:
// sfn_input = basis (spaced format, upper case); sfn_output = basis with ~n.
// FIO-SAVE-L1 (D4): the tail follows the retained base characters
// (min(base length, 8 - tail length)); no embedded spaces. tailNum 1..999.
//-----------------------------------------------------------------------------
#if FATFS_INC_LFN_SUPPORT
#if FATFS_INC_WRITE_SUPPORT
int fatfs_lfn_generate_tail(char *sfn_output, char *sfn_input, uint32 tailNum)
{
    int tail_chars;
    int keep;
    char tail_str[12];

    if (tailNum < 1 || tailNum > FATFS_SFN_TAIL_MAX)
        return 0;

    // Convert to number
    memset(tail_str, 0x00, sizeof(tail_str));
    tail_str[0] = '~';
    fatfs_itoa(tailNum, tail_str+1);
    tail_chars = (int)strlen(tail_str);

    keep = fatfs_sfn_base_length(sfn_input);
    if (keep > FAT_SFN_SIZE_PARTIAL - tail_chars)
        keep = FAT_SFN_SIZE_PARTIAL - tail_chars;

    memset(sfn_output, ' ', FAT_SFN_SIZE_PARTIAL);
    memcpy(sfn_output, sfn_input, (size_t)keep);
    memcpy(sfn_output + keep, tail_str, (size_t)tail_chars);
    memcpy(sfn_output + FAT_SFN_SIZE_PARTIAL, sfn_input + FAT_SFN_SIZE_PARTIAL, FAT_SFN_SIZE_FULL - FAT_SFN_SIZE_PARTIAL);

    return 1;
}
#endif
#endif
//-----------------------------------------------------------------------------
// fatfs_convert_from_fat_time: Convert FAT time to h/m/s
//-----------------------------------------------------------------------------
#if FATFS_INC_TIME_DATE_SUPPORT
void fatfs_convert_from_fat_time(uint16 fat_time, int *hours, int *minutes, int *seconds)
{
    *hours = (fat_time >> FAT_TIME_HOURS_SHIFT) & FAT_TIME_HOURS_MASK;
    *minutes = (fat_time >> FAT_TIME_MINUTES_SHIFT) & FAT_TIME_MINUTES_MASK;
    *seconds = (fat_time >> FAT_TIME_SECONDS_SHIFT) & FAT_TIME_SECONDS_MASK;
    *seconds = *seconds * FAT_TIME_SECONDS_SCALE;
}
//-----------------------------------------------------------------------------
// fatfs_convert_from_fat_date: Convert FAT date to d/m/y
//-----------------------------------------------------------------------------
void fatfs_convert_from_fat_date(uint16 fat_date, int *day, int *month, int *year)
{
    *day = (fat_date >> FAT_DATE_DAY_SHIFT) & FAT_DATE_DAY_MASK;
    *month = (fat_date >> FAT_DATE_MONTH_SHIFT) & FAT_DATE_MONTH_MASK;
    *year = (fat_date >> FAT_DATE_YEAR_SHIFT) & FAT_DATE_YEAR_MASK;
    *year = *year + FAT_DATE_YEAR_OFFSET;
}
//-----------------------------------------------------------------------------
// fatfs_convert_to_fat_time: Convert h/m/s to FAT time
//-----------------------------------------------------------------------------
uint16 fatfs_convert_to_fat_time(int hours, int minutes, int seconds)
{
    uint16 fat_time = 0;

    // Most FAT times are to a resolution of 2 seconds
    seconds /= FAT_TIME_SECONDS_SCALE;

    fat_time = (hours & FAT_TIME_HOURS_MASK) << FAT_TIME_HOURS_SHIFT;
    fat_time|= (minutes & FAT_TIME_MINUTES_MASK) << FAT_TIME_MINUTES_SHIFT;
    fat_time|= (seconds & FAT_TIME_SECONDS_MASK) << FAT_TIME_SECONDS_SHIFT;

    return fat_time;
}
//-----------------------------------------------------------------------------
// fatfs_convert_to_fat_date: Convert d/m/y to FAT date
//-----------------------------------------------------------------------------
uint16 fatfs_convert_to_fat_date(int day, int month, int year)
{
    uint16 fat_date = 0;

    // FAT dates are relative to 1980
    if (year >= FAT_DATE_YEAR_OFFSET)
        year -= FAT_DATE_YEAR_OFFSET;

    fat_date = (day & FAT_DATE_DAY_MASK) << FAT_DATE_DAY_SHIFT;
    fat_date|= (month & FAT_DATE_MONTH_MASK) << FAT_DATE_MONTH_SHIFT;
    fat_date|= (year & FAT_DATE_YEAR_MASK) << FAT_DATE_YEAR_SHIFT;

    return fat_date;
}
#endif
//-----------------------------------------------------------------------------
// fatfs_print_sector:
//-----------------------------------------------------------------------------
#ifdef FATFS_DEBUG
void fatfs_print_sector(uint32 sector, uint8 *data)
{
    int i;
    int j;

    FAT_PRINTF(("Sector %d:\n", sector));

    for (i=0;i<FAT_SECTOR_SIZE;i++)
    {
        if (!((i) % 16))
        {
            FAT_PRINTF(("  %04d: ", i));
        }

        FAT_PRINTF(("%02x", data[i]));
        if (!((i+1) % 4))
        {
            FAT_PRINTF((" "));
        }

        if (!((i+1) % 16))
        {
            FAT_PRINTF(("   "));
            for (j=0;j<16;j++)
            {
                char ch = data[i-15+j];

                // Is printable?
                if (ch > 31 && ch < 127)
                {
                    FAT_PRINTF(("%c", ch));
                }
                else
                {
                    FAT_PRINTF(("."));
                }
            }

            FAT_PRINTF(("\n"));
        }
    }
}
#endif
