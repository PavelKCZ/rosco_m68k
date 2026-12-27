# Kilo68k — 128 KiB gap-buffer editor with read-only SD file Open (hardware-validated)

**Current status (2026-12-27):** Stage 4 EDIT-BLOCK added block selection and an internal
clipboard, Stage 5 EDIT-FIND/REPLACE added text search and replace (both below, both
hardware-validated); the authoritative status is `docs/KILO68K_CURRENT_CHECKPOINT.md`. This
README is reviewed in full in Stage 7; parts of it still describe earlier stages.

**Status as of 2026-12-01: M2.3 FINAL + read-only file Open (FIO0–FIO-O4).**
- The M2.3 editor is validated on a real rosco_m68k with an MC68010 CPU
  (reference image KM23R3, see below).
- The read-only SD/FAT Open command (Ctrl-O) is hardware-validated with the image
  `KMOPR1.BIN` (see "Read-only file Open").

Technical checkpoints:
- [docs/KILO_M23_FINAL_CHECKPOINT.md](../../../docs/KILO_M23_FINAL_CHECKPOINT.md)
  (editor);
- [docs/KILO_FIO_OPEN_CHECKPOINT.md](../../../docs/KILO_FIO_OPEN_CHECKPOINT.md)
  (file Open);
- [docs/KILO_LIBS_LA_CHECKPOINT.md](../../../docs/KILO_LIBS_LA_CHECKPOINT.md)
  (libraries).
The sections under the heading "History of earlier stages" describe older models
(64×256, LINE FULL, status `Row 001/001 Len …`) and are not the current state.

## Purpose and scope

A standalone MC68010 application derived from the Kilo editor (antirez), without
curses. It edits one document in RAM over a serial terminal (ANSI/VT100).
- A text file can be **opened read-only** from the SD card (Ctrl-O).
- Save As (Ctrl-W) and verified replacement of the named file (Ctrl-S) exist since the
  FIO-SAVE work and Stage 3 (see `docs/KILO68K_CURRENT_CHECKPOINT.md`; this README
  describes them fully in Stage 7). Rename, truncate and delete are not implemented.
- Ctrl+Q exits; with unsaved changes it first asks
  `Unsaved changes. Discard them and quit? (y/n)`.
- Find and Replace work on the document in RAM (Stage 5). There is no syntax
  highlighting and no heap.

## Features and keys

| Input | Bytes | Behaviour |
| --- | --- | --- |
| Printable ASCII | 0x20–0x7E | insert at the cursor |
| Enter | CR (0x0D); LF is ignored | split the line |
| Backspace | 0x08 or 0x7F | delete to the left; at the start of a line, join with the previous line |
| Delete | CSI `3~` | delete to the right; at the end of a line, join with the next line |
| Arrows | CSI/SS3 `A/B/C/D` | Up/Down without a preferred column (cx is clamped); Left/Right only within the line |
| Home / End | CSI/SS3 `H/F`, CSI `1~`/`7~`, `4~`/`8~` | start / end of the current line |
| PgUp / PgDn | CSI `5~` / `6~` | move 23 rows up / down |
| Ctrl+B | 0x02 | start a selection (see "Block selection and clipboard") |
| Ctrl+A | 0x01 | select the whole document |
| Ctrl+C / Ctrl+X / Ctrl+V | 0x03 / 0x18 / 0x16 | copy / cut the selection, paste the internal clipboard |
| Esc | 0x1B alone | cancel the selection; clear a match highlight; stop a running search |
| Ctrl+F | 0x06 | find (see "Find and Replace") |
| Ctrl+N / F3 | 0x0E / SS3 `R`, CSI `13~` | find the next match |
| Ctrl+P | 0x10 | find the previous match |
| Ctrl+E | 0x05 | replace from the cursor, or within the selected block |
| Ctrl+O | 0x0F | open a file read-only from the SD card (see below) |
| Ctrl+Q | 0x11 | exit; with unsaved changes asks `Discard them and quit? (y/n)` first |

Screen 80×25: rows 1–23 show the document (minimal vertical and horizontal
viewport scrolling), row 24 is the status
`Row cy+1/lines Col cx/length Used bytes/capacity | READY` or `| DOCUMENT FULL`,
row 25 shows one of the following, in order of priority:
1. a prompt or command result (at most 79 characters);
2. for a named document, `FILE <path> [(MODIFIED)|(SAVED)] - ^W save as  ^O open  ^Q quit`;
3. otherwise `NEW TEXT [(NOT SAVED)] - ^W save as  ^O open  ^Q quit`.

(After an uncertain save the hint reads `WRITES BLOCKED` instead of `^W save as`.)
While a selection is active the status row also shows `| SEL n B` and selected text is
in reverse video (see "Block selection and clipboard"). A found match is shown in reverse
video with `| MATCH` on the status row (see "Find and Replace").
Lines longer than 80 characters are shown only within the visible column window.

The Save, Save As and help keys (Ctrl+S, Ctrl+W, F1/Ctrl+G) are listed on the built-in help
screen; this README describes them fully in Stage 7.

## Block selection and clipboard (Stage 4)

- **Selecting:** Ctrl+B anchors a selection at the cursor; the cursor keys (arrows,
  Home/End, PgUp/PgDn) extend it forwards or backwards, across lines. Ctrl+B while a
  selection is active is ignored. Ctrl+A selects the whole document (cursor at the end).
  Selected text is shown in reverse video; a selected line break is a reverse space when
  that cell is visible. The status row shows `| SEL n B`.
- **Cancel:** Esc alone (recognised after about 0.1 s without a following byte). Esc
  without a selection does nothing.
- **Copy (Ctrl+C) / Cut (Ctrl+X):** `COPIED n B` / `CUT n B`; the selection ends. An
  empty selection gives `NOTHING SELECTED` and keeps the selection and the clipboard.
- **Paste (Ctrl+V):** inserts the clipboard at the cursor (`PASTED n B`) and ends any
  selection. All or nothing: if the text does not fit, `PASTE REFUSED: DOCUMENT FULL`
  and nothing changes. An empty clipboard gives `CLIPBOARD EMPTY`.
- **Delete / Backspace** delete the selected text. Typing or Enter ends the selection and
  inserts normally; it does not replace the selected text.
- **Clipboard:** one internal 128 KiB RAM buffer on the rosco, independent of the PC
  clipboard. Ctrl+C/Ctrl+X/Ctrl+V use only this buffer; nothing is exchanged with the PC.
  It survives Open and is lost at exit.
