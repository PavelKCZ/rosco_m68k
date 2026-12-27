# Kilo68k — current development checkpoint

Living status document, updated in place at milestones (see `AGENTS.md`, "Session start").
Older `docs/KILO_*_CHECKPOINT.md` files and the resume documents in `/home/pavelk/rosco/` are
historical records.

Last update: 2026-12-27, Stage 5 EDIT-FIND/REPLACE complete: host, emulator and owner-operated hardware validation (Stage 5E) of K5DR1.BIN passed; committed together with this checkpoint update. Stage 4 is complete (`e13f088`), Stage 6A is closed (`f3a4a04`). Next: Stage 6B FINAL PERFORMANCE AND REGRESSION (not started). Mandatory constraints ARCH-PWR-01 and ARCH-MEDIA-01 below.

## Baseline

- Branch `feature/kilo-editor`: the Stage 5 commit on top of `e13f088` (Stage 4),
  `f3a4a04` (Stage 6A.5 E0), `6ddb1ba` (Stage 6A.1 instrumentation), `85191c4` (Stage 3),
  `bb35680` (Stage 2), `14f434c` (Stage 1), `fcb150b` (instructions) and `35d7f71` (Save As).
- Current hardware-tested image: **K5DR1.BIN** (Stage 5, below). Previous: **KILOS4C.BIN**
  (Stage 4), **K64E0P.BIN** (`f3a4a04`, Stage 6A.5). Earlier: KILOS3.BIN (Stage 3),
  KILOS2R1.BIN (Stage 2), KILOS1.BIN (Stage 1), KILOR2.BIN (FIO-SAVE I6 validation).
- Production build: libraries and Kilo68k with `EXTRA_CFLAGS="-g -O2 -DFATFS_DIR_EOD=1"`
  (README "Build and run").
- Features: editing (128 KiB gap buffer), read-only Open (Ctrl-O), Save As to a new file
  (Ctrl-W; Ctrl-S on an unnamed document), path editing with a cursor (Stage 1), built-in
  help (F1 or Ctrl-G, Esc closes; Stage 2), Ctrl-S verified replacement of the named file
  (Stage 3), FAT end-of-directory termination (Stage 6A.5), block selection with an
  internal 128 KiB clipboard and PgUp/PgDn (Stage 4), Find/Next/Previous and Replace with
  Replace All (Ctrl-F, Ctrl-N/F3, Ctrl-P, Ctrl-E; Stage 5). Rename, delete and truncate are
  not implemented.

## Stage 1 — UI-LINEEDIT (complete)

**Design:**
- `lineedit.c/.h`: terminal-independent single-line editor over a caller-owned buffer
  (text, capacity, cursor, view offset, view width). Keys come from the existing parser
  (`terminal.h` codes); no I/O.
- Keys: printable insert at the cursor, Left, Right, Home, End, Backspace, Delete, Ctrl-U
  (clear). Enter, Esc and Ctrl-Q stay prompt decisions in `prompt.c`.
- Insertion at full capacity is refused (no truncation, no overflow); a prefill stops at
  capacity or at a non-printable byte.
- Horizontal view: cell 0 shows `<` when text is hidden on the left, the last cell `>` when
  text is hidden on the right; the cursor never sits on a marker; the view scrolls minimally
  and never leaves blank cells while scrolled.
- `prompt_path()` (Open, Save As, unnamed Ctrl-S) uses it. Path capacity (`FIO_PATH_MAX` 255),
  validation and accepted characters are unchanged. A path typed to the end is shown exactly
  as before (`<` + tail).
- Rendering: the prompt draws one full frame, then only row 25 when the line or cursor
  changed (`editor_render_row25`, at most 111 bytes instead of a ~0.3–2.3 KB full frame).

**Files:** new `lineedit.c`, `lineedit.h`, `tests/test_lineedit.c`; changed `prompt.c`,
`prompt.h`, `editor.c`, `editor.h`, `tests/test_open.c`, `tests/Makefile`.

**Host tests (scratch tree):**
- `test-lineedit` / `sanitize-lineedit`: unit cases plus 2000 random sequences against a
  string model; 400076 state checks with view invariants.
- `test-open` / `sanitize-open`: 29 runs (2 new: cursor editing in the Open prompt with
  row-25-only redraws, long-path Home/`>` marker).
- All earlier suites rc 0 (`test`, `sanitize`, diagnostics, rxfix3, docid, fileio,
  fsave-unit, save, save-i3, fsave-img, fsave-r1, each with its sanitizer where present).

**MC68010 build (scratch, `git archive HEAD` + Stage 1 files, clean libraries):** rc 0,
0 warnings. Candidate `KILOS1.BIN`: 65008 B, CRC-32 `0x679151F9`, SHA-256
`6d0be763a9afe1811bf0cc0429d62877492f3e5e17b2f49695fc6da4b8c51e79`.

**Emulator (kemu, scratch lab copy, disposable class-C image):** scenario `s1_lineedit`
CLEAN PASS — unnamed Ctrl-S Save As with Home/Right/Delete/Left/Backspace/End edits, file
saved and verified (`/S1A.TXT`, content checked with fatcheck: 0 errors); 100-character path
with `<`/`>` scrolling and Esc cancel (document identity unchanged); Open with a mid-path
correction reads the file back (CRC match); cancelled Open leaves the document unchanged;
prompt edits produced only row-25 output.

**Hardware (owner-reported, 2026-12-17):** exact `KILOS1.BIN` on the rosco_m68k, MC68010
10 MHz, 5 MiB RAM — smoke test 6/6 PASS: H1 launch and menu CRC, H2 path editing and Save As
of a new file, H3 horizontal scrolling, Home/End and Esc cancel, H4 Open with a cursor-based
path correction and content check, H5 arrow-key autorepeat and responsiveness, H6 clean exit
to the SD menu. Prompt editing is noticeably more responsive.

## Stage 2 — UI-HELP (complete, hardware validated)

**Final:** F1 or Ctrl-G opens help; **Esc is the only dismissal key**. Validated candidate
**`KILOS2R1.BIN`**: 67424 B, CRC-32 `0x193A77F3`, SHA-256
`e8f7457cec31033bb8adf1da3ac9e267718d410f2a7b1e30cb597936611d8c36`. Hardware: original
smoke test of KILOS2.BIN 5/6 PASS (one failure, resolved by R1); R1 targeted retest 5/5 PASS.

**Key:** F1, decoded by the existing parser as SS3 `ESC O P` (VT100 / Tera Term default) or
CSI `ESC [ 1 1 ~` (PuTTY, xterm R6); **Ctrl-G** (0x07) as a fallback for terminals whose F1 is
remapped or intercepted. Ctrl-H stays Backspace. F1 works in the owner's Tera Term
(hardware test).

**Design:** `help.c/.h` — a static 25-row text (each row <= 79 characters, so column 80 of
row 25 is never written), drawn as one frame (<= 2265 bytes, `HELP_FRAME_BOUND`). Modal:
`help_command()` discards queued input (hold until an idle gap), draws the help, waits for
**Esc only** (`prompt_wait_dismiss`; F1, Ctrl-G, Ctrl-Q, editing and file keys are ignored; an
input overrun is acknowledged and ignored), discards queued input again and returns.
`main.c` handles `KEY_HELP` before the row-25 message is cleared, then redraws the editor.
The document, cursor, view, identity, dirty flag and message are not touched. Help is not
available inside prompts. After dismissal, keys are accepted after ~0.1 s idle (same hold as
after Open).

**Files:** new `help.c`, `help.h`; changed `terminal.c`, `terminal.h` (`KEY_HELP`),
`main.c`, `prompt.c`, `prompt.h`, `tests/test_open.c`, `tests/Makefile`.

**Host tests:** `test-open` / `sanitize-open` 34 runs (new: parser F1/Ctrl-G and
non-help sequences; help text bounds; help frame content and cursor; editor frame
identical before/after help, message kept; ignored keys incl. Ctrl-Q/Ctrl-O/Ctrl-W/Ctrl-S;
repeated help with F1 and Ctrl-G; F1 autorepeat and typed-ahead keys dropped; keys right
after Esc dropped until idle; arrow sequence is not a dismissal). All other suites rc 0
(with sanitizers).

**MC68010 build:** rc 0, 0 warnings. Candidate `KILOS2.BIN`: 67440 B, CRC-32 `0xD0F8E2E3`,
SHA-256 `f14a1df173398dbc93b6402dbfe115c489df68fa10b23f52b1a3f1e43fb7c72b`.

**Emulator (kemu scratch lab, disposable image):** scenario `s2_help` CLEAN PASS — F1 help
screen matches the source text; keys inside help produce no output and no RAM change;
Esc restores the exact editor frame and cursor; editing continues; Ctrl-G / F1 (CSI form)
twice; a `SAVE CANCELLED` message survives help; an F1 autorepeat burst with typed-ahead
keys gives one help screen and types nothing.

**Hardware, KILOS2.BIN (owner-reported, 2026-12-17): 5/6 PASS, 1 FAIL.** Everything worked
and F1 works in the owner's Tera Term, except: holding F1 opened help and then closed it
while F1 was still held (likely cause: the keyboard's initial autorepeat delay exceeds the
~0.1 s hold, and F1 also dismissed). Resolved by R1; the original result stays a FAIL.

