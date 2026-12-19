# os9lives -- the Bluetooth control strip module: file type 'sdev', a native
# fragment whose main entry (StripMain) Control Strip calls. Launches
# Connect Bluetooth Devices. Invoked from the top-level Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := BluetoothStrip
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -O1
LIBS    := -lInterfaceLib -lMenusLib

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: btstrip.c ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds -Wl,-e,StripMain \
	  -Wl,--gc-sections btstrip.c $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef btstrip.r
	$(REZ) -I $(RINC) btstrip.r -o $@ -t sdev -c o9BT --data $<
	python3 ../../scripts/macbin-rename.py $@ "Bluetooth"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).so $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
