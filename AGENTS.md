# AGENTS.md — rosco_m68k / Kilo Editor Port

## Project overview

This repository is a fork of the rosco_m68k project, maintained at:

- Fork: https://github.com/PavelKCZ/rosco_m68k
- Upstream: https://github.com/rosco-m68k/rosco_m68k
- Local repository: `~/rosco/rosco_m68k`
- Development branch: `feature/kilo-editor`
- Base commit: `78fcb15`

The task is to port the original Kilo text editor by antirez to the rosco_m68k single-board computer.
This is a hobby retrocomputing project: keep technical accuracy, safety and reproducibility, but
avoid unnecessary process.

**Target hardware: Motorola MC68010 CPU at 10 MHz, 5 MiB RAM.**

The project includes a custom POSIX-like `libtermios 1.0` library, integrated into the software build
system and validated on real hardware.

Read `docs/KILO_PORTING_CONTEXT.md` before making changes related to the Kilo port.

## Current state — M2.3 FINAL + library maintenance LA0–LA3 + read-only file Open FIO0–FIO-O4 (2026-12-01)

- Kilo68k (`code/software/kilo68k/`) is an editor with a 128 KiB gap buffer (131072 bytes including
  line separators) and RX servicing fixes RXFIX1–RXFIX3.
- **Read-only Open** (Ctrl-O) replaces the document with a text file from the SD card:
  - the FAT volume is mounted read-only (no write callback);
  - the replacement is transactional;
  - CRLF/CR are normalised to LF;
  - only 0x20–0x7E and LF are accepted;
  - raw and document CRC-32 values are shown.
- **Save is not implemented**, and neither are write, truncate, rename or delete. Ctrl-Q discards the
  text.
- Technical references:
  - `docs/KILO_M23_FINAL_CHECKPOINT.md` (editor, historical M2.3 record);
  - `docs/KILO_LIBS_LA_CHECKPOINT.md` (library build fix and current library state);
  - `docs/KILO_FIO_OPEN_CHECKPOINT.md` (read-only Open);
  - `code/software/kilo68k/README.md`.
- Library maintenance is technically complete:
  - The libs build recreates archives from exact member lists (LA1/LA1.1).
  - The working-tree installation `code/software/libs/build/` was rebuilt cleanly and verified (LA2).
- Git: branch `feature/kilo-editor`, pushed to the fork. The M2.3 code baseline is
  `4d69549dace18da88acfa5211e3592a69b9f6bca`; the library maintenance and the FIO Open commits are
  on top of it. The current resume document in `/home/pavelk/rosco/` records the current HEAD,
  the remote state and the expected working-tree state.

### Verified build identities

| Build | Image | Status |
| --- | --- | --- |
| Clean Source Build of the FIO Open commit (committed sources, libraries built from them) — **normal development baseline** | **KMOPR1.BIN**, 32008 B, SHA-256 `632ea054514fb0526a8296fd75c83e8b580319260ce3b1ae03e6a2ca6ab155a8`, CRC-32 `0xC8408BB3`; stripped ELF `754f732df842f4a6119570c9cc6e56ff106b8d1bcfcea7ca67344096d1972196` | FIO-O4 hardware validation (operator-performed, RX-log corroborated): S1–S8 8/8, E1–E18 18/18, E19a/E19c PASS |
| Clean Source Build of M2.3 (before Open) | 9736 B, SHA-256 `c92fc8dc6b257ff7d7844c4559dc31c70bd2061088510073b85446e1ca44f1bc`, CRC-32 `0xCF2C576F` | reproducible; basic hardware smoke test 8/8 PASS (`KMLA2.BIN`, LA3, operator-reported) |
| Historical Reference Reproduction (M2.3 sources, plus the archived historical `libm.a`) | **KM23R3.BIN**, 9736 B, SHA-256 `3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389`, CRC-32 `0xF554075B` | comprehensive M2.3 hardware validation (12/12) |

The historical contaminated `libm.a` (1928814 B, SHA-256
`61a037e79359bd492ed2677566c49decf7cf015592517ba50fc9caea89f48acb`) is no longer installed. It is
preserved outside Git only as historical reproduction and rollback evidence. Use it only for an
explicitly authorized historical reproduction, and never add it to Git.

