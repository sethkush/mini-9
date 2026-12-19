# os9lives -- the Bluetooth control panel ('APPC').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Bluetooth-Panel
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lAppearanceLib -lControlsLib -lWindowsLib -lMenusLib -lDialogsLib
SRCS    := btpanel.c

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) ../btd/btctl.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

# The icons are drawn by scripts/btpanel-icons.py (needs Pillow); its output,
# btpanel-icons.r, is kept here so a build does not need Pillow.
$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef btpanel.r btpanel-icons.r
	$(REZ) -I $(RINC) btpanel.r -o $@ --cc $(BUILD)/$(NAME).APPC \
	  -t APPC -c 'o9bp' --data $<
	python3 ../../scripts/macbin-rename.py $@ "Bluetooth" bundle
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).APPC
