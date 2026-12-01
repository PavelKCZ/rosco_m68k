ROSCO_M68K_DIR ?= ../../..
override CPU = 68010
override ARCH = 68010
override TUNE = 68010

# Select diagnostic source only for the explicit EXTRA_CFLAGS variants.
# software.mk expands these variables when selecting its objects.
ifneq ($(filter -DKILO_D07_TRACE_ONLY% -DKILO_D07_TRACE_TIMING%,$(EXTRA_CFLAGS)),)
override CSOURCES := $(wildcard *.c)
else
override CSOURCES := $(filter-out d07_diag.c,$(wildcard *.c))
endif

include $(ROSCO_M68K_DIR)/code/software/software.mk

# Existing libm provides __errno used by libtermios. libsdfat provides the
# read-only Open path (fileio.c); software.mk appends -lprintf -lcstdlib ...
EXTRA_LIBS = -ltermios -lm -lsdfat
