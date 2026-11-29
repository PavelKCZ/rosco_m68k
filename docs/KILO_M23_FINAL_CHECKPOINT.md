# Kilo68k M2.3 FINAL — technical checkpoint (2026-11-29)

**Status: M2.3 FINAL — complete, hardware-validated, archived.** RAM-only Kilo68k
editor with a 128 KiB gap buffer on a rosco_m68k with an MC68010 CPU. At the time
this checkpoint was written (2026-11-29/30), the M2.3 changes were not yet committed;
they were prepared as three commits (code, SYNCFIX2 test sender, documentation),
of which this document is part.

Evidence labels: [F] verified locally · [O] operator result on real hardware ·
[V] host-side time (Windows `perf_counter`, not CPU time) · [E] estimate · [H] hypothesis.

## 1. Reference image

| Item | Value |
| --- | --- |
| Image | **KM23R3.BIN** (build output `kilo68k.bin`) |
| Size | 9736 B |
| SHA-256 | `3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389` |
| CRC-32 | `0xF554075B` |
| Toolchain | m68k-elf-rosco GCC 13.3.1, vasm 1.9d |
| Flags | `-mcpu=68010 -march=68010 -mtune=68010 -O2 -std=c11 -ffreestanding -ffunction-sections -fdata-sections -fomit-frame-pointer` |
| Layout | load 0x40000 → run 0x2000, entry `_start` 0x2092, `_end` 0x29614, 32 KiB stack reserve |

Reproducibility [F]: two independent builds are byte-identical (BIN and ELF without
debug information); a control build from the previous sources reproduced the
previous image KM23R2 (9596 B, SHA-256
`12db7b3b0320dba4045796ce5c64ae284227c1d6110ca31acc8f2fc57e3b4653`) bit for bit.
These builds linked the library directory installed in the development working
tree (see "Build reproducibility" below).
Disassembly audit: `decimal()` makes no calls to `__udivsi3/__umodsi3/__mulsi3`.

### Build reproducibility and historical build dependency

Two kinds of build are distinguished [F]:

| Build | Inputs | Image | Hardware status |
| --- | --- | --- | --- |
| Clean Source Build | committed sources; all rosco_m68k libraries built from the committed sources in an isolated tree | 9736 B, SHA-256 `c92fc8dc6b257ff7d7844c4559dc31c70bd2061088510073b85446e1ca44f1bc`, CRC-32 `0xCF2C576F` | **not tested on physical hardware** |
| Historical Reference Reproduction | the same, except that the archived historical `libm.a` replaces the freshly built one | **KM23R3.BIN**, 9736 B, SHA-256 `3a39f5a5384ca63d81bb3ec2466e9883a9db28dbcd54b0fcaa7269e82ef12389`, CRC-32 `0xF554075B` | **hardware-validated**, 12/12 runs passed (section 5) |

- The Clean Source Build is reproducible from the committed source tree; it was
  reproduced byte for byte in independent isolated builds (BIN and ELF without
  debug information).
- The Historical Reference Reproduction is byte-identical to the archived KM23R3
  (BIN and ELF without debug information). It is **not** a hermetic build from
  committed sources only: exact reproduction requires the preserved historical
  `libm.a`.

**Historical `libm.a`** — the archive that was installed as
`code/software/libs/build/lib/libm.a` (ignored by Git): 1928814 B, SHA-256
`61a037e79359bd492ed2677566c49decf7cf015592517ba50fc9caea89f48acb`, 314 members
(288 libm objects and 26 objects of other libraries and of local sources). It is an
archived reproduction input, not a normal project dependency, and it is not stored
in Git; copies are kept in the project's diagnostic storage outside Git (package
`M23_GITFIN_F2_1_2026-11-30`). Its SHA-256 **was not recorded** when KM23R3 was
built — the build records only its path. Its historical identity is supported by
an independently archived copy taken on 2026-11-16 (before the KM23R3 build), by
file timestamps unchanged since 2026-10-29, and by the byte-exact reproduction of
KM23R3 with it.

Origin: before commit `c4a6745` (2026-11-03), `code/software/libs/src/libm/include.mk`
collected its sources with `find . -name "*.c"`, i.e. every C file below
`code/software/libs`, so the libm archive built on 2026-10-29 also contained objects
of other libraries. Commit `c4a6745` restricted the rule to `src/libm`, but the
previously installed archive was not rebuilt and stayed in use. A related risk of
incremental builds is that the library rules update archives in place (`ar rs`),
which never removes members that are no longer built, so stale objects can survive
in an existing archive. The library build is a separate future task; no library was
changed for M2.3.

Effect on the image: with `-ltermios -lm -lprintf -lcstdlib -lmachine
-lstart_serial`, the linker takes `memcpy` and `__kinit` from the stale copies in
the historical `libm.a` instead of `libcstdlib.a` and `libstart_serial.a`
(`__errno` comes from `libm.a` in both builds). This changes the order of a few
library routines. The two images differ in 335 bytes, all within 0x2099–0x4409:
the reordered library routines and the absolute addresses that refer to them in the
startup code (`_start`, `exit`) and in libtermios.