### Validation actually performed

**Offline:**
- M2.3: host C tests 96/96 and SYNCFIX2 sender tests 47/47 (143/143); CAP128 tools 18/18.
- FIO Open:
  - `test-open` and `sanitize-open`, 27 runs each;
  - `test-fileio` and `sanitize-fileio`, 71 cases each;
  - all earlier host suites rc 0;
  - the fixture cross-check 21/21.

**Hardware (operator, real MC68010):**
- KM23R3 12/12 PASS: H3-C1–C10, DIAG1 Stage 1, CAP128 (128 KiB fill, gap moves of 131072 and
  65472 B), zero detected data losses.
- The clean image `KMLA2.BIN` passed a basic smoke test 8/8: startup, editing, navigation, short
  paste, gap moves, autorepeat, exit and relaunch. No log or screenshots were provided; this does not
  repeat the comprehensive M2.3 validation.
- `KMOPR1.BIN` (FIO-O4):
  - S1–S8 8/8, E1–E18 18/18 (E10 4/4), E19a and E19c PASS; E19b informative;
  - results corroborated by the RX log;
  - the E7 load time of 11 s and the SD-card file comparison are owner-reported (no CSV
    inventories);
  - a file-level comparison does not prove that no sector was written.

**Library builds:** isolated builds and the working-tree installation are code-identical to the
clean reference; Kilo68k built against them reproduces the clean image and stripped ELF.

**Limits:**
- Content is checked via screens, CRC-32 values and a host model, not a direct RAM read.
- No flow control; the 512-byte RX FIFO overflow is fatal.
- Maximum throughput and DUART overrun were not measured.
- SD fault injection (card removal, corrupted media) was not tested on hardware.

### Historical and separate context

- M3.1 (read-only SD/FAT profile, `docs/KILO_M31_H1_D3_G1_FINAL_CHECKPOINT.md`) is separate
  from the editor. Its full manual audit is CONDITIONAL; its H1-D3-H1 hardware smoke test
  passed per operator report.
- `docs/KILO_F3_CHECKPOINT.md` and other older checkpoints are historical; their status
  statements and next-step lists are not current state and not authorization.
- D07 (D07-E2-H1) is CLOSED.

## Next development priorities (not yet authorized)

1. Write-path audit of `fat_io_lib`/`libsdfat` (FAT and directory updates, failure behaviour,
   power loss), before any Save design.
2. Save implementation only after write-path reliability is established.

Do not assume working POSIX file operations or safe FAT write semantics.

## Development principles

1. Make small, incremental, reviewable changes.
2. Inspect existing code, headers, Makefiles, and firmware APIs before proposing implementations.
3. Reuse existing rosco_m68k libraries and firmware interfaces wherever possible.
4. Do not introduce curses, ncurses, terminfo, or other large dependencies without explicit approval.
5. Do not replace or substantially rewrite the existing `libtermios 1.0` implementation without explicit approval.
6. Do not modify unrelated parts of the repository.
7. Do not delete existing source files, test programs, archives, or backups without explicit approval.
8. Explain significant architectural decisions and trade-offs before implementing them.
9. Never claim that hardware functionality has been verified unless the user has actually tested it on the physical board.
10. Keep process proportional to risk: prefer technically coherent small changes, targeted tests and
    short reports; do not add formal approval stages without a technical reason.

## Project Language Policy

All new or updated project material must be in English:

- documentation, README files, user and developer guides;
- source code comments, assembly comments, Makefile comments;
- Python comments and docstrings, test descriptions;
- build and diagnostic messages, user-facing application messages;
- AI agent and developer instructions;
- Git commit messages.

Communication with the owner may be in Czech. Historical evidence stays authentic and is never
rewritten only to meet this policy. Do not translate upstream rosco_m68k sources wholesale.

## Build and target constraints

- Primary hardware target: MC68010.
- Compiler toolchain: m68k-elf-rosco GCC 13.3.1, vasm 1.9d (verified 2026-11-30); check tool
  versions outside the repository so that no stray output files are created in it.
- The project is a freestanding embedded environment, not a full POSIX operating system.
- Do not assume that standard Unix system calls are available.
- Inspect actual compiler flags and linker scripts before modifying build configuration.
- Preserve compatibility with the existing rosco_m68k build system.
- Do not assume that successful compilation proves runtime correctness.

