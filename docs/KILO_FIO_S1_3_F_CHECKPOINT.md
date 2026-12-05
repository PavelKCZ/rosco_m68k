# Kilo68k FIO-S1.3-F — FAT hardening integration — technical checkpoint (2026-12-05)

**Status:**
- the hardened `fat_io_lib` candidate FIO-S1.3-E is integrated into `libsdfat` (commit
  `c3f0337d7cabce292add05d15e5591b8cd48330f`);
- it is validated on the host, built for the MC68010, and run read-only in the
  development emulator;
- **physical hardware validation (F4) and target write-path runtime validation are
  pending.**

FIO-S1.3-F is therefore **not closed**. Save is not implemented, and the library is not
declared safe for general-purpose Save.

**Evidence labels:**
- [H] HOST, executed on the development host;
- [T] TARGET BUILD, compiled and linked for the MC68010, not executed;
- [E] TARGET EMULATOR READ-ONLY RUNTIME: executed in the MAME-based Rosco development
  emulator on the owner's physical firmware 2.43 profile (MC68010 @ 10 MHz, 5 MiB, 38400
  8N1) with a read-only SD image;
- [P] PHYSICAL HARDWARE: pending.

The evidence bundles named below are kept outside Git in the project's diagnostic
storage.

## 1. What changed
**Integration commit `c3f0337`**, subject `fix(libs): harden sdfat FAT filesystem
operations`, parent `08a911a4`. It contains exactly 12 files:
- 9 FAT library files:
  - `code/software/libs/src/sdfat/fat_io_lib/fat_access.c`, `fat_filelib.c`,
    `fat_misc.c`, `fat_table.c`, `fat_write.c`;
  - `code/software/libs/src/sdfat/include/fat_access.h`, `fat_filelib.h`,
    `fat_table.h`, `fat_write.h`;
  - the 25-file sdfat source set is byte-identical to the FIO-S1.3-E candidate.
- 3 Kilo68k host-test stand-ins: `code/software/kilo68k/tests/sdfat_stub.c`,
  `test_fileio.c` and `test_open.c`. They now declare `int fl_fclose(void *)` and return
  0. Assertions, counters and failure simulation are unchanged.

Production Kilo68k sources (`fileio.c` and the rest), the Makefiles and the other
callers are unchanged.

**Hardening content** (FIO-S0 audit findings W01–W05 and W09–W22):
- **error reporting:** `fl_last_error()` with `FL_ERR_*` codes, and
  `fl_last_rollback_error()`;
- **return values:** `fl_fwrite` returns the bytes accepted; `fl_fflush` and `fl_fclose`
  report failures, and **`fl_fclose` now returns `int`**;
- **caches:** directory and cluster caches are invalidated on failure;
- **FAT writes:** aligned FAT windows written to every maintained FAT copy; cluster
  range validation;
- **directories:** a full FAT16 fixed root is reported before any allocation;
- **allocation:** lazy first-cluster allocation and one-cluster extension with
  rollback;
- **commit order:** data → FAT → directory entry; `fl_fflush` can be retried;
- **buffered I/O:** dirty data is no longer lost across `fl_fseek`/`fl_fread`;
- **truncation and removal:** immediate truncation for `"w"`/`"w+"`; LFN removal with
  the short entry written last;
- **FSInfo:** the free count is invalidated once before the first FAT change;
- **lookup and locking:** 8.3-alias lookup and per-entry exclusive open;
- **remount:** `fl_attach_media` refuses to remount while files are open or FAT changes
  are unwritten (`FAT_INIT_BUSY`).

Programs that link `libsdfat` must be rebuilt. The layouts of `struct fatfs` and
`FL_FILE` are unchanged.

## 2. Milestones
| Stage | Content | Result |
|---|---|---|
| S1.3-A … S1.3-E | FAT hardening candidate and HOST campaign (simulator, power-cut sweeps, independent checker, target cross-build) | [H][T] complete (bundles `KILO68K_FIO_S1_3_A…E`) |
| F0 | integration review | plan accepted |
| F1 | isolated integration (`git archive` + candidate + host-test stand-ins), clean libraries, host tests, target builds | [H][T] PASS (`KILO68K_FIO_S1_3_F1_2026-12-05`) |
| F2-A | read-only emulator image with the F1 binary (`KMS13F1.BIN`) | image built and verified |
| F2-B | runtime groups `g0`, `open_smoke`, `gA`, `gB` | [E] **4/4 CLEAN PASS, 261/261 steps** (`KILO68K_FIO_S1_3_F2_2026-12-05`) |
| F3-A | exact approved patches applied to the repository | 12 files, identities verified |
| F3-B | one atomic integration commit | `c3f0337` |
| F3-C | Committed Tree Verification of `c3f0337` | [H][T] binary byte-identical to F1/F2 |
| F3-D | clean rebuild and installation of the working-tree libraries | [T] verified; binary byte-identical |