**R1 correction:** Esc is the only dismissal key; F1 and Ctrl-G only open help and are
ignored while it is shown. No timing change. Help text row 22 now reads
`Esc          Return to the editor`. PgUp/PgDn are not implemented (the parser does not map
CSI 5~/6~), so they are not listed.
- Host: `test-open` / `sanitize-open` 34 runs (help tests now cover F1, Ctrl-G and CSI 11~
  repeats separated by idle gaps while help is shown: no dismissal, no redraw; Esc
  dismisses; state preserved; updated text); `test`, `sanitize`, diagnostics, `test-save`,
  `sanitize-save`, `test-save-i3` rc 0.
- Build: rc 0, 0 warnings. Candidate **`KILOS2R1.BIN`**: 67424 B, CRC-32 `0x193A77F3`,
  SHA-256 `e8f7457cec31033bb8adf1da3ac9e267718d410f2a7b1e30cb597936611d8c36`.
- Emulator: scenario `s2r1_hold` CLEAN PASS — F1, Ctrl-G and F1 (CSI form) each held
  (press, 0.5 s delay, 45 repeats at ~30/s) and pressed again: exactly one help frame, no
  dismissal, RAM state unchanged; Esc restores the exact editor frame; editing continues.

**Hardware, KILOS2R1.BIN (owner-reported, 2026-12-17): targeted retest 5/5 PASS** — R1-H1
identity and menu CRC; R1-H2 held F1 does not dismiss help; R1-H3 Esc dismissal and editor
state preserved; R1-H4 held Ctrl-G does not dismiss help; R1-H5 continued editing and clean
exit.

## Stage 3 — FIO-REPLACE (Ctrl-S over an existing file): complete

**Summary:** 3A design approved (strategy E2) · 3B FAT-EXCHANGE host-validated (incl. host
fault injection) · 3C DOCID EXTENSION host-validated · 3D FIO-REPLACE host-validated (incl.
host fault injection) · 3E emulator functional validation with focused corrections · 3F
owner-operated hardware smoke test **9/9 PASS**. Final image **KILOS3.BIN**: 78488 B,
CRC-32 `0x2730017B`, SHA-256
`b23732f010087a093f58520f3d7269e023e70585e10eba5b1909a70614f7e5f0`. Fault injection and
power-loss behaviour were exercised on the host only (no physical fault-injection or
power-loss qualification); the emulator covered normal operation and deterministic
refusals; hardware covered normal operation.

**Stage 3A (design): approved and closed.** Strategy **E2**: write and fully verify a
temporary file (existing Save As pipeline), then exchange the data ownership of the two
directory entries (`fl_exchange`), verify the final file, then remove the temporary file
(now holding the old text). Decisions: E2 write order; raw CRC re-read of the original
before replacement; fixed temporary name `KILOSAVE.TMP` in the file's directory; TMP removed
automatically only after the final verification and only with confirmed ownership;
`fl_rename` and `fl_ftruncate` deferred. Design report (scratch, outside Git):
`FIO_REPLACE_DESIGN.md` of the Stage 3A session.

**Stage 3B (FAT-EXCHANGE): implemented, host validation accepted by the owner.**
- API (`fat_filelib.h`): `int fl_exchange(const char *original, const char *replacement,
  int *outcome)` — swaps (start cluster, size) of the short entries of two closed regular
  files in the same directory. Names, LFN entries, SFN aliases, attributes and timestamps
  stay; no FAT, FSInfo or data write; no allocation or release. Returns 0 only for
  `FL_XCHG_EXCHANGED`; `*outcome` is one of `REJECTED` (refused before any write),
  `UNCHANGED` (validated, W1 not attempted), `EXCHANGED`, `INCOMPLETE` (W1 confirmed, W2 not
  attempted: cross-link + unowned replacement chain), `UNCERTAIN_W1`, `UNCERTAIN_W2`.
- Order: W1 replacement entry ← original chain/size; W2 original entry ← replacement
  chain/size. Each write re-reads its sector from the medium (a same-sector W2 keeps W1),
  rewrites the 8 bytes FstClusHI (20–21), FstClusLO (26–27) and FileSize (28–31) — on FAT16
  FstClusHI stays 0 — then writes and reads back.
- Validation before any write: STRICT/MUTATE lookups, same parent directory (by cluster),
  distinct entries (unique SFN; aliases refused), regular file without READ_ONLY/HIDDEN/
  SYSTEM, not open (checked by entry, not by path text), no unwritten FAT changes, chains
  of exactly ceil(size/cluster) valid clusters ending in an end mark (empty file ⇔ start 0),
  disjoint chains. Disjointness: two valid chains that share a cluster share the rest of
  the chain, so they are disjoint exactly when their last clusters differ — O(1) memory,
  O(n1 + n2) FAT lookups, bounded by the file sizes.
- Caller contract: after `INCOMPLETE`/`UNCERTAIN_*` stop all writes (no remove, retry or
  rollback); the library keeps no write inhibit. A write callback that can prove it refused
  a call before any device write may downgrade `UNCERTAIN_W1` → `UNCHANGED` and
  `UNCERTAIN_W2` → `INCOMPLETE`. Not atomic, not power-loss safe; disjointness is checked
  only between the two files.
- Files: `code/software/libs/src/sdfat/fat_io_lib/fat_filelib.c`,
  `code/software/libs/src/sdfat/include/fat_filelib.h`, new
  `code/software/kilo68k/tests/test_fat_exchange.c`, `code/software/kilo68k/tests/Makefile`
  (`test-fat-exchange`, `sanitize-fat-exchange`).
- Host (real library over the mkfat FAT16/FAT32 fixtures, in-memory medium):
  `test-fat-exchange` / `sanitize-fat-exchange` 154 checks — 22 successful exchanges (18
  same-sector, 4 different-sector; SFN, LFN, SFN alias as operand, subdirectory, equal and
  different lengths, single/multi-cluster, fragmented, empty/non-empty in both directions,
  two empty, repeated) with exact write footprint (2 writes; only the 8 cluster/size bytes
  of the two entries change: no FAT, FSInfo or data change); 26 refusals per FAT type with
  no write; 15 W1/W2 fault modes per FAT type (fail before/after storing, partial store,
  corrupted store reported as written, read-back failure, read-back mismatch; same and
  different sectors) plus UNCHANGED and INCOMPLETE, each with the predicted on-disk state and
  no follow-up write. Two deliberate defects (no disjointness check; W2 from the cached
  sector) were caught. `fatcheck`: success images 0 errors; interrupted images show exactly
  the predicted cross-link/orphan (also `fsck.fat -n`). `fsck.fat` additionally reports
  missing `.`/`..` in library-created test directories: `fl_createdirectory` creates no
  `.`/`..` entries — a pre-existing, independent FAT library limitation, deferred.
- Regression: `test-fsave-img`, `test-save`, `test-save-i3`, `test-fsave-r1`,
  `test-fsave-unit`, `test-fileio`, `test-open` (with sanitizers where present) rc 0.
- MC68010: isolated clean library build rc 0 (only the accepted libm warnings); no new
  external dependency; Kilo68k relinked against it is byte-identical to KILOS2R1.BIN.
- Not integrated into Kilo68k; no hardware test (none needed yet).
- **Caller contract (to be enforced in Stage 3D):** after `FL_XCHG_INCOMPLETE` or
  `FL_XCHG_UNCERTAIN_W1/W2` the application must inhibit all further writes (session latch).

**Stage 3C (DOCID EXTENSION): implemented, host validation accepted by the owner.**
- `struct doc_disk` in `struct docid` (`docid.h`, 28 bytes): `valid`, `attr`, `legacy`
  (opened only through the read-only padded-name rule), 11-byte `sfn`, raw `size`, raw
  `crc32`, `start_cluster` (0 for an empty file). It describes the FILE (raw bytes and
  directory entry), never the normalised RAM document (whose CRC stays separate). The CRC
  detects accidental change only; nothing identifies a particular card (no volume identity
  is exposed by the existing interfaces beyond the geometry, which Stage 3D revalidates).
- Sources: Open — `fio_result` now carries `start_cluster`, `attr`, `sfn` from the existing
  `fl_lookup`; `fio_disk_identity()` builds the record from the raw size and raw CRC
  (valid only on full success). Save As — the L2 verification lookup records start
  cluster and attributes (`fsave_report.v_start_cluster`, `v_attr`, appended);
  `fsave_disk_identity()` builds the record from the verified length, the CRC of the bytes
  read back (the actual LF/CRLF/CR file) and the created SFN, valid only for `FSAVE_OK`
  with a full verification.
- Lifecycle: new/unnamed → none; Open success → `docid_commit_open(…, &disk)`; Save As
  success → `docid_commit_save(…, &disk)` (Stage 3D replacement will commit the same way);
  failed or cancelled Open/Save As, partial saves, refusals and editing leave name, origin
  and baseline unchanged.
- Comparison: `docid_disk_compare(base, now, check_crc)` → `MATCH`, `NO_BASELINE`,
  `UNAVAILABLE` (missing/unreadable), `SIZE_CHANGED`, `META_CHANGED` (start cluster, SFN,
  READ_ONLY/HIDDEN/SYSTEM/VOLUME/DIRECTORY bits, legacy flag; ARCHIVE ignored),
  `CRC_CHANGED` (only with `check_crc`, so a lookup-only check is possible before the full
  re-read). No I/O.
