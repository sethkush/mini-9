# os9lives -- Mouse Fix, a background-only extension ('appe').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Mouse-Fix
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lUSBManagerLib -lUSBServicesLib -lInterfaceLib
SRCS    := mousefix.c

.PHONY: all clean

all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) 
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef mousefix.r
	$(REZ) -I $(RINC) mousefix.r -o $@ --cc $(BUILD)/$(NAME).appe \
	  -t appe -c 'msFx' --data $<
	python3 ../../scripts/macbin-rename.py $@ "Mouse Fix"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).appe