F3 evidence is prepared for the bundle `KILO68K_FIO_S1_3_F3_2026-12-05`. Its permanent
preservation is pending at the time of this checkpoint.

## 3. Authoritative Kilo68k image
| Item | Value |
|---|---|
| Image | `kilo68k.bin` of the integrated tree (loaded as `KMS13F1.BIN` in F2) |
| Size | 35 036 B |
| CRC-32 | `0x07E68F32` |
| SHA-256 | `230eaff8f7721b74b7f0e1fd9b6ba851c69ecb7cd16e3a8f4493ebaead8bc353` |
| Stripped ELF (`m68k-elf-rosco-strip -g`) | `72ddeb9798e50650bf9ebb431b30972234b01791574b2bcddadcc557e7214c1b` |
| Layout | load 0x40000, run 0x2000, `_start` 0x2092, `_end` 0x5D764 (+3 076 B against KMOPR1.BIN); RELOC requires a stack top ≥ 0x65764 (static) |

The same bytes were produced four times:
- the F1 isolated integration;
- the F3-C committed tree;
- the F3-D build against a copy of the new working-tree installation;
- the FIO-S1.3-E target build.

The hardware-validated read-only Open image remains **KMOPR1.BIN** (`632ea054…`,
[KILO_FIO_OPEN_CHECKPOINT.md](KILO_FIO_OPEN_CHECKPOINT.md)) until F4.

## 4. Validation
### HOST [H]
- **FAT library:** the FIO-S1.3-E campaign covers 302 scenario records on FAT16 and
  FAT32, uncertain write completion, 24 power-cut sweeps, an independent checker,
  sanitizers and negative controls. It was not repeated, because the sources are
  identical.
- **Kilo68k:** 10 invocations, each rc 0 in F1 and F3-C, with output identical to the
  read-only Open reference:
  - `test` and `sanitize`;
  - `test-diagnostics` and `sanitize-diagnostics`;
  - `test-fileio` and `sanitize-fileio` (71 cases);
  - `test-open` and `sanitize-open` (27 runs);
  - `test-rxfix3` and `sanitize-rxfix3`.
- Without the stand-in update, the three host suites do not compile
  (`conflicting types for 'fl_fclose'`).

### TARGET BUILD [T]
- **Libraries:** `make clobber`, `make all`, `make install`. The only warnings are the 2
  known libm `-Wmaybe-uninitialized` warnings; sdfat has 0 diagnostics.
  - Archive members are recreated exactly: `libsdfat.a` has 10 members and
    `librosco_m68k.a` has 324; there are no duplicate global symbols.
  - Against the previous installation, only the code of `fat_access.o`, `fat_filelib.o`,
    `fat_misc.o`, `fat_table.o` and `fat_write.o` changes (in both archives).
    `libtermios` is unchanged.
- **Callers** (`ROSCO_M68K_DIR` set to the isolated tree):
  - built: `kilo68k`, `sdfat_menu` (size unchanged; it embeds `__DATE__`/`__TIME__`),
    `sdfat_demo`, `updateflash` (built only; never run), `tests/malloc-test`,
    `tests/uberlib-test`;
  - the last two link FAT archives but extract no FAT object.
- **Pre-existing build failures, out of scope** (identical on the unmodified parent
  `08a911a4`):
  - `markm-ide/hdfat_menu`: `ata.c` `-Werror` unused variables (lines 66, 106, 112,
    216);
  - `markm-ide/fat_format`: `hdd.c:167` `-Werror=array-bounds`.

  Their FAT-calling sources compile against the new headers.
- **Excluded:** the firmware `stage2` and the M3.1 `newlib/m31a` profile have their own
  FAT sources and do not link `libsdfat`.

### TARGET EMULATOR READ-ONLY RUNTIME [E]
Read-only image `kilo_s13f`: the A4-B layout with `KMS13F1.BIN`, `ROSCODE1.BIN` and the
18 KOTEST fixtures. All four runs used the image `O_RDONLY`, its hash was unchanged
afterwards, and every emulator stop was clean (Lua acknowledgement, rc 0).

