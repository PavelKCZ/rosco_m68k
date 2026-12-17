/* Kilo68k document identity, line-ending model and serializer (FIO-SAVE I1).
 * BSD-2-Clause; see LICENSE.
 *
 * The identity (name, line-ending format, origin) changes only at the two
 * commit points: a successful Open (docid_commit_open) and a fully verified
 * Save As (docid_commit_save). Editing changes only the editor's dirty flag.
 * "Saved" is claimed only while the origin is SAVED and the text is clean.
 */
#ifndef KILO68K_DOCID_H
#define KILO68K_DOCID_H

#include <stdint.h>
#include "editor.h"

/* Maximum name length in characters (== FIO_PATH_MAX). */
#define DOC_NAME_MAX 255U
/* Largest serialized document: every byte an LF saved as CRLF. */
#define DOC_SERIALIZED_MAX (2UL * EDITOR_CAPACITY)

enum doc_eol { DOC_EOL_LF = 0, DOC_EOL_CRLF, DOC_EOL_CR, DOC_EOL_MIXED, DOC_EOL_NONE };
enum doc_origin {
    DOC_NEW = EDITOR_ORIGIN_NEW,
    DOC_OPENED = EDITOR_ORIGIN_OPENED,
    DOC_SAVED = EDITOR_ORIGIN_SAVED
};

/* Stage 3C: verified baseline of the on-disk file behind the document, taken
 * from the raw bytes actually read (Open) or read back (Save As) and the
 * directory entry found by fl_lookup. It describes the FILE, not the RAM
 * document (the normalised document has its own CRC); editing never changes
 * it. The CRC detects accidental change only (not authenticity), and nothing
 * here identifies a particular card. */
struct doc_disk {
    uint8_t valid;          /* 0 = no baseline (new or unnamed document) */
    uint8_t attr;           /* directory-entry attributes as found */
    uint8_t legacy;         /* matched only through the read-only padded-name rule */
    uint8_t sfn[11];        /* the 11-byte short entry name (unique in its directory) */
    uint32_t size;          /* raw byte length (= directory size) */
    uint32_t crc32;         /* CRC-32 of the raw bytes (zlib-compatible) */
    uint32_t start_cluster; /* first data cluster; 0 for an empty file */
};
/* Attribute bits that are compared: READ_ONLY, HIDDEN, SYSTEM, VOLUME_ID,
 * DIRECTORY (ARCHIVE is ignored: other systems set and clear it freely). */
#define DOC_DISK_ATTR_MASK 0x1FU
enum doc_disk_match {
    DOC_DISK_MATCH = 0,
    DOC_DISK_NO_BASELINE,   /* the document has no verified baseline */
    DOC_DISK_UNAVAILABLE,   /* the current file is missing or could not be read */
    DOC_DISK_SIZE_CHANGED,
    DOC_DISK_META_CHANGED,  /* start cluster, short name, compared attributes, legacy */
    DOC_DISK_CRC_CHANGED
};
/* Compare a baseline with a description of the file now (now == NULL or
 * !now->valid: unavailable). Checks in this order: baseline, availability,
 * size, metadata, then the CRC only if check_crc (a metadata-only "now"
 * from fl_lookup has no CRC). No I/O. */
enum doc_disk_match docid_disk_compare(const struct doc_disk *base, const struct doc_disk *now,
                                       int check_crc);

struct docid {
    char name[DOC_NAME_MAX + 1U];   /* "" = unnamed */
    enum doc_eol eol;               /* format of the current document */
    enum doc_origin origin;         /* how the last clean state was established */
    struct doc_disk disk;           /* Stage 3C: on-disk baseline (valid only when named) */
};

/* Startup or new session: unnamed, LF, NEW; attaches the row-25 state to e. */
void docid_reset(struct editor *e);
const struct docid *docid_get(void);
/* NONE (no line ending), one uniform kind, or MIXED (two or more kinds). */
enum doc_eol docid_classify(uint32_t lf, uint32_t crlf, uint32_t cr);
/* Open success: name = path, eol as classified, origin OPENED; disk = the
 * baseline of the file read (NULL = no baseline). */
void docid_commit_open(struct editor *e, const char *path, enum doc_eol eol,
                       const struct doc_disk *disk);
/* Verified Save As (commit point C): name = path, eol = the format written
 * (NONE stays NONE only when the document holds no LF), origin SAVED, and the
 * editor's dirty flag is cleared. eol_used must be LF, CRLF or CR. disk = the
 * baseline of the verified file (NULL = no baseline). Stage 3D replacement
 * commits through the same call. */
void docid_commit_save(struct editor *e, const char *path, enum doc_eol eol_used,
                       const struct doc_disk *disk);
/* 1 if the text equals the last verified save (origin SAVED and clean). */
int docid_saved_and_clean(const struct editor *e);
/* Row-25 indicator for the session write-blocked latch. */
void docid_set_writes_blocked(int blocked);
/* Format used to save the current document: LF/CRLF/CR as is, NONE -> LF.
 * MIXED returns MIXED: the caller must confirm conversion and then use LF. */
enum doc_eol docid_save_format(enum doc_eol eol);
/* Text for a format ("LF", "CRLF", "CR", "MIXED", "NONE"). */
const char *docid_eol_text(enum doc_eol eol);

/* Streaming serializer over the two gap-buffer spans; no allocation and no
 * document-sized buffer. The editor must not change while it is in use. */
struct docser {
    const char *span[2];
    uint32_t len[2];
    uint8_t idx;
    uint32_t off;
    enum doc_eol eol;
    uint8_t pending_lf;
};
/* Exact serialized size: length + (CRLF ? number of LFs : 0) <= 262144. */
uint32_t docser_length(const struct editor *e, enum doc_eol eol_used);
void docser_init(struct docser *s, const struct editor *e, enum doc_eol eol_used);
/* Next at most max bytes into out; 0 at the end. */
uint32_t docser_next(struct docser *s, unsigned char *out, uint32_t max);

#endif
