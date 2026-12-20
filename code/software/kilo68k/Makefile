ROSCO_M68K_DIR ?= ../../..
override CPU = 68010
override ARCH = 68010
override TUNE = 68010

# Select diagnostic source only for the explicit EXTRA_CFLAGS variants.
# software.mk expands these variables when selecting its objects.
ifneq ($(filter -DKILO_D07_TRACE_ONLY% -DKILO_D07_TRACE_TIMING%,$(EXTRA_CFLAGS)),)
override CSOURCES := $(filter-out perf.c,$(wildcard *.c))
else
override CSOURCES := $(filter-out d07_diag.c perf.c,$(wildcard *.c))
endif
# Stage 6A.1-B: the performance instrumentation only with -DKILO_PERF (the
# matching libsdfat must be built with the same flag).
ifneq ($(filter -DKILO_PERF,$(EXTRA_CFLAGS)),)
override CSOURCES += perf.c
endif

include $(ROSCO_M68K_DIR)/code/software/software.mk

# Stage 6A.5: the production Kilo68k requires a libsdfat built with
# -DFATFS_DIR_EOD=1 (FAT end-of-directory termination). The link fails against
# a library built without it instead of silently using the full-scan
# reference. KILO_DIR_EOD=0 builds the reference configuration.
KILO_DIR_EOD ?= 1
ifeq ($(KILO_DIR_EOD),1)
EXTRA_LDFLAGS += --require-defined=fatfs_cfg_dir_eod
endif

# Existing libm provides __errno used by libtermios. libsdfat provides the
# read-only Open path (fileio.c); software.mk appends -lprintf -lcstdlib ...
EXTRA_LIBS = -ltermios -lm -lsdfat
