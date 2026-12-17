# Kilo68k — current development checkpoint

Living status document, updated in place at milestones (see `AGENTS.md`, "Session start").
Older `docs/KILO_*_CHECKPOINT.md` files and the resume documents in `/home/pavelk/rosco/` are
historical records.

Last update: 2026-12-17, Stage 1 UI-LINEEDIT complete (hardware smoke test passed).

## Baseline

- Branch `feature/kilo-editor`: Stage 1 is the commit that adds this file; before it
  `fcb150b` (instructions) and `35d7f71` (Save As).
- Current hardware-tested image: **KILOS1.BIN** (Stage 1, below). Previous: KILOR2.BIN
  (64040 B, CRC-32 `0x2180CF2C`, FIO-SAVE I6 validation).
- Features: editing (128 KiB gap buffer), read-only Open (Ctrl-O), Save As to a new file
  (Ctrl-W; Ctrl-S on an unnamed document). Overwrite, rename, delete and truncate are not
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

## Known limitations

- **Saving a file takes several seconds** (owner observation, Stage 1 hardware
  test). Not investigated; deferred to Stage 6. Possible contributors (hypotheses only): SPI
  throughput, FAT allocation, per-sector write/read-back verification, the fresh SD
  initialisation and the final file verification.
- See `AGENTS.md` "Known limitations". Stage 1 adds none; the confirmation prompts
  (`Discard changes?`, quit, mixed line endings) still redraw the full frame (rare).
- `code/software/kilo68k/README.md` does not yet describe Save As or the new prompt keys
  (Stage 7).

## Next

- **Stage 2 UI-HELP** (pending, not started): built-in shortcut help screen. Ctrl-H (0x08)
  is Backspace in the parser; choose a non-conflicting key.
