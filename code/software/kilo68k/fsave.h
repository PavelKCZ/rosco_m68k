/* Kilo68k Save As storage core (FIO-SAVE I2). BSD-2-Clause; see LICENSE.
 *
 * Normative specification: FIO-SAVE-S1-R2 §5-§10 as amended by S1-R2-R1 and
 * the final reviewer clarifications RV-S1R2-R1-01..04.
 *
 * Save As creates a NEW file only (fl_fcreate; never fl_fopen with a write
 * mode), on a volume that passes strict application validation, through a
 * write callback that fences every LBA, reads back every written sector (L3)
 * and closes a physical write gate on the first problem. Success requires an
 * independent verification (L2) after a fresh SD initialisation and a
 * read-only attach. It is not transactional and not power-loss safe.
 */
#ifndef KILO68K_FSAVE_H
#define KILO68K_FSAVE_H

#include <stdint.h>
#include <sdfat.h>
#include "docid.h"
#include "fileio.h"

enum fsave_status {
    FSAVE_OK = 0,                 /* written, verified, cleaned up: caller commits */
    FSAVE_CANCELLED,              /* (used by the UI layer) */
    FSAVE_REFUSED,                /* no write callback was invoked */
    FSAVE_FAILED_CLEAN_PARTIAL,   /* clean disk full, published prefix verified */
    FSAVE_FAILED_UNCERTAIN,       /* writes happened; state not established */
    FSAVE_FAILED_GATE,            /* physical gate cause FW/L3/FENCE/BOUNDS/INTERNAL */
    FSAVE_FAILED_VERIFY,          /* clean writable phase, L2 verification failed */
    /* R1 (RV-I1I4-03): no write callback ran, but a library cleanup step
     * (shutdown) failed: the library lifecycle is not established, so the
     * session latch is set. No claim about the medium is made. */
    FSAVE_FAILED_CLEANUP
};

enum fsave_reason {
    FR_NONE = 0, FR_BLOCKED, FR_BADPATH, FR_BADNAME, FR_TOOLONG, FR_NAMEUNSUP,
    FR_RESERVED, FR_NOSD, FR_SDINIT, FR_MOUNT, FR_GEOM, FR_CHANGED, FR_EXISTS,
    FR_ISDIR, FR_NOPARENT, FR_NOTDIR, FR_AMBIG, FR_PROBE, FR_DIRFULL, FR_NOSPACE,
    FR_INTERNAL, FR_LIB, FR_VERIFY, FR_SERVICE, FR_CLEANUP,
    /* Stage 3D replacement refusals */
    FR_NOBASE,      /* no verified on-disk baseline */
    FR_LEGACY,      /* opened through the read-only padded-name rule */
    FR_TMPNAME,     /* the document itself is KILOSAVE.TMP */
    FR_TMPPATH,     /* the KILOSAVE.TMP path would exceed FIO_PATH_MAX */
    FR_MISSING,     /* the original no longer exists */
    FR_FILECHANGED, /* size, metadata or raw CRC differ from the baseline */
    FR_ATTR,        /* READ_ONLY, HIDDEN or SYSTEM (or not a regular file) */
    FR_TMPEXISTS    /* KILOSAVE.TMP (or an alias of it) exists in the folder */
};

enum fsave_stage {
    FS_NONE = 0, FS_VALIDATE, FS_SD, FS_RO_PROBE, FS_RO_ATTACH, FS_RO_GEOMETRY, FS_RO_LOOKUP,
    FS_RO_SHUTDOWN, FS_RW_PROBE, FS_RW_ATTACH, FS_RW_GEOMETRY, FS_RW_LOOKUP, FS_CREATE,
    FS_WRITE, FS_CLOSE, FS_RW_SHUTDOWN, FS_VERIFY
};

enum fsave_gate_cause {
    GC_NONE = 0, GC_FW, GC_L3_READ, GC_L3_DIFF, GC_FENCE, GC_BOUNDS, GC_INTERNAL, GC_LIB
};

/* Verification failure points (S1-R2-R1 A7). */
enum fsave_vfail {
    V_NONE = 0, V_MOUNT, V_MEDIA, V_LOOKUP, V_ID, V_SIZE, V_OPEN, V_READ, V_DATA,
    V_EOF_EARLY, V_EOF, V_INTERNAL, V_CLOSE, V_SHUTDOWN,
    V_OTHER         /* Stage 3D: the second entry checked with it is not as expected */
};
enum fsave_vmode { VM_FULL = 0, VM_PREFIX };

