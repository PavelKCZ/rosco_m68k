# Kilo68k — checkpoint for resuming after a restart

## Current state — M2.3 FINAL (as of 2026-11-29)

- **Stage M2.3 is complete and hardware-validated**: a RAM-only editor with a
  128 KiB gap buffer and the RX servicing fixes RXFIX1–RXFIX3. Reference image
  **KM23R3.BIN** (9736 B, SHA-256
  `3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389`, CRC-32
  `0xF554075B`). Offline RXFIX3 143/143 PASS; KM23R3 12/12 HW PASS VERIFIED
  (H3-C1–C10, DIAG1 Stage 1, CAP128), zero detected data losses. Details, evidence
  limitations and the checksums of the permanent archives:
  [KILO_M23_FINAL_CHECKPOINT.md](KILO_M23_FINAL_CHECKPOINT.md).
- **Git state as of 2026-11-30**: the M2.3 changes were prepared as three commits
  (code, SYNCFIX2 test sender, documentation) on the branch `feature/kilo-editor`
  on top of commit `6b55ee2`; this document is part of the documentation commit.
- **Next stage (not started, not authorized)**: a read-only audit of the file
  operations available on rosco_m68k, then the design of a safe read-only file
  open; file writing only later.
- The latest M3.1 state is recorded in
  [KILO_M31_H1_D3_G1_FINAL_CHECKPOINT.md](KILO_M31_H1_D3_G1_FINAL_CHECKPOINT.md)
  (full manual audit CONDITIONAL); D07 remains closed. The M2.2-A sections below are
  historical records, not the current state or an authorization.

## Historical checkpoint M2.2-A

Written 2026-11-11, updated 2026-11-12 after confirmation of HW Tests 01–07-B.
This document records the development state and the scope of hardware verification stated below.

## Most important next step (historical, M2.2-A)

**M2.2-A HW Tests 01, 02-A, 02-B, 03, 04-A, 04-B, 04-C, 05-A, 05-B,
05-C1, 05-C2, 06-A, 06-B1, 06-B2, 06-C1, 06-C2, 07-A and 07-B: PASS — confirmed by the user
on real hardware.**
The recorded tests are complete. Now wait for further instructions; without further
instruction, do not proceed with broader testing, implementation of further stages, or a commit.

## M2.2-A HW Test 01 — PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM. Terminal: PuTTY.

The user confirmed:

- The editor starts and the screen and status lines are rendered correctly.
- The cursor remains visible while typing.
- The sequence `abcd` → Left twice → `X` produces exactly `abXcd`.
- The cursor is visibly immediately after `X`, before `c`.
- The status shows **Length 005/256, Cursor 003, View offset 000**.

**Assessment: PASS for this scenario.** This does not close the whole of M2.2-A nor
confirm the other scenarios: filling to 256 characters, scrolling,
parser recovery and terminal exit/restore are not verified by this test.
Deletion has a separate record in HW Test 02 below.

### Reproducible procedure of the completed HW Test 01

1. Connect PuTTY: Windows, COM6, 38400 baud, 8N1, flow control **None**,
   local echo **Off**, terminal **80×25**.
2. On the real rosco_m68k test board, **MC68010 with 5 MB of physical RAM**,
   upload and run the existing file
   `code/software/kilo68k/kilo68k.bin` using the usual rosco_m68k procedure.
3. Verify the editor title, the status information, the help line, the persistent
   RAM ONLY warning, and a visible cursor in the empty editing row 5.
   The status starts at Length 000, Cursor 000, View offset 000.
4. Type `abcd`.
5. Press the Left arrow twice.
6. Type `X`.
7. Verify the text **`abXcd`**, with the cursor immediately after `X` (before `c`).
   Expected status: Length 005, Cursor 003, View offset 000;
   physical cursor position row 5, column 4.
8. **Stop here and report the result before proceeding further.** State the
   actual text, the cursor position, any deviations and the terminal used.
   The user confirmed the result; the PASS record is given above.

A detailed broader plan is in `code/software/kilo68k/README.md`, but the current
first test is already complete and further work awaits instructions. Ctrl+Q is available
as an immediate exit that discards the RAM text; it is not part of the first
editing test required above.

