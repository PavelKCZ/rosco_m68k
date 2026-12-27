# Native tests only: never included by the firmware Makefile.
HOST_CC ?= cc
# O2: main.c links the Open path (open.c, fileio.c); the editor/terminal
# suites use inert SD/FAT stand-ins (sdfat_stub.c). The sdfat headers need
# -Wno-unused-function, as in software.mk for the target.
CPPFLAGS = -I.. -I../../libs/src/termios/include -I../../libs/src/sdfat/include
CFLAGS = -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic -Wno-unused-function
SOURCES = test.c ansi.c ../editor.c ../terminal.c ../main.c ../open.c ../fileio.c ../docid.c ../prompt.c ../lineedit.c ../help.c ../save.c ../fsave.c sdfat_stub.c ../clip.c ../block.c ../find.c ../findcmd.c hostclock.c
HEADERS = ansi.h ../findcmd.h ../find.h ../editor.h ../terminal.h ../open.h ../fileio.h ../docid.h ../prompt.h ../lineedit.h ../help.h ../save.h ../fsave.h ../../libs/src/termios/include/termios.h

.PHONY: test sanitize
test: build/test
	./build/test

sanitize: build/test-sanitize
	./build/test-sanitize

build/test: $(SOURCES) $(HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SOURCES) -o $@