- **Terminal-side paste** (the terminal program's own paste, e.g. Tera Term's menu or
  mouse paste) is different: the terminal sends the PC text as ordinary keystrokes, which
  are inserted like typing (printable ASCII and Enter only), subject to the serial limits
  (no flow control) and without touching the internal clipboard.
- A selection survives Help, Save, Save As and a cancelled or failed Open; a successful
  Open ends it. The text never changes while a selection is active.
- While a selection is active, only the screen rows that changed are resent; other
  changes redraw the full frame as before.
- Terminal: Ctrl+C and Ctrl+V must reach the board as bytes 0x03 and 0x16 (true for the
  tested Tera Term setup).

## Find and Replace (Stage 5)

- **Find (Ctrl+F):** the row-25 prompt `Find: ` is prefilled with the last search text
  (at most 64 characters; longer input scrolls horizontally). The usual line-editor keys
  work (Left/Right, Home/End, Backspace/Delete, Ctrl+U, Enter, Esc). **Tab** toggles case
  sensitivity; the label then reads `Find [Case]: `. The default is ASCII
  case-insensitive. The search runs forwards from the cursor over the whole document and
  wraps around at the end (`FOUND (WRAPPED)`); otherwise `NOT FOUND: <text>` and the
  cursor does not move. An empty text gives `NOTHING TO FIND`.
- **Next / Previous (Ctrl+N or F3 / Ctrl+P):** repeat the last search forwards or
  backwards, with wraparound. Overlapping occurrences are visited. Without an earlier
  search: `NO SEARCH TEXT: USE Ctrl-F`.
- **Match highlight:** a found match is shown in reverse video and the status row shows
  `| MATCH`. It is separate from a block selection (the two are never shown together; a
  found match ends a selection). Any key other than Next, Previous or Help clears it;
  Esc clears it without any other effect.
- **Stopping a search:** Esc alone (recognised after about 0.1 s) stops a long search:
  `SEARCH CANCELLED`, cursor and view unchanged. Keys typed while a search or count runs
  are discarded, never inserted.
- **Replace (Ctrl+E):** prompts `Replace: ` (Tab toggles `Replace [Case]: `) and
  `With: ` (an empty replacement deletes). Without a selection the scope runs from the
  cursor to the end of the document (no wraparound); with an active selection the scope
  is the selected block (`Block replace: `), and the selection ends while replacing. At
  each match row 25 asks `Replace? (y)es (n)o (a)ll  Esc=stop` (after a short pause; keys
  typed ahead do not answer it):
  - `y` replaces this match and continues; `n` skips it; Esc stops;
  - `a` (Replace All) first counts the remaining matches in the scope, then checks the
    capacity and asks a fresh question `Replace k occurrences? (y/n)` (or `Replace k of n
    matches? (y/n)` when some matches already equal the replacement). Only a `y` typed
    after that question confirms; nothing changes before it. If the result would exceed
    131 072 B: `REPLACE REFUSED: DOCUMENT FULL (NEEDS n B)` and nothing changes. Esc
    during the count gives `REPLACE ALL CANCELLED`. The confirmed replacement itself
    cannot be interrupted.
  - Results: `REPLACED n`, `NOTHING REPLACED`, `NOT FOUND: <text>`, `NO CHANGE NEEDED`,
    `, n UNCHANGED` for matches whose bytes already equal the replacement, `STOPPED:
    DOCUMENT FULL` (interactive `y` that does not fit).
  - When nothing was changed, the cursor, view and any selection are restored exactly.
- Search and replacement texts are printable ASCII; matching is byte-exact apart from the
  optional ASCII A–Z/a–z case folding. Line breaks cannot be searched for.
- **Help:** the built-in help (F1/Ctrl+G) has a FIND AND REPLACE section.
- **Hardware timings** (MC68010 10 MHz, 128 KiB documents in RAM; see the checkpoint): an
  unsuccessful search of 131 008 B takes ≈ 2.6 s; Replace All of 1 163 occurrences took
  ≈ 5–8 s after the confirmation (manual, approximate); counting 131 072 single-byte
  matches takes ≈ 19.6 s.

## Gap buffer and capacity

- `EDITOR_CAPACITY` = **131072 B** of stored text including the `\n` separators;
  an empty document = 0 B and 1 line; there is no other limit on the number or
  length of lines.
- The storage is the static array `document_text` in `.bss` (`main.c`), passed to
  `editor_init(e, storage, capacity)`. `struct editor` holds the gap bounds, the
  line count, the cursor (cy, cx), a cache of the current line's start and length,
  `rowoff/coloff` and the offset of the first visible line.
- The gap moves only on edits, not on cursor movement.
- A full document rejects a character and Enter atomically: only the
  `DOCUMENT FULL` indication changes (a redraw happens only when it changes);
  deletion and movement keep working and freed space can be reused.
- Document API: `editor_load` (used by Open; clears the dirty flag),
  `editor_read`, `editor_length` and `editor_goto`. `editor_check` is an O(n)
  consistency check for tests.
- A dirty flag is set by every content change (insert, split, join, delete). It
  is not set by movement, no-ops or `DOCUMENT FULL` rejections.

## Input, RX servicing and libtermios 1.0

The application uses **libtermios 1.0** (`code/software/libs/src/termios/`,
unchanged): raw mode, VMIN/VTIME, reads and writes through `rosco_termios_*`.
The firmware reads the DUART by polling (no RX interrupt). The editor processes
input in batches of at most 64 bytes; after a batch with a change, the whole frame
(≤ 2492 B, `EDITOR_FRAME_BOUND`, including the selection attributes) is assembled in
memory. Without a selection it is always sent in full; while a selection is active only
the rows whose bytes changed are sent, unless the text, the view or the screen (prompt,
help) changed, which sends the full frame. Bytes received meanwhile are stored in
a 512 B software FIFO (`terminal_service_rx`, at most 16 reads per service); while
the frame is being sent, RX is serviced after every byte. A FIFO overflow is fatal:
the application exits with `Kilo68k: error; RAM text discarded`. No flow control
is used.

RX servicing fixes from the M2.3 hardware validation:
- **RXFIX1** — RX servicing while scanning lines (`find_eol`/`find_bol`, every 16 B)
  and before the top viewport line advances (`update_offsets`).
- **RXFIX2** — RX servicing while moving the gap (`move_gap`), every 16 B in both
  directions (previously every 1024 B).
