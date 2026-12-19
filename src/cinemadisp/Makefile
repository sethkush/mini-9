# os9lives -- Apple Cinema HD Display driver (a USB interface driver: file type
# 'ndrv', creator 'usbd', in the Extensions folder). Invoked from the top-level
# Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := CinemaDisplay
CFLAGS  := -Wno-scalar-storage-order -Wall -Wextra -O1
LIBS    := -lUSBServicesLib -lInterfaceLib

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/$(NAME).so: cinemadisp.c cinemadisp.exp ../ndrv/ndrv.lds
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T ../ndrv/ndrv.lds \
	  -Wl,-bE:cinemadisp.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  cinemadisp.c $(LIBS)

$(BUILD)/$(NAME).pef: $(BUILD)/$(NAME).so
	$(MAKEPEF) -o $@ $<

$(BUILD)/$(NAME).bin: $(BUILD)/$(NAME).pef cinemadisp.r
	$(REZ) -I $(RINC) cinemadisp.r -o $@ -t ndrv -c usbd --data $<
	python3 ../../scripts/macbin-rename.py $@ "os9lives Cinema Display"
	@echo "built $@"

clean:
	rm -f $(BUILD)/$(NAME).so $(BUILD)/$(NAME).pef $(BUILD)/$(NAME).bin