build/test-sanitize: $(SOURCES) $(HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(SOURCES) -o $@

.PHONY: test-diagnostics sanitize-diagnostics
test-diagnostics: build/test-diagnostics
	./build/test-diagnostics

sanitize-diagnostics: build/test-diagnostics-sanitize
	./build/test-diagnostics-sanitize

build/test-diagnostics: $(SOURCES) $(HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_RX_DIAGNOSTICS $(SOURCES) -o $@

build/test-diagnostics-sanitize: $(SOURCES) $(HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_RX_DIAGNOSTICS -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(SOURCES) -o $@

# Read-only file loading core (fileio.c, stage O1) against a mocked SD/FAT
# layer (fat_types.h selects a 32-bit uint32 on the 64-bit host itself). The
# sdfat headers need -Wno-unused-function, as in software.mk for the target.
FILEIO_CFLAGS = $(CFLAGS) -Wno-unused-function
FILEIO_CPPFLAGS = -I.. -I../../libs/src/sdfat/include
FILEIO_SOURCES = test_fileio.c ../fileio.c ../editor.c ../docid.c
FILEIO_HEADERS = ../fileio.h ../editor.h ../docid.h ../../libs/src/sdfat/include/sdfat.h ../../libs/src/sdfat/include/fat_filelib.h

.PHONY: test-fileio sanitize-fileio
test-fileio: build/test-fileio
	./build/test-fileio

sanitize-fileio: build/test-fileio-sanitize
	./build/test-fileio-sanitize

build/test-fileio: $(FILEIO_SOURCES) $(FILEIO_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(FILEIO_SOURCES) -o $@

build/test-fileio-sanitize: $(FILEIO_SOURCES) $(FILEIO_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(FILEIO_SOURCES) -o $@

# O2: read-only Open integration (real kmain, terminal, editor, open, fileio)
# against scripted termios and SD/FAT mocks.
OPEN_SOURCES = test_open.c ansi.c ../main.c ../terminal.c ../editor.c ../open.c ../fileio.c ../docid.c ../prompt.c ../lineedit.c ../help.c ../save.c ../fsave.c ../clip.c ../block.c ../find.c ../findcmd.c hostclock.c
OPEN_HEADERS = ansi.h ../editor.h ../terminal.h ../open.h ../fileio.h ../docid.h ../prompt.h ../lineedit.h ../help.h ../save.h ../fsave.h ../prompt.h ../save.h ../fsave.h ../../libs/src/sdfat/include/sdfat.h

.PHONY: test-open sanitize-open
test-open: build/test-open
	./build/test-open

sanitize-open: build/test-open-sanitize
	./build/test-open-sanitize

build/test-open: $(OPEN_SOURCES) $(OPEN_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(OPEN_SOURCES) -o $@

build/test-open-sanitize: $(OPEN_SOURCES) $(OPEN_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(OPEN_SOURCES) -o $@

# M2.3-RXFIX3 white-box checks: test_rxfix3.c includes ../editor.c directly.
.PHONY: test-rxfix3 sanitize-rxfix3
test-rxfix3: build/test-rxfix3
	./build/test-rxfix3

sanitize-rxfix3: build/test-rxfix3-sanitize
	./build/test-rxfix3-sanitize

build/test-rxfix3: test_rxfix3.c ../editor.c ../editor.h ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) test_rxfix3.c -o $@

build/test-rxfix3-sanitize: test_rxfix3.c ../editor.c ../editor.h ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all test_rxfix3.c -o $@

# FIO-SAVE I1: document identity, line-ending model and serializer, with the
# production Open normaliser (fileio.c) over an in-memory single-file mock.
DOCID_SOURCES = test_docid.c ../docid.c ../editor.c ../fileio.c
DOCID_HEADERS = ../docid.h ../editor.h ../fileio.h

.PHONY: test-docid sanitize-docid
test-docid: build/test-docid
	./build/test-docid

sanitize-docid: build/test-docid-sanitize
	./build/test-docid-sanitize

build/test-docid: $(DOCID_SOURCES) $(DOCID_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(DOCID_SOURCES) -o $@

build/test-docid-sanitize: $(DOCID_SOURCES) $(DOCID_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(DOCID_SOURCES) -o $@

# FIO-SAVE I2: Save As storage core against the REAL integrated fat_io_lib.
# The library is compiled separately with the target's fat_custom.h values
# (only the endianness differs); the application sources use their default
# view of the headers, exactly as in the target build. A few fl_* entry
# points are wrapped (-Wl,--wrap) for clearly labelled test doubles; the
# wrappers pass through unless a case arms an injection.
LIBSRC = ../../libs/src/sdfat/fat_io_lib
# Stage 6A.5: the library is tested in the production configuration (FAT
# end-of-directory termination). DIR_EOD=0 tests the full-scan reference;
# compiler flags are not tracked, so remove build/ when switching.
DIR_EOD ?= 1
HOSTLIB_DEFS = -DFATFS_IS_LITTLE_ENDIAN=1 -DFATFS_INC_WRITE_SUPPORT=1 -DFATFS_INC_FORMAT_SUPPORT=1 \
	-DFATFS_INC_TIME_DATE_SUPPORT=0 -DFATFS_INC_LFN_SUPPORT=1 -DFATFS_DIR_LIST_SUPPORT=1 \
	-DFATFS_MAX_OPEN_FILES=16 -DFAT_BUFFER_SECTORS=8 -DFAT_BUFFERS=4 \
	-DFAT_CLUSTER_CACHE_ENTRIES=128 -DBUILD_ROSCOM68K_SDFAT_LIB -DFATFS_DIR_EOD=$(DIR_EOD)
HOSTLIB_NAMES = fat_access fat_cache fat_filelib fat_format fat_misc fat_string fat_table fat_write
HOSTLIB_OBJS = $(HOSTLIB_NAMES:%=build/hostlib/%.o)
HOSTLIB_SAN_OBJS = $(HOSTLIB_NAMES:%=build/hostlib-san/%.o)
SAN = -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
WRAPS = -Wl,--wrap=fl_fclose,--wrap=fl_shutdown,--wrap=fl_last_error,--wrap=fl_last_rollback_error,--wrap=fl_attach_media,--wrap=fl_get_geometry,--wrap=fl_lookup,--wrap=fl_fopen,--wrap=fl_fread,--wrap=fl_fcreate
FSAVE_APP = ../fsave.c ../fileio.c ../docid.c ../editor.c hostsd.c
FSAVE_HEADERS = ../fsave.h ../fileio.h ../docid.h ../editor.h hostsd.h

build/hostlib/%.o: $(LIBSRC)/%.c
	mkdir -p build/hostlib
	$(HOST_CC) -std=c11 -g -O1 -Wno-unused-function -Wno-unused-parameter -Wno-format $(HOSTLIB_DEFS) -I../../libs/src/sdfat/include -c $< -o $@

build/hostlib-san/%.o: $(LIBSRC)/%.c
	mkdir -p build/hostlib-san
	$(HOST_CC) -std=c11 -g -O1 $(SAN) -Wno-unused-function -Wno-unused-parameter -Wno-format $(HOSTLIB_DEFS) -I../../libs/src/sdfat/include -c $< -o $@

build/fixtures/fixtures.json: mkfat_fixtures.py
	mkdir -p build/fixtures
	/usr/bin/python3 -I -B mkfat_fixtures.py build/fixtures

.PHONY: fixtures test-fsave-img sanitize-fsave-img
fixtures: build/fixtures/fixtures.json

test-fsave-img: build/test-fsave-img build/fixtures/fixtures.json
	rm -rf build/out && mkdir -p build/out
	./build/test-fsave-img

sanitize-fsave-img: build/test-fsave-img-sanitize build/fixtures/fixtures.json
	rm -rf build/out && mkdir -p build/out
	./build/test-fsave-img-sanitize

build/test-fsave-img: test_fsave_img.c $(FSAVE_APP) $(FSAVE_HEADERS) $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) -DKILO_FSAVE_TEST_HOOKS test_fsave_img.c $(FSAVE_APP) $(HOSTLIB_OBJS) $(WRAPS) -o $@

build/test-fsave-img-sanitize: test_fsave_img.c $(FSAVE_APP) $(FSAVE_HEADERS) $(HOSTLIB_SAN_OBJS) Makefile
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(SAN) -DKILO_FSAVE_TEST_HOOKS test_fsave_img.c $(FSAVE_APP) $(HOSTLIB_SAN_OBJS) $(WRAPS) -o $@

# FIO-SAVE I2: pure fsave.c helpers (path rules, raw validation, snapshot
# checks, fence) with synthetic inputs.
UNIT_SOURCES = test_fsave_unit.c ../fsave.c ../fileio.c ../docid.c ../editor.c

.PHONY: test-fsave-unit sanitize-fsave-unit
test-fsave-unit: build/test-fsave-unit
	./build/test-fsave-unit

sanitize-fsave-unit: build/test-fsave-unit-sanitize
	./build/test-fsave-unit-sanitize

build/test-fsave-unit: $(UNIT_SOURCES) $(FSAVE_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(UNIT_SOURCES) -o $@

build/test-fsave-unit-sanitize: $(UNIT_SOURCES) $(FSAVE_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(SAN) $(UNIT_SOURCES) -o $@

# FIO-SAVE I3/I4: integrated Save As / Open / Quit / overflow scenarios with
# the real kmain, a scripted terminal and the REAL fat_io_lib over images.
SAVE_APP = ../main.c ../terminal.c ../editor.c ../prompt.c ../lineedit.c ../help.c ../open.c ../save.c ../fsave.c ../fileio.c ../docid.c ../clip.c ../block.c ../find.c ../findcmd.c hostclock.c
SAVE_SOURCES = test_save.c ansi.c hostsd.c $(SAVE_APP)
SAVE_WRAPS = -Wl,--wrap=fl_shutdown,--wrap=fl_last_error,--wrap=fl_fwrite,--wrap=fl_last_rollback_error
SAVE_HEADERS = ansi.h hostsd.h ../editor.h ../terminal.h ../prompt.h ../lineedit.h ../help.h ../open.h ../save.h ../fsave.h ../fileio.h ../docid.h

.PHONY: test-save sanitize-save test-save-i3
test-save: build/test-save build/fixtures/fixtures.json
	./build/test-save

sanitize-save: build/test-save-sanitize build/fixtures/fixtures.json
	./build/test-save-sanitize

test-save-i3: build/test-save-i3 build/fixtures/fixtures.json
	./build/test-save-i3

build/test-save: $(SAVE_SOURCES) $(SAVE_HEADERS) $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_FSAVE_TEST_HOOKS $(SAVE_SOURCES) $(HOSTLIB_OBJS) $(SAVE_WRAPS) -o $@

build/test-save-i3: $(SAVE_SOURCES) $(SAVE_HEADERS) $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_FSAVE_TEST_HOOKS -DKILO_TEST_I3_ONLY $(SAVE_SOURCES) $(HOSTLIB_OBJS) $(SAVE_WRAPS) -o $@

build/test-save-sanitize: $(SAVE_SOURCES) $(SAVE_HEADERS) $(HOSTLIB_SAN_OBJS) Makefile
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) -DKILO_FSAVE_TEST_HOOKS $(SAVE_SOURCES) $(HOSTLIB_SAN_OBJS) $(SAVE_WRAPS) -o $@

# Stage 6A.1-B: the same integration suite with the performance
# instrumentation compiled into the application and the library. The report
# screen is not shown (KILO_PERF_NOSHOW), so the scripted terminal input is
# unchanged; KILO_PERF_HOST_DUMP=1 prints the reports to stderr. With
# HOSTSD_TRACE=<file> hostsd.c records every SD call for the reference
# equivalence comparison.
PERF_DEFS = -DKILO_PERF -DKILO_PERF_HOST -DKILO_PERF_NOSHOW
HOSTLIB_PERF_OBJS = $(HOSTLIB_NAMES:%=build/hostlib-perf/%.o)
HOSTLIB_PERF_SAN_OBJS = $(HOSTLIB_NAMES:%=build/hostlib-perf-san/%.o)

build/hostlib-perf/%.o: $(LIBSRC)/%.c ../../libs/src/sdfat/include/fat_perf.h
	mkdir -p build/hostlib-perf
	$(HOST_CC) -std=c11 -g -O1 -Wno-unused-function -Wno-unused-parameter -Wno-format $(HOSTLIB_DEFS) -DKILO_PERF -I../../libs/src/sdfat/include -c $< -o $@

build/hostlib-perf-san/%.o: $(LIBSRC)/%.c ../../libs/src/sdfat/include/fat_perf.h
	mkdir -p build/hostlib-perf-san
	$(HOST_CC) -std=c11 -g -O1 $(SAN) -Wno-unused-function -Wno-unused-parameter -Wno-format $(HOSTLIB_DEFS) -DKILO_PERF -I../../libs/src/sdfat/include -c $< -o $@

.PHONY: test-save-perf sanitize-save-perf
test-save-perf: build/test-save-perf build/fixtures/fixtures.json
	./build/test-save-perf

sanitize-save-perf: build/test-save-perf-sanitize build/fixtures/fixtures.json
	./build/test-save-perf-sanitize

build/test-save-perf: $(SAVE_SOURCES) ../perf.c ../perf.h $(SAVE_HEADERS) $(HOSTLIB_PERF_OBJS) Makefile
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(PERF_DEFS) -DKILO_FSAVE_TEST_HOOKS $(SAVE_SOURCES) ../perf.c $(HOSTLIB_PERF_OBJS) $(SAVE_WRAPS) -o $@

build/test-save-perf-sanitize: $(SAVE_SOURCES) ../perf.c ../perf.h $(SAVE_HEADERS) $(HOSTLIB_PERF_SAN_OBJS) Makefile
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) $(PERF_DEFS) -DKILO_FSAVE_TEST_HOOKS $(SAVE_SOURCES) ../perf.c $(HOSTLIB_PERF_SAN_OBJS) $(SAVE_WRAPS) -o $@

# FIO-SAVE I1-I4-R1: focused regression tests for RV-I1I4-01..05 (REAL and
# clearly labelled DOUBLE cases). NEGCTRL_DIR may point to the original
# I1-I4 candidate sources for the negative control (-DKILO_R1_NEGCONTROL).
R1_WRAPS = $(WRAPS),--wrap=fl_fwrite
R1_APP = ../fsave.c ../fileio.c ../docid.c ../editor.c hostsd.c

.PHONY: test-fsave-r1 sanitize-fsave-r1
test-fsave-r1: build/test-fsave-r1 build/fixtures/fixtures.json
	./build/test-fsave-r1

sanitize-fsave-r1: build/test-fsave-r1-sanitize build/fixtures/fixtures.json
	./build/test-fsave-r1-sanitize

build/test-fsave-r1: test_fsave_r1.c $(R1_APP) $(FSAVE_HEADERS) $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) -DKILO_FSAVE_TEST_HOOKS test_fsave_r1.c $(R1_APP) $(HOSTLIB_OBJS) $(R1_WRAPS) -o $@

build/test-fsave-r1-sanitize: test_fsave_r1.c $(R1_APP) $(FSAVE_HEADERS) $(HOSTLIB_SAN_OBJS) Makefile
	$(HOST_CC) $(FILEIO_CPPFLAGS) $(FILEIO_CFLAGS) $(SAN) -DKILO_FSAVE_TEST_HOOKS test_fsave_r1.c $(R1_APP) $(HOSTLIB_SAN_OBJS) $(R1_WRAPS) -o $@

# Stage 1 UI-LINEEDIT: the single-line input editor (no I/O).
LINEEDIT_SOURCES = test_lineedit.c ../lineedit.c
LINEEDIT_HEADERS = ../lineedit.h ../terminal.h

.PHONY: test-lineedit sanitize-lineedit
test-lineedit: build/test-lineedit
	./build/test-lineedit

sanitize-lineedit: build/test-lineedit-sanitize
	./build/test-lineedit-sanitize

build/test-lineedit: $(LINEEDIT_SOURCES) $(LINEEDIT_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) $(LINEEDIT_SOURCES) -o $@

build/test-lineedit-sanitize: $(LINEEDIT_SOURCES) $(LINEEDIT_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(LINEEDIT_SOURCES) -o $@

# Stage 4B EDIT-BLOCK core: selection, block operations and the internal
# clipboard (editor.c, clip.c) against a string model; terminal stand-ins in
# the test itself.
BLOCK_SOURCES = test_block.c ../editor.c ../clip.c
BLOCK_HEADERS = ../editor.h ../clip.h ../terminal.h

.PHONY: test-block sanitize-block
test-block: build/test-block
	./build/test-block

sanitize-block: build/test-block-sanitize
	./build/test-block-sanitize

build/test-block: $(BLOCK_SOURCES) $(BLOCK_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) $(BLOCK_SOURCES) -o $@

build/test-block-sanitize: $(BLOCK_SOURCES) $(BLOCK_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all $(BLOCK_SOURCES) -o $@

# Stage 4C EDIT-BLOCK integration. test-block-keys: the terminal parser
# (block keys, PgUp/PgDn, lone Esc) in the production, KILO_PERF and
# KILO_RX_DIAGNOSTICS configurations. test-block-ui: selection rendering,
# partial/full frame equivalence, frame sizes and the block commands through
# the real kmain (inert SD/FAT stubs).
KEYS_SOURCES = test_block_keys.c ../terminal.c
UI_SOURCES = test_block_ui.c ../main.c ../terminal.c ../editor.c ../open.c ../fileio.c ../docid.c ../prompt.c ../lineedit.c ../help.c ../save.c ../fsave.c ../clip.c ../block.c sdfat_stub.c ../find.c ../findcmd.c hostclock.c
UI_HEADERS = ../editor.h ../terminal.h ../clip.h ../block.h ../help.h ../prompt.h

.PHONY: test-block-keys sanitize-block-keys test-block-ui sanitize-block-ui
test-block-keys: build/test-block-keys build/test-block-keys-perf build/test-block-keys-rxdiag
	./build/test-block-keys && ./build/test-block-keys-perf && ./build/test-block-keys-rxdiag

sanitize-block-keys: $(KEYS_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) $(KEYS_SOURCES) -o build/test-block-keys-sanitize
	./build/test-block-keys-sanitize

build/test-block-keys: $(KEYS_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(KEYS_SOURCES) -o $@

build/test-block-keys-perf: $(KEYS_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_PERF $(KEYS_SOURCES) -o $@

build/test-block-keys-rxdiag: $(KEYS_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_RX_DIAGNOSTICS $(KEYS_SOURCES) -o $@

test-block-ui: build/test-block-ui
	./build/test-block-ui

sanitize-block-ui: build/test-block-ui-sanitize
	./build/test-block-ui-sanitize

build/test-block-ui: $(UI_SOURCES) $(UI_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(UI_SOURCES) -o $@

build/test-block-ui-sanitize: $(UI_SOURCES) $(UI_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) $(UI_SOURCES) -o $@

# Stage 3B FAT-EXCHANGE: fl_exchange against the REAL library (hostlib objects)
# over copies of the mkfat FAT16/FAT32 fixtures, with an in-memory medium and
# deterministic write/read faults. Images of representative cases go to
# build/xchg_out for fatcheck / fsck.fat -n.
XCHG_FLAGS = -std=c11 -g -O1 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter $(HOSTLIB_DEFS) -I../../libs/src/sdfat/include

.PHONY: test-fat-exchange sanitize-fat-exchange
test-fat-exchange: build/test-fat-exchange build/fixtures/fixtures.json
	rm -rf build/xchg_out && mkdir -p build/xchg_out
	./build/test-fat-exchange build/fixtures build/xchg_out

sanitize-fat-exchange: build/test-fat-exchange-sanitize build/fixtures/fixtures.json
	rm -rf build/xchg_out && mkdir -p build/xchg_out
	./build/test-fat-exchange-sanitize build/fixtures build/xchg_out

build/test-fat-exchange: test_fat_exchange.c $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(XCHG_FLAGS) test_fat_exchange.c $(HOSTLIB_OBJS) -o $@

build/test-fat-exchange-sanitize: test_fat_exchange.c $(HOSTLIB_SAN_OBJS) Makefile
	$(HOST_CC) $(XCHG_FLAGS) $(SAN) test_fat_exchange.c $(HOSTLIB_SAN_OBJS) -o $@

# Stage 6A.5: FAT end-of-directory termination (expectations follow DIR_EOD)
.PHONY: test-dir-eod sanitize-dir-eod
test-dir-eod: build/test-dir-eod build/fixtures/fixtures.json
	./build/test-dir-eod build/fixtures

sanitize-dir-eod: build/test-dir-eod-sanitize build/fixtures/fixtures.json
	./build/test-dir-eod-sanitize build/fixtures

build/test-dir-eod: test_dir_eod.c $(HOSTLIB_OBJS) Makefile
	$(HOST_CC) $(XCHG_FLAGS) test_dir_eod.c $(HOSTLIB_OBJS) -o $@

build/test-dir-eod-sanitize: test_dir_eod.c $(HOSTLIB_SAN_OBJS) Makefile
	$(HOST_CC) $(XCHG_FLAGS) $(SAN) test_dir_eod.c $(HOSTLIB_SAN_OBJS) -o $@

# Stage 5B EDIT-FIND/REPLACE core. test-find: KMP search, counting and
# Replace All (find.c) and the editor primitives against a naive oracle, with
# terminal stand-ins (step-counted RX service cadence). test-find-rx: the
# operation-scoped input mode and the cancellation scanner (terminal.c) with
# a scripted termios and a test clock.
FIND_SOURCES = test_find.c ../find.c ../editor.c ../clip.c
FIND_HEADERS = ../find.h ../editor.h ../clip.h ../terminal.h
FIND_RX_SOURCES = test_find_rx.c ../terminal.c

.PHONY: test-find sanitize-find test-find-rx sanitize-find-rx
test-find: build/test-find
	./build/test-find

sanitize-find: build/test-find-sanitize
	./build/test-find-sanitize

build/test-find: $(FIND_SOURCES) $(FIND_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) -DFIND_TEST_STATS $(FIND_SOURCES) -o $@

build/test-find-sanitize: $(FIND_SOURCES) $(FIND_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) -I.. $(CFLAGS) -DFIND_TEST_STATS $(SAN) $(FIND_SOURCES) -o $@

test-find-rx: build/test-find-rx build/test-find-rx-perf build/test-find-rx-rxdiag
	./build/test-find-rx && ./build/test-find-rx-perf && ./build/test-find-rx-rxdiag

sanitize-find-rx: build/test-find-rx-sanitize
	./build/test-find-rx-sanitize

build/test-find-rx: $(FIND_RX_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(FIND_RX_SOURCES) -o $@

build/test-find-rx-perf: $(FIND_RX_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_PERF $(FIND_RX_SOURCES) -o $@

build/test-find-rx-rxdiag: $(FIND_RX_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) -DKILO_RX_DIAGNOSTICS $(FIND_RX_SOURCES) -o $@

build/test-find-rx-sanitize: $(FIND_RX_SOURCES) ../terminal.h Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) $(FIND_RX_SOURCES) -o $@

# Stage 5C EDIT-FIND/REPLACE integration: the commands through the real kmain
# (scripted terminal, attribute VT model, host clock) and direct full/partial
# frame equivalence with match highlights.
FIND_UI_SOURCES = test_find_ui.c ../main.c ../terminal.c ../editor.c ../open.c ../fileio.c ../docid.c ../prompt.c ../lineedit.c ../help.c ../save.c ../fsave.c ../clip.c ../block.c ../find.c ../findcmd.c hostclock.c sdfat_stub.c
FIND_UI_HEADERS = ../editor.h ../terminal.h ../find.h ../findcmd.h ../prompt.h ../lineedit.h ../help.h

.PHONY: test-find-ui sanitize-find-ui
test-find-ui: build/test-find-ui
	./build/test-find-ui

sanitize-find-ui: build/test-find-ui-sanitize
	./build/test-find-ui-sanitize

build/test-find-ui: $(FIND_UI_SOURCES) $(FIND_UI_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(FIND_UI_SOURCES) -o $@

build/test-find-ui-sanitize: $(FIND_UI_SOURCES) $(FIND_UI_HEADERS) Makefile
	mkdir -p build
	$(HOST_CC) $(CPPFLAGS) $(CFLAGS) $(SAN) $(FIND_UI_SOURCES) -o $@