- Files: `docid.c/.h`, `fileio.c/.h`, `fsave.c/.h`, `open.c`, `save.c`,
  `tests/test_docid.c`, `tests/test_save.c`.
- Host: `test-docid` / `sanitize-docid` 2550 checks (new: lifecycle, raw vs normalised CRC
  for LF/CRLF/CR/mixed, empty file, maximum 262144-byte raw file, failed read, every
  comparison outcome); `test-save` / `sanitize-save` 35 runs (new 3C-IDENTITY with the REAL
  library: Open and Save As baselines equal the real entry and raw bytes for CRLF, mixed→LF,
  empty, long-name files; edits, cancelled/refused Save As, failed/cancelled Open, a gate
  failure keep the baseline; a partial save gives none; named Ctrl-S still reports
  `OVERWRITE NOT SUPPORTED YET`); all other suites rc 0 with sanitizers.
- MC68010: clean library + application build rc 0, no new warnings; 68076 B (not a
  hardware candidate). Emulator not used (the REAL-library host integration covers the
  identity paths).

**Stage 3D (FIO-REPLACE): implemented, host validation accepted by the owner (Stage 3E review corrections below).** Ctrl-S on a named, modified
document replaces the file; Ctrl-S on a clean document (`NO CHANGES TO SAVE`), on an unnamed
document (Save As) and Ctrl-W (new file only) are unchanged.
- API (`fsave.h`): `fsave_replace(e, path, eol, base, service, …, struct
  fsave_replace_report *)` → `FREP_OK`, `FREP_OK_CLEANUP`, `FREP_REFUSED`,
  `FREP_TMP_FAILED`, `FREP_NOT_EXCHANGED`, `FREP_INCOMPLETE`, `FREP_UNCERTAIN_W1/W2`,
  `FREP_VERIFY_FAILED`, `FREP_FINAL_UNCERTAIN`. UI in `save.c` (`replace_command`,
  `replace_message`). New library helpers (minimal, `fat_filelib.c/.h`):
  `fl_exchange_check(a, b)` (the full `fl_exchange` validation, including chain
  disjointness, without writing) and `fl_free_clusters_at_least(n)` (FAT scan that stops at
  n free clusters; never writes; FSInfo not used).
- Sequence: R0 checks without card access (latch, path, valid non-legacy baseline, name not
  `KILOSAVE.TMP`, TMP path ≤ 255) → R1 read-only preflight (fresh SD init, geometry,
  original: regular file without RO/HIDDEN/SYSTEM, size/start/SFN/attributes = baseline,
  `KILOSAVE.TMP` absent (case-insensitive, aliases included), ≥ ceil(size/cluster)+1 free
  clusters, full raw re-read with CRC = baseline, using the 512-byte verify buffer) → R2
  `KILOSAVE.TMP` through the unchanged `fsave_save_as` (fence, gate, L3 read-back, L2 full
  verification) → R3 fresh writable session (same raw medium and geometry as the
  preflight), revalidation of both entries (metadata; no second CRC read), `fl_exchange`
  inside the gated callback → R4 full verification of the original name (new chain, size,
  SFN, attributes) with `KILOSAVE.TMP` holding the old chain and size → R5 fresh writable
  session, ownership checks (`fl_exchange_check`, expected chains), `fl_remove` of
  `KILOSAVE.TMP` → R6 full verification again, with `KILOSAVE.TMP` absent → commit
  (`docid_commit_save` with the verified identity: same name and SFN, new start cluster,
  raw CRC).
- Revalidation boundary: every phase starts with a fresh SD initialisation and must see the
  same raw medium probe (boot sector/BPB CRCs) and geometry as the preflight. The raw CRC of
  the original is read once (R1); later phases trust metadata equality plus medium
  continuity. **Assumption: the card is not removed or exchanged during a Save.** Matching
  boot sector and geometry prove neither physical card identity nor unchanged file content
  (an identical clone or an external edit between phases that keeps the metadata is not
  detected).
- Capacity: `ceil(serialized size / cluster) + 1` free clusters (the extra cluster covers
  growth of the directory for the single 8.3 entry of `KILOSAVE.TMP`; conservative by one
  cluster). A full FAT16 fixed root is refused by the write-free `fl_fcreate` preflight of
  the TMP step (`NOT SAVED: DIRECTORY FULL; NOTHING WRITTEN`, host test, zero writes).
- Write latch: any `INCOMPLETE`, `UNCERTAIN_*`, `VERIFY_FAILED`, `FINAL_UNCERTAIN`,
  `OK_CLEANUP`, an uncertain TMP failure or `UNCHANGED` (failed read) sets the session latch;
  Ctrl-S and Ctrl-W are then refused before any card access (tested: no further write),
  Open stays read-only. No automatic removal, retry or rollback after an uncertain state.
  The write callback's counters refine the library result only on positive evidence that a
  write never reached the firmware: `attempted` is incremented before `SD_write_block` is
  called, so `attempted == 0` after W1 → UNCHANGED, and `attempted == 1` with W1 read back
  (`l3_ok == 1`) after W2 → INCOMPLETE. A failed firmware call is never assumed to have
  left the medium unchanged.

| Outcome | Original | KILOSAVE.TMP | Writes after | Dirty / identity | Message (row 25) |
|---|---|---|---|---|---|
| REFUSED | untouched | unchanged (a pre-existing one may be the reason) | allowed | kept | `NOT SAVED: …` reason, e.g. `FILE CHANGED ON CARD; USE Ctrl-W` |
| TMP_FAILED (refused) | untouched | unchanged | allowed | kept | the Save As refusal text |
| TMP_FAILED (clean disk full) | not replaced | partial, verified prefix | allowed | kept | `NOT SAVED: DISK FULL; ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT` |
| TMP_FAILED (written) | not replaced; its directory sector may have been written | unknown | blocked | kept | `NOT SAVED: KILOSAVE.TMP WRITE FAILED; WRITES BLOCKED; CHECK ON A PC` |
| NOT_EXCHANGED | not replaced (no exchange write reached the firmware) | left | allowed (blocked after a read failure) | kept | `NOT SAVED: ORIGINAL NOT REPLACED; KILOSAVE.TMP LEFT; CHECK ON A PC` |
| INCOMPLETE | old entry | shares the original's chain | blocked | kept | `SAVE INCOMPLETE: CARD INCONSISTENT; WRITES BLOCKED; CHECK ON A PC` |
| UNCERTAIN_W1/W2 | old entry (W1) / unknown (W2) | unknown | blocked | kept | `SAVE UNCERTAIN (STEP n); WRITES BLOCKED; CHECK THE CARD ON A PC` |
| VERIFY_FAILED | not verified | entry was exchanged; content not guaranteed | blocked | kept | `SAVE NOT VERIFIED; WRITES BLOCKED; DELETE NOTHING; CHECK CARD ON PC` |
| OK_CLEANUP | new text, verified after the removal step | unknown (removal failed, skipped or partial) | blocked | committed, clean | `SAVED AND VERIFIED; CLEANUP FAILED; WRITES BLOCKED; CHECK CARD ON PC` |
| FINAL_UNCERTAIN | not verified after removal | removed or unknown | blocked | kept | `SAVE STATE UNCERTAIN AFTER CLEANUP; WRITES BLOCKED; CHECK ON A PC` |
| OK | new text, verified twice | removed | allowed | committed, clean | `SAVED AND VERIFIED <n> B <EOL> CRC=<crc>` |

  Manual recovery: after any blocked outcome do not delete files on the rosco; check the
  card on a PC (chkdsk/fsck -n first) before deleting `KILOSAVE.TMP` or touching the
  original. The application never advises ordinary deletion, because it does not
  re-establish the ownership of `KILOSAVE.TMP` at that point.
- Files: `fsave.c/.h`, `save.c`, `help.c` (rows 5–7), `fat_filelib.c/.h` (helpers above),
  tests `test_save.c` (3D suites), `hostsd.c/.h` (read failure of a chosen sector after
  write N), stubs in `sdfat_stub.c`, `test_open.c`, `test_fsave_unit.c`.
- Host (REAL library, FAT16/FAT32 fixtures): `test-save` / `sanitize-save` 73 runs —
  3D-SUCCESS (shorter, longer multi-cluster CRLF, same length, empty replacement, empty
  original, mixed→LF with confirmation, repeated Ctrl-S, SFN and LFN (alias kept),
  subdirectory, fragmented FAT16 chains, LFN in a FAT16 subdirectory, Save As then Ctrl-S,
  clean Ctrl-S; each: exact content, name/SFN/attributes kept, identity, TMP removed, old
  chain freed, unrelated file unchanged), 3D-REFUSALS (13 kinds, zero writes), 3D-FAULTS
  (15 injected failures across TMP write/L3/init/verify, exchange init, revalidation, W1/W2
  firmware failure and dropped writes, INCOMPLETE, final verification, cleanup init/firmware,
  post-cleanup verification: status, message, latch, dirty/identity, TMP and original state,
  exact write counts, Ctrl-S/Ctrl-W refused afterwards). `fatcheck`: success and cleanup
  images show only the fixture's deliberate duplicate name; W2/INCOMPLETE images show the
  predicted cross-link. All other suites rc 0 with sanitizers (lineedit, open, docid,
  fileio, fsave-unit/img/r1, save-i3, fat-exchange, test, diagnostics, rxfix3).