Comparison of the two images:
- Instruction-level equivalence after address normalisation: the disassembly of
  the executable sections consists of 57 labelled blocks (functions, assembler
  labels and read-only data placed in `.text`); all 57 are identical once absolute
  addresses are replaced by symbol names. The 37 text-section symbols with a
  recorded size (functions and read-only data objects) have identical sizes in
  both images.
- Structural equivalence: the same sections and section sizes; the application
  functions are byte-identical at the same addresses; read-only data, `.data` and
  the `.bss` layout are identical.
- Hardware-validated binary identity applies only to KM23R3.
- Functional equivalence of the clean image has not been independently
  demonstrated; the clean image has not been run on hardware.

## 2. Architecture (summary)

A gap buffer with a capacity of **131072 B** including the `\n` separators (static
storage in `.bss`); a cache of the current line and a sticky viewport; input batches
of ≤ 64 B, after a batch with a change one redraw of the whole screen (frame ≤ 2264 B
assembled in memory); a 512 B software RX FIFO filled by polling the DUART through
libtermios 1.0. A full document rejects a character and Enter atomically
(`DOCUMENT FULL`). Open and Save are not implemented. Details and keys:
`code/software/kilo68k/README.md`.

## 3. RX fixes

| Fix | Documented cause | Change | Hardware evidence |
| --- | --- | --- | --- |
| RXFIX1 | scan of the departing top line without RX servicing (29 B lost in H3-B1; DIAG1 9 cases / 23 B) | RX service every 16 B in `find_eol/find_bol` and before `next_lines` | DIAG1 24/24 CLEAN |
| RXFIX2 | `move_gap` serviced RX only every 1024 B (7/12 B lost during a 4 KiB move) | service every 16 B in both directions | H3-D 4/16/32 KiB PASS |
| RXFIX3 | 9 isolated losses with 128 B batches during frame assembly (H3-C6 on KM23R2) | `decimal()` without library division; RX service in the status line, after the row prefix and after `find_eol` | 12/12 HW PASS (below) |

The physical cause of the losses (DUART overrun during stretches without RX
servicing) is a **hypothesis** [H]; it was not confirmed by instrumentation and the
stretches were not timed on the board. RXFIX3 is empirically effective for the
tested patterns.

## 4. Offline validation [F]

- RXFIX3: **143/143 PASS** = host `test` 22 + ASan/UBSan 22 + diagnostics 24 +
  diagnostics ASan/UBSan 24 + `test_rxfix3` 2 + ASan/UBSan 2 + SYNCFIX2 sender tests 47.
  `test_rxfix3`: `decimal()` compared exhaustively over 0…9 999 999 with `snprintf`,
  the exact position of the new services within the frame, a simulated failure of
  every service (1395 cases) with no TX and the document unchanged. Frames
  byte-identical to KM23R2 in 21 276 renders.
- CAP128 tools (outside the repository): **18/18 PASS** — a complete run of the plan
  against the production `editor.c` (host harness) and against a model editor,
  negative sender scenarios and evidence mutations.

## 5. Hardware validation of KM23R3 [O]+[F]: **12/12 HW PASS VERIFIED**

| Run | Payload B | TX B | Write calls | Frames | Losses |
| --- | ---: | ---: | ---: | ---: | ---: |
| H3-C1–C10 (cumulative; 64/128/256 B blocks and single bytes) | 10240 | 10260 | 3174 | 774 | 0 |
| DIAG1 Stage 1 (24 critical cases) | 4941 | 4943 | 223 | 223 | 0 |
| CAP128 (128 KiB) | 143383 | 143385 | 2261 | 2260 | 0 |
| **Total** | **158564** | **158588** | **5658** | **3257** | **0** |

The payload is not pure document text: text input **including CR** amounts to
146252 B (H3-C 10240 + DIAG1 4941 + CAP128 filling 131071 = 129024 printable
characters + 2047 CR); the CAP128 navigation and editing input amounts to 12312 B.
Every frame was compared independently with a model (content of the 23 rows,
status line, cursor, viewport). DIAG1: 24/24 CLEAN, RX output byte-identical to
KM23R1 and KM23R2. Zero data losses were detected.

## 6. CAP128 [O]+[F]

- Fresh document → 2048 writes up to 131071 B; **2048/2048 document rows observed
  completely on screen during filling**; inserting `Z` → exactly **131072 B**; Used
  never exceeded 131072.
- **4× DOCUMENT FULL** (rejection of a character and of Enter at the end, of a
  character at the start, of Enter in the middle). After a repeated rejection no
  frame was produced — an **expected unobservable no-op**, not proof that the target
  received the byte.
