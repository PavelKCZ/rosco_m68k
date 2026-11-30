LIB=heap
LIBOBJECTS=$(DIR)/heap.o $(DIR)/llist.o $(DIR)/rosco_m68k.o
LIBINCLUDES=$(DIR)/include

# ---===---
DIR := $(shell dirname $(lastword $(MAKEFILE_LIST)))
UPPERLIB := $(shell echo $(LIB) | tr '[:lower:]' '[:upper:]')
BINARY := lib$(LIB).a
CFLAGS  := $(CFLAGS) -I$(LIBINCLUDES) -DBUILD_ROSCOM68K_$(UPPERLIB)_LIB
CXXFLAGS := $(CXXFLAGS) -I$(LIBINCLUDES) -DBUILD_ROSCOM68K_$(UPPERLIB)_LIB
OBJECTS := $(OBJECTS) $(LIBOBJECTS)
INCLUDES := $(INCLUDES) $(DIR)/include/*
LIBS := $(LIBS) $(DIR)/$(BINARY)

$(eval $(call ARCHIVE_MEMBERS_CHECK,$(DIR)/$(BINARY),$(LIBOBJECTS)))
$(DIR)/$(BINARY): $(LIBOBJECTS)
	$(ARCHIVE_RECIPE)
