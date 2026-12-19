# os9lives -- WiFi Autojoin, a background-only extension ('appe').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := WiFi-Autojoin
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lInterfaceLib
SRCS    := autojoin.c ../bcm/wificfg.c ../bcm/wcrypt.c

.PHONY: all clean

all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../bcm/wificfg.h ../bcm/bcmctl.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef autojoin.r
	$(REZ) -I $(RINC) autojoin.r -o $@ --cc $(BUILD)/$(NAME).appe \
	  -t appe -c 'wfAj' --data $<
	python3 ../../scripts/macbin-rename.py $@ "WiFi Autojoin"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).appe
