# rosco_m68k library maintenance LA0–LA3 — technical checkpoint (2026-11-30)

**Status: technically complete.**
- The library build system is corrected (LA1/LA1.1).
- The working-tree library installation was rebuilt cleanly and verified (LA2).
- The Kilo68k Clean Source Build image passed a basic hardware smoke test, 8/8
  operator-reported (LA3).

This checkpoint supersedes the library-status statements of
`docs/KILO_M23_FINAL_CHECKPOINT.md` ("Build reproducibility"), which remains
unchanged as the historical M2.3 record.

Evidence labels:
- [F] verified locally;
- [O] operator result on real hardware, not independently verified.

## 1. LA0 — audit findings and root causes [F]
The installed archives in `code/software/libs/build/lib` (2026-10-29) were audited
against a clean build of the committed tree.

**Confirmed defects:**
1. **The installed `libm.a` contained 26 foreign members** (314 instead of 288):
   - objects of cstdlib, machine, start_serial, sdfat, heap, gdb, sst_flash, vterm
     and printf;
   - the stale objects `printf.o`, pre-1.0 `termios.o` and `termios_echo.o` (which
     defines `main`);
   - 224 global symbols were defined in more than one library.

   Kilo68k took `memcpy` and `__kinit` from these copies; this is the origin of
   the KM23R3 image identity.

   Root causes:
   - the pre-`c4a6745` libm rule `find . -name "*.c"`;
   - an installed archive that was never refreshed;
   - in-place archive updates (`ar rs`), which never remove members.
2. **The installed `librosco_m68k.a` was stale:** it contained `printf.o`,
   `termios_echo.o` and the pre-1.0 `termios.o`.
3. **The aggregate-archive filter `$(filter-out **/printf-*.o, …)` was
   ineffective** (`filter-out` takes `%` patterns only). Both printf variants were
   archived, so 6 global symbols were defined twice.
4. **The printf variant objects had no prerequisites**: a change to `printf.c` did
   not rebuild them. The `printfs` target referenced undefined variables.
5. **The working tree was half-built:** `make all` had run on 2026-11-03 without
   `make install`. Only libtermios was staged, through its special `all` rule.

All other installed archives were code-identical to a clean build. The installed
headers were identical to their sources.

## 2. LA1/LA1.1 — build-system corrections [F]
Changed files:
- `code/software/libs/Makefile`;
- `src/{cstdlib,debug_stub,easy68k,gdb,libm,machine,printf,sdfat,shmall,sst_flash,start_serial,termios,vterm}/include.mk`;
- `src/termios/README.md` and `src/termios/INSTALL.md`.

C and assembly sources and compiler options are unchanged.

**Archive recipe (`ARCHIVE_RECIPE`):** every archive is recreated from exactly its
listed objects: `rm -f $@`, then `ar rs`, then `ranlib`.

**Membership check (`ARCHIVE_MEMBERS_CHECK`):**
- At parse time, the exact, ordered `ar t` member list is compared with the
  intended objects. A difference forces a rebuild.
- This detects removed objects, foreign or stale members, duplicates and
  reordering.
- Object lists must not name the same object twice.

**printf:**
- The aggregate archive `librosco_m68k.a` keeps `printf-nofloat.o` and excludes
  `printf-softfloat.o` (owner-approved variant B). Programs that link only
  `-lrosco_m68k`, such as `tests/uberlib-test`, keep their previous printf.
- Both variant objects depend on `printf.c`, and their recipes use `$@`/`$<`.
- `printfs` builds both printf archives.

**libtermios lifecycle:** libtermios follows the same lifecycle as the other
libraries:
- `make all` builds only;
- `make install` installs;
- `make clean` leaves `build/` untouched;
- `make clobber` also removes `build/`.

**Validation:**
- Isolated builds: compile commands and warnings identical to the F4 clean
  reference.
- All library members code-identical to F4.
- Incremental scenarios with negative controls (removed object, removed libm
  source, foreign member, duplicate member, `printf.c` change, `printfs`).
- Unchanged builds perform no rebuild.

## 3. LA2 — backup and clean installation [F]
**Backup:** all 513 ignored files under `code/software/libs`, before the
reinstallation, including the contaminated `libm.a`. The restore and rollback were
tested on an isolated copy.

**Installation** in the working tree:
- `make clobber`, `rm -f src/printf/printf.o`, `make all install`, all with exit
  status 0;
- the compile commands are identical to the LA1.1 isolated build.

**Result:**

| Item | Value |
|---|---|
| Archives | 15 + 2 link scripts; 148 headers (byte-identical to the F4 clean reference) |
| `libm.a` | 288 members, no foreign members |
| `librosco_m68k.a` | 324 members, with `printf-nofloat.o`, without `printf-softfloat.o`; no duplicate global symbols |
| Code identity | every member code-identical to the LA1.1 and F4 references |
| Ignored files under `libs` | 512 (backup set minus the obsolete `src/printf/printf.o`) |

