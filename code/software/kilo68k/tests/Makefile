# Native tests only: never included by the firmware Makefile.
HOST_CC ?= cc
# O2: main.c links the Open path (open.c, fileio.c); the editor/terminal
# suites use inert SD/FAT stand-ins (sdfat_stub.c). The sdfat headers need
# -Wno-unused-function, as in software.mk for the target.
CPPFLAGS = -I.. -I../../libs/src/termios/include -I../../libs/src/sdfat/include
CFLAGS = -std=c11 -O1 -g -Wall -Wextra -Werror -pedantic -Wno-unused-function
SOURCES = test.c ansi.c ../editor.c ../terminal.c ../main.c ../open.c ../fileio.c sdfat_stub.c
HEADERS = ansi.h ../editor.h ../terminal.h ../open.h ../fileio.h ../../libs/src/termios/include/termios.h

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
FILEIO_SOURCES = test_fileio.c ../fileio.c ../editor.c
FILEIO_HEADERS = ../fileio.h ../editor.h ../../libs/src/sdfat/include/sdfat.h ../../libs/src/sdfat/include/fat_filelib.h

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
OPEN_SOURCES = test_open.c ansi.c ../main.c ../terminal.c ../editor.c ../open.c ../fileio.c
OPEN_HEADERS = ansi.h ../editor.h ../terminal.h ../open.h ../fileio.h ../../libs/src/sdfat/include/sdfat.h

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
