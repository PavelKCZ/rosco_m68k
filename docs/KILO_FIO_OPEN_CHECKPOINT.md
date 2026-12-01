# Kilo68k read-only SD file Open (FIO0–FIO-O4) — technical checkpoint (2026-12-01)

**Status: complete and hardware-validated.**
- Kilo68k can replace its RAM document with a text file read from the SD card
  (Ctrl-O).
- The SD/FAT volume is mounted read-only.
- Save, write, truncate, rename and delete are **not** implemented and are not part
  of this milestone.

Evidence labels:
- [F] verified locally;
- [L] corroborated by the hardware RX log;
- [O] operator result on real hardware, not independently verified;
- [I] informative only;
- [E] estimate.

## 1. Scope and design
**Files:**
- `fileio.c/.h`: read-only SD/FAT loading.
- `open.c/.h`: the interactive Open command.
- Extensions to `editor.c/.h`, `terminal.c/.h` and `main.c`.
- Build: `Makefile` (`EXTRA_LIBS = -ltermios -lm -lsdfat`) and `tests/Makefile`.
- Host tests: `tests/test_fileio.c`, `tests/test_open.c` and `tests/sdfat_stub.c`.

**Read-only FAT access:**
- `fio_mount` initialises the card through the firmware SD TRAP and attaches
  the FAT volume with `fl_attach_media(read, NULL)`. No write callback is given to
  `fat_io_lib`.
- Files are opened with mode `"r"` only.
- The mount is cached. It is dropped after any failure that may involve the medium
  or the transport (mount, not found, size, read, EOF, serial). The next Open then
  re-initialises the card.
- A path must be absolute (`/DIR/NAME.EXT`, at most 255 characters). Long file
  names and subdirectories are supported.
- Short names with a one- or two-character extension use a padded-name fallback.

**Transactional replacement:**
- The file is read in 512-byte chunks into a static 128 KiB staging buffer.
- The editor document is replaced through `editor_load` only after the whole file
  has been read and validated.
- On any failure the document, cursor, viewport, dirty flag and file name stay
  unchanged, and row 25 reports `OPEN FAILED: <reason>; TEXT UNCHANGED`.

**Normalisation and accepted bytes:**
- CRLF and lone CR become LF; this works across chunk boundaries, including a
  trailing CR.
- Accepted document bytes are 0x20–0x7E and LF. TAB, NUL, DEL, other control bytes
  and bytes ≥ 0x80 are rejected with `UNSUPPORTED BYTE 0xNN AT OFFSET n`.
- The normalised text may hold up to 131 072 B (`EDITOR_CAPACITY`, separators
  included). Larger text is rejected with
  `FILE TOO LARGE (LIMIT 131072 B)`.

**Diagnostics:**
- On success row 25 shows `OPENED <n> B RAW=<crc32> DOC=<crc32>`, where `<n>` is the
  normalised document size.
- The two zlib-compatible CRC-32 values cover the raw file and the normalised
  document. They identify the loaded content without a direct RAM read.
- The other failure texts are:
  - `INVALID PATH`, `CANNOT OPEN FILE`, `IS A DIRECTORY`;
  - `SD INIT FAILED`, `FAT MOUNT FAILED`, `NO SD SUPPORT`;
  - `SIZE ERROR`, `READ ERROR`, `UNEXPECTED EOF`, `INTERNAL ERROR`.
- A serial (RX service or terminal) failure during or after Open is fatal. The
  editor takes its normal error exit (`Kilo68k: error; RAM text discarded`) and
  never reports such a failure as `TEXT UNCHANGED`.

**User interface:**
- Ctrl-O (0x0F) starts Open.
- If the document is modified, the editor first asks `Discard changes? (y/n)`.
  `n` or Esc gives `OPEN CANCELLED`.
- The path prompt `Open file: ` sits on row 25:
  - It shows a 67-character tail view, with a `<` marker when the path is cut.
  - Keys: Backspace, Ctrl-U (clear), Enter, Esc (cancel), Ctrl-Q (exit).
  - It is prefilled with the last successfully opened path.
