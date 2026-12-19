# os9lives -- wifi configuration tool
#
# Console application that sends control/status calls to the BCM43xx NDRV.
# See src/probe/Makefile for the three-step PowerPC build pipeline.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := os9lives-wifictl

CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 \
           -Wno-scalar-storage-order -Wall -Wextra
CFLAGS  := $(CDEFS) -O1

LIBS    := -lInterfaceLib

SRCS    := main.c ../bcm/sha1.c ../bcm/wificfg.c

.PHONY: all
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../bcm/bcmctl.h ../bcm/sha1.h ../bcm/wificfg.h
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