- **2260 writes confirmed individually** by their own frame, 1 expected no-op.
- Gap moves of **131072 B** and **65472 B**; the last line preserved; final state
  `Row 2048/2048 Col 64/64 Used 131072/131072 | READY`; final verification passed.
- **4018568 B of hardware RX output byte-identical** to the offline output of the
  production `editor.c`.
- The content audit = screens + host model; **it is not a direct read of the whole
  board RAM** (after the far edits only the displayed windows were verified; the
  editor has neither Save nor a document checksum).

## 7. Timing [V] (host-side; MC68010 CPU time not measured)

- CAP128: total **2227 s**; filling **1998 s**, effectively **65.6 B/s** (each 64 B
  write confirmed before the next one); DEL with a 131072 B gap move: write → frame
  5.231 s; **longest wait 5.531 s** with a 15 s timeout; DEL with a 65472 B gap move:
  2.773 s.
- Gap move [E]: ≈ 35 µs/B towards the start, ≈ 32.5 µs/B forwards, approximately
  linear from 4 KiB to 128 KiB — an estimate from host timings, **not a measured CPU
  characteristic**.
- Cumulative H3-C load: editor cycle with a full screen ≈ 0.61–0.64 s per 64 B batch
  (displayed throughput ≈ 99–102 B/s). RXFIX3 overhead ≈ +14 ms per frame (+2.3 %).
- The observed transfer rates are not the editor's maximum throughput.

## 8. Known limitations

- RAM only: Open and Save are not implemented; Ctrl+Q discards the text.
- No flow control; a 512 B FIFO overflow is fatal. The maximum sustained
  throughput and the overflow limit were not measured (the test sender does not
  reach them; the single-byte steps H3-C8–C10 reached only 7–8 B/s). A DUART
  overrun was not measured directly.
- `coordinate()` (cursor position) still uses library division (~0.1–0.15 ms per
  call [E]); the surrounding stretches are bounded by RX services.
- Content can be checked only through the screen (80 columns); no document checksum.
- Navigation without PgUp/PgDn and without jumping to the start/end of the document.
- Results apply to the tested host and serial adapter; the identity of the Windows
  copy of the DIAG1 sender is confirmed only indirectly.

## 9. Permanent archives (outside the repository) and checksums

The archives are stored outside Git in the project's diagnostic storage; verify
with `sha256sum -c SHA256SUMS`.

| Archive | Content | SHA-256 of the manifest |
| --- | --- | --- |
| `M23R3_RXFIX3_2026-11-29` | KM23R3 BIN/ELF/MAP, sources, build logs, audit | `b20dcd92ac01616cf6df336659f53e4240c5d257eedbcd0a00dcfeffecc430f4` |
| `M23R3_H3C1-C6_SYNCFIX2_PASS_2026-11-29` | hardware evidence and audit H3-C1–C6 | `c6b42405462e7d916aa79d5da141a432e472c0ca0a7d2e3374562fbf410bab0b` |
| `M23R3_H3C7-C10_SYNCFIX2_PASS_2026-11-29` | hardware evidence and audit H3-C7–C10 | `9b6e881c983e173d2ce0d8979eb9fbbb2be7327efa139cfa465e0ad5098e5a8a` |
| `M23R3_DIAG1_S1_PASS_2026-11-29` | hardware evidence and audit DIAG1 | `b6d2f17ad24b150b75a209b3c7aff601a00a0bdbfd0d2d26d066131f95c37972` |
| `M23R3_CAP128_PREP_2026-11-29` | CAP128 sender, auditor, offline validation | `476a3b35613021a7ea9f87ac423f4e13e26e2645235fa060b23be064433313e6` |
| `M23R3_CAP128_HW_PASS_2026-11-29` | hardware evidence and audit CAP128 | `dc727d1cae5b7d28ebb15812720ad2a28ec120669b0099db3972f6d22ad9776d` |
| `M23R2_H3C6_SYNCFIX2_FAIL_RXLOSS_2026-11-29` | evidence of the 9 B loss before RXFIX3 | `59472216fd47b20ec13b2d0f3d06b199230aa9d516fb144fd2cf45a3622d4c12` |
| `M23R2_RXFIX2_2026-11-28` | KM23R2 image and sources | `361dc16edf8567460146415c86964bc468742c85d8b2af68a6efc993a6df91c3` |

Further historical archives of KM23/KM23R1/KM23R2 (DIAG1, H3-B, H3-D, H3-C1–C5) and
the backups taken before each fix (`pre_M23`, `pre_RXFIX1`, `pre_RXFIX2`,
`pre_RXFIX3`, `pre_H3_SYNCFIX1`, `pre_H3_SYNCFIX2`) are preserved and verified the
same way.

## 10. Next steps (each requires separate approval)

1. Git closure of M2.3 (three commits: code, test sender, documentation).
2. Read-only audit of the file operations available on rosco_m68k.
3. Design of a safe read-only file open; file writing only later.