/* Geometry codes: 0 = eligible (G00), else G01..G19 (S1-R2-R1 A5). */
#define FSAVE_G_OK 0U
/* R1 (RV-I1I4-02): geom_field values. 0 = no field involved; 1..26 = the
 * first differing snapshot field (G06); FSAVE_FIELD_UNAVAILABLE = the
 * snapshot itself could not be obtained (fl_get_geometry failed, G06). */
#define FSAVE_FIELD_NONE 0U
#define FSAVE_FIELD_UNAVAILABLE 0xFFU

struct fsave_counters {
    uint32_t callbacks;         /* write-callback invocations */
    uint32_t rejected;          /* invocations refused before any firmware call */
    uint32_t attempted;         /* sectors handed to SD_write_block */
    uint32_t fw_ok;             /* sectors SD_write_block reported as written */
    uint32_t l3_ok;             /* sectors read back identical */
    uint32_t l3_read_fail;
    uint32_t l3_mismatch;
    uint32_t fence_violations;  /* FENCE and BOUNDS refusals */
    uint32_t unexpected;        /* callbacks while the gate was closed without a cause */
};

struct fsave_report {
    enum fsave_status status;
    enum fsave_stage stage;     /* stage of the first failure */
    enum fsave_reason reason;
    uint8_t geom_code;          /* G code of a geometry refusal */
    uint8_t geom_field;         /* G06: index of the first differing snapshot field */
    int primary, primary_rb;    /* first library failure (fl_last_error / rollback) */
    int close_rc, close_err, close_rb, shut_err;
    /* R1 (RV-I1I4-03): cleanup provenance, recorded independently of primary */
    int pre_shut_err;           /* shutdown of a cached Open mount before the preflight */
    int ro_shut_err;            /* read-only preflight shutdown */
    uint8_t cleanup_failed;     /* any shutdown/cleanup step reported an error */
    uint8_t gate_cause;         /* first cause (GC_*) */
    uint32_t fail_lba;
    struct fsave_counters w;
    uint32_t expected, accepted, verified, published_len;
    uint8_t published_known;
    uint8_t v_mode, v_fail;     /* VM_*, first V_* failure */
    int v_err, v_close_rc, v_close_err, v_shut_err;
    uint32_t verify_offset;
    uint8_t verify_expected, verify_actual;
    uint8_t sfn[11];
    uint8_t service_failed;     /* the RX service reported a transport error */
    uint32_t crc32;             /* diagnostic: CRC-32 of the verified bytes */
    /* Stage 3C: entry metadata seen by the L2 verification lookup */
    uint32_t v_start_cluster;
    uint8_t v_attr;
};

/* Progress: verifying 0 = writing, 1 = verifying; bytes done / total. */
typedef void (*fsave_progress_fn)(void *context, int verifying, uint32_t done, uint32_t total);

/* Session write-blocked latch (cleared only by a restart). */
int fsave_writes_blocked(void);

/* N1-N7 (S1-R2 §5.2): FR_NONE if the path may be used for a new file. */
enum fsave_reason fsave_check_path(const char *path);

/* The whole Save As storage operation (S1-R2 §8 with S1-R2-R1). The editor
 * is only read. eol_used is LF, CRLF or CR. service is called between
 * operations (never inside media callbacks); progress may be NULL. */
enum fsave_status fsave_save_as(const struct editor *e, const char *path, enum doc_eol eol_used,
                                fio_service_fn service, void *service_context,
                                fsave_progress_fn progress, void *progress_context,
                                struct fsave_report *report);

/* Stage 3C: the on-disk baseline of a verified save (FSAVE_OK with a full
 * L2 verification): size, CRC of the bytes read back, short name, start
 * cluster and attributes of the entry; invalid otherwise. */
