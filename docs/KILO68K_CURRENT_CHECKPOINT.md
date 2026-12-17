# Kilo68k — current development checkpoint

Living status document, updated in place at milestones (see `AGENTS.md`, "Session start").
Older `docs/KILO_*_CHECKPOINT.md` files and the resume documents in `/home/pavelk/rosco/` are
historical records.

Last update: 2026-12-17, Stage 2 UI-HELP complete (KILOS2R1.BIN hardware validated).

## Baseline

- Branch `feature/kilo-editor`: Stage 2 commit on top of `14f434c` (Stage 1), `fcb150b`
  (instructions) and `35d7f71` (Save As).
- Current hardware-tested image: **KILOS2R1.BIN** (Stage 2, below). Earlier: KILOS1.BIN
  (Stage 1), KILOR2.BIN (64040 B, CRC-32 `0x2180CF2C`, FIO-SAVE I6 validation).
- Features: editing (128 KiB gap buffer), read-only Open (Ctrl-O), Save As to a new file
  (Ctrl-W; Ctrl-S on an unnamed document), path editing with a cursor (Stage 1), built-in
  help (F1 or Ctrl-G, Esc closes; Stage 2). Overwrite, rename, delete and truncate are not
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

## Known limitations

- **Saving a file takes several seconds** (owner observation, Stage 1 hardware
  test). Not investigated; deferred to Stage 6. Possible contributors (hypotheses only): SPI
  throughput, FAT allocation, per-sector write/read-back verification, the fresh SD
  initialisation and the final file verification.
- PageUp/PageDown are not implemented (the parser does not map CSI 5~/6~); an optional
  future navigation enhancement, outside the current roadmap stages.
- See `AGENTS.md` "Known limitations". Stages 1 and 2 add none; the confirmation prompts
  (`Discard changes?`, quit, mixed line endings) still redraw the full frame (rare).
- `code/software/kilo68k/README.md` does not yet describe Save As or the new prompt keys
  (Stage 7).

## Next

- **Stage 3 FIO-REPLACE** (pending, not started): Ctrl-S saves over an existing file; begins
  with a focused review of the FAT library's remove/rename/truncate capabilities.
- Deferred: SD saving performance (Stage 6), README update (Stage 7).
