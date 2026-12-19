# os9lives -- Startup Chime Volume, a background-only extension ('appe').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Startup-Chime-Volume
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lSoundLib
SRCS    := chimevol.c

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS)
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef chimevol.r
	$(REZ) -I $(RINC) chimevol.r -o $@ --cc $(BUILD)/$(NAME).appe \
	  -t appe -c 'cVol' --data $<
	python3 ../../scripts/macbin-rename.py $@ "Startup Chime Volume"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).appe
