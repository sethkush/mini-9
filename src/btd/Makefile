# os9lives -- os9lives Bluetooth, a background-only extension (HID host) ('appe').
# Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := os9lives-Bluetooth
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lUSBServicesLib -lUSBManagerLib -lNameRegistryLib -lCursorDevicesGlue -lDriverServicesLib -lDriverLoaderLib -lSoundLib -lm
SRCS    := btd.c sbc.c ../common/handoff.c ../btobex/obex.c ../btobex/obexname.c ../btobex/obexfile.c ../btserial/btd_side.c ../btserial/btsring.c

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).xcoff: $(SRCS) rfcomm.inc obexsend.inc voice.inc hsout.inc avrcp.inc ../btmic/btmic.h
	@mkdir -p $(BUILD)
	$(PPCGCC) $(CFLAGS) -o $@ $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).xcoff
	$(MAKEPEF) $< -o $@

# The headset's sound input driver, carried as 'BtMc' 128 (src/btmic).
# (A recipe on the file itself, so make looks at its time again after.)
.PHONY: FORCE
FORCE:
$(BUILD)/btmic.pef: FORCE
	$(MAKE) -C ../btmic RETRO68=$(RETRO68) BUILD=$(BUILD) all

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef btd.r $(BUILD)/btmic.pef
	sed -e 's|BTMIC_PEF|$(BUILD)/btmic.pef|' btd.r > $(BUILD)/btd.r
	$(REZ) -I $(RINC) $(BUILD)/btd.r -o $@ --cc $(BUILD)/$(NAME).appe \
	  -t appe -c 'o9bt' --data $<
	python3 ../../scripts/macbin-rename.py $@ "os9lives Bluetooth"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).xcoff $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin $(BUILD)/$(NAME).appe
