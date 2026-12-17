/* Kilo68k read-only SD/FAT document loading (M3 Open, stage O1).
 * BSD-2-Clause; see LICENSE.
 *
 * The loader mounts the SD card read-only (the FAT library gets no write
 * callback), reads one file in bounded chunks into a static staging buffer,
 * normalises line endings and validates every byte. The editor document is
 * replaced only after the whole file was read and validated; on any failure
 * the current document, cursor and viewport are left untouched.
 */
#ifndef KILO68K_FILEIO_H
#define KILO68K_FILEIO_H

#include <stdint.h>
#include "editor.h"
#include "docid.h"

/* Bytes requested per fl_fread call. */
#define FIO_CHUNK_BYTES 512U
/* Maximum path length in characters, excluding the terminating NUL. */
#define FIO_PATH_MAX 255U

enum fio_error {
    FIO_OK = 0,
    FIO_ERR_ARGUMENT,       /* NULL pointer or zero capacity */
    FIO_ERR_PATH,           /* empty, not absolute, too long, ends with '/' or non-printable */
    FIO_ERR_NO_SD_SUPPORT,  /* firmware has no SD TRAP support */
    FIO_ERR_SD_INIT,        /* SD card initialisation failed */
    FIO_ERR_MOUNT,          /* FAT volume could not be attached */
    FIO_ERR_NOT_FOUND,      /* fl_fopen failed (missing file, bad directory, no free handle) */
    FIO_ERR_IS_DIRECTORY,   /* the path names a directory */
    FIO_ERR_SIZE,           /* file size could not be determined */
    FIO_ERR_TOO_LARGE,      /* normalised text exceeds the capacity */
    FIO_ERR_BAD_BYTE,       /* unsupported byte (TAB, NUL, DEL, control, >= 0x80) */
    FIO_ERR_SHORT_READ,     /* fl_fread returned fewer bytes than requested (media error) */
    FIO_ERR_PREMATURE_EOF,  /* fl_fread reported EOF before the expected size */
    FIO_ERR_SERVICE,        /* the RX service callback failed */
    FIO_ERR_EDITOR,         /* editor_load rejected the validated text (internal error) */
    /* FIO-SAVE I1: fl_lookup results (OD-R1-3, OD-L1-2) */
    FIO_ERR_AMBIGUOUS,      /* more than one entry matches the name (fails closed) */
    FIO_ERR_NOT_DIR,        /* a path component that must be a directory is a file */
    FIO_ERR_READ,           /* media read or directory chain error during the lookup */
    FIO_ERR_BUSY            /* the library reported unwritten FAT changes (internal) */
};

/* Called between bounded filesystem operations; return < 0 to abort.
 * Firmware block reads themselves cannot be interrupted. */
typedef int (*fio_service_fn)(void *context);

struct fio_result {
    enum fio_error error;
    uint32_t raw_size;      /* file size from the directory entry */
    uint32_t raw_read;      /* raw bytes accepted from fl_fread */
    uint32_t doc_size;      /* normalised bytes produced */
    uint32_t raw_crc32;     /* CRC-32 of the raw file (valid on success) */
    uint32_t doc_crc32;     /* CRC-32 of the normalised text (valid on success) */
    uint32_t error_offset;  /* raw offset for FIO_ERR_BAD_BYTE / FIO_ERR_TOO_LARGE */
    uint8_t error_byte;     /* offending byte for FIO_ERR_BAD_BYTE */
    /* FIO-SAVE I1: 1 if fl_lookup matched only through the read-only legacy
     * padded short-extension rule (a typed padded name). */
    uint8_t padded_name;
    /* FIO-SAVE I1: raw line endings (valid on success) and their class. */
    uint32_t lf_count, crlf_count, cr_count;
    enum doc_eol eol;
    /* Stage 3C: the directory entry found by fl_lookup (valid on success). */
    uint32_t start_cluster;
    uint8_t attr;
    uint8_t sfn[11];
};

/* Stage 3C: the on-disk baseline of a successful read (raw size, raw CRC,
 * entry metadata); invalid unless r->error == FIO_OK. */
void fio_disk_identity(const struct fio_result *r, struct doc_disk *d);

/* CRC-32 (IEEE 802.3, reflected, as zlib crc32): start with crc = 0 and
 * feed the data in any number of pieces. */
uint32_t fio_crc32(uint32_t crc, const void *data, uint32_t length);

/* FIO-SAVE I2: the SD card object and the read callback shared with fsave.c. */
#include <sdfat.h>
SDCard *fio_card(void);
int fio_media_read(uint32 sector, uint8 *buffer, uint32 sector_count);

/* Initialise the SD card and attach the FAT volume read-only. Marks the
 * volume as mounted only on success. */
enum fio_error fio_mount(void);
/* Forget the cached mount; the next fio_open_document mounts again. */
void fio_unmount(void);
/* 1 if a successful fio_mount is cached. */
int fio_mounted(void);

/* Read and normalise path into buffer[0..capacity). The volume must be
 * mounted. Only buffer and *result are written; the file is always closed. */
enum fio_error fio_read_document(const char *path, char *buffer, uint32_t capacity,
                                 fio_service_fn service, void *context,
                                 struct fio_result *result);

/* Mount if no mount is cached, read into the static EDITOR_CAPACITY staging
 * buffer and, only on full success, replace the document with editor_load.
 * The mount is kept after success and after content errors (path, directory,
 * size limit, unsupported byte); any failure that may involve the medium or
 * the transport (mount, not found, size, read, EOF, service) drops it, so
 * the next Open re-initialises the card and re-reads the FAT volume. */
enum fio_error fio_open_document(struct editor *e, const char *path,
                                 fio_service_fn service, void *context,
                                 struct fio_result *result);

/* Short upper-case description for the status line (at most 24 chars). */
const char *fio_error_text(enum fio_error error);

#endif