## M2.2-A HW Test 02 — deletion

Results recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.

### HW Test 02-A — Backspace: PASS

- Initial text: `abcde`.
- Procedure: Left twice, then Backspace.
- Confirmed result: **`abde`**.
- Confirmed status: **Length 004/256, Cursor 002, View offset 000**.

### HW Test 02-B — Delete in PuTTY: PASS

- Terminal: PuTTY.
- Initial text: `abcde`.
- Procedure: Left twice, then Delete.
- Confirmed result: **`abce`**.
- Confirmed status: **Length 004/256, Cursor 003, View offset 000**.

### Observation in Tera Term — cause not determined

Delete behaved like Backspace. The exact bytes sent have not yet been
captured. This observation confirms neither a defect in the editor implementation nor
a specific cause on the terminal side. Without capturing the bytes, the cause cannot
be settled; no change to the application or the libraries has been made.

PASS applies to the scenarios described above; this is not a complete verification of all deletion
positions or capacity boundaries, nor a closure of the whole of M2.2-A. Wait for further instructions.

## M2.2-A HW Test 03 — Home and End: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM. Terminal: PuTTY.

- Home correctly moves the cursor to the start of the editable line.
- End correctly moves the cursor to the end of the editable line.
- Both keys work correctly: **PASS**.

The exact status line values were not separately recorded for this test;
they are not presented as independently captured results. The test does not confirm closure
of the whole of M2.2-A. Wait for further instructions.

## M2.2-A HW Test 04-A — horizontal scrolling to the right: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

Procedure:

1. Start the editor with an empty line.
2. Enter exactly 85 ASCII characters `a`.
3. Observe the status line and the physical cursor.

Confirmed results:

- **Length 085/256, Cursor 085, View offset 006**.
- The cursor remained visible on the editable line.
- No line wrapping occurred.

**Assessment: PASS.** Horizontal scrolling to the right beyond the boundary of the 80-column
terminal works correctly in this test. The result does not confirm scrolling
to the left, the 256-character capacity boundary, or other unrecorded scenarios.
Wait for further instructions.

## M2.2-A HW Test 04-B — viewport return to the start: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM. Terminal: PuTTY.

- Initial state: **Length 085/256, Cursor 085, View offset 006**.
- Action: press Home once.
- Observed state: **Length 085/256, Cursor 000, View offset 000**.
- The cursor returned to the start of the editable line.

**Assessment: PASS.** The horizontal viewport correctly returns to offset 000 when navigating to the start
of a long line. The test confirms the return using
Home, not all variants of scrolling to the left nor closure of the whole of M2.2-A.
Wait for further instructions.

## M2.2-A HW Test 04-C — return to the end of a long line: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM. Terminal: PuTTY.

- Initial state: **Length 085/256, Cursor 000, View offset 000**.
- Action: press End once.
- Observed state: **Length 085/256, Cursor 085, View offset 006**.
- The cursor returned to the end of the editable line.

**Assessment: PASS. HW Tests 04-A, 04-B and 04-C all PASS.** Horizontal
scrolling and Home/End navigation across the boundary of the 80-column viewport are
verified for the tested 85-character line. This result does not confirm other
lengths, all navigation methods, or closure of the whole of M2.2-A.
Wait for further instructions.

## M2.2-A HW Test 05-A — reaching the 256-character capacity: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

Procedure:

1. Start kilo68k with an empty buffer.
2. Enter exactly 256 ASCII characters `a`.

Observed results:

- **Length 256/256, Cursor 256, View offset 177**.
- The cursor remains visible at the end of the editable line.
- No line wrapping occurred.

**Assessment: PASS.** The editor successfully reached the maximum capacity of 256 characters
without any observed display or cursor error. Rejection of the 257th character is not
verified by this test; it has a separate record in HW Test 05-B below.
This is not a closure of the whole of M2.2-A.
Wait for further instructions.

## M2.2-A HW Test 05-B — rejection of insertion beyond capacity: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

Initial state:

- The buffer contains exactly 256 ASCII characters `a`.
- **Length 256/256, Cursor 256, View offset 177**.

Action: attempt to insert one more ASCII character `X`.

Observed results:

- **Length 256/256, Cursor 256, View offset 177** — unchanged.
- The editor remained functional.
- Diagnostic message: `FULL - insertion rejected; text and cursor unchanged`.

**Assessment: PASS.** The editor correctly rejected insertion beyond the 256-character capacity
and preserved the observed editor state. **HW Tests 05-A and 05-B both PASS.**
This scenario verifies rejection with the cursor at the end of a full line;
it does not confirm rejection at all other positions nor closure of the whole of M2.2-A.
Wait for further instructions.

## M2.2-A HW Test 05-C — freeing space and inserting again: PASS

Final results recorded 2026-11-12 based on the user's explicit
confirmation. Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

### HW Test 05-C1 — Backspace from a full line: PASS

- Initial state: **Length 256/256, Cursor 256, View offset 177**.
- Action: press Backspace once.
- Observed state: **Length 255/256, Cursor 255, View offset 177**.
- The cursor remained visible.

### HW Test 05-C2 — insertion after freeing space: PASS

- Initial state: **Length 255/256, Cursor 255, View offset 177**.
- Action: insert one ASCII character `X`.
- Observed state: **Length 256/256, Cursor 256, View offset 177**.
- The character `X` was accepted and was visible at the end of the line.

**Summary: HW Tests 05-A, 05-B, 05-C1 and 05-C2 all PASS.** In the tested
scenarios, the editor correctly handles the 256-character capacity limit, rejects
further insertion, and accepts input again after space is freed.
**These hardware observations do not constitute a formal proof of memory
safety.** They do not confirm all editing positions nor closure of the whole of M2.2-A.
Wait for further instructions.

## M2.2-A HW Test 06 — editing a long line with active scrolling: PASS

Results recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

### HW Test 06-A — initial long line: PASS

- Entered 85 ASCII characters `a`.
- Confirmed status: **Length 085/256, Cursor 085, View offset 006**.
- Cursor visible, no line wrapping.

### HW Test 06-B1 — moving left: PASS

- Action: press Left ten times.
- Confirmed status: **Length 085/256, Cursor 075, View offset 006**.
- The cursor remained visible.

### HW Test 06-B2 — insertion with a scrolled viewport: PASS

- Action: insert `X` at cursor position 75.
- Confirmed status: **Length 086/256, Cursor 076, View offset 006**.
- `X` is visible, with the cursor immediately after it.

### HW Test 06-C1 — Backspace: PASS

- Action: press Backspace once.
- Confirmed status: **Length 085/256, Cursor 075, View offset 006**.
- `X` removed, cursor visible.

### HW Test 06-C2 — Delete: PASS

- Action: press Delete once.
- Confirmed status: **Length 084/256, Cursor 075, View offset 006**.
- One character `a` removed.

**Summary: HW Tests 06-A, 06-B1, 06-B2, 06-C1 and 06-C2 all PASS.**
Editing and navigation within a long line with active horizontal scrolling
work correctly in the tested scenarios. This is not a verification of all positions nor
closure of the whole of M2.2-A. Wait for further instructions.

## M2.2-A HW Test 07-A — exit via Ctrl+Q: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, 38400 baud, 8N1.

- Initial state: **Length 084/256, Cursor 075, View offset 006**.
- Action: press Ctrl+Q once.

Observed results:

- The Kilo68k editor exited.
- Control returned to the rosco_m68k firmware.
- The system performed a warm boot.
- No program hang was observed.

**Assessment: PASS. A warm boot is the expected platform behaviour after a program
exits, not a fault.** This test alone does not confirm that terminal
input and output work after the warm boot; the subsequent response to Enter is recorded
separately in HW Test 07-B below.
This is not a separate verification of all terminal restore steps nor closure of the whole of
M2.2-A. Wait for further instructions.

## M2.2-A HW Test 07-B — firmware response after warm boot: PASS