- MC68010: clean library + application build rc 0, no new warnings; 78480 B (text +10404,
  BSS +3856 vs. Stage 3C: replacement report 964 B, exchange sector buffers 1 KiB); the four
  library functions are linked. No hardware candidate yet.
- Stage 3E review corrections (host `test-save` / `sanitize-save` 74 runs after the change):
  conservative failure texts above (no claim that the original is intact after a TMP write
  failure, no deletion advice, no recoverability promise, OK_CLEANUP text as requested); new
  host case: FAT16 fixed root full refused with zero writes.

**Stage 3E (EMULATOR INTEGRATION): validated.**
- Candidate **`KILOS3.BIN`**: 78488 B, CRC-32 `0x2730017B`, SHA-256
  `b23732f010087a093f58520f3d7269e023e70585e10eba5b1909a70614f7e5f0`; clean isolated
  build (libraries rebuilt from the Stage 3B–3D sources, application clean), 0 warnings.
  Sources: HEAD `bb35680` + the uncommitted Stage 3B–3E working-tree changes.
- Emulator (kemu scratch lab, clean disposable images built from manifests, class-C copies):
  - `s3_replace` on `kilo_s3` — CLEAN PASS: help rows for Ctrl-S/Ctrl-W, F1/Esc; shorter
    replacement with keys (incl. Ctrl-W) typed during the save discarded; editing resumes;
    repeated Ctrl-S; longer replacement (4492 B, 2 clusters); empty replacement; empty
    original; long name in a subdirectory (SFN alias `ALONGF~1` kept); CRLF kept; mixed EOL
    (cancel keeps the document dirty, then LF with confirmation); repeated Ctrl-S and clean
    Ctrl-S (`NO CHANGES TO SAVE`); refusals `KILOSAVE.TMP EXISTS` (Ctrl-W still offered) and
    reserved name; unnamed Save As then Ctrl-S; Ctrl-W refuses the existing file; every
    file reopened with the expected raw CRC.
  - `s3_full` on `kilo_s3full` (1 free cluster) — CLEAN PASS: `NOT ENOUGH FREE SPACE;
    NOTHING WRITTEN`, document dirty, Ctrl-W available; image SHA-256 identical before and
    after the session.
  - Image check of the `s3_replace` session: 13 files byte-exact, no `KILOSAVE.TMP` left in
    the edited folders, the pre-existing `KILOSAVE.TMP` files unchanged, `fatcheck` 0 errors,
    `fsck.fat -n` clean (only the intentionally invalidated FSInfo free count); used
    clusters 44 → 46, exactly the net growth (old chains released).
  - One invalid harness attempt (a Python formatting error in the scenario, image
    unchanged) is not counted.
- Host-validated only (no safe emulator mechanism): original changed or missing between Open
  and Ctrl-S, read-only/hidden original, and all fault injection (the emulator fault
  mailbox exists only in the special I5 fault build).
- Emulator save times (emulated time, not MC68010 hardware performance): about 17–18 s for
  small files, 20 s for 4.5 KiB, 25 s for the long name in a subdirectory; refusals 0.2–2.3
  s; a plain Save As 5 s.

**Stage 3F (hardware smoke test, owner-reported, 2026-12-17):** exact `KILOS3.BIN` on the
rosco_m68k, MC68010 10 MHz, 5 MiB RAM, Tera Term COM6 38400 8N1 — H1 identity, H2 shorter
replacement, H3 repeated and clean-document Save, H4 CRLF preserved, H5 long filename, H6
Save As stays new-file-only, H7 reopen with content/CRC check, H8 normal exit, H9 offline
filesystem and content inspection: **9/9 PASS**.

**Physical performance observations (owner, not instrumented):** Ctrl-S replacement of a
small text file took **145 s** (2 min 25 s); other replacements took about as long, with
particularly long delays during the verify phase; Ctrl-O of a small text file took about
**15 s**. (Emulator for comparison: 17–18 s small replacement, 20 s for 4.5 KiB, 25 s long
name in a subdirectory, Save As about 5 s.) No root cause is established.

## Known limitations

- **Saving a file takes several seconds** (owner observation, Stage 1 hardware
  test). Not investigated; deferred to Stage 6. Possible contributors (hypotheses only): SPI
  throughput, FAT allocation, per-sector write/read-back verification, the fresh SD
  initialisation and the final file verification.
- **SD/file I/O performance (resolved for practical use in Stage 6A.5, see below):** with
  end-of-directory termination a small-file Ctrl-S replacement takes ≈ 14 s (was ≈ 149 s),
  Open < 1 s (was 6–19 s), Save As ≈ 4.6 s (was 37 s); LARGE (117 KiB) replacement ≈ 69 s.
  The remaining cost is mainly SD reads at 22.9 ms per sector. Historical text:
  Ctrl-S replacement ≈ 145 s and Open ≈ 15 s for small files on the
  hardware. A Ctrl-S replacement performs four full-content reads, one write and eight SD
  initialisations (corrected from nine by the 6A.0 source audit). To investigate with UPTICKS instrumentation: SD initialisation latency,
  SPI throughput and per-sector overhead, FAT attach and metadata reads, lookups,
  free-cluster search and allocation, the verify phases, raw CRC calculation, repeated
  initialisation/attach, progress display.
- Replacement (strategy E2) is not atomic and not power-loss safe; it assumes the card is
  not removed or exchanged during a Save; there is no automatic recovery or rollback;
  incomplete or uncertain operations block all further writes until restart, and leftovers
  need a PC check.
- Deferred FAT library work: general rename, truncate, `.`/`..` entries in
  `fl_createdirectory`.
- PgUp/PgDn (CSI 5~/6~, 23 rows) are implemented since Stage 4; jumping to the document
  start/end and word navigation are not.
- Large block operations take seconds and block the editor; no undo (hardware, LARGE.TXT
  119 813 B, manual: Copy ≈ 4 s, Cut ≈ 3 s, Paste ≈ 4 s; see Stage 4).
- Ordinary cursor navigation redraws the full frame (possible Stage 6B improvement).
- Find/Replace (Stage 5): ASCII only, no regular expressions or line breaks in the search
  text, at most 64 characters; no undo. Searches and Replace All block the editor for
  seconds on 128 KiB documents; a confirmed Replace All cannot be interrupted. **Dense
  count RX interval (accepted for 1.0, owner 2026-12-22):** while counting very many short
  matches the operation services RX only every ≈ 2.2–2.4 ms (emulator; hardware estimate
  ≈ 2.4 ms), above the ≈ 0.8–1 ms the DUART buffers at 38 400 baud, so keys typed at full
  speed during such a count can be lost (they are discarded anyway; at worst a split
  escape sequence cancels the count harmlessly). Not observed in Stage 5E. Not a
  full-line-rate DUART qualification. Improvement deferred to Stage 6B.
- B-R1 (accepted deviation): input already queued when a search or count starts is
  consumed (discarded) by that operation.
- See `AGENTS.md` "Known limitations". Stages 1 and 2 add none; the confirmation prompts
  (`Discard changes?`, quit, mixed line endings) still redraw the full frame (rare).
- `code/software/kilo68k/README.md` does not yet describe Save As or the new prompt keys
  (Stage 7).

## Next — revised roadmap (owner decision, 2026-12-17; status 2026-12-27)

File-I/O performance came before further editing features. Stage identifiers are kept;
execution order:
1. Stage 6A — FILE I/O PERFORMANCE AND FILESYSTEM ARCHITECTURE: **closed** (E0 committed
   as `f3a4a04`; directory-sector cache preserved outside the repository, deferred).
2. Stage 4 — EDIT-BLOCK: **complete** (`e13f088`, below).
3. Stage 5 — EDIT-FIND/REPLACE: **complete** (below).
4. **Stage 6B — FINAL PERFORMANCE AND REGRESSION** (next; not started; scope to be agreed
   by the owner). Candidates (not approved): a lighter dense-count loop for short
   patterns (preferred) or weighted step accounting (fallback); high-count Replace All
   cost; the second walk for cursor positioning after a far match; partial redraw for
   ordinary cursor navigation (see Stage 4); operation-scoped RX handling for the Stage 4
   block operations; `make clean` leaving diagnostic objects; the deferred FAT items
   (directory-sector cache, FAT window).
5. Stage 7 — DOCUMENTATION AND KILO68K 1.0 RELEASE (full README update included).

**Reference baseline for 6A comparisons:** `85191c4` / KILOS3.BIN (identity above), kept
unchanged. Owner hardware observations (not instrumented): small-file Ctrl-S replacement
≈ 145 s, small-file Ctrl-O ≈ 15 s. No root cause established; no numerical target approved.

**Approved architecture direction (owner, 2026-12-18; objectives, not a selected
design).** Stage 6A may go beyond incremental optimisation and, where technically justified
by source analysis and measurements, substantially redesign sdfat and the SD/filesystem
interaction model. Model: the SD card is a normally reliable, continuously attached system
disk (like an MS-DOS hard disk). Objectives to investigate:
- initialise the card once per appropriate storage session; keep the mounted filesystem
  state across file operations where feasible;