- After success, row 25 shows `FILE <path> [(MODIFIED)] - Ctrl-Q discards`. A
  dirty flag tracks content changes.
- `EDITOR_FRAME_BOUND` grows from 2264 to 2285 B (row 25 carries up to 79
  characters).
- Without a message or a file name, every frame is byte-identical to M2.3.

**RX servicing and the post-Open HOLD state:**
- During the blocking read the RX FIFO is serviced between filesystem operations,
  and every received byte is dropped. Keys typed during Open are intentionally
  lost, and the FIFO cannot overflow.
- After the read, `terminal_discard_input` performs these steps:
  1. drains at most 32 service rounds;
  2. empties the FIFO;
  3. puts the parser in HOLD (O3.1).
- In HOLD every byte is ignored, Ctrl-Q and ESC included. HOLD ends only when a
  timed read times out with an empty FIFO, which means an idle line for about
  0.1 s.
- This stops a key stream that started during Open from deleting text, moving the
  cursor or exiting before the first idle gap.

## 2. Hardware candidate
| Item | Value |
|---|---|
| Image | **KMOPR1.BIN**, 32 008 B |
| SHA-256 | `632ea054514fb0526a8296fd75c83e8b580319260ce3b1ae03e6a2ca6ab155a8` |
| CRC-32 | `0xC8408BB3` |
| Stripped ELF (`m68k-elf-rosco-strip -g`) | `754f732df842f4a6119570c9cc6e56ff106b8d1bcfcea7ca67344096d1972196` |
| Inputs | `git archive 74488d40` + the 14 FIO files (O3.1 `final_source_identities.sha256`); libraries built clean in the isolated tree |
| Layout | load 0x40000, run 0x2000, `_start` 0x2092; `.text` + `.data` 31 988 B, `.bss` 339 544 B (128 KiB staging, 128 KiB document, FAT handles and volume); `_end` 0x5CB60 |

**Startup and memory (analysed in O3):**
- The BSS overlaps the load area. This is safe because relocation copies the image
  before `__kinit` clears the BSS, and RELOC checks the stack top, `_end` and that
  source and destination are disjoint.
- Stack estimate [E]: about 1.9 KiB on the deepest Open path, about 2.1 KiB with an
  IRQ allowance, against the 32 KiB reserve. Not measured on hardware.

## 3. Offline validation [F] (O3.1 isolated tree)
| Suite | Result |
|---|---|
| `test-open` / `sanitize-open` | rc 0, 27 runs each |
| `test-fileio` / `sanitize-fileio` | rc 0, 71 cases each |
| `test` / `sanitize`, `test-diagnostics` / `sanitize-diagnostics` | rc 0 |
| `test-rxfix3` / `sanitize-rxfix3` | rc 0 |

**Further offline checks:**
- **Fixture cross-check:** the production `fileio.c` against the 18 O4 fixture
  files plus 3 path cases. All 21 match an independent Python reference.
- **HOLD negative control:** the new `test_open.c` built with the pre-O3.1
  `terminal.c` fails.

## 4. Hardware validation (FIO-O4, 2026-12-01)
**Setup:**
- rosco_m68k, MC68010 @ 10 MHz, 5 MiB RAM, firmware SD menu.
- Tera Term on COM6, 38400 baud, 8N1, no flow control, local echo off, 80×25.

| Test group | Result |
|---|---|
| S1–S8 (smoke tests: menu CRC, open, edit, dirty confirmation, failed open, repeated open, exit and relaunch) | **8/8 PASS** [O][L] |
| E1–E18 (all fixtures and path cases, including E10 TAB/NUL/DEL/0xE9 4/4) | **18/18 PASS** [O][L] |
| E19a (keys typed during the blocking Open are ignored) | **PASS** [O][L] |
| E19b (Delete held across the end of Open) | expected behaviour observed [I] |
| E19c (keys work after the idle gap) | **PASS** [O][L] |
| E7 load time of `MAX.TXT` (131 072 B) | **11 s** [O] (above the 5–10 s estimate; not a failure) |
| SD file inventory before and after the tests | no differences, owner-reported PASS [O]; the CSV inventories are not available |

