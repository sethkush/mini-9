# os9lives -- the Brightness control strip module: file type 'sdev', a native
# fragment whose main entry (StripMain) Control Strip calls. Sets the Cinema HD Display brightness.
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := BrightnessStrip
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lMenusLib -lAppearanceLib -lControlsLib -lWindowsLib

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: brightstrip.c sunlogo.h ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds -Wl,-e,StripMain \
	  -Wl,--gc-sections brightstrip.c $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef brightstrip.r
	$(REZ) -I $(RINC) brightstrip.r -o $@ -t sdev -c o9Br --data $<
	python3 ../../scripts/macbin-rename.py $@ "Brightness"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).so $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
