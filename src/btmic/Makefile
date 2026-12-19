# os9lives -- .BtMic, the Bluetooth headset's sound input driver (a native
# driver PEF). btd carries it as resource 'BtMc' 128 and installs it at
# startup; see src/btmic/driver.c. Invoked from src/btd's Makefile.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF

CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 -Wno-scalar-storage-order
CFLAGS  := $(CDEFS) -Wall -Wextra -Os -ffunction-sections -fdata-sections
LDS     := ../ndrv/ndrv.lds
LIBS    := -lDriverServicesLib -lInterfaceLib -lSoundLib

.PHONY: all clean
all: $(BUILD)/btmic.pef

$(BUILD)/btmic.so: driver.c driver.exp btmic.h $(LDS)
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T $(LDS) \
	  -Wl,-bE:driver.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  driver.c $(LIBS)

$(BUILD)/btmic.pef: $(BUILD)/btmic.so
	$(MAKEPEF) -o $@ $<

clean:
	rm -f $(BUILD)/btmic.so $(BUILD)/btmic.pef
