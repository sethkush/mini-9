# os9lives -- userland Name Registry / PCI probe
#
# Built as a PowerPC application (not an NDRV): it needs the Name Registry and
# PCI expansion-manager calls, and it wants a normal C library and console,
# which a driver cannot have.
#
# A PowerPC Mac application is not just a linked binary: the data fork holds a
# PEF container and the resource fork holds a 'cfrg' telling the Code Fragment
# Manager where to find it. So the pipeline is
#     gcc -> .xcoff  ->  MakePEF -> .pef  ->  Rez -> .bin/.APPL
# which is what Retro68's own add_application.cmake does.
#
# Invoked from the top-level Makefile as `make probe`.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := os9lives-probe

# AUTORUN=1 builds a variant for the System Folder's Startup Items: it writes
# its report at boot and then shuts the machine down, so the whole
# install -> boot -> read-report loop needs no GUI interaction at all.
ifdef AUTORUN
CDEFS_EXTRA := -DAUTORUN
endif

CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 \
           -Wno-scalar-storage-order -Wall -Wextra
CFLAGS  := $(CDEFS) $(CDEFS_EXTRA) -O1

SRCS    := main.c ../common/ringread.c

# OpenTransportAppPPC is static glue and must precede the import libraries: the
# public entry points (InitOpenTransport) exist only as ...Priv in
# OpenTransportLib, and the glue is what supplies the public names for a classic
# (non-Carbon) build. OTGetIndexedPort and OTFindPort come from the import
# library itself. Same ordering rule as src/relay.
LIBS    := -lNameRegistryLib -lPCILib \
           -lOpenTransportAppPPC \
           -lOpenTransportLib \
           -lInterfaceLib

.PHONY: all
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../ndrv/bcm43xx_ids.h ../common/ringread.h ../ndrv/log.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

# Produces both MacBinary (.bin) and AppleSingle-ish (.APPL) forms; the
# installer uses the MacBinary one because it carries type, creator and both
# forks in a single stream.
$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef
	$(REZ) -I $(RINC) $(RINC)/RetroPPCAPPL.r \
	  -DCFRAG_NAME='"$(NAME)"' \
	  -o $@ --cc $(BUILD)/$(NAME).APPL \
	  -t APPL -c 'OS9L' --data $<
	@echo "built $@"