**How the results were checked:**
- The SD menu printed `CRC-32=0xC8408BB3` on all three launches [L].
- The RX log `teraterm5.log` was replayed on an 80×25 screen model. Every result
  message, both CRCs and every status line match the expected values [L].
- No `Kilo68k: error`, reset or hang occurred.

**Procedural deviations** (none is a functional failure):
- D1 (S4): `x` was typed without the separate "any key" step, so the clean
  `FILE … - Ctrl-Q discards` line was not shown first. The clean line is shown
  elsewhere in the log.
- D2: one extra relaunch.
- D3: an extra reopen of MAX.TXT after E8.
- D4 (E10): the typo `NULL.TXT` correctly gave `CANNOT OPEN FILE`.
- D5 (E18): an extra Enter and Backspace.
- D6: a third MAX.TXT Open within E19.

**Limits of the evidence:**
- An RX log does not show keystrokes or timing. E19b relies on manual keyboard
  autorepeat and does not establish the serial HOLD boundary; the host tests cover
  that boundary.
- The file-level SD comparison cannot prove the absence of physical sector writes
  (FAT, FSINFO). The read-only guarantee rests on the source: no write callback is
  attached and only mode `"r"` is used.
- Not reported: the menu's RAM size and the Windows hash outputs. The on-board
  identity is confirmed by the menu CRC and the fixture CRCs.

## 5. Known limitations
- No Save, write, truncate, rename or delete; Ctrl-Q still discards the text.
- Documents are limited to printable ASCII and LF (no TAB, no 8-bit text) and to
  131 072 B after normalisation.
- Open blocks the editor:
  - about 11 s for a 128 KiB file [O];
  - keys typed meanwhile are discarded;
  - after Open, input (Ctrl-Q included) is ignored until the line has been idle for
    about 0.1 s.
- Firmware block reads cannot be interrupted.
- Fault injection (card removal, corrupted media) was not tested on hardware.
- No data CRC on the SD transfer.
- No flow control: sustained input faster than the editor still causes the fatal
  512-byte FIFO overflow (unchanged from M2.3).
- The hardware results apply to KMOPR1.BIN on the owner's board.

## 6. Evidence (outside Git, `/home/pavelk/rosco/kilo68k_diag/`)
| Bundle | Content | Manifest SHA-256 |
|---|---|---|
| `KILO68K_FIO0_AUDIT_2026-11-30` | file I/O capability audit | `562f722d4c9e3023172f2034fb7d5d3aedd2b7d2f02bfb909259943957b8e0f2` |
| `KILO68K_FIO_O1_2026-11-30` | `fileio.c` loading core | `ccac1602ea314cdf0da317ec5d051b9a064dc06a8cd16926aea3f9b6c96d791c` |
| `KILO68K_FIO_O2_2026-11-30` | interactive Open integration | `078377d1c7693375d0e60179d3cbf359d23cdef6857df51fc75b0f5b310cb1e6` |
| `KILO68K_FIO_O3_2026-11-30` | target, memory and stack analysis; O4 fixtures | `9f4e11083fdf8b4e131b670b0e8541193b824fcf36d1ba177a11b22df577dd39` |
| `KILO68K_FIO_O3_1_2026-11-30` | HOLD fix, KMOPR1.BIN, O4 guide | `4e2d71d2b4b6f49288f2153c4ded5464ac17a15184b07e49c788f86fb63776be` |
| `KILO68K_FIO_O4_CLOSE_2026-12-01` | hardware results, RX log, screenshots, log analysis | `7c0d25a551ff08aaf5955bbe22bc51acf30b5652cf79dc1329602a60d3255c02` |

## 7. Next development priority (not authorized)
- Save, only after write-path reliability is established. This needs a separate
  audit of the `fat_io_lib` write path and its failure behaviour.
- Do not assume safe FAT write semantics.
