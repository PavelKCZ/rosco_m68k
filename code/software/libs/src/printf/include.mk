LIB=printf
LIBOBJECTS=$(DIR)/putchar.o
LIBINCLUDES=$(DIR)/include
LOCAL_DEFINES=-DPRINTF_INCLUDE_CONFIG_H

# ---===---
DIR := $(shell dirname $(lastword $(MAKEFILE_LIST)))
UPPERLIB := $(shell echo $(LIB) | tr '[:lower:]' '[:upper:]')
SOFTFLOAT_BINARY := lib$(LIB)-softfloat.a
NOFLOAT_BINARY := lib$(LIB).a
CFLAGS  := $(CFLAGS) -I$(LIBINCLUDES) -DBUILD_ROSCOM68K_$(UPPERLIB)_LIB $(LOCAL_DEFINES)
OBJECTS := $(OBJECTS) $(LIBOBJECTS) $(DIR)/printf-nofloat.o $(DIR)/printf-softfloat.o
INCLUDES := $(INCLUDES) $(DIR)/include/*
LIBS := $(LIBS) $(DIR)/$(SOFTFLOAT_BINARY) $(DIR)/$(NOFLOAT_BINARY)

.PHONY: printfs
printfs: $(DIR)/$(SOFTFLOAT_BINARY) $(DIR)/$(NOFLOAT_BINARY)

# Use $@/$< in the recipes: $(DIR) is expanded only when the recipe runs and
# by then refers to whichever include.mk was read last.
$(DIR)/printf-softfloat.o: $(DIR)/printf.c
	$(CC) -c $(CFLAGS) $(EXTRA_CFLAGS) -o $@ $<

$(DIR)/printf-nofloat.o: $(DIR)/printf.c
	$(CC) -c $(CFLAGS) $(EXTRA_CFLAGS) -DPRINTF_DISABLE_SUPPORT_FLOAT -o $@ $<

$(eval $(call ARCHIVE_MEMBERS_CHECK,$(DIR)/$(SOFTFLOAT_BINARY),$(LIBOBJECTS) $(DIR)/printf-softfloat.o))
$(DIR)/$(SOFTFLOAT_BINARY): $(LIBOBJECTS) $(DIR)/printf-softfloat.o
	$(ARCHIVE_RECIPE)

$(eval $(call ARCHIVE_MEMBERS_CHECK,$(DIR)/$(NOFLOAT_BINARY),$(LIBOBJECTS) $(DIR)/printf-nofloat.o))
$(DIR)/$(NOFLOAT_BINARY): $(LIBOBJECTS) $(DIR)/printf-nofloat.o
	$(ARCHIVE_RECIPE)