- **RXFIX3** — status-line number conversion without library division
  (subtracting powers of ten) and additional RX services while the frame is
  assembled: in the middle of the status line, after the prefix of each document
  row and after the end of the line is found.
The cause of the original losses (DUART overrun during longer stretches without
RX servicing) is a hypothesis; the timing was not measured on the board. The fixes
are empirically effective for the tested load patterns.

## Build and run

From the repository root (m68k-elf-rosco GCC 13.3.1 cross-toolchain, vasm).
The libraries are built and installed into the ignored `code/software/libs/build/`
first:

```sh
make -C code/software/libs EXTRA_CFLAGS="-g -O2 -DFATFS_DIR_EOD=1" all install
make -C code/software/kilo68k EXTRA_CFLAGS="-g -O2 -DFATFS_DIR_EOD=1"
```

In `code/software/libs/Makefile`, `-g -O2` is only the default value of `EXTRA_CFLAGS`, so
the library command must repeat it: `EXTRA_CFLAGS=-DFATFS_DIR_EOD=1` alone builds
unoptimised libraries and a larger image (91 840 B instead of the production 78 844 B at
`f3a4a04`). The application already compiles with `-g -O2`; the production builds pass the
same `EXTRA_CFLAGS` to both.

**FAT end-of-directory termination (Stage 6A.5).** The production Kilo68k requires a
libsdfat built with `-DFATFS_DIR_EOD=1`: a directory scan ends at the first entry whose
first byte is 0x00, as the FAT specification defines. The library default stays 0 (the
full-scan reference) for the other sdfat clients (`sdfat_menu`, `sdfat_demo`, `updateflash`).
The Kilo68k link references the marker symbol `fatfs_cfg_dir_eod`, so linking against a
library built without the flag fails instead of silently producing a full-scan build.
`make -C code/software/kilo68k KILO_DIR_EOD=0` (with a library built without the flag) builds
the reference configuration. Compiler flags are not dependency-tracked: rebuild the library
(`clobber`, `all`, `install`) after changing them.

