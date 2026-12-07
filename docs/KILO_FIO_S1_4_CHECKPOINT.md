# Kilo68k FIO-S1.4 — FAT write-path runtime validation — technical checkpoint (2026-12-07)

**Status:** **COMPLETE / VERIFIED / PRESERVED** within the agreed scope:
- normal-write validation on the host, in the development emulator and on physical hardware;
- fault validation in the emulator only.

The hardened `libsdfat` of commit `c3f0337` ([KILO_FIO_S1_3_F_CHECKPOINT.md](KILO_FIO_S1_3_F_CHECKPOINT.md))
completed one physical normal write campaign on an SDHC card. The result was verified
independently from full-device host images.

**Not established:**
- physical fault behaviour;
- write-rejection handling;
- busy timing;
- power-loss durability.

**Save is not implemented**, and the library is not declared safe for general-purpose Save.

No repository source changed in S1.4. The diagnostic program, the tools and all evidence are kept
outside Git in the project's diagnostic storage.

**Evidence labels:**
- [H] host;
- [T] target build;
- [E] development emulator (MAME `rosco_m68k_010p` with the physical firmware 2.43);
- [P] physical hardware, owner-operated;
- [R] reference expectation.

## 1. Method
- **Diagnostic** `S14DIAG.BIN` (53 292 B, SHA-256 `cc275adb…8518`, CRC-32 0xBC2E9E06):
  - a standalone MC68010 program linked against the F3D `libsdfat`;
  - write path: library → media callback → TRAP #13 → firmware `EFP_SD_WRITE`.
- **Fail-closed write interlock:**
  - the callback stays LOCKED until all of these pass:
    - known-answer tests;
    - firmware, CPU, VBR, TRAP #13 and 13 EFP identity checks;
    - MBR, BPB, FSInfo and geometry checks;
    - marker and directory checks;
    - the selection `N` and the literal `WRITE`;
  - every request is range-checked against the partition;
  - any unplanned firmware or verify error locks immediately (`LOCKED_FATAL`).
- **N session:** 23 scenarios.
  - N01–N19: create, extend, append, overwrite, truncate, remove, long name, churn, interleave,
    verify mode, re-attach re-verification;
  - L01–L03 and L05: API limits, including the 17th open being refused.
  - Expected net allocation: −111 clusters.
- **Independent host verifier** (`s14verify`, `s14model`, `s14gen`):
  - its own FAT32 parser and payload generator;
  - semantic and sector-change verification of before/after images;
  - second opinions from `fatcheck` and `fsck.fat -n`;
  - a region and invariance comparison of whole devices.

