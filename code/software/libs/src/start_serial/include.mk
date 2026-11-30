LIB=start_serial
LIBOBJECTS=$(DIR)/init.o $(DIR)/kinit.o

# ---===---
DIR := $(shell dirname $(lastword $(MAKEFILE_LIST)))
UPPERLIB := $(shell echo $(LIB) | tr '[:lower:]' '[:upper:]')
BINARY := lib$(LIB).a
CFLAGS  := $(CFLAGS) -DBUILD_ROSCOM68K_$(UPPERLIB)_LIB
OBJECTS := $(OBJECTS) $(LIBOBJECTS)
LIBS := $(LIBS) $(DIR)/$(BINARY)

$(eval $(call ARCHIVE_MEMBERS_CHECK,$(DIR)/$(BINARY),$(LIBOBJECTS)))
$(DIR)/$(BINARY): $(LIBOBJECTS)
	$(ARCHIVE_RECIPE)
