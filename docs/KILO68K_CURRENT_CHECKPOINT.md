# Kilo68k — current development checkpoint

Living status document, updated in place at milestones (see `AGENTS.md`, "Session start").
Older `docs/KILO_*_CHECKPOINT.md` files and the resume documents in `/home/pavelk/rosco/` are
historical records.

Last update: 2026-12-17, Stage 3 FIO-REPLACE complete (KILOS3.BIN hardware smoke test 9/9 PASS); next Stage 4 EDIT-BLOCK.

## Baseline

- Branch `feature/kilo-editor`: the Stage 3 commit on top of `bb35680` (Stage 2),
  `14f434c` (Stage 1), `fcb150b` (instructions) and `35d7f71` (Save As).
- Current hardware-tested image: **KILOS3.BIN** (Stage 3, below). Earlier: KILOS2R1.BIN
  (Stage 2), KILOS1.BIN (Stage 1), KILOR2.BIN (FIO-SAVE I6 validation).
- Features: editing (128 KiB gap buffer), read-only Open (Ctrl-O), Save As to a new file
  (Ctrl-W; Ctrl-S on an unnamed document), path editing with a cursor (Stage 1), built-in
  help (F1 or Ctrl-G, Esc closes; Stage 2), Ctrl-S verified replacement of the named file
  (Stage 3). Overwrite, rename, delete and truncate are not
  implemented.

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
- **SD/file I/O performance is a significant usability problem (high-priority Stage 6
  task before 1.0):** Ctrl-S replacement ≈ 145 s and Open ≈ 15 s for small files on the
  hardware. A Ctrl-S performs about four full reads, one write and nine SD
  initialisations. To investigate with UPTICKS instrumentation: SD initialisation latency,
  SPI throughput and per-sector overhead, FAT attach and metadata reads, lookups,
  free-cluster search and allocation, the verify phases, raw CRC calculation, repeated
  initialisation/attach, progress display.
- Replacement (strategy E2) is not atomic and not power-loss safe; it assumes the card is
  not removed or exchanged during a Save; there is no automatic recovery or rollback;
  incomplete or uncertain operations block all further writes until restart, and leftovers
  need a PC check.
- Deferred FAT library work: general rename, truncate, `.`/`..` entries in
  `fl_createdirectory`.
- PageUp/PageDown are not implemented (the parser does not map CSI 5~/6~); an optional
  future navigation enhancement, outside the current roadmap stages.
- See `AGENTS.md` "Known limitations". Stages 1 and 2 add none; the confirmation prompts
  (`Discard changes?`, quit, mixed line endings) still redraw the full frame (rare).
- `code/software/kilo68k/README.md` does not yet describe Save As or the new prompt keys
  (Stage 7).

## Next

- **Stage 3F HARDWARE SMOKE TEST** (pending, owner-operated): `KILOS3.BIN`; proposal in the
  Stage 3E scratch report.
- **Stage 4 EDIT-BLOCK** (pending, not started).
- **Stage 6 (high priority, before 1.0): SD/file I/O performance** — see "Known
  limitations"; investigate with UPTICKS instrumentation, keep the safety guarantees.
- Deferred: SD saving performance (Stage 6), README update (Stage 7).