### Build modes

Both modes use a new, empty isolated directory under `/tmp`, build the libraries inside that tree
(`make -C <tree>/code/software/libs all install`) and then the application
(`make -C <tree>/code/software/kilo68k ROSCO_M68K_DIR=<tree>`). Never build in the working tree
and never depend on the working tree's installed `code/software/libs/build/` for evidence builds.

- **Development Build** — for an authorized development task: extract the appropriate committed
  baseline with `git archive`, then overlay only explicitly identified, task-related working files.
  Record the source inputs (paths and SHA-256) and the build configuration. Never silently include
  unrelated working-tree changes.
- **Committed Tree Verification** — for verification of a committed revision: `git archive` of the
  exact commit, without any working-tree overlay.

Use cleanly built libraries; this is the normal baseline. A historical reference reproduction
with the archived historical `libm.a` is an explicit exception that needs authorization and must be
documented as such.

Library build notes (details in `docs/KILO_LIBS_LA_CHECKPOINT.md`):
- for a fresh library installation run `make clobber`, `make all` and `make install` as
  sequential commands (or joined with `&&`), not as one combined make invocation;
- header and compiler-flag dependencies are not tracked;
- `librosco_m68k.a` contains only the no-float printf, so link order decides which printf
  is used.

Within an approved development task, relevant builds and offline tests do not need separate
authorization.

## Existing libtermios 1.0

Library location:

`code/software/libs/src/termios/`

Important files:

- `termios.c`
- `include/termios.h`
- `include.mk`
- `README.md`
- `API.md`
- `LIMITATIONS.md`
- `INSTALL.md`
- `TEST_REPORT.md`

The library supports canonical and noncanonical terminal input, including tested VMIN/VTIME behavior.

The completed library passed 78 out of 78 test scenarios on real MC68010 hardware.

Treat this as the established baseline. Investigate integration problems before changing the library itself.

## Kilo porting strategy

The goal is a minimal, functional port of the original antirez Kilo editor, without curses or ncurses.
Terminal input/output, screen refresh, in-RAM editing (M2.3) and read-only file Open (FIO) are
implemented. Remaining areas:

- File saving via the existing MicroSD/FAT facilities, only after a write-path audit; inspect
  `sdfat.h`, `fat_filelib.h` and their implementations before choosing an API.
- Further editor features only when needed.

Prefer a working minimal editor over adding advanced features prematurely.

At 38400 baud, full-screen refreshes are slow (host-measured editor cycle with a full screen is about
0.6 s per 64-byte input batch). Measure performance before implementing redraw optimizations.

## Testing

- Test changes incrementally.
- Separate build verification from hardware verification.
- Record compiler diagnostics and test outcomes accurately.
- The user performs physical hardware testing.
- Typical serial setup: Windows host, COM6, 38400 baud, 8N1, Tera Term (DELETE and Ctrl-Q as in PuTTY).
- Do not report a test as PASS unless there is actual evidence.
- Preserve reproducible test procedures.
- Re-run tests only when their relevant inputs changed; otherwise cite the earlier evidence by identity.

## Git workflow

- Work on `feature/kilo-editor`.
- Keep `develop` as the established integration baseline.
- Do not stage, commit, push, merge, rebase, reset, or force-push without explicit user approval.
- Never push to the upstream repository.
- Review changes before staging or committing; stage by explicit path, never `git add .`.
- Write commit messages in English; add no Co-Authored-By or other trailers unless the owner approves.
- Do not include generated object files, binaries, logs, temporary files, or backups in commits unless explicitly requested.
- The working tree deliberately contains unrelated uncommitted files (M3.1 and D07 evidence, senders,
  checkpoints, and the working version of `docs/KILO_DEVELOPMENT_CHECKPOINT.md`). Preserve them;
  never clean, revert, stash or tidy the working tree automatically.

## Collaboration

- Communicate with the user in Czech unless requested otherwise.
- Prefer precise, verified information over speed.
- Explain the next proposed action before making significant changes.
- Ask for confirmation when a change could affect existing working functionality.
- Clearly distinguish verified facts, assumptions, and proposals.