- use the available RAM for FAT, directory and possibly data sector caching;
- efficient free-cluster allocation (hints, cached free information, bitmaps or other);
- fewer repeated physical accesses; coalesced metadata updates where appropriate;
- investigate removing redundant read-backs and repeated full-file verification in normal
  operation, while still checking device results, error responses, timeouts and write
  completion; an optional enhanced verification mode for diagnostics;
- accept the ordinary power-loss risk of a non-journaled FAT during an active write;
- keep FAT compatibility with modern hosts; allow later reuse by a command shell and other
  rosco applications.
No cache algorithm, size, bitmap or replacement policy is selected. Verification steps of
the E2 exchange are not simply removed: some carry its correctness, outcome classification
and safe cleanup. If the new operating model needs a different replacement algorithm, that
must be identified and justified explicitly.

**ARCH-PWR-01 — no graceful shutdown (mandatory; Stage 6A, Kilo68k, sdfat, any future
resident filesystem service or shell).** rosco_m68k has no software-controlled power-off;
the power switch is not connected to software, which gets no warning. The user may switch
off at any time without exit, sync or unmount. Therefore:
- persistence of a completed file operation must never depend on application or shell
  termination, periodic background flushing or a shutdown;
- read caching, write-through caching and write-back caching **within** a file operation
  are allowed; before an operation reports success, all required dirty data and metadata
  are flushed to the device and device-level write completion is confirmed; clean sectors
  may stay cached;
- no required dirty sector may wait for a later operation, a periodic flush or a shutdown;
- power loss during an active write is an accepted limitation; an SD write acknowledgement
  is not claimed as absolute durability (the card controller's internal behaviour is outside
  software control);
- a future SYNC/UNMOUNT command may exist but must never be needed to preserve completed
  operations.

**ARCH-MEDIA-01 — fixed storage, no hot swapping (mandatory, alongside ARCH-PWR-01).** The
SD card is a fixed system disk (like an internal MS-DOS hard disk). It is inserted or removed
only with rosco powered off; insertion, removal or replacement while powered on is
unsupported, and the filesystem need not support it. Routine operations need no repeated
media identity checks or SD re-initialisation to detect a card exchange; a mounted
filesystem and its clean cached sectors may stay valid for the storage session.
Communication errors, device failures, timeouts and failed writes must still be detected and
handled; a reset, remount, explicit re-initialisation or storage failure must never reuse
stale cached state. Card detect: the firmware reads no such signal and the r2-family
schematics route only SPI signals (SPICLK, SPICS, SPICS2, SPIMISO, SPIMOSI) to the SD/SPI
header — no software-accessible card detect (strong source evidence; the owner's exact board
and adapter wiring unconfirmed). The model does not depend on it. Note for Stage 7: upstream
`SDCardGuide.md` says cards may be swapped while powered; Kilo68k documentation must say
otherwise.

**Stage 6A methodology (owner-accepted 2026-12-18; acceptance criteria agreed after the
hardware baseline):**
- 6A.0 architecture and source audit (SD/SPI, sdfat, Kilo68k: current architecture,
  existing caches, initialisation lifecycle, allocation, verification, dependencies).
- 6A.1 instrumentation **and physical hardware baseline**: an instrumented build of the
  reference implementation without intentional file-I/O behaviour changes (100 Hz tick at
  phase boundaries, operation counters, aggregated output, no serial traffic inside timed
  loops); owner-operated hardware measurements of SD init, attach, raw sector read/write,
  write-completion waits, FAT/directory accesses, allocation, data transfer, read-back, full
  verify, exchange and cleanup, total Ctrl-O/Ctrl-W/Ctrl-S. The emulator serves functional
  checks and deterministic operation counts only; its elapsed time is not hardware
  performance. Selected before any cache architecture.
- 6A.2 cache architecture design (organisation, replacement, RAM, FAT16/FAT32, allocation,
  dirty management, write ordering, flush boundaries, errors and invalidation, init/mount
  lifecycle, ARCH-PWR-01, firmware and library consumer compatibility; incremental
  refactoring vs. redesign).
- 6A.3 isolated experimental prototype (host tests, emulator; correctness, consistency,
  sector-operation reduction).
- 6A.4 comparative owner-operated hardware benchmark, reference vs. experimental,
  equivalent workloads.
- 6A.5 production integration, regression, emulator, targeted hardware confirmation.

**Stage 6A.0 (architecture and source audit): complete, 2026-12-18** — static, read-only;
report `KILO68K_STAGE6A0_AUDIT.md` in the session scratchpad (`stage6a0/`). Main confirmed
findings (source, not measurements): a Ctrl-S replacement does 8 SD initialisations and 8
attaches (Save As 3); every directory lookup scans the whole directory (two passes when the
name exists) and directory sectors are not cached, so a replacement reads about 45 × D
directory sectors (D = sectors of the directory, e.g. 64 for one 32 KiB FAT32 cluster) and an
Open about 4 × D; every attach resets the allocation hint, so free-cluster searches start at
cluster 2 (twice per replacement); FAT write-back writes whole 8-sector windows to every FAT
copy; every written sector is read back and a replacement reads the content four times; the
firmware write ignores the SD data-response token (busy end only), so the read-back is
currently the only detection of a rejected write; SPI is bit-banged (estimated 20–30 ms per
sector, not measured). E2 itself needs no change; its cost lies in the surrounding probes,
mounts, lookups and verifications. Hypotheses to measure in 6A.1: directory passes dominate
on large-cluster cards; FAT scans dominate on full cards; per-sector and SD-init costs.

**6A.0 review conclusions (owner, accepted 2026-12-18):** keep the directory ambiguity and
structural checks; reduce their physical I/O cost instead of removing them. Evaluate
directory caching and lifecycle changes separately. Per-sector FAT dirty tracking is a
candidate if the write-ordering rules are kept. E2 stays the baseline. X6 is split: X6A
corrected SD driver with the existing verification; X6B revised verification policy only
after X6A is validated. An application-level SD driver over the firmware SPI interface is a
preferred candidate (not approved); do not modify the global EFP vectors without a compelling
reason and safe lifecycle management. Cache invalidation or re-initialisation after an I/O
failure must never clear the write latch of an uncertain or incomplete write. A matching
read-back does not replace the data-response token check (a rejected write over identical old
content compares equal). Assess instrumentation overhead on the MC68010. Do not move FAT
scans from Save into startup without evaluating startup latency. Not decided: dropping the
R1 CRC re-read, cache size, allocation bitmap, final verification policy.

**Stage 6A.1** is split into 6A.1-A hardware and media characterization, 6A.1-B
instrumentation and reference equivalence, 6A.1-C physical hardware baseline.

**Stage 6A.1-A (complete, 2026-12-18; report `KILO68K_STAGE6A1A_REPORT.md` in the session
scratchpad `stage6a1a/`):**
- Hardware (owner): MC68010 10 MHz, 5 MiB, board 2.42, firmware 2.43, SanDisk Ultra 32 GB.
- Card (read-only: udisks `ro` mount and owner-captured MBR/boot sectors): 62 333 952 ×
  512 B; MBR, one partition 0x0C at LBA 8192 (62 325 760 sectors); FAT32, 32 KiB clusters
  (64 sectors), 1170 reserved sectors, 2 mirrored FATs of 7607 sectors, 973 584 clusters,
  root cluster 2, FSInfo at sector 1 (recorded hints: free 973 423, next free 479 449; not
  verified); about 159–161 clusters (≈ 5 MiB) in use. Root and every existing subdirectory
  occupy one cluster, so **D = 64 sectors per directory pass**.
- Estimates (not measurements): Ctrl-O ≈ 256 / 512 / 768 directory sector reads for a file
  in the root / one / two levels down; Ctrl-S replacement ≈ 2 900 / 6 200 / 9 500. FAT
  prefix scans are negligible on this nearly empty card; a full FAT scan would read 7607
  sectors (minutes), so startup-time scans are not acceptable here.
- Physical ROM (`rosco_m68k_physical_fw243.bin`, disassembled locally): SD write = CMD24,
  token, 512 B, then up to 2500 byte reads until 0xFF; **the data-response token is not
  checked**; read = CMD17 with a 200-byte start-token wait, CRC ignored; init constants equal
  the repository source; TRAP #13 exposes raw SPI (FC 6–14); EFP vectors at 0x44C–0x48C. The
  ROM is not a byte-identical build of the repository source (LED handling differs), but the
  inspected SD logic is the same.
- Card detect: none accessible to software (6A.0).
- Benchmark workload prepared, not created on the card: `/B6ROOT.TXT` 1 024 B,
  `/BENCH6A/SMALL.TXT` 1 024 B, `/BENCH6A/MED.TXT` 40 960 B, `/BENCH6A/LARGE.TXT` 119 808 B,
  `/BENCH6A/SUB/SMALLSUB.TXT` 1 024 B, Save As target `/BENCH6A/NEW1.TXT`; deterministic
  64-byte LF lines (generator and identities in the report).

