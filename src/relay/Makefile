# os9lives -- debug log relay
#
# PowerPC application: needs the Name Registry (to find the driver's published
# log buffer) and Open Transport (to forward lines off the machine).
#
# See src/probe/Makefile for why building a PowerPC application takes three
# steps rather than one.
#
# Invoked from the top-level Makefile as `make relay`.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := os9lives-relay

CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 \
           -Wno-scalar-storage-order -Wall -Wextra
CFLAGS  := $(CDEFS) -O1

# Open Transport needs more than the import libraries. The public entry points
# (InitOpenTransport, OTOpenEndpoint, ...) do not exist in OpenTransportLib at
# all -- it exports only the ...Priv forms. Under Carbon the public names are
# macros onto the ...InContext calls, but this is a classic (non-Carbon) build,
# where they come from a static glue library instead: OpenTransportAppPPC for
# applications, OpenTransportExtnPPC for extensions and drivers.
#
# The glue must precede the import libraries, since it is what references the
# Priv symbols they export.
LIBS    := -lNameRegistryLib \
           -lOpenTransportAppPPC -lOpenTptInetPPC \
           -lOpenTransportLib -lOpenTptInternetLib \
           -lInterfaceLib

SRCS    := relay.c ../common/ringread.c

.PHONY: all
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../common/ringread.h ../ndrv/log.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef
	$(REZ) -I $(RINC) $(RINC)/RetroPPCAPPL.r \
	  -DCFRAG_NAME='"$(NAME)"' \
	  -o $@ --cc $(BUILD)/$(NAME).APPL \
	  -t APPL -c 'OS9L' --data $<
	@echo "built $@"
