# Make rosco_m68k libraries
# 
# Copyright (c) 2020 Ross Bamford
# See LICENSE

CPU?=68010
EXTRA_CFLAGS?=-g -O2
EXTRA_CXXFLAGS?=-g -O2
DEFINES:=$(DEFINES) -DROSCO_M68K_SYSLIBS
FLAGS=-ffreestanding -ffunction-sections -fdata-sections				\
			-nostartfiles -Wall -Wpedantic -Werror      				\
			-mcpu=$(CPU) -march=$(CPU) -mtune=$(CPU)    				\
			$(DEFINES)
CFLAGS=-std=c11 $(FLAGS)
CXXFLAGS=-std=c++20 -fno-exceptions -fno-rtti $(FLAGS)
ASFLAGS=-Felf -m$(CPU) -quiet $(DEFINES)
ARFLAGS=
CC=m68k-elf-rosco-gcc
CXX=m68k-elf-rosco-g++
LD=m68k-elf-rosco-ld
AR=m68k-elf-rosco-ar
RANLIB=m68k-elf-rosco-ranlib
AS=vasmm68k_mot
RM_F=rm -f
RM_RF=$(RM_F) -r
MKDIR_P=mkdir -p
CP_R=cp -r

INSTALL_DIR=./build
INSTALL_LIB=$(INSTALL_DIR)/lib
INSTALL_INC=$(INSTALL_DIR)/include

UBERLIB=librosco_m68k.a

# Recipe for every library archive: recreate the archive from exactly its
# listed objects. Updating an existing archive in place ("ar r") never
# removes members that are no longer built, so they would survive.
define ARCHIVE_RECIPE
$(RM_F) $@
$(AR) $(ARFLAGS) rs $@ $(filter %.o,$^)
$(RANLIB) $@
endef

# $(call ARCHIVE_MEMBERS_CHECK,archive,objects): force the archive to be
# rebuilt when its current members differ from the intended objects (for
# example an object removed from the list, or a stale member). File
# timestamps alone cannot detect a removed object. The comparison is exact
# and ordered ("ar t" lists members in the order ARCHIVE_RECIPE adds them),
# so duplicate members are detected too; object lists must therefore not
# contain the same object twice.
define ARCHIVE_MEMBERS_CHECK
ifneq ($$(strip $$(notdir $(2))),$$(strip $$(shell $$(AR) t $(1) 2>/dev/null)))
$(1): FORCE
endif
endef

# Avoid plain "make" building only the first target encountered, causing confusion
decoy:
	@echo Please use \"make all\" to build all the libraries.

include src/cstdlib/include.mk
include src/termios/include.mk
include src/sdfat/include.mk
include src/machine/include.mk
include src/easy68k/include.mk
include src/debug_stub/include.mk
include src/start_serial/include.mk
include src/vterm/include.mk
include src/libm/include.mk
include src/sst_flash/include.mk
include src/shmall/include.mk
include src/kernel/include.mk
include src/gdb/include.mk

# Keep this at the end, or it'll error out _sometimes_ and we don't really know why...
include src/printf/include.mk

%.o : %.c
	$(CC) -c $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $<

%.o : %.cpp
	$(CXX) -c $(CXXFLAGS) $(EXTRA_CXXFLAGS) -o $@ $<

%.o : %.S
	$(AS) $(ASFLAGS) -o $@ $<

%.o : %.asm
	$(AS) $(ASFLAGS) -o $@ $<

.PHONY: all install clean clobber FORCE

FORCE:

all: $(UBERLIB) $(LIBS)

# The aggregate archive keeps the no-float printf and excludes the soft-float
# variant: both define the same symbols, and programs that link only
# -lrosco_m68k (e.g. tests/uberlib-test) have always resolved printf to the
# no-float object. Floating-point printf needs -lprintf-softfloat linked
# without -lrosco_m68k providing printf first. (filter-out takes % patterns,
# not shell globs.)
UBERLIB_OBJECTS := $(filter-out %/printf-softfloat.o,$(OBJECTS))
$(eval $(call ARCHIVE_MEMBERS_CHECK,$(UBERLIB),$(UBERLIB_OBJECTS)))

$(UBERLIB): $(UBERLIB_OBJECTS)
	$(ARCHIVE_RECIPE)

install: $(UBERLIB) $(LIBS)
	$(MKDIR_P) $(INSTALL_INC)
	$(MKDIR_P) $(INSTALL_LIB)
	$(MKDIR_P) $(INSTALL_LIB)/ld/serial
	$(CP_R) $(INCLUDES) $(INSTALL_INC)
	$(CP_R) $(LIBS) $(INSTALL_LIB)
	$(CP_R) $(UBERLIB) $(INSTALL_LIB)
	$(CP_R) src/start_serial/link_scripts/* $(INSTALL_LIB)/ld/serial

clean: 
	$(RM_F) $(OBJECTS) $(LIBS) $(UBERLIB)

clobber: clean
	$(RM_RF)	$(INSTALL_DIR)