The installed-file inventory (SHA-256) is `verify/installed_tree.sha256` in the LA2
bundle. Archive bytes are not deterministic (timestamps, debug paths), so identity
is checked by members and code.

**Kilo68k** built from the committed tree against a verified copy of the new
installation:
- BIN 9736 B, SHA-256 `c92fc8dc6b257ff7d7844c4559dc31c70bd2061088510073b85446e1ca44f1bc`,
  CRC-32 `0xCF2C576F`;
- stripped ELF `ec2878351a84b6f42cfde3f03b4944e730ab84a169ee05662537c05864fb7677`;
- both identical to the F4 Build A reference;
- linked only against `build/lib` plus the toolchain `libgcc.a`.

## 4. LA3 — basic hardware smoke test [O]
**Image:** `KMLA2.BIN`, the clean image above.

**Setup:** rosco_m68k, MC68010 @ 10 MHz, 5 MiB RAM; Tera Term, COM6, 38400 baud,
8N1.

**Scenarios:**
- S01 startup;
- S02 insert, Enter, Backspace, Delete;
- S03 navigation, Home/End, PgUp/PgDn ignored;
- S04 multiline paste;
- S05 edits at the start, middle and end of the document;
- S06 autorepeat;
- S07 exit;
- S08 relaunch.

**Result:** 8/8 PASS, operator-reported. No log, screenshots or SD-card hash outputs
were provided.

| Image | Hardware evidence |
|---|---|
| KM23R3.BIN (`3a39f5a5…`) | comprehensive M2.3 validation, 12/12 (H3-C1–C10, DIAG1, CAP128) |
| KMLA2.BIN / Clean Source Build (`c92fc8dc…`) | basic smoke test 8/8 (LA3), operator-reported; no capacity, throughput or DUART stress testing |

## 5. Current baseline
- Clean builds (committed sources and libraries built from them) are the normal
  development baseline. The reference image is `c92fc8dc…` above.
- The historical contaminated `libm.a` (`61a037e7…`, 1928814 B) is no longer
  installed. It is preserved only as historical reproduction and rollback evidence
  (F2.1 bundle, LA2 backup). Reproducing KM23R3 requires explicit authorization.

## 6. Accepted limitations
- Static link order: `-lrosco_m68k` before `-lprintf-softfloat` silently selects the
  no-float printf. Put `-lprintf-softfloat` first when floating-point formatting
  is needed.
- The build does not track header or compiler-flag dependencies.
- `install` copies with `cp -r` and does not remove obsolete installed files.
- After header or flag changes, before evidence builds and for any fresh
  reinstallation, run the three steps sequentially in `code/software/libs`
  (as separate commands, or joined with `&&`; not as one combined make
  invocation):

  ```sh
  make clobber
  make all
  make install
  ```
- The membership check compares member basenames.
- The ignored historical `code/software/libs/SHA256SUMS` (libtermios 1.0 package)
  no longer matches the intentionally changed `src/termios/include.mk`, `README.md`
  and `INSTALL.md`. It is preserved unchanged as historical evidence.

## 7. Evidence (outside Git)
| Content | Path | Manifest SHA-256 |
|---|---|---|
| Pre-install backup of all library artifacts, LA0/LA1/LA1.1 evidence | `/home/pavelk/rosco/kilo68k_backups/KILO68K_LA2_PRE_INSTALL_LIBS_BACKUP_2026-11-30/` | `f8c22a93f0e678cec58b97ab51679a3e96de5b55eff546008157a5e2b8466af5` |
| LA2 installation evidence, KMLA2.BIN | `/home/pavelk/rosco/kilo68k_diag/KILO68K_LA2_INSTALL_2026-11-30/` | `44cbbda0945f1c1816d94427184ec261025eaf3300155112feebe5b752375353` |
| LA3 procedure | `/home/pavelk/rosco/kilo68k_diag/KILO68K_LA3_SMOKE_PREP_2026-11-30/` | `865806315318c88564659d91fae78d62a9c2f1577346e692189ec65b47ae3600` |
| LA3 closure | `/home/pavelk/rosco/kilo68k_diag/KILO68K_LA3_CLOSE_2026-11-30/` | `13f516b6dd6689928fa279507a2ef7368d9677749ba9ac5ce47f25218d92bc92` |
| Historical `libm.a`, F2.1 builds | `/home/pavelk/rosco/kilo68k_diag/M23_GITFIN_F2_1_2026-11-30/` | `ed16682a74bcc151392cf94712fe52e0c03a2a573fff017f7ed38ac691da0cd9` |

## 8. Next development priority
1. File I/O capability audit: re-assess the M3.1 evidence, `sdfat.h`, `basicio.h`
   and `machine.h`. Do not assume working POSIX file operations or safe FAT write
   semantics.
2. Safe read-only Open.
3. Save only after write-path reliability is established.
