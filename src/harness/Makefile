# os9lives -- ethernet harness
#
# PowerPC application + host-side controller.
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := os9lives-harness

CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 \
           -Wno-scalar-storage-order -Wall -Wextra
CFLAGS  := $(CDEFS) -O1

LIBS    := -lPowerMgrLib -lNameRegistryLib \
           -lOpenTransportAppPPC -lOpenTptInetPPC \
           -lOpenTransportLib -lOpenTptInternetLib \
           -lInterfaceLib -lDriverServicesLib -lPCILib

SRCS    := harness.c ../common/ringread.c ../common/nvfix.c ../bcm/dhcp.c ../bcm/wificfg.c

.PHONY: all host clean

all: $(BUILD)/$(NAME).bin host

$(BUILD)/$(NAME).xcoff: $(SRCS) protocol.h ../common/ringread.h ../common/nvfix.h ../ndrv/log.h ../bcm/bcmctl.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef harness.r
	$(REZ) -I $(RINC) harness.r \
	  -o $@ --cc $(BUILD)/$(NAME).APPL \
	  -t APPL -c 'OS9L' --data $<
	@echo "built $@"

host: $(BUILD)/harnessctl

$(BUILD)/harnessctl: harnessctl.c protocol.h ../bcm/sha1.c
	@mkdir -p $(BUILD)
	cc -std=c99 -Wall -Wextra -o $@ harnessctl.c ../bcm/sha1.c

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
	rm -f $(BUILD)/$(NAME).APPL
	rm -f $(BUILD)/harnessctl
