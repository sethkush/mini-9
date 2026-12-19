# os9lives -- WirelessAPI: our replacement for the shared library inside
# Apple's "AirPort Driver", so Apple's AirPort application (and the rest of
# AirPort 2.x) drives the BCM4306 card through our driver. File type 'shlb'
# in the Extensions folder; fragment name "WirelessAPI", version 2 (what the
# AirPort application imports). Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := WirelessAPI
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lOpenTransportExtnPPC -lOpenTransportLib -lOpenTptInternetLib -lInterfaceLib -lAppearanceLib -lControlsLib -lDialogsLib
SRCS    := wirelessapi.c ../bcm/sha1.c ../bcm/wificfg.c ../bcm/wcrypt.c

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: $(SRCS) wirelessapi.exp ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds \
	  -Wl,-bE:wirelessapi.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<
	@# The container's currentVersion must match the cfrg's (2), or the Code
	@# Fragment Manager passes the file over: "no library", -2804.
	python3 -c 'import sys; f=open(sys.argv[1],"r+b"); f.seek(0x1C); f.write((2).to_bytes(4,"big"))' $@
	@# MakePEF misfiles exports when the hash table has more than one slot:
	@# they enumerate, but no lookup by name finds them (-2802), so every weak
	@# import in the AirPort application would come back NULL.
	python3 -I ../../scripts/pef-rehash.py $@ --fix

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef wirelessapi.r
	$(REZ) -I $(RINC) wirelessapi.r -o $@ -t shlb -c o9wa --data $<
	python3 ../../scripts/macbin-rename.py $@ "os9lives AirPort Extreme"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).so $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