**Stage 6A.1-B (instrumentation and reference equivalence): complete, 2026-12-18** (report
`KILO68K_STAGE6A1B_REPORT.md` in the session scratchpad `stage6a1b/`; changes uncommitted).
- `-DKILO_PERF` diagnostic configuration: new `kilo68k/perf.c/.h`,
  `libs/src/sdfat/include/fat_perf.h`; hooks in `fileio.c`, `fsave.c`, `open.c`, `save.c`,
  `main.c`, `terminal.c`, `Makefile`, `fat_filelib.c`, `fat_access.c`, `fat_table.c`. Without
  the flag the build is byte-identical to KILOS3.BIN.
- Counters: physical firmware calls (init, CSD, read, write: attempts, failures, ticks),
  physical read purpose (library, probe, L3, benchmark), logical library requests by purpose
  (attach, reserved, FAT, directory, file data), lookups/passes/parent resolutions, FAT
  window hits/loads/write-backs, allocation and chain activity, attach/exchange/remove,
  byte volumes. Exclusive phases (Open O.*, Save As S.*, replacement R0–R6 with R2.*) add up
  to the total; every report shows a reconciliation line. A report screen follows every file
  operation (Esc); Ctrl-B read-only microbenchmarks; Ctrl-L last report.
- Equivalence (host, `test-save` 74 runs with a full SD-call trace incl. data hashes):
  HEAD = modified sources without the flag = instrumented build, identical traces. All
  relevant host suites and sanitizers rc 0 (incl. new `test-save-perf`/`sanitize-save-perf`).
- Emulator (FAT32, 64 sectors per cluster, D = 64; not hardware time): CLEAN PASS; Open
  directory reads 256/512/768 (root/one/two levels), replacement 2693 (root) and 5894 (one
  level) — the 6A.0/6A.1-A estimates confirmed; overhead vs KILOS3 within ±1 % (method
  limit), per counter increment 2.7 µs emulated.
- Diagnostic image **K6A1B.BIN**: 93 128 B, CRC-32 `0x80099CBC`, SHA-256
  `adb33d5d1edd26ca995346c4f2586a34ea0b3e52a3f89a87439919c9205a46fe` (scratch). Stage 6A.1-C
  procedure and card package prepared (Save As before the SMALL replacement); not started.

**Stage 6A.1-C (physical hardware baseline): complete, 2026-12-18** (owner-operated, K6A1B;
report `KILO68K_STAGE6A1C_REPORT.md` and the original serial log in the session scratchpad
`stage6a1c/`). One full pass H1–H5: 15 operation reports + microbenchmarks, all status 0,
every reconciliation check OK, no failure; post-test card check (read-only) OK, no
`KILOSAVE.TMP`.
- Measured on the MC68010: one sector read 22.9 ms (≈ 22 KB/s, repeated = sequential),
  write call incl. busy 28.3 ms (busy not separable), SD init 15.5 ms, CRC-32 10.8 µs/byte,
  512-byte compare 2.37 ms; instrumentation ≈ 0.1–0.2 %.
- Totals: Open small file root / one / two levels 6.3–6.6 / 12.6 / 18.6 s, Open 117 KiB
  24.5 s; Save As 37.0 s; replacement root 71.4 s, one level **149.1 s** (matches the earlier
  ≈ 145 s observation), 117 KiB one level 202.8 s; clean Ctrl-S 0 s.
- Dominant cost: directory sector reads (5 896 per one-level replacement; ≈ 90 % of its time
  derived from counts × the measured read cost; 88–95 % of small-file Opens). SD init,
  attach, probes, FAT scans and writes are minor on this card (lifecycle change alone ≈ 1 %).
  For large files the full-content verifications and CRC/compare CPU work come next.
- Preliminary 6A.2 direction (not decided): directory sector caching first (checks kept,
  write-through, invalidation on errors), lifecycle change as its prerequisite, then
  verification/driver (X6A, X6B) and CPU work for large files; FAT per-sector write-back and
  allocation structures low priority on this card.
- Qualification limits: one board, one card, one pass; directory time is a derived estimate
  (counts × mean read cost), not a separate measurement; SD busy time is not separable;
  the instrumentation overhead (≈ 0.1–0.2 %) is an estimate, not a proven error bound; the
  post-test check covered the benchmark files only (no complete filesystem check).

**Stage 6A.1 closure (accepted by the owner, 2026-12-18).** The instrumentation is kept as a
reusable development capability (`-DKILO_PERF`, diagnostic build only; Ctrl-B/Ctrl-L exist
only there — Ctrl-B is reserved for a possible Stage 4 block command in the production
editor). **Since Stage 4 the microbenchmark key is Ctrl-Y** (Ctrl-B starts a selection);
Ctrl-L is unchanged. Evidence package `KILO68K_STAGE6A0_6A1_EVIDENCE_2026-12-18` prepared in scratch
(838 files, 9.6 MB, without the reproducible 2 GiB emulator images).

**Stage 6A.2 — proposed discussion order (not an approved design):** 1. directory-sector
caching; 2. storage lifecycle and cache lifetime (operation-scoped and session-scoped
caches are separate alternatives; a persistent mount is not the only way to keep cache
contents across the existing attach phases); 3. fewer redundant path resolutions;
4. corrected SD driver (X6A); 5. verification-policy revision (X6B); 6. CRC and memory
operation efficiency; 7. FAT dirty-sector tracking; 8. allocation improvements for fuller
volumes. No cache capacity, replacement policy, ownership model or verification change is
approved. ARCH-PWR-01 and ARCH-MEDIA-01 remain mandatory.

**Stage 6A.1 integration and cleanup (2026-12-18):** commit `6ddb1ba` "feat(kilo68k): add
optional file I/O performance instrumentation" (parent `85191c4`, 18 files) pushed to the
fork; remote `feature/kilo-editor` = `6ddb1ba` (verified with ls-remote). Permanent evidence
`kilo68k_diag/KILO68K_STAGE6A0_6A1_EVIDENCE_2026-12-18/` (839 files, manifest SHA-256
`71b301be…83e2`, verified). Scratch cleanup D1–D5 done (≈ 27.8 GiB reclaimed: the four 2 GiB
benchmark images, the eight session work-image copies, redundant build/host trees and host
test outputs); retained: instrumented build tree with libraries, host source tree, reports,
logs, traces, session evidence without images, lab manifests/inputs/scenarios, KILOS3/K6A1B
binaries. Next: Stage 6A.2 discussion (not started).

Deferred independently: general FAT rename and truncate, `.`/`..` in
`fl_createdirectory`; a future command shell is a separate later project.

**Stage 6A.2–6A.4-A (2026-12-19): experimental directory-sector cache — outside the
repository.**
- **Design (6A.2-A…E, consolidated in 6A.2-E):**
  - L1 attach-scoped, clean-only, static `fat_dcache` in sdfat (fully associative, hash index,
    fill-until-full, absolute-LBA keys);
  - write-range invalidation before every write, and `currentsector` reuse dropped after it;
  - `DIR_FRESH` load + revalidation for the M1/M2/M4 mutations and E2 W1/W2;
  - C-4 published start/size snapshot (E-1: refused after an uncertain publication);
  - disarm on loss of trust (also from Kilo68k via `fl_dcache_disarm`); V0 bypass in
    `verify()`;
  - capacity-0 default = unchanged reference;
  - capacity/application link guard;
  - L2/L3/L4 deferred.
- **Implementation and validation (6A.3, 6A.3-R1):** isolated scratch candidate.
  - C0 is byte-identical to KILOS3/K6A1B.
  - Host suites and sanitizers pass; ordered write traces are identical to the reference.
  - Emulator: 11 CLEAN PASS sessions. SMALL replacement uses 2 632 directory reads (V0-128) and
    1 032 (V1-128), against 5 896.
  - Stack painting is compiled out (`KILO_STACK_PAINT`, off) because its physical safety was
    not established.
- **Hardware candidates:** C0 = K6A1B.BIN; V0-128 = K63RV0.BIN (106 308 B, CRC-32
  `0xB4BAE9D7`); V1-128 = K63RV1.BIN (106 292 B, `0x12DB39FC`, experimental only).
- **Stage 6A.4-A:** offline runbook and helpers. Progressive workload on the operational card,
  no restoration, only two new binaries copied.
- **Evidence:** `kilo68k_diag/KILO68K_STAGE6A2_6A4A_EVIDENCE_2026-12-19/`; resume
  `KILO68K_POST_STAGE6A4A_RESUME_2026-12-20.md`.
- **Next:** 6A.4-B physical benchmark and analysis → 6A.5 production integration → Stage 4 → 5
  → 6B → 7.

**Stage 6A.4-B – 6A.5-C (2026-12-20): physical cache benchmark, end-of-directory
termination (E0), integration.**
- **6A.4-B/C (hardware, owner-operated):** on the operational card, progressive workload,
  S3 verified read-only.
  - SMALL replacement: C0 149.14 s; cache V0-128 75.73 s; cache V1-128 39.70 s.
  - The 6A.2-D model was accurate within 1 %.
  - The analysis showed that full 64-sector directory-cluster scans dominated.
- **6A.4-D (design review, host, emulator):** the "every physical slot" scan was inherited
  from upstream fat_io_lib. The L1 rule only requires complete coverage of the live entries
  (no early return at the first match).