void fsave_disk_identity(const struct fsave_report *r, struct doc_disk *d);
/* ---- Stage 3D: verified replacement of an existing file (strategy E2) ---- */
#define FSAVE_TMP_NAME "KILOSAVE.TMP"
enum fsave_rstatus {
    FREP_OK = 0,          /* exchanged, verified, KILOSAVE.TMP removed, verified again */
    FREP_OK_CLEANUP,      /* exchanged and verified; removal failed or was skipped; latched */
    FREP_REFUSED,         /* preflight refusal: no write callback ran */
    FREP_TMP_FAILED,      /* KILOSAVE.TMP not written/verified (see tmp); original untouched */
    FREP_NOT_EXCHANGED,   /* TMP verified, exchange refused or not attempted: original untouched */
    FREP_INCOMPLETE,      /* W1 confirmed, W2 not attempted (cross-link); latched */
    FREP_UNCERTAIN_W1,    /* latched */
    FREP_UNCERTAIN_W2,    /* latched */
    FREP_VERIFY_FAILED,   /* exchanged, the final verification failed; latched */
    FREP_FINAL_UNCERTAIN  /* after the removal step the final file could not be verified; latched */
};
struct fsave_replace_report {
    enum fsave_rstatus status;
    enum fsave_reason reason;   /* refusal / NOT_EXCHANGED cause */
    int x_outcome;              /* fl_exchange outcome, -1 = not called */
    int x_err;                  /* fl_last_error of the exchange (or of its check) */
    int rm_err;                 /* fl_remove error; FL_OK when removed */
    uint8_t removed;            /* KILOSAVE.TMP was removed */
    uint8_t service_failed;     /* any phase saw a transport failure */
    uint32_t orig_crc;          /* raw CRC of the original read in the preflight */
    struct fsave_report pre;    /* read-only preflight */
    struct fsave_report tmp;    /* KILOSAVE.TMP written by the Save As pipeline */
    struct fsave_report x;      /* exchange phase (write callback counters) */
    struct fsave_report c;      /* removal phase (write callback counters) */
    struct fsave_report v;      /* verification after the exchange */
    struct fsave_report v2;     /* verification after the removal step */
    struct doc_disk final;      /* identity to commit: valid only for FREP_OK / FREP_OK_CLEANUP */
};
/* Replace the existing file path (the document's name) with the document,
 * strategy E2: preflight (baseline metadata and raw CRC re-read, KILOSAVE.TMP
 * absent, free space), KILOSAVE.TMP through fsave_save_as, revalidation,
 * fl_exchange, full verification, fl_remove of KILOSAVE.TMP (now the old
 * text), full verification again. base is the document's baseline. Every
 * incomplete or uncertain outcome sets the session write latch. Not atomic,
 * not power-loss safe. */
enum fsave_rstatus fsave_replace(const struct editor *e, const char *path, enum doc_eol eol_used,
                                 const struct doc_disk *base,
                                 fio_service_fn service, void *service_context,
                                 fsave_progress_fn progress, void *progress_context,
                                 struct fsave_replace_report *report);
/* ---- pure helpers, exported for the host unit tests ---- */
struct fsave_raw {
    uint32_t card;              /* SD_get_size sectors */
    uint8_t layout;             /* 1 = MBR, 2 = superfloppy */
    uint8_t e1_type;            /* sector 0 partition entry 1, raw (both layouts) */
    uint32_t e1_lba, e1_count;
    uint32_t p_end;             /* MBR: e1_lba + e1_count */
    uint32_t vol;               /* BPB sector LBA */
    uint16_t byts, rsvd, rootent, totsec16, fatsz16, ext, fsinfo, bkboot;
    uint8_t spc, nfats, type;   /* type 16 or 32 */
    uint32_t totsec32, fatsz32, rootclus;
    uint32_t fatsz, tot, rootsec, fats, overhead, clusters;
    uint32_t vol_end, fat_region, fat_end, root_lba, data_lba, data_full_end;
    uint32_t s0_crc, bpb_crc;
};
struct fsave_fence {
    uint32_t fsinfo_lba;        /* 0 = none */
    uint32_t fat_lo, fat_hi;
    uint32_t root_lo, root_hi;  /* FAT16 fixed root, else 0, 0 */
    uint32_t data_lo, data_hi;
    uint32_t max_count;
    uint32_t vol_end, card;
};
/* Reads one sector into buf (512 B); 1 = success. */
typedef int (*fsave_read_fn)(void *context, uint32_t lba, uint8_t *buf);
/* R0-R10: raw medium validation before any attach. card_ok and card are
 * the SD_get_size status and value, kept separate (RV-S1R2-R1-01). No sector
 * is read before its LBA has been validated against card. Returns a G code. */
unsigned int fsave_probe_raw(int card_ok, uint32_t card, fsave_read_fn read, void *context,
                             uint8_t *buf, struct fsave_raw *a);
/* R11: library snapshot validation after a successful attach. */
unsigned int fsave_check_snapshot(const struct fsave_raw *a, const struct fl_geometry *g,
                                  int writable, uint32_t previous_generation,
                                  uint8_t *field);
/* R12: fence construction and self-check (G19). */
unsigned int fsave_build_fence(const struct fsave_raw *a, const struct fl_geometry *g,
                               struct fsave_fence *f);
int fsave_fence_allows(const struct fsave_fence *f, uint32_t sector, uint32_t count);
/* Snapshot equality across phases (all fields except generation, writable,
 * shutdown_since_attach). */
int fsave_geometry_equal(const struct fl_geometry *a, const struct fl_geometry *b);

#ifdef KILO_FSAVE_TEST_HOOKS
/* Host tests only: reset the session state (latch, gate). */
void fsave_test_reset(void);
#endif

#endif
