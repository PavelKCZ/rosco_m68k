# libtermios 1.0: integrated rosco_m68k libs build.
# Included by libs/Makefile; preserves existing LIBS/OBJECTS convention.
LIB=termios
LIBOBJECTS=$(DIR)/termios.o
LIBINCLUDES=$(DIR)/include

DIR := $(shell dirname $(lastword $(MAKEFILE_LIST)))
UPPERLIB := $(shell echo $(LIB) | tr '[:lower:]' '[:upper:]')
BINARY := lib$(LIB).a
CFLAGS := $(CFLAGS) -I$(LIBINCLUDES) -I$(dir $(lastword $(MAKEFILE_LIST)))../machine/include -DBUILD_ROSCOM68K_$(UPPERLIB)_LIB
OBJECTS := $(OBJECTS) $(LIBOBJECTS)
INCLUDES := $(INCLUDES) $(DIR)/include/*
LIBS := $(LIBS) $(DIR)/$(BINARY)

$(eval $(call ARCHIVE_MEMBERS_CHECK,$(DIR)/$(BINARY),$(LIBOBJECTS)))
$(DIR)/$(BINARY): $(LIBOBJECTS)
	$(ARCHIVE_RECIPE)

# libtermios is installed by "make install" like every other library.