- **E0 semantics (owner-accepted):**
  - a scan ends at the first entry with `DIR_Name[0] == 0x00`; 0xE5 continues as before;
  - entries after the marker are not in use (invisible to lookup, collision checks, SFN tails
    and listing);
  - a placement that reaches the marker must find blank slots and a blank successor
    (or the directory end), otherwise `FL_ERR_CHAIN` before any write; no write moves the
    marker over a non-blank slot.
- **Defensive limits:**
  - malformed data beyond the marker is ignored, not detected, unless a placement would
    consume it;
  - chain defects beyond the marker cluster are no longer reached by lookups.

  Write order and data, E2, the latch, L3 and verification are unchanged; the host write
  traces are identical.
- **6A.5-B hardware acceptance:**
  - card S3 → S4; the session copied only `K64DE0.BIN` / `K64E0P.BIN`;
  - instrumented K64DE0 (93 488 B, CRC-32 `0x3D437979`) against C0:

    | Operation | C0 | E0 |
    |---|---:|---:|
    | Open | 6.7–18.6 s | 0.65–0.99 s |
    | Save As | 37.01 s | 4.56 s |
    | SMALL replacement ×3 | 149.14 s | 14.08 s (14.08–14.09) |
    | LARGE replacement | 202.86 s | 69.22 s |

  - per SMALL replacement 477 reads instead of 6 119, of which directory reads 5 896 → 350;
    FAT reads fall 128 → 32 as a secondary benefit (scans no longer walk to the end of the
    directory chain);
  - production K64E0P (78 844 B, CRC-32 `0x9A16FE8C`, SHA-256
    `aab1fb1c4118ac58144544c4dfd3f1fe6327c0e3d1ed8de0a514cffed23fb7ee`) passed Open,
    verified replacement, reopen and normal exit.
- **S4 read-only verification:**
  - `CHECK OK`: SMALL 1 036 B `2B92E387`, LARGE 119 813 B `D14E2C71`, NEW9 1 032 B
    `F4071B4F`;
  - no `KILOSAVE.TMP`; 150 unrelated files unchanged.
- **Accepted omission:** in the instrumented session, steps 14–17 (clean Ctrl-S, reopen of
  NEW9/SMALL/LARGE) were skipped. The production session covered reopen; S4 established the
  file contents. Clean Ctrl-S was validated in the emulator but not exercised on hardware with
  E0. It can be included opportunistically in a future hardware test; not a blocker.
  **Closed in Stage 4E:** reopen followed by a clean Ctrl-S reported `NO CHANGES TO SAVE` on
  the hardware (owner-reported, KILOS4C.BIN).
- **6A.5-C integration:**
  - library-only change, `FATFS_DIR_EOD` (default 0 for all sdfat clients);
  - the Kilo68k production build uses `-DFATFS_DIR_EOD=1` for libs and kilo68k;
  - the link guard `--require-defined=fatfs_cfg_dir_eod` (marker object `fat_config.c`)
    refuses a library built without it; `KILO_DIR_EOD=0` builds the reference;
  - host tests compile sdfat with EOD by default (`DIR_EOD=0` for the reference), new target
    `test-dir-eod` / `sanitize-dir-eod`.
- **Isolated build identities:**
  - production = K64E0P (byte-identical);
  - `-DKILO_PERF` = K64DE0;
  - EOD off = KILOS3;
  - `sdfat_menu` unchanged apart from its embedded build time.
- **Preserved, deferred:** directory-sector cache V0-128, V1-128 (experimental) and EV0
  (termination + V0, emulator-validated; useful for large directories, e.g. a future shell).
  FAT-window optimization is also deferred.
- **Evidence (scratch, private, not in the repository):** `stage6a4b/` (6A.4-B/C), `stage6a4d/`
  (EOD candidate, emulator `kilo_6a4d`), `stage6a5a/` (candidates, runbook, hardware
  acceptance).

**Stage 6A closure:** E0 committed as `f3a4a04` "feat(sdfat): add FAT end-of-directory
termination for Kilo68k" and pushed; production image K64E0P.BIN. Stage 6A is closed.

## Stage 4 — EDIT-BLOCK (complete, hardware validated, 2026-12-21/22)

**Scope (owner decisions D1–D13 with amendments):**
- Keys: Ctrl-B begins a selection (ignored while one is active), Ctrl-A Select All (anchor
  0, cursor at the end), Ctrl-C Copy, Ctrl-X Cut, Ctrl-V Paste, Esc cancels, Delete /
  Backspace delete the selection, PgUp/PgDn (CSI 5~/6~) move 23 rows. Word navigation is
  deferred. The `KILO_PERF` microbenchmark moved from Ctrl-B to Ctrl-Y.
- Selection: anchor + cursor, forwards and backwards, across lines; the text never changes
  while a selection is active. Typing and Enter cancel the selection and insert (no implicit
  replace). Copy ends the selection (cursor and dirty flag unchanged). An empty selection:
  Copy/Cut report `NOTHING SELECTED` and keep selection and clipboard; Delete/Backspace only
  cancel. Kept across Help, Save, Save As, cancelled and failed Open; a successful Open
  clears it.
- Clipboard: static 128 KiB RAM buffer, survives Open, lost at exit. Paste is all or
  nothing (`PASTE REFUSED: DOCUMENT FULL`, state unchanged). Messages `COPIED/CUT/PASTED n
  B`, `CLIPBOARD EMPTY`; status `| SEL n B`.
- Lone Esc: detected by the parser timeout (≈ 0.1 s) in the main loop only
  (`terminal_read_input_esc`); prompts, help and HOLD unchanged; Esc without a selection
  does nothing.
- Rendering: reverse video (SGR 7/0, reset within the row); a selected line break is a
  reverse space; `EDITOR_FRAME_BOUND` 2285 → 2492. Partial redraw during a selection only:
  rows whose rendered bytes changed are resent; full frames after content changes, view
  changes and modal output (`editor_render_invalidate`). Normal-mode rendering unchanged.
- Core: O(1) cursor/line bookkeeping, range delete moves the gap to the nearer end, insert
  validates every byte before commit, RX serviced at least every 16 bytes.
- Help: 25 rows with a BLOCK section.
- Files: new `block.c/.h`, `clip.c/.h`, `tests/test_block.c`, `tests/test_block_keys.c`,
  `tests/test_block_ui.c`; changed `editor.c/.h`, `terminal.c/.h`, `main.c`, `help.c`,
  `perf.c` (comment), `tests/Makefile`, `tests/test_open.c` (0x16 is now `KEY_PASTE`).
  sdfat, file I/O, E0, E2, the verification policy and the write latch are unchanged.

**Host (4B/4C):** `test-block` / `sanitize-block` 234 325 model checks including byte-exact
131 072-byte Copy/Cut/Paste, 7/7 deliberate defects caught; `test-block-keys` (production,
`KILO_PERF`, `KILO_RX_DIAGNOSTICS`) and `test-block-ui` (15 000 full/partial equivalence
checks against an attribute VT model, 7/7 rendering mutants caught); all 30 suites rc 0
with sanitizers, including save/open with the real library, `fsave-*`, `fat-exchange`,
`dir-eod`, `rxfix3`.

**Candidate KILOS4C.BIN:** 84 072 B, CRC-32 `0x948060E7`, SHA-256
`1dd98cc60b7035bf7c18a401b410ad77a8b3c4d2d6eb74b7a780edefc0d342bc`; isolated build from
`f3a4a04` + the Stage 4 files, libraries and application with `EXTRA_CFLAGS="-g -O2
-DFATFS_DIR_EOD=1"` (control: unmodified `f3a4a04` built the same way equals K64E0P).
text 84 037 B, bss 485 064 B (clipboard 131 072, stored rows 2 600), `_end` 0x8CF30
(baseline 0x6AF2C); about 426 KiB remain below the stack floor 0xF7800.

**Emulator (4D, `kilo_s4`):** session `20261221-175710-0f18` CLEAN PASS, 73 screen checks
(selection, navigation, editing, clipboard, D6, 131 072-byte capacity with refusal and
byte-exact Paste, Save/reopen/clean Ctrl-S on `ARRANGE.TXT`); image: fatcheck 0 errors,
`fsck.fat -n` rc 0, no `KILOSAVE.TMP`. The earlier session `20261221-174850-db04` failed on
a harness timing error (a RAM read during the silent 128 KiB Copy), not a product defect.
Emulated times (not hardware): 128 KiB Copy ≈ 3.9 s, Cut ≈ 3.4 s, Paste ≈ 5.4 s. Serial
output during a selection step ≈ 79–176 B instead of a full frame (≈ 1.2–2.2 KB).

**Hardware (4E, owner-reported, 2026-12-22):** exact KILOS4C.BIN on the rosco_m68k
(MC68010 10 MHz, 5 MiB), Tera Term COM6 38400 8N1, operational card. Runbook groups 1–8 —
start and Open, Tera Term key delivery and selection display (Ctrl-A/B/C/X/V, Esc,
PgUp/PgDn), autorepeat and responsiveness, Copy/Cut/Paste/Delete, Save + reopen + clean
Ctrl-S (`NO CHANGES TO SAVE`) + clipboard across Open, 128 KiB block operations on
`/BENCH6A/LARGE.TXT` in RAM only (not saved), Help with a selection, exit: **all 8 PASS,
no problems reported.** The clean Ctrl-S outstanding from Stage 6A.5 is physically
validated. Owner observations (manual, approximate, not instrumented):
- interactive block selection feels noticeably more responsive than ordinary cursor
  navigation;