Result recorded 2026-11-12 based on the user's explicit confirmation.
Hardware: real rosco_m68k, MC68010 CPU, 5 MB physical RAM.
Terminal: PuTTY, COM6, 38400 baud, 8N1.

- Precondition: Kilo68k was exited using Ctrl+Q and the rosco_m68k
  performed the expected warm boot.
- Action: after the warm boot, press Enter in PuTTY.
- Observed result: the rosco_m68k firmware responded correctly to Enter.

**Assessment: PASS for the verified terminal interaction. HW Tests 07-A
and 07-B both PASS.** Kilo68k exits via Ctrl+Q, the platform performs
the expected warm boot, and the firmware serial input remains functional afterwards,
as confirmed by the response to Enter.

This result does not mean that all terminal settings or all of their restore steps
have been independently verified. This is not a closure of the whole of M2.2-A.
Wait for further instructions.

## Repositories and branch

- Working repository: `/home/pavelk/rosco/rosco_m68k` (`~/rosco/rosco_m68k`).
- Fork / origin: `https://github.com/PavelKCZ/rosco_m68k`.
- Upstream rosco: `https://github.com/rosco-m68k/rosco_m68k`.
- Verified current branch: `feature/kilo-editor`.
- HEAD: `b67ae1d38e48e4ff185305be3adad7315795265b`.
- Last commit: `feat(kilo): add hardware-validated M2.1 terminal prototype`.
- The local reference `origin/feature/kilo-editor` points to the same commit.
  The user confirmed that the M2.1 push was completed; the remote server was not
  contacted while writing the checkpoint.
- `develop` is the integration baseline; do not change it or merge into it.
- The original antirez Kilo is kept separately in `/home/pavelk/rosco/kilo-upstream`,
  analysed commit `323d93b29bd89a2cb446de90c4ed4fea1764176e`.
  The original checkout is not modified.
- Before continuing, read `AGENTS.md`, `docs/KILO_PORTING_CONTEXT.md`,
  this checkpoint and the READMEs of both applications. Communicate in Czech.

## Completed milestones (historical, as of M2.2-A)

### libtermios 1.0

Stable baseline in `code/software/libs/src/termios/`. **78/78 scenarios
passed on real MC68010 hardware.** It supports both canonical and noncanonical
input and verified VMIN/VTIME behaviour. These are software handles over the firmware
character-device API, not Unix descriptors. Do not change the library for the sake of
editor integration. This verification does not prove the correctness of the new editor.

### M2.1 — serial terminal prototype

Completed, built, hardware-validated by the user and committed as
`b67ae1d` (full hash above). Application: `code/software/kilo_terminal_test/`.
Confirmed: rendering, ordinary characters and hex dump, arrow keys, special keys
(without an individual inventory), Ctrl+A/B/C/P as 01/02/03/10, q/Q as 71/51,
exit by an actual byte 11 via Tera Term and by Ctrl+Q in PuTTY. A normal
exit was followed by the expected firmware/reset behaviour. Details are in the M2.1
README. M2.1 was not changed during M2.2-A or while saving the checkpoint.

## Approved M2.2 architecture

- Separate application `code/software/kilo68k/`; M2.1 remains the reference test.
- Preserve the Kilo concepts: text lines, explicit lengths, a logical cursor,
  a viewport and ANSI rendering. Do not adopt upstream unchanged.
- Separate a small terminal module from the editor; the main loop has a common cleanup.
- No curses, Unix ioctl, signals, atexit, or assumption of a full POSIX runtime.
- Static memory and bounded buffers; do not add a heap merely because of larger RAM.
- The approved and implemented stage **M2.2-A is a single line / 256 characters only**.
- The architecture plan subsequently considered a multiline stage B (64×256),
  navigation C and robustness/closure D. These further stages are not currently an authorization
  to implement. Do not start them without a new approval.
- No file open/save and no FAT/MicroSD in M2.2-A. Future saving
  needs its own write-safety analysis: the existing FAT flush/close
  do not propagate all errors, and upstream truncate+write is not a safety guarantee.
- Upstream has unchecked malloc/realloc, a dependency on memmove, and defects in
  length/render updates or cursor movement. The adaptation avoids them;
  stable libraries are not fixed or rewritten as part of the editor.
