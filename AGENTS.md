# AGENTS.md — rosco_m68k / Kilo68k

## Project overview

This repository is a fork of the rosco_m68k project:

- Fork: https://github.com/PavelKCZ/rosco_m68k
- Upstream: https://github.com/rosco-m68k/rosco_m68k
- Local repository: `~/rosco/rosco_m68k`
- Development branch: `feature/kilo-editor` (integration baseline: `develop`)

Kilo68k is a port of antirez's Kilo text editor to the rosco_m68k single-board computer,
without curses. **Target hardware: Motorola MC68010 CPU at 10 MHz, 5 MiB RAM.**

This is a personal hobby retrocomputing project, not a safety-critical or formally audited
system. Aim for a practical, working editor; keep process light (see "Development
methodology").

Background reading for the port: `docs/KILO_PORTING_CONTEXT.md`, `code/software/kilo68k/README.md`.

## Current state (initial baseline, 2026-12-17)

This section is the baseline as of 2026-12-17. Once the living development checkpoint in `docs/`
exists (created in Stage 1), that checkpoint is the authoritative source of evolving project
status; this file stays a stable instruction document and is not edited after every milestone.

Kilo68k (`code/software/kilo68k/`) is a working standalone editor:

- **Editing:** 128 KiB gap buffer (131072 B including line separators), full-screen redraw
  over serial, RX servicing fixes RXFIX1–RXFIX3; `libtermios 1.0` for terminal I/O.
- **Open (Ctrl-O):** read-only SD/FAT load. Transactional replacement of the document;
  CRLF/CR normalised to LF; only 0x20–0x7E and LF accepted; raw and document CRC-32 shown.
- **Save As (Ctrl-W; Ctrl-S on an unnamed document):** creates a **new** file only
  (`fl_fcreate`). The write callback fences every LBA and reads back every written sector;
  the file is verified after a fresh SD initialisation and a read-only attach. A preflight
  disk-full refusal writes nothing; disk exhaustion after writing began keeps a reported
  partial file. **Not transactional and not power-loss safe.**
- **Not implemented:** overwriting an existing file (Ctrl-S on a named document reports
  `OVERWRITE NOT SUPPORTED YET`), rename, delete, truncate.
- **FAT library (`code/software/libs/src/sdfat`):** hardened filename handling, exclusive
  file creation and directory growth by the full cluster run (commits `c3f0337`, `d13c798`,
  `8061649`).
- **Development emulator:** Rosco Development Emulator (MAME-based) in
  `~/rosco/rosco-emulator`, automation `kemu` in `~/rosco/rosco-emulator-lab/automation/`
  (see its `README.md`). The `fw243` profile uses the PRIVATE physical firmware image: never
  publish sessions, images or evidence containing firmware-derived output.

Git: HEAD `35d7f71` (Save As) is pushed to the fork. The detailed history of the Save work is in
the resume documents `/home/pavelk/rosco/KILO68K_*_RESUME_*.md` (latest V21, 2026-12-16); they
are historical records, not instructions.

### Reference images

| Image | Identity | Status |
| --- | --- | --- |
| **KILOR2.BIN** (current, HEAD `35d7f71`) | 64040 B, CRC-32 `0x2180CF2C`, SHA-256 `68d6cdc32b813a31bc2f8b32867b0be607fd888dae41e66e8872330221a8e912` | hardware-validated Save As (FIO-SAVE I6, one board, one card, two volume layouts); reproduced byte-for-byte from the committed sources |
| KMOPR1.BIN (read-only Open) | 32008 B, CRC-32 `0xC8408BB3`, SHA-256 `632ea054…` | hardware-validated Open (FIO-O4) |
| KMLA2.BIN / M2.3 clean build | 9736 B, CRC-32 `0xCF2C576F`, SHA-256 `c92fc8dc…` | basic smoke test 8/8 |
| KM23R3.BIN (historical, contaminated `libm.a`) | 9736 B, CRC-32 `0xF554075B`, SHA-256 `3a39f5a5…` | comprehensive M2.3 validation 12/12 |

Milestone details: `docs/KILO_M23_FINAL_CHECKPOINT.md`, `docs/KILO_LIBS_LA_CHECKPOINT.md`,
`docs/KILO_FIO_OPEN_CHECKPOINT.md`, `docs/KILO_FIO_S1_3_F_CHECKPOINT.md`,
`docs/KILO_FIO_S1_4_CHECKPOINT.md`. Status statements and next-step lists in older checkpoints are
historical, not current state or authorization.

### Known limitations

- No flow control; a 512-byte RX FIFO overflow is fatal. Full-screen refresh at 38400 baud is
  slow (~0.6 s per 64-byte input batch with a full screen).
- Documents: printable ASCII and LF only (no TAB, no 8-bit text), at most 131072 B.
- Open and Save block the editor; keys typed meanwhile are discarded. A 128 KiB Open takes
  about 11 s. FAT allocation on nearly full volumes is very slow (observed: disk-full refusal
  289 s, partial save 569 s) — not yet investigated.
- Save is neither transactional nor power-loss safe; no power-loss or fault-injection testing
  was done. Hardware results cover only the owner's board, card and reader.
- `code/software/kilo68k/README.md` still describes the pre-Save state (update in Stage 7 or
  earlier when touched).

## Roadmap to Kilo68k 1.0 (owner-approved)

Each stage is started by the owner; within a started stage normal development needs no further
approval (see below).

1. **UI-LINEEDIT** — reusable single-line input for file names, paths and other prompts: Left/Right,
   Home/End, insert at cursor, Backspace/Delete, Ctrl-U clear, Enter, Esc, horizontal scrolling,
   pasted text, prefill. Start from `prompt_path()` in `prompt.c`. Keep it simple enough to reuse
   in a future command line, without premature generalisation.
2. **UI-HELP** — built-in shortcut help screen, no SD file, returns to the editor with the
   document and state unchanged. Ctrl-H (0x08) is currently Backspace (`terminal.c`); choose a
   key that does not conflict.
3. **FIO-REPLACE** — Ctrl-S saves over an existing file. First review what `fat_io_lib` really
   offers (remove, rename, truncate). Prefer keeping the original until the new content is
   written and verified. Never claim atomic, transactional or power-loss-safe behaviour unless
   it is established.
4. **EDIT-BLOCK** — multi-line selection with highlighting, internal RAM clipboard, Ctrl-C/X/V,
   delete and cancel selection. Check terminal interception of Ctrl-C/Ctrl-V.
5. **EDIT-FIND** — text search with navigation between matches, reusing the line editor.
6. **FINAL TEST AND PERFORMANCE** — focused regression and usability testing on the MC68010;
   optimise only from measurements.
7. **Kilo68k 1.0 RELEASE** — user documentation, shortcut reference, build and install
   instructions, known limitations, release binary, Git release preparation.

**Deferred (not part of 1.0):** syntax highlighting, file manager, undo/redo, IDE features and
other nonessential enhancements. Finish and release rather than keep expanding.

**After 1.0 (direction only, do not start):** a lightweight command shell for rosco_m68k
(DOS COMMAND.COM / Unix-shell inspired: line editing and history, program execution, file
commands, small utilities, redirection, pipes). No design, audit or feasibility work until the
owner starts it. Native compiler/assembler work is not planned; development stays on the Ubuntu
cross toolchain.

## Development methodology

- **Within an authorized task**, routine work needs no separate approval: source edits, builds,
  host tests, emulator tests, debugging and reasonable corrective iterations.
- **Prefer:** small incremental changes, short cycles, focused host unit/regression tests,
  emulator integration tests, short targeted hardware tests at meaningful milestones, concise
  reports, practical documentation.
- **Avoid by default:** repeating historical integrity checks, hashing unrelated or unchanged
  files, full SD-card image acquisitions, full-media comparisons, qualification packages,
  extensive preflights, extra approval gates, re-running passed tests only for completeness,
  long reports. Use them only when a specific technical reason exists (e.g. suspected
  filesystem corruption, unexpected persistent changes, a unique failure).
- **SD-card tests:** prefer verifying the affected files' content, relevant filesystem checks and
  the existing serial automation.
- **Always requires explicit owner approval:** Git commits and pushes, destructive operations,
  any write to physical media, and significant scope changes.
- **Deletion:** reproducible temporary files the agent created within the current authorized
  task (generated build artifacts, disposable test fixtures in the current scratch workspace)
  may be cleaned up without further approval. Deleting pre-existing files, historical evidence,
  permanent archives, unique failure evidence or unrelated scratch data requires explicit owner
  approval. The deny rules in `.claude/settings.json` remain in force.
- **Essential safety (always):**
  - positively identify a physical device (model, size, serial) before any destructive or raw
    write operation; never touch the system disk;
  - never overwrite or delete historical evidence, permanent archives or resume documents;
  - preserve unique failure evidence (logs, the affected image or files) before retrying;
  - never claim hardware results without the owner's physical test; label results as verified
    locally, emulator, operator-reported or historical.

## Session start

1. Read this file and the current development checkpoint (a single short living file in `docs/`,
   updated in place at milestones; until it exists, "Current state" above).
2. Check branch, HEAD and `git status` (`GIT_OPTIONAL_LOCKS=0`).
3. Review the open stage and the relevant known limitations.
4. Do further checks only for a specific technical concern.

Do not create new cumulative resume documents; historical ones stay preserved and unchanged.

## Build and target constraints

- Toolchain: m68k-elf-rosco GCC 13.3.1, vasm 1.9d, GNU Make 4.3. Check tool versions outside the
  repository (no stray output files in it).
- Freestanding embedded environment, not POSIX: do not assume Unix system calls, working POSIX
  file operations or safe FAT write semantics.
- Inspect compiler flags, linker scripts and existing APIs (`sdfat.h`, `fat_filelib.h`, firmware
  headers) before changing build configuration or choosing an API.
- Successful compilation does not prove runtime correctness.

### Builds

- Do not build in the working tree and do not rebuild or reinstall its installed libraries
  (`code/software/libs/build/`) without approval.
- **Development build:** in a scratch directory under `/tmp`: `git archive HEAD` plus the task's
  changed files, then `make -C <tree>/code/software/libs all install` and
  `make -C <tree>/code/software/kilo68k ROSCO_M68K_DIR=<tree>`. A library tree built once may be
  reused while library sources are unchanged.
- **Release/verification build:** the same from `git archive <commit>` with no overlay.
- Host tests: `code/software/kilo68k/tests/Makefile` (`test`, `sanitize`, `test-open`,
  `test-save`, …), run in the scratch tree.
- Library notes:
  - for a fresh library installation run `make clobber`, `make all`, `make install` as separate
    sequential commands, not one make invocation;
  - header and compiler-flag dependencies are not tracked;
  - `librosco_m68k.a` contains only the no-float printf; put `-lprintf-softfloat` first when
    floating point formatting is needed.
- The historical contaminated `libm.a` (`61a037e7…`) is used only for an explicitly authorized
  KM23R3 reproduction and never added to Git.

## libtermios 1.0

`code/software/libs/src/termios/` (`termios.c`, `include/termios.h`, `API.md`, `LIMITATIONS.md`).
It passed 78/78 hardware scenarios and is the established baseline: investigate integration
problems before changing it; do not replace or substantially rewrite it without approval.

## Testing

- The owner performs all physical hardware tests. Typical setup: Windows host, Tera Term, COM6,
  38400 baud, 8N1, 80×25, no flow control.
- Separate build, host, emulator and hardware results; report them accurately, with diagnostics.
- Re-run tests when relevant inputs have changed or when a specific technical reason justifies
  repetition. Avoid redundant reruns solely for administrative completeness.

## Git workflow

- Work on `feature/kilo-editor`; never push to upstream; no force push.
- Review the diff before staging; stage by explicit path, never `git add .`.
- English commit messages; no Co-Authored-By or other trailers unless the owner approves.
- Do not commit object files, binaries, logs, temporary files or backups unless requested.
- **Push (only after explicit owner approval):** first verify that the effective push
  destination is the owner's fork (`https://github.com/PavelKCZ/rosco_m68k.git`), then use the
  command-scoped GitHub credential helper:

  ```bash
  GIT_TERMINAL_PROMPT=0 git \
    -c credential.helper= \
    -c 'credential.https://github.com.helper=!/snap/bin/gh auth git-credential' \
    push origin HEAD:refs/heads/feature/kilo-editor
  ```

  Verify the result with `git ls-remote origin refs/heads/feature/kilo-editor` using the same
  two `-c` options. Do not modify persistent Git configuration and never expose credentials.
- The working tree deliberately contains unrelated modified and untracked files (M3.1 and D07
  evidence, senders, checkpoints, the working copy of `docs/KILO_DEVELOPMENT_CHECKPOINT.md`).
  Preserve them; never clean, revert, stash or tidy the working tree.

## Project language policy

All project material is in English: documentation, comments (C, assembly, Makefile, Python),
test descriptions, build/diagnostic/application messages, agent instructions and commit
messages. Communication with the owner may be in Czech. Historical evidence is never rewritten
for this policy. Do not translate upstream rosco_m68k sources wholesale.

## Collaboration

- Communicate in Czech unless asked otherwise.
- Explain significant architectural decisions and trade-offs before implementing them; ask
  before changes that could break existing working functionality.
- Distinguish verified facts, assumptions and proposals.
- Do not add curses/ncurses/terminfo or other large dependencies, and do not modify unrelated
  parts of the repository.