- on `LARGE.TXT` (119 813 B, not the 131 072-byte emulator capacity workload): Copy ≈ 4 s,
  Cut ≈ 3 s, Paste ≈ 4 s.

No offline filesystem check of the card was performed after the test. Evidence:
`kilo68k_diag/KILO68K_STAGE4_EDIT_BLOCK_EVIDENCE_2026-12-21/` (private) and the supplement
`kilo68k_diag/KILO68K_STAGE4E_HARDWARE_ACCEPTANCE_2026-12-22.md`.

**Stage 6B candidate (not approved):** ordinary cursor navigation always sends the full
frame; selection movement uses partial redraw and was observed to be noticeably more
responsive. Extending row-level partial redraw (or scrolling) to normal-mode navigation is
a possible Stage 6B improvement, to be decided from measurements.

## Stage 5 — EDIT-FIND/REPLACE (complete, hardware validated, 2026-12-22/27)

**Scope (5A design and R1 addendum, owner decisions D1–D12, E1–E8):**
- Keys: Ctrl-F Find, Ctrl-N or F3 (SS3 `R`, CSI `13~`) Next, Ctrl-P Previous, Ctrl-E
  Replace; Tab in the Find/Replace prompt toggles case sensitivity (labels `Find: ` /
  `Find [Case]: `, `Replace: `, `Block replace: `, `With: `). Texts up to 64 characters,
  printable ASCII, line-editor keys (Stage 1) with horizontal scrolling.
- Search: KMP with a fast path for the first byte, optional ASCII case folding, forwards
  and backwards over the whole document with wraparound (`FOUND (WRAPPED)`), overlapping
  occurrences for Next/Previous; `NOT FOUND`, `SEARCH CANCELLED` and every other no-edit
  path restore cursor, view and selection exactly (`editor_mark_save`/`restore`).
- Match highlight: separate state (`match_active/off/len`), reverse video, status `| MATCH`;
  never shown together with a selection; cleared by any key other than Next, Previous and
  Help.
- Replace: from the cursor to the end of the document, or within the selected block;
  dialog `Replace? (y)es (n)o (a)ll  Esc=stop`. Replace All = count, capacity preflight
  (`find_fits`, `REPLACE REFUSED: DOCUMENT FULL (NEEDS n B)`), fresh confirmation
  `Replace k occurrences? (y/n)` / `Replace k of n matches? (y/n)`, then the
  non-overlapping mutation (leftmost first). Matches whose bytes already equal the
  replacement are skipped and reported as `UNCHANGED`; `NO CHANGE NEEDED` when none would
  change.
- Operation-scoped input mode (`terminal_op_begin/_service/_cancelled/_end`): searches and
  counts pump the DUART into a scanner only (the software FIFO never grows, input is
  discarded); a lone Esc (> 100 ms) cancels; the mutation runs in discard mode and is
  followed by an input boundary, so typed-ahead keys never answer a question.
  `FIND_SERVICE_STEPS` 16. Accepted deviation B-R1: input already queued when an
  operation starts is consumed by it.
- 5D-R1 correction: one accounted step per counted match in `find_count`; the work between
  RX services is bounded by 3 × 16 units (host work counter).
- Help: FIND AND REPLACE section.
- Files: new `find.c/.h`, `findcmd.c/.h`, `kclock.c`, `tests/hostclock.c`,
  `tests/test_find.c`, `tests/test_find_rx.c`, `tests/test_find_ui.c`; changed
  `editor.c/.h` (match highlight, `editor_goto_offset`, `editor_splice`, marks), `terminal.c/.h`
  (operation mode, keys), `main.c`, `prompt.c/.h` (`prompt_text`, `prompt_choice`,
  `prompt_confirm_fresh`), `lineedit.c/.h` (`lineedit_set_width`), `help.c`, `perf.c` (P5),
  `tests/Makefile`, `tests/test.c`, `tests/test_open.c`, `tests/test_block_keys.c`,
  `tests/test_lineedit.c`. sdfat, file I/O, E0, E2, read-back verification and the write
  latch are unchanged.

**Host:** 41/41 host targets rc 0 with sanitizers; `test_find` 284 869 checks including
the dense suite (maximum work between services ≤ 33 units, bound 48). Mutation testing:
5B 23/24, 5C 11/12 caught; the original (pre-R1) count loop fails both new dense tests.

**Candidates** (isolated builds: `git archive e13f088` + the 25 Stage 5 files; libraries
`clobber`, `all`, `install` and application with `EXTRA_CFLAGS="-g -O2 -DFATFS_DIR_EOD=1"`,
the instrumented build with `-DKILO_PERF` added; control: unmodified `e13f088` built the
same way equals KILOS4C.BIN):

| Image | Size | CRC-32 | SHA-256 |
|---|---:|---|---|
| **K5DR1.BIN** (production) | 95 592 | `0x760AB320` | `a1e9f82fac4c2e2ac6fab35485a7612e507d90d04a60883edb5403a2d5f33010` |
| **K5R1PERF.BIN** (`KILO_PERF`) | 111 256 | `0x9365A3DF` | `53177fb755f9bf777c9c07a66d77c6d11862e282fd1e81473c7f713eb2ae536a` |

K5DR1: text 95 565 B, bss 486 308 B, `_end` 0x9010C; 423 668 B remain below the stack floor
0xF7800. KILOS5C/K5CPERF (5C, with the dense-count defect) are historical only.

**Emulator (5D, 5D-R1):** functional with file I/O (Save, reopen, clean Ctrl-S; fatcheck 0
errors, `fsck.fat -n` rc 0, no `KILOSAVE.TMP`), stress, dense count, old/new comparison and
performance sessions CLEAN PASS; the 5D run found the dense-count defect (no RX service and
no cancellation while counting dense single-byte matches), fixed in 5D-R1. The Stage 5E
runbook was dry-run in the emulator (`20261222-194515-c04a`, CLEAN PASS, 42 checks).
Invalid sessions were harness errors only (recorded in the evidence).

**Hardware (5E, owner-reported, 2026-12-27):** exact K5DR1.BIN and K5R1PERF.BIN on the
rosco_m68k (MC68010 10 MHz, 5 MiB), Tera Term COM6 38400 8N1 80×25, operational card.
**All functional steps PASS, no blocking defect:** Find forwards/backwards, F3, wraparound,
case sensitivity, block-restricted Replace with selection restoration, interactive Replace
and Replace All, rejection of a premature Replace All confirmation, Save
(`SAVED AND VERIFIED 120 B LF CRC=F2113A46`, expected `F2113A46`), verified reopen and clean
Ctrl-S, Esc cancellation including the dense count, held Down autorepeat without unexpected
cancellation or inserted text, normal editing after every operation. No unexpected
dense-count cancellation was observed. Physical evidence (prefix ticks are 10 ms):

| Measurement (K5R1PERF) | Hardware | Emulator |
|---|---|---|
| P5, 2 000 calls: op-mode pump / full service | 33 / 70 t and 33 / 71 t (165 / 350–355 µs per call, ≈ 2.14×) | 32–33 / 67–68 t (165 / 340 µs) |
| S5BIG unsuccessful search `ZZQ` | `[T260 G0 S132153 V8260 E8260]` (2.60 s) | T258–259, same S/V/E |
| S5DENSE Replace All count, declined | `[T0 G214 C1960 M0 S131072 V16385 E16385]` (count 19.60 s) | count ≈ 18.4–18.7 s (production) |
| Replace All 1 163 × `the`→`THE` (S5BIG, K5DR1) | ≈ 5–8 s, manual, approximate | mutation 9.2–9.6 s |
| Open S5BIG / S5DENSE (perf report) | 14.17 s / 13.86 s, 287 / 276 SD reads, 0 failures, 0 writes, all CHECK OK | — |

Counter meanings (`findcmd.c`): T search, G cursor positioning to the match, C count,
M mutation (ticks); S accounted search steps; V operation-mode RX services; E services
that found no input byte. In the dense row V includes the services of the 2.14 s cursor
walk to the first match (emulator: a far-match positioning adds ≈ 8 300); the count's own
services are not shown separately, so the hardware dense-count interval (≈ 2.4 ms) is an
estimate. The perf report banner still reads `K6A1B-PERF r1` (historical label, kept).
Hardware searches and P5 agree with the emulator within ≈ 1–5 %; the manual Replace All
timing is lower than the emulated mutation and is not a precise benchmark. No PC-side card
check was performed after the test. These manual tests are not a full-line-rate DUART
qualification and give no guaranteed worst-case RX bound.

**Accepted limitation (owner, 2026-12-22, confirmed after 5E):** the dense-count RX
interval (see "Known limitations") is accepted for 1.0; option (c) a lighter count loop
(preferred) or (b) weighted accounting are Stage 6B candidates.

Evidence (private): `kilo68k_diag/KILO68K_STAGE5_FIND_REPLACE_EVIDENCE_2026-12-22/` and the
supplement `kilo68k_diag/KILO68K_STAGE5E_HARDWARE_ACCEPTANCE_2026-12-27.md`.
