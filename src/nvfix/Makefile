# os9lives -- Mini NVRAM Fix, a background-only extension ('appe').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Mini-NVRAM-Fix
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lNameRegistryLib -lInterfaceLib
SRCS    := nvfix-ext.c ../common/nvfix.c

.PHONY: all clean

all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../common/nvfix.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef nvfix-ext.r
	$(REZ) -I $(RINC) nvfix-ext.r -o $@ --cc $(BUILD)/$(NAME).appe \
	  -t appe -c 'nvFx' --data $<
	python3 ../../scripts/macbin-rename.py $@ "Mini NVRAM Fix"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).appe