These commands produce the Clean Source Build image (see "Build
reproducibility" below), not the historical KM23R3. The library rules recreate
every archive from its exact member list (see
[docs/KILO_LIBS_LA_CHECKPOINT.md](../../../docs/KILO_LIBS_LA_CHECKPOINT.md)).
For a completely fresh library installation, run the steps sequentially:

```sh
make -C code/software/libs clobber && \
make -C code/software/libs all && \
make -C code/software/libs install
```

The Makefile forces CPU/ARCH/TUNE 68010 and uses the local startup
`kilo_start.asm` (relocation from load address 0x40000 to run address 0x2000,
a 32 KiB stack reserve checked before the first RAM write) and the libraries
`-ltermios -lm -lsdfat`. The output `kilo68k.bin` is copied to the SD card and started
from the firmware SD menu. Diagnostic variants (`KILO_RX_DIAGNOSTICS`, D07) are
selected through `EXTRA_CFLAGS` and are not part of the reference image.

Host tests (native compilation of the production sources with a mock termios):

```sh
make -C code/software/kilo68k/tests test sanitize
make -C code/software/kilo68k/tests test-diagnostics sanitize-diagnostics
make -C code/software/kilo68k/tests test-rxfix3 sanitize-rxfix3
make -C code/software/kilo68k/tests test-fileio sanitize-fileio
make -C code/software/kilo68k/tests test-open sanitize-open
make -C code/software/kilo68k/tests test-dir-eod sanitize-dir-eod
make -C code/software/kilo68k/tests test-block sanitize-block
make -C code/software/kilo68k/tests test-block-keys sanitize-block-keys
make -C code/software/kilo68k/tests test-block-ui sanitize-block-ui
make -C code/software/kilo68k/tests test-find sanitize-find
make -C code/software/kilo68k/tests test-find-rx sanitize-find-rx
make -C code/software/kilo68k/tests test-find-ui sanitize-find-ui
```

The library-based host tests compile sdfat with `FATFS_DIR_EOD=1` by default;
`DIR_EOD=0` tests the reference (remove `tests/build/` when switching).

`test-fileio` checks the loading core against a mocked SD/FAT layer.
`test-open` runs the real `kmain`, terminal, editor, Open and file layers
against scripted termios and SD/FAT mocks.

## Read-only file Open

**Opening a file (Ctrl-O):**
- If the document is modified, the editor first asks `Discard changes? (y/n)`.
  `n` or Esc gives `OPEN CANCELLED`.
- Row 25 then shows the prompt `Open file: `. It is prefilled with the last
  successfully opened path; long paths show their tail with a `<` marker.
- Prompt keys:
  - printable characters edit the path;
  - Backspace deletes, Ctrl-U clears;
  - Enter opens, Esc cancels;
  - Ctrl-Q exits the editor.
- Paths are absolute, for example `/KOTEST/LF.TXT`, at most 255 characters. Long
  file names and subdirectories work.

**Loading (`fileio.c`):**
- The SD card is initialised through the firmware and the FAT volume is attached
  read-only (`fl_attach_media(read, NULL)`; no write callback). Files are opened
  with mode `"r"`.
- The file is read in 512-byte chunks into a static 128 KiB staging buffer.
- CRLF and CR are normalised to LF.
- Accepted bytes are 0x20–0x7E and LF. Up to 131 072 B of normalised text are
  accepted.
- The document is replaced only after the whole file has been read and
  validated.

**Results:**
- On success row 25 shows `OPENED <n> B RAW=<crc32> DOC=<crc32>`: the
  normalised size and zlib-compatible CRC-32 values of the raw file and of the
  document.
- On any failure it shows `OPEN FAILED: <reason>; TEXT UNCHANGED`. The document,
  cursor and dirty flag are kept. Example reasons:
  - `CANNOT OPEN FILE`;
  - `IS A DIRECTORY`;
  - `FILE TOO LARGE (LIMIT 131072 B)`;
  - `UNSUPPORTED BYTE 0x09 AT OFFSET 4`;
  - `SD INIT FAILED`, `FAT MOUNT FAILED`, `READ ERROR`.
- A serial failure during or after Open is fatal (normal error exit).

**Input during and after Open:**
- Open blocks the editor; a 128 KiB file took about 11 s on the board.
- Received bytes are serviced and dropped during the read, so typed keys are
  intentionally lost and the FIFO cannot overflow.
- After the read, the parser enters a hold state. Every byte, Ctrl-Q and Esc
  included, is ignored until the line has been idle for about 0.1 s.

**Hardware validation (FIO-O4, 2026-12-01, operator-performed):**
- Image `KMOPR1.BIN`: 32 008 B, SHA-256
  `632ea054514fb0526a8296fd75c83e8b580319260ce3b1ae03e6a2ca6ab155a8`, CRC-32
  `0xC8408BB3`.
- Results:
  - smoke tests S1–S8: 8/8 PASS;
  - extended tests E1–E18: 18/18 PASS;
  - input tests E19a and E19c: PASS;
  - E19b: informative only.
- Results and CRCs are corroborated by the RX log. The SD-card file comparison
  is owner-reported.
- File-level comparison cannot prove that no sector was written; the read-only
  guarantee rests on the source.

Details, deviations and evidence:
[docs/KILO_FIO_OPEN_CHECKPOINT.md](../../../docs/KILO_FIO_OPEN_CHECKPOINT.md).

## Tested configuration

rosco_m68k, MC68010 @ 10 MHz, 5 MiB RAM (the image is also designed for 1 MiB,
not tested there); Windows host, serial line 38400 baud 8N1 without flow control,
Tera Term terminal (DELETE and Ctrl+Q set as in PuTTY, local echo off).

## M2.3 validation

Reference image **KM23R3.BIN**: 9736 B, SHA-256
`3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389`, CRC-32
`0xF554075B`; two independent builds against the library directory installed in
the development working tree were byte-identical.

- Offline: RXFIX3 **143/143 PASS** (host tests normal and with ASan/UBSan,
  diagnostic variants, the white-box `test_rxfix3`, SYNCFIX2 sender tests);
  frames byte-identical to the previous image in 21 276 renders.
- Hardware: KM23R3 **12/12 HW PASS VERIFIED** (cumulative load H3-C1–C10,
  DIAG1 Stage 1, capacity test CAP128): 158588 TX bytes, 5658 write calls,
  3257 independently verified frames, **zero detected data losses**.
- CAP128: exactly **131072 B** reached, all 2048 rows shown during filling,
  4× `DOCUMENT FULL` on rejection, gap moves of 131072 and 65472 B.
  Content verification is based on screens and a host model; it is not a direct
  read of the whole board RAM.

### Build reproducibility

Two builds are distinguished; details in
[docs/KILO_M23_FINAL_CHECKPOINT.md](../../../docs/KILO_M23_FINAL_CHECKPOINT.md)
and, for the current library state,
[docs/KILO_LIBS_LA_CHECKPOINT.md](../../../docs/KILO_LIBS_LA_CHECKPOINT.md).
The Clean Source Build is the normal development baseline.

| | Clean Source Build | Historical Reference Reproduction |
| --- | --- | --- |
| Inputs | committed sources; all libraries built from them in a fresh tree | the same, except that the archived historical `libm.a` replaces the freshly built one |
| Image | 9736 B, SHA-256 `c92fc8dc6b257ff7d7844c4559dc31c70bd2061088510073b85446e1ca44f1bc`, CRC-32 `0xCF2C576F` | **KM23R3.BIN**, 9736 B, SHA-256 `3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389`, CRC-32 `0xF554075B` |
| Reproduction | reproduced in independent isolated builds | byte-identical to the archived KM23R3 |
| Hardware | basic hardware smoke test **8/8 PASS** (image `KMLA2.BIN`, LA3, operator-reported); no capacity or throughput testing | **hardware-validated**: 12/12 runs passed (comprehensive M2.3 validation) |

The historical `libm.a` (1928814 B, SHA-256
`61a037e79359bd492ed2677566c49decf7cf015592517ba50fc9caea89f48acb`) is an archived
reproduction input, not a normal project dependency, and is not stored in Git.
It is no longer installed in the working tree; it is used only for an explicitly
authorized historical reproduction.
Before commit `c4a6745`, the libm source list in
`code/software/libs/src/libm/include.mk` was `find . -name "*.c"`, so the archive
installed at that time also contained objects of other libraries; the linker takes
`memcpy` and `__kinit` from those copies, which moves a few library routines.
The two images differ in 335 bytes; the application code is byte-identical at the
same addresses. The SHA-256 of this `libm.a` was not recorded when KM23R3 was
built; its identity is supported by an independently archived copy and by the
byte-exact reproduction of KM23R3. The clean image is equivalent at instruction
level after address normalisation. A basic hardware smoke test of the clean
image (start, editing, navigation, short paste, gap moves, autorepeat, exit and
relaunch) passed 8/8 according to the operator; the comprehensive M2.3 hardware
validation (H3-C1–C10, DIAG1, CAP128) applies only to KM23R3.

## Known limitations

- No rename, truncate or delete. Save is not transactional and not power-loss safe.
- Open accepts only printable ASCII and LF/CRLF/CR text up to 131 072 B. It
  blocks the editor (about 11 s for 128 KiB) and discards keys typed meanwhile.
- After Open, input is ignored until about 0.1 s of line silence.
- Card removal and corrupted media were not tested on hardware.
- No flow control: sustained input faster than redrawing (roughly 100 B/s with a
  full screen, host-side measurement) fills the FIFO; an overflow is fatal.
  The observed transfer rate is not the editor's maximum throughput; neither the
  maximum throughput nor a direct DUART overrun has been measured.
- Large gap moves take seconds (measured on the host: 131072 B ≈ 5.2 s until the
  frame is shown); input is buffered in the FIFO meanwhile.
- No jump to the start/end of the document and no word navigation (PgUp/PgDn exist
  since Stage 4).
- Large block operations take seconds and block the editor; there is no undo.
  Hardware (MC68010 10 MHz, `/BENCH6A/LARGE.TXT`, 119 813 B, owner's manual stopwatch
  observation, not instrumented): Copy ≈ 4 s, Cut ≈ 3 s, Paste ≈ 4 s. The emulator's
  separate full-capacity test (131 072 B) took Copy ≈ 3.9 s, Cut ≈ 3.4 s, Paste ≈ 5.4 s
  of emulated time; the two are different workloads and not directly comparable.
- Ordinary cursor movement redraws the full frame; selection movement (partial redraw)
  feels noticeably more responsive on the hardware.
- The document content cannot be checked with a checksum inside the editor.
- Find/Replace (Stage 5): ASCII only, no regular expressions, no line breaks in the
  search text, at most 64 characters per text; no undo for Replace. Searches and Replace
  All block the editor for seconds on large documents (Esc stops a search or a count, not
  a confirmed Replace All). While counting very many short matches (e.g. 131 072
  single-byte matches) the serial input is checked only about every 2.4 ms (estimated;
  emulator ≈ 2.2–2.4 ms), longer than the DUART buffers at 38 400 baud, so keys typed
  at full speed meanwhile can be lost. They are discarded anyway; at worst a split
  escape sequence acts as Esc and cancels the count harmlessly. Not observed in the
  hardware test; a lighter count loop is a Stage 6B candidate.

---

# History of earlier stages

The following sections preserve the records of earlier stages (M2.2 and
before) with unchanged content; they do not describe the current state.

## M2.3 startup (2026-11-23, historical)

Startup: local `kilo_start.asm` (SP = min(0x414, 0x000) switched before
relocation, 32 KiB stack reserve). Test A `KSTART.BIN` (SHA-256
`61c58655…4183`, 8732 B): **PASS according to the operator** — start, multiline input,
Ctrl-Q, warm boot, return to the SD menu. Backspace, the arrow keys and the loader CRC line
were not separately documented in the log. Test B (no SD boot) not performed / cannot be
performed: `upload` and `/` in the menu immediately perform a warm boot into the Kermit receiver.

# Kilo68k M2.2-B1 — F3-I1 hardware-validated

**F3-I1: hardware-validated, 12/12 scenarios PASS on a real rosco_m68k
MC68010**, confirmed by the user on 2026-11-13. This does not automatically
mark the entire M2.2-B1 milestone as closed.

F3 also services RX while the ANSI frame is being assembled, and continues to use the F1 FIFO
of 512 B and a bounded pump of at most 16 reads. D2 diagnostics remain under
`KILO_RX_DIAGNOSTICS`; Ctrl+R resets, Ctrl+T freezes the report, Ctrl+Q exits.

Confirmed scenarios: Python 2 ms, Python 1 ms and its repetition (all 100/100),
fast Paste in Tera Term and PuTTY (both 100/100), 10 s of autorepeat down and
up, Backspace/DELETE with the result `AC`, mid-line editing with the result
`ABCDXE`, multiline editing, scrolling across the 23-row boundary, and visual
integrity of 100 characters with the expected diagnostics. The detailed inventory is in
[docs/KILO_F3_CHECKPOINT.md](../../../docs/KILO_F3_CHECKPOINT.md).

Before F3: PuTTY Paste 59/100 and Python 1 ms twice 96/100. After F3, no
character loss was observed in the scenarios performed. **UART overrun was not directly
measured; F3 does not guarantee error-free transfer under arbitrary load.** The tests are not
a formal proof of memory safety. Tera Term is now preferred;
DELETE and Ctrl+Q are configured to the same codes as in PuTTY.
Host tests, ASan/UBSan and builds passed earlier; this update is
documentation-only, nothing was rebuilt or retested. The next step awaits
explicit instructions; F2 is not being started.

Historical builds and results of earlier stages are also preserved below.
The current F3 sizes are in the checkpoint: regular BIN 7988 B, diagnostic
`kilo68k-rxdiag.bin` 10416 B.
The renderer displays a 23×80 document viewport, the status on row 24 and a persistent
RAM-only warning on row 25. The first display and subsequent refreshes use
the same layout; the preview title and messages have been removed.
B1.1 and B1.2 remain preserved: the editing semantics do not change.
The 18/18 results below belong
exclusively to the earlier M2.2-A baseline, commit `e2e8db67c6a7da6b66b0be1a8cf51d175189409c`.

A standalone application for the MC68010. The concept of lines, the cursor and ANSI rendering
is derived from antirez Kilo; the terminal interface from the validated M2.1 prototype.
Upstream reference: `~/rosco/kilo-upstream`, commit
`323d93b29bd89a2cb446de90c4ed4fea1764176e`. The BSD 2-Clause copyright,
conditions and disclaimer are preserved in LICENSE; include it with any binary
distribution as well. Neither the original checkout nor the M2.1 prototype is modified.

## Functionality and structure

- A fixed array of 64 lines, each at most 256 printable ASCII characters (0x20–0x7E).
  Each character array has 257 bytes; the explicit uint16_t length does not include the NUL.
  Initialization creates one empty line and zeroes the lengths and first bytes
  of all slots, but not their unused contents. The document never has zero lines.
- Enter splits the current line at cx: the original line on the left, a new line on the right,
  cy is incremented and cx goes to zero. The following lines are shifted from the end.
  With 64 lines, Enter is rejected atomically with the message DOCUMENT FULL.
- Left/Right, Home/End, Backspace (both BS and DEL) and forward Delete.
  They apply only within the current line. At the boundaries, Left/Right/BS/Delete are
  no-ops: no joining and no Left/Right transitions between lines. Tab, other
  control characters and non-ASCII bytes are not inserted.
- Up/Down change cy by one within the document bounds and set
  `cx = min(original cx, target line length)`. The preferred column is
  not retained. On an empty line, cx=0. Up on the first line and Down on the last
  line are no-ops with no change to the document, cursor, offsets, diagnostics or redraw.
- Fixed 80×25 screen. Physical rows 1–23 contain document lines
  rowoff through rowoff+22. Rows past the end of the document are empty.
  The status on row 24 has the format
  `Row 001/001 Len 000/256 Col 000 Off 000,000 | READY`, where Off is rowoff,coloff.
  The diagnostic is READY, LINE FULL or DOCUMENT FULL. The status is not truncated.
  Row 25 contains `RAM ONLY - Ctrl-Q exits immediately and discards all text.`
  (58 characters). Each physical row is cleared entirely before output.
- The horizontal offset applies to all visible lines. When length <= coloff,
  nothing is output and no text+coloff pointer is created; otherwise
  at most 80 characters are output. The cursor corresponds to the physical position
  `(cy-rowoff+1, cx-coloff+1)`, checked against the ranges 1–23 and 1–80.
  The cursor is hidden during a refresh and visible after it completes.
- A full buffer rejects an insertion without changing the text, length or cursor. The first
  rejection displays LINE FULL; a repeated identical rejection no longer redraws.
  A rejection changes only the diagnostic; it preserves the document, cursor and offsets.
  A successful change or movement restores READY; a no-op does not change the diagnostic.
- Ctrl+Q (`0x11`) immediately exits the application and discards the text. No saving,
  searching, highlighting, heap or FAT/MicroSD operations.
- `main.c`: static document, loop and a single cleanup path.
  `editor.c/.h`: byte shifts, invariants, viewport and a static 4096 B frame.
  `terminal.c/.h`: libtermios lifecycle, parser and checked writes.

Invariants: `1 <= row_count <= 64`, `cy < row_count`,
`cx <= rows[cy].length <= 256`, `rows[i].text[rows[i].length] == '\0'`
for every active line; only printable ASCII is stored.
`coloff <= cx`, `cx - coloff < 80`, `rowoff <= cy`, `cy - rowoff < 23`.
Insertion shifts bytes
from the end, including the NUL; deletion shifts forward, including the NUL. No dependency on memmove
and no casting of character addresses to word/long. The output frame is first
assembled entirely with capacity checks; it is then sent. No large local arrays.

## Terminal and parser

`rosco_termios_bind(0, 0)`, tcgetattr, cfmakeraw, VMIN=0, VTIME=1,
tcsetattr(TCSANOW). Interactive I/O exclusively via rosco_termios_read/write.
Each parser call reads at most one byte with a timeout of approximately 0.1 s
(requires the firmware 100Hz timer to be running). A timeout is not a character and does not cause
a redraw. Partial, zero-length and failed writes are also checked.

**Enter:** the user observed the CR byte (`0x0D`) in PuTTY using the existing M2.1
hardware diagnostics. B1.1 maps CR to KEY_ENTER only in the INPUT state;
LF (`0x0A`) is ignored. CRLF therefore means a single split, even with a timeout between the bytes.
A standalone LF has no effect. A CR inside an incomplete/discarded ESC sequence is not Enter.

Supported sequences: CSI/SS3 `A/B/C/D/H/F` (Up/Down/Right/Left/Home/End);
CSI `1~/7~` Home, `4~/8~` End, `3~` Delete.
A standalone Escape changes nothing. A further ESC restarts the parser; Ctrl+Q takes
precedence in all states. `0x1C` is not treated as Ctrl+Q.

The sequence buffer is limited to 16 bytes after the introducer. An unknown completed
CSI/SS3 is discarded. After the limit is exceeded, after an invalid byte, or after a timeout
in an in-progress CSI/SS3, the continuation is ignored up to the first final byte
0x40–0x7E or a new ESC; timeouts still return control to the main loop.
This prevents sequence remnants from being inserted into the document. The cost of this conservative
behavior: after an incomplete sequence, the first ordinary letter may be consumed as
its terminator. Pressing a standalone ESC and waiting at least 0.1 s restores normal
input. Other ESC families are ignored until the first idle gap with no data or a new ESC.
After this gap, further bytes form new input, not a continuation of the old
family. Modified keys, Alt, OSC/DCS and bracketed paste are not supported.

Cleanup attempts to show the cursor, restore the saved attributes, output the final
status and release the handle, even if a previous operation failed. If bind fails,
there is nowhere to output an error through this interface. If tcgetattr fails, the
uninitialized structure is not restored. The attributes are software values after bind;
the UART and the Windows terminal are not configured. The screen contents are not restored.
Cleanup cannot be guaranteed on reset, power loss or a firmware I/O failure.
The firmware startup ignores the return code of kmain.

**Current configuration (2026-11-13):** Tera Term preferred;
DELETE and Ctrl+Q set to the same codes as in PuTTY. The following differences
are historical observations; their root cause was not confirmed.

**Historically, Tera Term 5.6.1:** in M2.1 the user observed the value `0x1C` for Ctrl+Q
instead of `0x11`, with both the Czech and the US layout and flow control None. The exact cause
was not determined. PuTTY sends a working Ctrl+Q; via Tera Term, sending
a binary file containing the single byte `0x11` worked. For Ctrl+Q validation,
PuTTY was recommended at that time. There is no workaround in the application or in libtermios.
During HW Test 02, Delete in Tera Term behaved like Backspace; the exact
bytes sent were not captured. The root cause of the differences was not determined;
neither an editor bug nor a specific cause on the terminal side is confirmed.

## Build and memory

From the repository root:

```sh
make -C code/software/kilo68k clean
make -C code/software/kilo68k CPU=68010
```

The local Makefile enforces CPU/ARCH/TUNE 68010 and uses the existing software.mk,
serial startup and installed libraries; `-ltermios -lm` because of __errno.
The libraries are not rebuilt. This build does not independently verify their original
compilation settings. The output for uploading is `kilo68k.bin`.

The user confirmed physical configurations of 1 MB and 5 MB; the current MC68010 test board
has **5 MB**. The application does not use the additional RAM. The linker script used
places the program in the base 1MB region, not automatically across the full 5 MB.
The load address is 0x40000, the run address 0x2000; the startup sets the stack according to
the firmware SDB_MEMSIZE. The _STACK_SIZE symbol in the script is not by itself a check for
stack collision. Without libheap, its 32KiB reserve is not activated. Future available
memory must be determined from the firmware report, the map, and the needs of the startup and stack,
not merely from the physical capacity. The static size of this prototype makes it possible to
retain practical compatibility with 1 MB; it was not tested in that configuration.
The shared context document is not modified in this stage.

## B1.2 viewport logic

After a successful edit or an actual movement: if cy < rowoff, set rowoff=cy,
otherwise if cy-rowoff >= 23, set rowoff=cy-22. If cx < coloff, set
coloff=cx, otherwise if cx-coloff >= 80, set coloff=cx-79. In all other
cases, do not change the offsets. Comparisons use unsigned arithmetic, and subtraction
of the offset takes place only after the reverse ordering of the coordinates has been handled. Rejection of Enter
with 64 lines still changes only the diagnostic; a no-op does not even change the diagnostic.
The full renderer now maps rowoff to physical row 1; it applies the same coloff to all visible
lines. The earlier rows[cy]-only preview is no longer active.

## ANSI frame and its upper bound B1.3a

Sequences used: CUP, ESC[2K, ESC[0m, ESC[?25l and ESC[?25h.
The renderer does not need ESC[2J: every refresh clears all 25 rows.
It does not emit CR/LF, colors, padding or user-unbounded messages.
CUP(r,c) has a length of `4 + digits(r) + digits(c)` bytes. Coordinates have
one or two digits; status numbers have exactly three digits.

| Component | Maximum length in bytes |
| --- | ---: |
| Attribute reset + cursor hide | 10 |
| CUP(s,1) for s=1..23: 23×5 + 9 + 14×2 | 152 |
| Clearing 23 rows: 23×4 | 92 |
| Visible text: at most 23×80 | 1840 |
| Status: CUP(24,1) + clear + at most 59 characters | 70 |
| Warning: CUP(25,1) + clear + 58 characters | 69 |
| Final CUP (at most 8 B) + cursor show | 14 |
| **Total** | **2247** |

This bound covers both the first and subsequent frames. It is smaller than the original conservative
audit of 2327 B. Margin 4096−2247 = 1849 B. Every append has a capacity check;
before sending, the proven bound is additionally checked. Nothing is silently truncated.
The entire frame is assembled before terminal_write; a preparation error does not send any part of it.
Visible lines are checked for length/NUL and the characters sent for printable ASCII.

A character in column 80 is followed by an absolute CUP, which is intended to cancel the pending
auto-wrap. No text is ever written to cell 25:80. The real behavior of this
VT mode is covered by the HW scenarios listed above, within their scope; it is not
a guarantee for all terminals and modes. A single write is not
an atomic screen change nor a guarantee of physical TX completion.

## Historical build and host verification of B1.3a

All commands passed with exit code 0:

```sh
make -C code/software/kilo68k/tests test
ASAN_OPTIONS=detect_leaks=0 make -C code/software/kilo68k/tests sanitize
make -C code/software/kilo68k CPU=68010
```

The native tests compile the production editor.c, terminal.c and main.c with a mock
libtermios and a standalone test ANSI interpreter `tests/ansi.c/.h`.
The interpreter processes the stream even byte by byte, models a 25×80
matrix, the cursor, visibility and pending wrap, and counts wraps/scrolls as well as writes to
25:80. It supports exactly the sequences used plus ED; it rejects unknown, malformed and
out-of-range CUP. A new ESC during cleanup may cancel an interrupted CSI.
Separate tests also verify the behavior of the model itself.

Each render is compared against independently computed **all 2000 cells**,
the cursor and its visibility. Verified are line counts 1/5/23/24/64,
rowoff 0/1/41, the first/last visible line, lengths 0/1/79/80/81/256,
coloff 0/1/6/177, shorter neighboring lines, a full viewport, shortening and emptying
of text without remnants, diagnostic changes, repeated refreshes and the persistent warning.
The capture is bounded and the interpreter streams without accumulating the entire session.

The largest observed production frame was **2247 B**, exactly the upper bound.
Writes limited to 1/2/3 bytes passed, including split ANSI sequences.
Errors before/inside/at the end of the frame, zero-length writes and preparation errors did not lead
to a host overflow; cleanup attempts to restore the cursor, the attributes and to unbind.
The test also explicitly confirms that if all outputs fail, cursor visibility
cannot be guaranteed. All B1.1/B1.2 regressions passed with the new renderer.

ASan/UBSan with no findings; LeakSanitizer was disabled because of the ptrace environment.
MC68010 GCC 13.3.1: no warnings/errors and no unresolved symbols.
ELF 55712 B including debug information, BIN 7260 B;
text 7238 B, data 4 B, BSS 36500 B, `_end = 0xCAF0`.
The structures remain 260 B (editor_row) and 16652 B (editor) on the target.
No heap, file I/O, library changes or linker changes.

At the time of this historical B1.3a build, hardware tests had not yet been performed.
Subsequently, the user confirmed B1.3b H01–H11 (11/11 PASS) and the F3 scenarios
above (12/12 PASS). These results do not automatically close the entire B1.
Latency and general serial throughput are not universally guaranteed. The largest frame theoretically takes about 0.585 s
at 38400 baud and 8N1; fast typing/paste still has no guaranteed throughput.
The historical Tera Term differences are described above; LF-only input and recovery from
incomplete ESC sequences remain limitations.

## Historical build and verification of B1.2

All three commands passed with exit code 0:

```sh
make -C code/software/kilo68k/tests test
ASAN_OPTIONS=detect_leaks=0 make -C code/software/kilo68k/tests sanitize
make -C code/software/kilo68k CPU=68010
```

No warnings/errors and no ASan/UBSan findings; LeakSanitizer is disabled.
The new host tests add Up/Down at the boundaries and between lines of equal length,
all columns for the length combinations 0,1,79,80,81,255,256 in both directions,
clamping without a preferred column, empty lines, Home/End, rowoff at
cy=22/23 up to cy=63 and back to cy=0, repeated no-ops including preservation of diagnostics,
Enter followed by navigation, and rejection in a full document. Each operation
verifies the invariants and the preview output; movement additionally verifies preservation of the entire document.
A main-loop test confirms that boundary Up/Down does not send an unnecessary redraw.
All existing B1.1 tests remain, except for the intentionally changed expectation
that Up/Down between lines were no-ops. The parser and cleanup have regression coverage.

B1.2 target sizes: text 7064 B, data 4 B, BSS 32788 B.
ELF 53744 B including debug information, BIN 7076 B, `_end = 0xBBB8`.
The structures do not change: target editor_row 260 B and editor 16652 B (B1.1 measurement).
No unresolved symbols, new libraries, heap or file I/O.
The B1.2 scope at that time ended with navigation and offsets, without a full renderer.
B1.3a is now implemented above; hardware validation remains future work.

## Historical build and verification of B1.1

The command `make -C code/software/kilo68k CPU=68010` passed compilation and linking
without warnings/errors after fixing the signedness comparison of the uint16_t offsets.
ELF 53744 B including debug information, BIN 7080 B;
text 7058 B, data 4 B, BSS 32788 B, `_end = 0xBBBC`.
From the DWARF of the target editor.o: sizeof(struct editor_row) = 260 B,
sizeof(struct editor) = 16652 B. This is not merely an estimate based on the host ABI.
No unresolved symbols, heap or FAT; the original linker and libraries are unchanged.

Reproducible native tests are in `tests/`, outside the firmware sources:

```sh
make -C code/software/kilo68k/tests test
make -C code/software/kilo68k/tests sanitize
```

An environment in which LeakSanitizer does not work under ptrace may use:

```sh
ASAN_OPTIONS=detect_leaks=0 make -C code/software/kilo68k/tests sanitize
```

The host tests use the real editor.c, terminal.c and main.c with a mock termios
API and the original termios header. The host-only libc and memmove belong only to the tests.
They verify every split for lengths 0–256 and all positions, the order of subsequent lines,
shifting up to slot 63, repeated atomic rejection of the 65th line, existing
editing at all positions and length bounds, offsets, NUL and ASCII invariants
after every operation, bounded preview output, CR/LF/CRLF, parser regressions,
Ctrl+Q, lifecycle and I/O errors. Preparing direct fixtures in the test is not new
application navigation. In this historical B1.1 stage, Up/Down were no-ops;
in the current B1.2 they are replaced by the navigation described above.

The regular host test and ASan/UBSan with detect_leaks=0 passed. LeakSanitizer is thereby
not verified. B1.1 hardware tests were not performed; acceptance is deferred
until the full B1 renderer is completed. The B1.1 scope ends here, with no further stages.

## Historical host verification of M2.2-A

GCC m68k-elf-rosco 13.3.1 (20240927): compilation and linking without warnings
or errors after marking the intentional fall-through in the Backspace branch.
ELF 48900 B including debug information, BIN 6132 B;
text 6118 B, data 4 B, BSS 16412 B. `_end = 0x7810`.
A significant part of the BSS belongs to the existing startup and libtermios.
The ELF has no unresolved symbols; the application did not link in a heap or FAT.

A temporary host harness outside the repository (`/tmp/kilo68k-review/check.c`)
with a substitute termios API verified the real application sources:

- Every length 0–256 and every cursor position: insertion, Backspace and Delete
  against a reference text, including preservation of the text when full.
- NUL, length/cursor/offset ranges, the horizontal viewport and the output cursor
  position for every such operation; gradual deletion of a full line.
- CSI/SS3, repeated ESC, timeouts, unknown/malformed/overlong sequences,
  Ctrl+Q during recovery and ignoring of `0x1C`, CR and Tab.
- Cleanup on failure of bind/getattr/setattr/read/write/restore/unbind,
  partial and zero-length writes, and the absence of redraw on an idle timeout.

Result: the host checks passed with AddressSanitizer and UBSan.
LeakSanitizer cannot run under ptrace in this environment; the check was
repeated with `ASAN_OPTIONS=detect_leaks=0`. The harness is not part of the application.
These tests do not replace running on a real MC68010 board.

## Historical hardware validation of M2.2-A

The earlier single-line editor M2.2-A completed **18/18 planned scenarios on real hardware
(HW 01–07 including subtests), all PASS**, according to results confirmed
by the user. Tested environment: a real rosco_m68k, MC68010 CPU,
5 MB RAM, PuTTY, 38400 baud, 8N1.

The authoritative record of the detailed procedures and observed results is
[docs/KILO_DEVELOPMENT_CHECKPOINT.md](../../../docs/KILO_DEVELOPMENT_CHECKPOINT.md).
PASS applies to the recorded scenarios, not to all input combinations.
A warm boot after exiting with Ctrl+Q is expected platform behavior; the subsequent firmware
response to Enter was confirmed. Not all terminal settings were
independently verified. Hardware tests are not a formal proof of memory safety.

Historical limitations at the closure of M2.2-A: malformed/incomplete ESC sequences and error paths were not
comprehensively tested on hardware; neither the 1 MB RAM configuration nor the throughput
of fast insertion (fast paste) was tested on hardware. Differences in key
behavior in Tera Term remain unresolved. The application scope remains a single
RAM-only ASCII line of up to 256 characters, without a filesystem, file I/O
or dynamic memory allocation.
This paragraph describes the historical baseline A, not the current B1.1 model.

## Historical procedure for repeating and extending the M2.2-A tests

The following broader procedure is not identical to the list of 18 completed scenarios;
it also contains variants not yet verified. The actually confirmed scope is determined by
the checkpoint referenced above.
The procedure is not an acceptance plan for B1.3a: since B1.1 the status has changed and Enter
splits the document; B1.3a newly uses a full renderer. Its hardware tests
had not yet been performed in this historical stage. The current F3 results are
given in the introduction and in the F3 checkpoint; the following old procedure is not a current
testing instruction.

1. On the confirmed 5MB MC68010 board, use Windows, COM6, 38400 baud,
   8N1, flow control None, local echo off, an 80×25 terminal.
   Use PuTTY for the first test. Upload the BIN using the usual rosco_m68k procedure.
2. Verify the title, the persistent RAM ONLY warning, an empty row 5,
   length/cursor/offset 000 and a visible cursor in column 1. Do not type for
   a few seconds: no flickering or periodic redrawing.
3. Type `abcd`, Left twice and `X`: expect `abXcd` and cursor 003.
   Backspace returns `abcd` and cursor 002; Delete gives `abd` and cursor 002.
   Home, Backspace: unchanged. End, Delete: unchanged. Home, Delete
   gives `bd`. End and two Backspaces return an empty line.
4. Press Enter, Tab, Up/Down, Ctrl+A/B/C/P, q and Q. Only q and Q
   should be inserted as text. Delete them with Backspace. Optionally send `0x1C`:
   the application must neither exit nor change the text.
5. Enter the pattern `0123456789abcdef` sixteen times, exactly 256 characters in total.
   While inserting slowly, watch the length transitions 079/080/081 and 255/256;
   the cursor must not leave row 5. At the end: length 256, cursor 256,
   offset 177, physical column 80. The next character must display FULL,
   but preserve the text and coordinates. Try the same at Home and in the middle of the line.
6. End, Backspace: length 255. Insert the original last character `f`:
   length 256 again. Traverse the entire text with Left/Right and Home/End; verify
   the original repeated pattern and scrolling in both directions. Using repeated Delete
   from Home, delete the line; at zero, further deletion must not corrupt anything.
7. Send the literal bytes of the sequences (for example, with a terminal macro/serial
   tool): `1B 5B 39 7E` (unknown CSI), `1B 1B 5B 44` (repeated ESC),
   ESC + `[` + 32 digits `1` + `~` (limit exceeded). Neither the digits nor `~`
   may be inserted. For the incomplete `1B 5B`, wait >0.1 s, then send
   `33 7E`; both bytes are discarded. A subsequent `x` should be inserted normally.
   A standalone ESC followed by a pause must not change the document. Also verify SS3 Left/Right
   `1B 4F 44` / `1B 4F 43` and CSI Home/End/Delete according to the mapping above.
8. Ctrl+Q in PuTTY must immediately exit the application, show the cursor and the final
   text, and then return to the expected firmware behavior. Repeat the launch and also exit
   after an incomplete CSI: `1B 5B`, pause, `11`.
9. As needed, repeat in Tera Term 5.6.1; record the Ctrl+Q key anomaly
   separately and verify exit by sending the actual byte `11`.
   Record each result, the terminal, any deviations found and the typing responsiveness.

Limitations: fast bulk insertion has no guaranteed throughput; performance has not yet
been measured. This is neither a multiline editor nor a terminal with size negotiation.
The recorded 18/18 M2.2-A scenarios passed on the board; a successful build
and host tests alone do not replace further hardware verification beyond this scope.
