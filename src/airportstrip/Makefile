# os9lives -- the AirPort control strip module: file type 'sdev', a native
# fragment whose main entry (StripMain) Control Strip calls. Uses our
# WirelessAPI library, found at run time. Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := AirPortStrip
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lInterfaceLib -lMenusLib -lDialogsLib -lWindowsLib -lControlsLib

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: airportstrip.c ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds -Wl,-e,StripMain \
	  -Wl,--gc-sections airportstrip.c $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef airportstrip.r
	$(REZ) -I $(RINC) airportstrip.r -o $@ -t sdev -c o9cs --data $<
	python3 ../../scripts/macbin-rename.py $@ "os9lives AirPort"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).so $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