## 2. Results
| Stage | Result |
|---|---|
| Host [H][T] | diagnostic unit tests 125/125 and 136/136 (ASan/UBSan); host harness; interlock and verifier negative controls |
| Emulator normal N session [E] | 23/23 CLEAN_PASS; `s14verify` CLEAN_PASS; final image byte-identical to the host harness |
| Emulator limits and faults [E] | L04 CLEAN_PASS (no-space handling); F01–F05 and E01-A/B expected faults observed. W07 confirmed in the emulator model: the firmware reports a write that did not happen as successful |
| Physical pre-arm (HW-1) [P] | identity checks passed on hardware (FW `0x60000243`, VBR 0, TRAP #13, 13/13 EFP); selection declined, 0 writes; full-device image unchanged (equal SHA-256) |
| Physical N session (HW-2) [P] | 23/23 CLEAN_PASS, `SUMMARY pass=23`, free 130 785 → 130 674 (−111), 962 write callbacks / 4 874 sectors, all failure counters 0, `vfy_mis=0`, `guard_violation=0`, `LOCKED_DONE reason=COMPLETE` |
| Host verification of the physical image [P] | full-device and bounded `s14verify` CLEAN_PASS errors=0; FAT1 = FAT2; 0 lost clusters; 111 FAT entries changed; `fatcheck` 0 errors; `fsck.fat -n` rc 0 (only the intended uninitialised FSInfo free count); 2 340 changed sectors only in FSInfo (1), FAT1 (2), FAT2 (2) and data (2 335); MBR, boot sectors, reserved sectors, root entries, protected files and the card tail unchanged |
| Comparison with the offline model [R] | the physical prefix image (LBA 0–1 050 623) and partition image are **byte-identical** to the host-harness prediction (`d31bcf76…`, `b7215b3d…`) |

**First physical coverage:**
- SDHC (type 2) block addressing on the write path;
- the runtime identity of the physical firmware write vectors.

**Physical setup:**
- rosco_m68k with MC68010 @ 10 MHz, 5 MiB and firmware 2.43;
- one SanDisk Ultra 32 GB SDHC card (62 333 952 sectors), imaged on the host through a USB reader;
- serial at 38 400 8N1.

## 3. Limitations
- **One normal physical campaign:** one card, one board, one controlled power-off afterwards.
  This is not a general card or durability guarantee.
- **W07:** the SD write data-response token is not decoded. Physical write rejection was never
  provoked. Successful writes cannot show this resolved.
- **W08:** read-back and verify mode show only what the card returned in this run.
- **W23:** the firmware busy bound is unresolved.
  - The observed maximum write-callback duration was ≤ about 260 ms at 100 Hz resolution.
  - This is not a measurement of SD busy time.
- **Untested:** power loss, card-internal state, SPI-01 and physical L04. Physical fault
  injection and mode S are deferred.
- **Unchanged from S1.3-F:**
  - W06 (no rename or truncate API);
  - no general power-loss atomicity (in-place overwrite, destructive `"w"` truncation,
    sequential FAT copies, no journal).
- Kilo68k still has no Save, write, truncate, rename or delete.

## 4. Evidence (outside Git, `/home/pavelk/rosco/`)
| Content | Location | Manifest SHA-256 |
|---|---|---|
| Plan and revision R1 | `KILO68K_FIO_S1_4_VALIDATION_PLAN.md`, `KILO68K_FIO_S1_4_VALIDATION_PLAN_R1.md` | `0a04726e…`, `f31a6ae6…` (file hashes) |
| Diagnostic and host verifier | `kilo68k_diag/KILO68K_FIO_S1_4_B_2026-12-06` | `7abb8011…` |
| Emulator infrastructure | `kilo68k_diag/KILO68K_FIO_S1_4_C1_2026-12-06`, `…_C2_2026-12-06` | `f5b73c18…`, `ca92fce3…` |
| Emulator campaigns | `kilo68k_diag/KILO68K_FIO_S1_4_D1_2026-12-06`, `…_D2_2026-12-06` | `f32c4838…`, `1cd7c13e…` |
| Physical preparation | `kilo68k_diag/KILO68K_FIO_S1_4_E_PREP_2026-12-06` and its Safety Addendum 1 | `caf2682b…`, `67639e6b…` |
| Physical campaign | `KILO68K_FIO_S1_4_PHYSICAL_WORK_2026-12-07` (logs, reports, checksum records; retained full-device images I0 and I2) | `SHA256SUMS_LIGHT_HW0B` `87d9297c…`, `_HW1` `2eafafa2…`, `_HW2` `44b6d21c…` |
| Closure | `kilo68k_diag/KILO68K_FIO_S1_4_CLOSE_2026-12-07` | `5f529545…` |
| Retention addendum and cleanup record | `kilo68k_diag/KILO68K_FIO_S1_4_RETENTION_ADDENDUM_2026-12-07`, `…_CLEANUP_RECORD_2026-12-07` | `4c20658e…`, see the package |

**Evidence retention (after the validation):**
- The post-HW-1 image I1 and the four bounded views were retired on 2026-12-07 under the retention
  addendum.
- I1 was bit-identical to I0 (equal measured size and SHA-256). The views are deterministic extracts
  of I0 and I2.
- Their identities stay recorded, and the reconstruction procedure is documented. The files are
  no longer on disk.
- The validation results above were obtained before the retirement and are not affected.

The analysis of the firmware write path (S1.4-B0) is private and is not distributed.

## 5. Next step (not authorised)
- The Save design has to start from these results:
  - the W06 limits;
  - the W07, W08 and W23 decisions;
  - a write-trust model that states what "saved" may claim.
- Physical fault work (L04 on hardware, write rejection, power loss) needs a separate
  decision.