| Group | Steps | Result |
|---|---:|---|
| `g0` (boot, SD menu, load `Loaded 35036 bytes … CRC-32=0x07E68F32`, first frame, Ctrl-Q, menu) | 7 | CLEAN PASS |
| `open_smoke` (LF, TAB rejected, directory rejected, `MAX.TXT` 131 072 B) | 22 | CLEAN PASS |
| `gA` (RAM editing, paced paste, relaunch) | 142 | CLEAN PASS |
| `gB` (full Open set: dirty or cancel, rejections, CRLF, CR, MIXED, TRAILCR, EMPTY, `SHORT.TX`, long file name, nested, SPLIT, MAX, OVER, BIGCRLF, Esc) | 90 | CLEAN PASS |

**Comparison with the KMOPR1.BIN emulator references:**
- every step, screen row 1/24/25 and cursor position is identical;
- every frame transition is identical;
- byte-level differences are explained (application name and size, CRC, load progress
  dots, uptime).

**Read-path coverage is external only:**
- covered: mount and remount after failures; open and close; not-found, directory,
  long-name, nested and padded short names; seek and tell; multi-cluster reads;
- not demonstrated: opening a long-name file through its 8.3 alias, `FAT_INIT_BUSY`,
  the error branches, any write path.

**Relocation:** a successful first frame is indirect evidence that RELOC's checks
passed. Stack depth was not measured.

The binary validated here is the integrated binary itself (§3), so this evidence applies
to commit `c3f0337` unchanged.

## 5. Working-tree library baseline
**`F3D_ACTIVE_LIBRARY_BASELINE`** is the installation in `code/software/libs/build/`
after the F3-D clean rebuild of `c3f0337`:
- 165 files; inventory SHA-256 `0b95f13c661b4d3bf9f694bc3c0deb2f4e8b27953d0251629e6ca291d636d3f3`;
- member lists are equal to LA2;
- member code after `strip --strip-debug` is equal to the verified isolated build
  (650/650);
- it differs from LA2 only in the 5 FAT objects (in both archives) and the 4 FAT
  headers.

The LA2 installation ([KILO_LIBS_LA_CHECKPOINT.md](KILO_LIBS_LA_CHECKPOINT.md)) remains
the historical and recovery baseline:
- a verified backup of all 512 ignored library artifacts, taken immediately before the
  F3-D rebuild, is part of the F3 evidence;
- the 7 historical and owner files in `code/software/libs` (including the historical
  `SHA256SUMS`) were not touched.

## 6. Remaining limitations
- **No physical hardware run of the integrated library yet (F4):**
  - KMOPR1.BIN remains the hardware-validated image;
  - emulator results do not establish physical SD-card, timing or electrical behaviour.
- **Write paths are TARGET BUILD only:**
  - there is no target write-path runtime validation and no fault injection on the
    target (S1.4 is not authorised);
  - there is no physical persistence or power-loss validation.
- **No general power-loss atomicity:**
  - an in-place overwrite is not atomic;
  - `"w"` truncation is destructive;
  - FAT copies are written sequentially;
  - there is no journal and no lost-cluster reclamation.
- **Open findings:**
  - W06: no rename or truncate API;
  - W07: the SD write data-response token is not checked;
  - W08: read-back alone is not sufficient;
  - W23: the firmware busy timeout;
  - W24: firmware identity and the replaceable write vector.

  W07, W08, W23 and W24 are firmware or hardware findings and are not solvable in the
  library alone.
- **API usage:** one global error state; no thread safety; new directories get no
  `.`/`..` entries; no seek beyond EOF.
- Kilo68k still has no Save, write, truncate, rename or delete, and Ctrl-Q discards the
  text. FIO-SAVE is future work.

## 7. Next step: F4 (not authorised)
A targeted read-only regression of the §3 image on the board, owner-performed. It reuses
the O4 setup and the KOTEST fixtures:
1. menu load line with size and CRC;
2. editor start;
3. a representative successful Open;
4. `MAX.TXT`, 131 072 B, with its load time;
5. a rejected Open with the text unchanged;
6. recovery after a missing file, followed by a successful Open;
7. a long-name file opened through its **actual 8.3 alias**. The alias must be read from
   the physical card first; it is not assumed to be `ALONGF~1.TXT`;
8. exit to the SD menu;
9. an SD file inventory before and after.

Writes on the target are not part of F4.