- The upstream BSD 2-Clause copyright, conditions and disclaimer are preserved
  in the application LICENSE; include it also with distributed binaries.

## Confirmed hardware and memory

The user explicitly confirmed: **base configuration 1 MB of physical RAM,
expanded 5 MB; the current MC68010 test board has 5 MB**. This is not an estimate
derived from the linker script. Physical RAM capacity is not the size of memory available
to the application. For future larger allocations, inspect the firmware report, linker,
startup, stack and map.

The current build uses the existing serial linker script
`libs/build/lib/ld/serial/hugerom_rosco_m68k_program.ld`, a base RAM region of
1 MB, load address 0x40000 and run address 0x2000. The startup sets the stack according to
SDB_MEMSIZE. The _STACK_SIZE symbol by itself is not a stack collision check;
without libheap its 32KiB reserve is not activated. The script does not automatically expose the expanded 5 MB
to all application sections. The prototype is small and static;
practical 1 MB compatibility is maintained, but it has not been tested on the board.

The RAM facts are recorded here and in the README of the new application. The original
`docs/KILO_PORTING_CONTEXT.md` remains unchanged in this session.

## M2.2-A implementation (historical)

All nine new application files are on disk, not yet tracked by Git:

| File under `code/software/kilo68k/` | Purpose |
| --- | --- |
| `main.c` | Static document, main loop, single cleanup path |
| `terminal.c` | libtermios initialization/restore, parser, checked writes |
| `terminal.h` | Terminal API and key codes |
| `editor.c` | Editing operations, viewport, bounded ANSI frame |
| `editor.h` | Editor state, length and limits |
| `Makefile` | Existing build conventions, CPU/ARCH/TUNE 68010 |
| `.gitignore` | Ignores o/elf/bin/dis/map/sym |
| `README.md` | Functionality, limits, build, host tests and broader HW procedure |
| `LICENSE` | Original upstream BSD 2-Clause licence |

Functionality:

- Single line: at most 256 printable ASCII characters 20–7E, a 257 B array.
- Explicit length/cursor/offset; NUL preserved. A full line rejects insertion
  without changing the text, length or cursor and displays FULL.
- Left/Right, Home/End, Backspace (both 08 and 7F) and forward Delete.
- Enter, Tab, Up/Down, other controls and non-ASCII are not inserted.
- Fixed 80×25, editing on row 5, horizontal scrolling; status on rows 7–8,
  help on row 24, RAM-only warning on row 25. Visible cursor while waiting.
- No redraw on timeout. The static output frame is 384 B.
- Ctrl+Q (11) immediately exits the application and discards the text; 1C is not a substitute for Ctrl+Q.
- Bind handle 0 → firmware device 0; save attributes, cfmakeraw,
  VMIN=0/VTIME=1, TCSANOW. Interactive I/O only via rosco_termios_read/write.
- Checking of partial/zero/error writes; cleanup, even on errors,
  attempts the cursor, restoration of the saved attributes and unbind. It does not save the screen.
- No dynamic allocation, memmove, large automatic arrays or file I/O.

## Last build and host verification (historical, M2.2-A)

Performed before the checkpoint; nothing was rebuilt while saving the checkpoint:

```sh
make -C code/software/kilo68k clean
make -C code/software/kilo68k CPU=68010
```

Both commands exited with 0. m68k-elf-rosco GCC 13.3.1 (20240927), final
compilation/linking without diagnostics. Existing libraries linked,
local EXTRA_LIBS = `-ltermios -lm` (__errno); the libraries are not rebuilt.
The first attempt caught an unrecognized fall-through comment in the Backspace branch;
the comment was fixed without changing the logic, and the subsequent clean build passed.

| Item | Latest size |
| --- | ---: |
| `kilo68k.bin` | 6132 B |
| `kilo68k.elf`, including debug information | 48900 B |
| text | 6118 B |
| data | 4 B |
| BSS | 16412 B |

