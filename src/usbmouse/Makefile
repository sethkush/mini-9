# os9lives -- USB mouse driver (a USB interface driver: file type 'ndrv',
# creator 'usbd', in the Extensions folder). Invoked from the top-level Makefile.
#   make -C src/usbmouse            the Gtech build
#   make -C src/usbmouse QEMU=1     matches QEMU's usb-mouse, for the emulator

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

ifeq ($(QEMU),1)
NAME    := USB-Mouse-QEMU
DEFS    := -DMATCH_QEMU
else
NAME    := USB-Mouse
DEFS    :=
endif
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1 $(DEFS)
LIBS    := -lUSBServicesLib -lCursorDevicesGlue -lInterfaceLib
SRCS    := usbmouse.c

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: $(SRCS) usbmouse.exp ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds \
	  -Wl,-bE:usbmouse.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  $(SRCS) $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef usbmouse.r
	$(REZ) -I $(RINC) usbmouse.r -o $@ -t ndrv -c usbd --data $<
	python3 ../../scripts/macbin-rename.py $@ "os9lives USB Mouse"
	@echo "built $@"

clean:
	rm -f $(BUILD)/USB-Mouse*.so $(BUILD)/USB-Mouse*.pef $(BUILD)/USB-Mouse*.bin
