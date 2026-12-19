# os9lives -- "Bluetooth Serial" (Extensions): the Bluetooth serial port.
# An 'INIT' file: startup code that installs two native serial drivers,
# .BtIn and .BtOut, and registers them with the Communications Resource
# Manager. Invoked from the top-level Makefile. btd's half is btd_side.c,
# which btd builds itself.

RETRO68 ?= $(CURDIR)/../../toolchain/Retro68-build/toolchain
BUILD   ?= $(CURDIR)/../../build

PPCGCC  := $(RETRO68)/bin/powerpc-apple-macos-gcc
MAKEPEF := $(RETRO68)/bin/MakePEF
REZ     := $(RETRO68)/bin/Rez
RINC    := $(RETRO68)/powerpc-apple-macos/RIncludes

NAME    := Bluetooth-Serial
CDEFS   := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 -Wno-scalar-storage-order
CFLAGS  := $(CDEFS) -Wall -Wextra -Os -ffunction-sections -fdata-sections
LDS     := ../ndrv/ndrv.lds
HDRS    := btserial.h btsring.h

# The drivers link no shared C library (see the top-level Makefile's NDRVLIBS
# note); memcpy comes from the static newlib, which is plain code.
DRVLIBS := -lDriverServicesLib -lInterfaceLib
INITLIBS := -lInterfaceLib -lDriverLoaderLib -lNameRegistryLib

.PHONY: all clean
all: $(BUILD)/$(NAME).bin

$(BUILD)/btserial-in.so: driver.c btsring.c driver.exp $(HDRS) $(LDS)
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -DBTS_OUTPUT=0 -T $(LDS) \
	  -Wl,-bE:driver.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  driver.c btsring.c $(DRVLIBS)

$(BUILD)/btserial-out.so: driver.c btsring.c driver.exp $(HDRS) $(LDS)
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -DBTS_OUTPUT=1 -T $(LDS) \
	  -Wl,-bE:driver.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  driver.c btsring.c $(DRVLIBS)

$(BUILD)/btserial-init.so: init.c btsring.c $(HDRS) $(LDS)
	@mkdir -p $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) -T $(LDS) -Wl,-e,InitMain -Wl,--gc-sections \
	  init.c btsring.c $(INITLIBS)

$(BUILD)/btserial-%.pef: $(BUILD)/btserial-%.so
	$(MAKEPEF) -o $@ $<

$(BUILD)/btserial-init.rsrc: $(BUILD)/btserial-init.pef ../../scripts/accel-rsrc.py
	python3 ../../scripts/accel-rsrc.py $< $@

# The Bluetooth icon family the control panel uses (btpanel-icons.r, made by
# scripts/btpanel-icons.py), only the large and small Finder icons.
$(BUILD)/btserial-icons.r: ../btpanel/btpanel-icons.r
	awk '/^data / { keep = ($$0 ~ /^data .(ICN#|icl8|ics#|ics8). \(128\)/) } keep { print }' $< > $@

$(BUILD)/$(NAME).bin: btserial.r $(BUILD)/btserial-init.rsrc $(BUILD)/btserial-in.pef \
                      $(BUILD)/btserial-out.pef $(BUILD)/btserial-icons.r
	sed -e 's|BTSERIAL_INIT|$(BUILD)/btserial-init.rsrc|' \
	    -e 's|BTSERIAL_IN"|$(BUILD)/btserial-in.pef"|' \
	    -e 's|BTSERIAL_OUT|$(BUILD)/btserial-out.pef|' \
	    -e 's|BTSERIAL_ICONS|$(BUILD)/btserial-icons.r|' btserial.r > $(BUILD)/btserial.r
	$(REZ) -I $(RINC) $(BUILD)/btserial.r -o $@ -t INIT -c 'o9bs'
	python3 ../../scripts/macbin-rename.py $@ "Bluetooth Serial" bundle
	@echo "built $@"

clean:
	rm -f $(BUILD)/btserial-* $(BUILD)/btserial.r $(BUILD)/$(NAME).bin