`_end = 0x7810`. A large part of BSS is startup and libtermios. ELF without unresolved
symbols, without heap/FAT/memmove. BIN compared against the ELF load segments: it matches.
SHA-256 of the existing BIN:
`1f567bc9ff638705d0cc6fe7e7c605f4deb7c86af99abc35ee92f456a94e0535`.
The build artefacts are on disk and ignored; do not delete them when resuming the session.

The temporary host harness `/tmp/kilo68k-review/check.c` with a mock termios API
tested the actual application sources. **After a restart, /tmp may not exist**;
neither the harness nor its binary can be relied on as permanent project files.
Recorded result before the checkpoint:

- All lengths 0–256 and all cursor positions passed for insertion, Backspace
  and Delete against a reference text; including the boundaries 0, 1, 255, 256 and FULL.
- Checks of NUL, length/cursor/offset, scrolling and output position passed.
- CSI/SS3, incomplete, unknown, malformed and long sequences, repeated
  ESC, timeouts, Ctrl+Q during recovery and ignoring of 1C/CR/Tab passed.
- Simulated bind/getattr/setattr/read/write/restore/unbind errors,
  partial/zero writes and the absence of redraw on timeout passed.
- AddressSanitizer and UBSan reported no findings. The first run could not complete
  LeakSanitizer due to the ptrace environment; a repeated run with
  `ASAN_OPTIONS=detect_leaks=0` passed. It cannot be claimed that LeakSanitizer passed.
- Static review found no blocking defect. These results are not hardware
  tests nor a guarantee of correctness on the MC68010.

## Known terminal limitations

- Tera Term 5.6.1: in M2.1 the user observed 1C instead of 11 on Ctrl+Q,
  with both the Czech and US Windows layouts and flow control None. The exact cause
  in the terminal or configuration is unknown; do not attribute it to a specific component.
  PuTTY Ctrl+Q worked; a binary byte 11 sent via Tera Term also worked.
  Use PuTTY for the first M2.2-A test. No workaround and no change to libtermios.
- The parser has 16 B after the introducer, one timed read per call.
  After an incomplete/malformed/oversized CSI/SS3 it discards up to a final byte 40–7E
  or a new ESC. It may therefore consume the first following ordinary letter
  as the terminator. An ESC with a delay of at least 0.1 s restores normal input.
- Another ESC restarts the parser; Ctrl+Q has priority in all states.
  Other ESC families are discarded until an idle delay; later bytes are new input.
- No support for modified keys, Alt, UTF-8, OSC/DCS or bracketed paste.
- VTIME depends on the running firmware 100Hz timer. Fast-paste throughput
  and responsiveness on the real board have not been measured.
- What is restored are the software attributes after bind and the cursor visibility, not the UART
  configuration, Windows settings or the original screen contents. On reset,
  power loss or a firmware I/O fault, cleanup is not guaranteed.

## Git state and constraints for the follow-up session (historical, 2026-11-12)

At the time of writing the checkpoint there are no modifications of tracked files and no staged
changes. Untracked are the nine application files listed above and, newly,
`docs/KILO_DEVELOPMENT_CHECKPOINT.md`. The changes are **local only**; neither M2.2-A
nor this checkpoint is committed or pushed. Ignored artefacts
remain on disk. Before further work, re-verify the branch and `git status`;
do not overwrite any new user changes.

- Without explicit approval, do not stage, commit, push, merge,
  reset or rewrite history. Never push to the upstream repository.
- Do not change M2.1, libtermios, the firmware, stable libraries or the global build
  without separate explicit consent; preserve the M2.2-A implementation for now.
- Do not delete sources, backups or generated files.
- Do not implement multiple lines, file operations, FAT writes, highlighting or
  search. HW Tests 01, 02-A, 02-B, 03, 04-A, 04-B, 04-C, 05-A, 05-B, 05-C1 and 05-C2
  and further 06-A, 06-B1, 06-B2, 06-C1, 06-C2, 07-A and 07-B are recorded as PASS;
  wait for further instructions.
- Hardware tests are performed by the user. Do not mark scenarios that were not performed as PASS.

This document was created as the only change of this checkpoint operation;
`AGENTS.md`, the original context, the applications and their artefacts remained unchanged.
