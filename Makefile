# os9lives -- Broadcom BCM43xx AirPort Extreme driver for Mac OS 9
#
# Build with the Retro68 PowerPC cross-compiler:
#     make            # build the NDRV
#     make probe      # build the userland Name Registry / log relay tool
#
# See docs/01-toolchain.md for why this is Retro68 and not CodeWarrior, and for
# the Universal Interfaces prerequisite.

RETRO68     ?= $(CURDIR)/toolchain/Retro68-build/toolchain
PPCGCC      := $(RETRO68)/bin/powerpc-apple-macos-gcc
M68KGCC     := $(RETRO68)/bin/m68k-apple-macos-gcc
MAKEPEF     := $(RETRO68)/bin/MakePEF
REZ         := $(RETRO68)/bin/Rez
RINC        := $(RETRO68)/powerpc-apple-macos/RIncludes

BUILD       := build
# Set by `make firmware=...`; see scripts/make-firmware.py
FWBLOB      ?=
NDRVSRC     := src/ndrv/main.c src/ndrv/pci.c src/ndrv/log.c src/ndrv/driverdesc.c src/ndrv/sleepfix.c \
               src/ndrv/bcmmmio.c src/ndrv/dmaalloc.c \
               src/bcm/pcibus.c src/bcm/backplane.c src/bcm/core80211.c \
               src/bcm/dma.c src/bcm/sprom.c src/bcm/initvals.c src/bcm/dmamem.c \
               src/bcm/shm.c src/bcm/coreinit.c src/bcm/hostflags.c \
               src/bcm/intr.c src/ndrv/interrupt.c src/bcm/ringset.c \
               src/bcm/frame.c src/bcm/ether.c src/ndrv/rings.c \
               src/bcm/firmware.c src/bcm/bringup.c src/common/handoff.c \
               src/common/findprop.c src/bcm/chipset.c \
               src/bwn/bwn_glue.c src/bwn/if_bwn_phy_g.c \
               src/bcm/mgmt.c src/bcm/mlme.c src/bcm/station.c \
               src/bcm/aes.c src/bcm/ccmp.c src/bcm/wpa.c src/bcm/wcrypt.c src/bcm/regdom.c \
               src/bcm/sha1.c src/bcm/eapol.c src/bcm/aeskeywrap.c src/bcm/ratectl.c \
               src/bcm/nonce.c src/bcm/beaconmon.c src/bcm/bssage.c src/bcm/dhcp.c \
               src/ndrv/synth.c src/ndrv/hwtest.c \
               src/common/synthframe.c src/common/synthbeacon.c $(FWBLOB)

# -DTYPE_BOOL and friends settle a disagreement between Apple's MacTypes.h and
# stdbool.h; -Wno-scalar-storage-order is needed because these headers describe
# big-endian structures to a compiler that wants to warn about it.
CDEFS       := -DTYPE_BOOL -Dbool=_Bool -Dtrue=1 -Dfalse=0 \
               -Wno-scalar-storage-order -Wall -Wextra

CFLAGS      := $(CDEFS) -Os -ffunction-sections -fdata-sections

# Deliberately NOT linking -lStdCLib: a driver that pulls in the C library has
# a dependency it cannot rely on during early boot, which is why log.c carries
# its own formatter. If a link error ever names memcpy or similar, fix the
# caller rather than adding the library back.
NDRVLIBS    := -lDriverServicesLib -lNameRegistryLib -lPCILib \
               -lDriverLoaderLib -lInterfaceLib

# Which Name Registry node the driver claims. Override once src/probe has told
# us what the AirPort node is really called on this machine, e.g.
#     make MATCH='-DMATCH_NAME=\"\\x05radio\" -DMATCH_NAME_LEN=5'
MATCH       ?=

# The emulator has no Broadcom card, so the default match string can never hit
# there: `make all` produces a driver that is installed, registered, and silently
# never loaded. That has already cost one wasted boot cycle, where a missing log
# looked like an Open Transport problem and was really a build-flag problem. Use
# `make emu` for anything aimed at QEMU -- see docs/04-emulation-harness.md.
EMU_MATCH   := -DMATCH_NAME=\"\\x0cpci10ec,8139\" -DMATCH_NAME_LEN=12

# Let the emulator exercise the MMIO path: see EMU_ANY_BAR in src/ndrv/main.c.
# Never set this for a real build.
EMU_MATCH   += -DEMU_ANY_BAR

# Manufacture received frames on a timer, so the entire Open Transport path --
# handoff, deferred task, allocb/putnext, DLPI, and the transmit hook on the way
# back -- can be exercised with no Broadcom card present. See src/ndrv/synth.h.
#
# NEVER set this for a real build: it presents invented packets to TCP/IP as
# though they had arrived off the air.
EMU_MATCH   += -DEMU_SYNTH_FRAMES

# Overridable addresses for those frames, e.g.
#   make emu SYNTH='-DkSynthTargetIp=0xC0A80102'
# kSynthTargetIp must match what the guest's TCP/IP is configured to own on our
# interface, or the ARP request is correctly ignored and a configuration
# mismatch looks like a delivery failure.
SYNTH       ?=
EMU_MATCH   += $(SYNTH)

# The scanner needs the same node name as a plain C string rather than the
# driver description's Pascal one, so it is a second flag rather than a reuse of
# the first. Keep the two in step.
MATCH_C     ?=
EMU_MATCH_C := -DMATCH_NAME_C=\"pci10ec,8139\"

.PHONY: minisound all emu loopback hwtest preflight otmod scanner probe relay wifictl \
        harness btstrip btserial btd chimevol nvfix autojoin mousefix usbmouse cinemadisp brightstrip scrollwheel wirelessapi airportstrip btobex-check test clean toolchain-check firmware fwdriver help

help:
	@echo "os9lives build targets:"
	@echo ""
	@echo "  make all        build driver, OT module, scanner, probe, relay, wifictl"
	@echo "  make emu        build for QEMU emulator (RTL8139 stand-in)"
	@echo "  make loopback   emulator build with TX→RX frame loopback"
	@echo "  make hwtest     hardware smoke test build (run FIRST on real hardware)"
	@echo "  make preflight  run host tests + cross-compile (run before installing)"
	@echo "  make test       run all host tests"
	@echo "  make firmware   build firmware container from microcode files"
	@echo "  make fwdriver   build driver with firmware blob linked in"
	@echo "  make clean      remove build artifacts"
	@echo ""
	@echo "  make harness    build the Mac harness app, harnessctl, probe and relay"
	@echo "  make mousefix   build Mouse Fix (extension: USB mice in the boot protocol)"
	@echo "  make usbmouse   build the USB mouse driver (Gtech; right button = control-click)"
	@echo "  make cinemadisp build the Apple Cinema HD Display brightness driver"
	@echo "  make brightstrip build the Brightness control strip module"
	@echo "  make wirelessapi build WirelessAPI, so Apple's AirPort software drives the card"
	@echo "  make airportstrip build the AirPort control strip module"
	@echo "  make btobex-check compile Bluetooth File Exchange (src/btobex) for PowerPC"
	@echo "  make btserial   build Bluetooth Serial (extension: a serial port over Bluetooth)"
	@echo "  make scrollwheel build Scroll Wheel (68k INIT: the wheel clicks scroll arrows)"
	@echo "  make autojoin   build WiFi Autojoin (extension: joins the saved network at startup)"
	@echo "  make nvfix      build Mini NVRAM Fix (extension: Startup Disk/PRAM stick on the mini)"
	@echo "  make otmod      build OT DLPI module"
	@echo "  make scanner    build OT port scanner"
	@echo "  make wifictl    build wifi configuration tool"
	@echo ""
	@echo "first hardware session: make hwtest → harnessctl driver → restart → harnessctl start"
	@echo "see docs/08-hardware-bringup.md for the full procedure"

all: $(BUILD)/BCM43xx.ndrv.bin otmod scanner harness wifictl

# Everything, built to claim the emulator's stand-in Ethernet card instead of a
# Broadcom device. Same sources, two build flags.
emu:
	@$(MAKE) MATCH='$(EMU_MATCH)' MATCH_C='$(EMU_MATCH_C)' all

# Loopback build for the emulator: frames sent via DL_UNITDATA_REQ are staged
# straight back as received, exercising both DLPI directions and both fragment
# crossings in one observation. Use instead of `make emu` when you want to test
# the transmit path.
loopback:
	@$(MAKE) MATCH='$(EMU_MATCH) -DEMU_SYNTH_LOOPBACK' MATCH_C='$(EMU_MATCH_C)' all

# Pre-flight check: run all host tests, then cross-compile to verify the
# PowerPC build links. Run this before installing on the boot volume —
# it catches missing symbols, wrong types, and test regressions in one pass.
preflight: test
	@echo ""
	@echo "=== Cross-compile check ==="
	@$(MAKE) all
	@echo ""
	@echo "=== Preflight PASSED ==="
	@echo "Host tests and cross-compile both succeeded."
	@echo "Safe to install on the boot volume."

# Hardware smoke test build. Run this FIRST on real hardware. It validates
# each layer (PCI, MMIO, byte order, backplane, core, SPROM, firmware, DMA,
# interrupts, TX/RX) independently with go/no-go gates. A failure at any
# stage stops the sequence and tells you exactly what to fix.
#
# The results appear in the driver log ring, readable via the relay tool.
# After the smoke test passes, rebuild with plain `make` for the real driver.
# If src/ndrv/fwblob.c exists, include it so stages 6-9 can run.
# Without it, stages 0-5 still validate PCI/MMIO/backplane/SPROM.
hwtest:
	@if test -f src/ndrv/fwblob.c; then \
	  $(MAKE) FWBLOB=src/ndrv/fwblob.c MATCH='-DHW_SMOKE_TEST -DHAVE_FWBLOB' all; \
	else \
	  echo "NOTE: no fwblob.c -- stages 6-9 will report 'no firmware blob'"; \
	  $(MAKE) MATCH='-DHW_SMOKE_TEST' all; \
	fi

# The debug harness: the driver-side ring buffer is compiled into the NDRV
# itself; these are the two userland halves.
harness: probe relay toolchain-check | $(BUILD)
	$(MAKE) -C src/harness RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

# Startup Chime Volume (Extensions): the chime follows OS 9's volume.
chimevol: toolchain-check | $(BUILD)
	$(MAKE) -C src/chimevol RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

nvfix: toolchain-check | $(BUILD)
	$(MAKE) -C src/nvfix RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

mousefix: toolchain-check | $(BUILD)
	$(MAKE) -C src/mousefix RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

scrollwheel: toolchain-check | $(BUILD)
	$(MAKE) -C src/scrollwheel RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

wirelessapi: toolchain-check | $(BUILD)
	$(MAKE) -C src/wirelessapi RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

# os9lives Bluetooth (Extensions): the Bluetooth HID host.
btd: toolchain-check | $(BUILD)
	$(MAKE) -C src/btd RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

btpanel: toolchain-check | $(BUILD)
	$(MAKE) -C src/btpanel RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

btstrip: toolchain-check | $(BUILD)
	$(MAKE) -C src/btstrip RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

# "Bluetooth Serial" (Extensions): the serial port "Bluetooth Serial", drivers
# .BtIn/.BtOut, registered with the CRM at startup. btd's half is
# src/btserial/btd_side.c, built into btd.
btserial: toolchain-check | $(BUILD)
	$(MAKE) -C src/btserial RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

airportstrip: toolchain-check | $(BUILD)
	$(MAKE) -C src/airportstrip RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

usbmouse: toolchain-check | $(BUILD)
	$(MAKE) -C src/usbmouse RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all
	$(MAKE) -C src/usbmouse RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) QEMU=1 all

cinemadisp: toolchain-check | $(BUILD)
	$(MAKE) -C src/cinemadisp RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

brightstrip: toolchain-check | $(BUILD)
	$(MAKE) -C src/brightstrip RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

autojoin: toolchain-check | $(BUILD)
	$(MAKE) -C src/autojoin RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

# "Connect Bluetooth Devices" (Extensions; the Bluetooth control strip module,
# btstrip, launches it) restarts the Bluetooth module's

# "Restart in Mac OS X" for the OS 9 desktop. Its icon is the Aqua Apple from Tiger's
# loginwindow.app MacOSX.tif (cropped to 128x128), made into $(BUILD)/restartx-icons.r
# with scripts/png2icons.py (Apple's artwork: not in the repository).
# Bluetooth File Exchange (src/btobex): compile-only for PowerPC until btd
# links it (its SRCS gain ../btobex/obex.c ../btobex/obexname.c
# ../btobex/obexfile.c, and -I../btobex).
BTOBEX_SRCS := src/btobex/obex.c src/btobex/obexname.c src/btobex/obexfile.c
# Mini Sound Enabler (src/minisound, GPL-3.0): its own build script.
minisound: toolchain-check | $(BUILD)
	RETRO68=$(RETRO68) sh src/minisound/Retro68/build.sh
	cp "src/minisound/Retro68/build/Mini Sound Enabler.bin" $(BUILD)/Mini-Sound-Enabler.bin

btobex-check: toolchain-check | $(BUILD)
	@mkdir -p $(BUILD)/btobex
	for f in $(BTOBEX_SRCS); do \
	  $(PPCGCC) -Wno-scalar-storage-order -Wall -Wextra -Wno-pointer-sign -Werror -O1 \
	    -c $$f -o $(BUILD)/btobex/$$(basename $$f .c).o || exit 1; \
	done
	@echo "btobex: compiles for PowerPC"

restartx: toolchain-check | $(BUILD)
	$(MAKE) -C src/restartx RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD) all

harnessctl: | $(BUILD)
	$(MAKE) -C src/harness BUILD=$(CURDIR)/$(BUILD) host

toolchain-check:
	@test -x $(PPCGCC) || { \
	  echo "PowerPC cross-compiler not found at $(PPCGCC)"; \
	  echo "Build the toolchain first -- see docs/01-toolchain.md"; \
	  exit 1; }

$(BUILD):
	@mkdir -p $(BUILD)

# Link to XCOFF-ish ELF with the section layout MakePEF expects, exporting only
# the two symbols the Mac OS driver loader looks for.
$(BUILD)/BCM43xx.so: toolchain-check $(NDRVSRC) src/ndrv/bcmwl.exp src/ndrv/ndrv.lds | $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) $(MATCH) \
	  -T src/ndrv/ndrv.lds \
	  -Wl,-bE:src/ndrv/bcmwl.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  $(NDRVSRC) $(NDRVLIBS)

$(BUILD)/BCM43xx.pef: $(BUILD)/BCM43xx.so
	$(MAKEPEF) -o $@ $<

# A PEF with file type 'ndrv' is not a driver the loader will look at: it also
# needs a resource fork with a 'cfrg' (see src/ndrv/driver.r for the evidence).
# Rez emits MacBinary, which carries both forks plus type/creator in one stream;
# scripts/install-to-volume.py unpacks it onto the target volume.
$(BUILD)/BCM43xx.ndrv.bin: $(BUILD)/BCM43xx.pef src/ndrv/driver.r
	$(REZ) -I $(RINC) src/ndrv/driver.r \
	  -o $@ -t ndrv -c os9l --data $(BUILD)/BCM43xx.pef
	@echo "built $@ -- install with scripts/install-to-volume.py"

# ---------------------------------------------------------------- scanner ---
#
# The Open Transport port scanner. A separate fragment from the driver, because
# OT loads it separately and long before it will look at OTModl$bcmwl -- see
# docs/05. It links its own copy of log.c and writes into the driver's ring at
# runtime (LogAttach), so the two fragments produce one transcript.
#
# OTKernelUtilLib is where the kernel-side OTRegisterPort/OTCreatePortRef live;
# the client-side OpenTransportLib has same-named routines that are NOT the same
# routines, which is a mistake the header warns about in so many words.
SCANSRC     := src/scanner/scanner.c src/ndrv/log.c src/common/findlog.c \
               src/common/findprop.c
SCANLIBS    := -lOpenTptKernelUtilLib -lNameRegistryLib -lInterfaceLib

$(BUILD)/bcmwlscan.so: toolchain-check $(SCANSRC) src/scanner/scanner.exp | $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) $(MATCH_C) \
	  -T src/ndrv/ndrv.lds \
	  -Wl,-bE:src/scanner/scanner.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  $(SCANSRC) $(SCANLIBS)

$(BUILD)/bcmwlscan.pef: $(BUILD)/bcmwlscan.so
	$(MAKEPEF) -o $@ $<

# Type 'shlb' creator 'cfrg', matching Apple Enet DLPI Support: this is a shared
# library that the Code Fragment Manager registers at startup, not a driver.
$(BUILD)/BCM43xxScanner.bin: $(BUILD)/bcmwlscan.pef src/scanner/scanner.r
	$(REZ) -I $(RINC) src/scanner/scanner.r \
	  -o $@ -t shlb -c cfrg --data $(BUILD)/bcmwlscan.pef
	@echo "built $@"

scanner: $(BUILD)/BCM43xxScanner.bin

# ---------------------------------------------------------- OT module -------
#
# The Open Transport STREAMS driver, in its own file for a reason established by
# experiment rather than preference: OT cannot load a fragment out of an
# Extensions file of type 'ndrv', but loads the identical PEF out of a 'shlb'.
# See src/otmod/otmod.r and docs/05.
OTMODSRC    := src/ndrv/otmodule.c src/ndrv/dlpi.c src/ndrv/log.c \
               src/common/findlog.c src/common/findprop.c \
               src/common/findhandoff.c src/common/handoff.c
# OTModuleLib supplies the STREAMS primitives -- allocb, freemsg, qreply.
OTMODLIBS   := -lOpenTptModuleLib -lNameRegistryLib -lInterfaceLib

$(BUILD)/bcmwlot.so: toolchain-check $(OTMODSRC) src/otmod/otmod.exp | $(BUILD)
	$(PPCGCC) -o $@ $(CFLAGS) \
	  -T src/ndrv/ndrv.lds \
	  -Wl,-bE:src/otmod/otmod.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
	  $(OTMODSRC) $(OTMODLIBS)

$(BUILD)/bcmwlot.pef: $(BUILD)/bcmwlot.so
	$(MAKEPEF) -o $@ $<

$(BUILD)/BCM43xxOT.bin: $(BUILD)/bcmwlot.pef src/otmod/otmod.r
	$(REZ) -I $(RINC) src/otmod/otmod.r \
	  -o $@ -t shlb -c os9l --data $(BUILD)/bcmwlot.pef
	@echo "built $@"

otmod: $(BUILD)/BCM43xxOT.bin

# ------------------------------------------------------ Bluetooth PAN -------
#
# A network port for TCP/IP over Bluetooth (BNEP, carried by src/btd). One
# Extensions file, three fragments, like Apple Enet DLPI Support: the port
# scanner, the port's OT module (the WiFi port's otmodule.c and dlpi.c, finding
# their log and frames through Gestalt: src/btpan/panfind.c) and the helper
# that names the port. See src/btpan/btpan.r.
PANSCANSRC  := src/btpan/panscan.c src/btpan/panfind.c src/ndrv/log.c src/common/handoff.c
PANMODSRC   := src/ndrv/otmodule.c src/ndrv/dlpi.c src/ndrv/log.c \
               src/btpan/panfind.c src/common/handoff.c
PANDEFS     := -DOT_NO_PCI '-DkModuleName="btpan"' -DkModuleID=7358 \
               -DPAN_BUS=kOTPCIBus -DPAN_SLOT=9
PANLINK     := $(PPCGCC) $(CFLAGS) $(PANDEFS) -T src/ndrv/ndrv.lds -Wl,--gc-sections -Wl,--gc-keep-exported

$(BUILD)/panscan.so: toolchain-check $(PANSCANSRC) src/btpan/panscan.exp | $(BUILD)
	$(PANLINK) -o $@ -Wl,-bE:src/btpan/panscan.exp $(PANSCANSRC) \
	  -lOpenTptKernelUtilLib -lNameRegistryLib -lInterfaceLib
$(BUILD)/panmod.so: toolchain-check $(PANMODSRC) src/otmod/otmod.exp | $(BUILD)
	$(PANLINK) -o $@ -Wl,-bE:src/otmod/otmod.exp $(PANMODSRC) \
	  -lOpenTptModuleLib -lNameRegistryLib -lInterfaceLib
$(BUILD)/pancfg.so: toolchain-check src/btpan/pancfg.c src/btpan/pancfg.exp | $(BUILD)
	$(PANLINK) -o $@ -Wl,-bE:src/btpan/pancfg.exp src/btpan/pancfg.c -lInterfaceLib
$(BUILD)/panscan.pef: $(BUILD)/panscan.so
	$(MAKEPEF) -o $@ $<
$(BUILD)/panmod.pef: $(BUILD)/panmod.so
	$(MAKEPEF) -o $@ $<
$(BUILD)/pancfg.pef: $(BUILD)/pancfg.so
	$(MAKEPEF) -o $@ $<

# The three PEFs end to end, each on a 16-byte boundary.
$(BUILD)/Bluetooth-PAN.bin: $(BUILD)/panscan.pef $(BUILD)/panmod.pef $(BUILD)/pancfg.pef src/btpan/btpan.r
	python3 scripts/catpef.py $(BUILD)/btpan.data $(BUILD)/btpan-offsets.h \
	  $(BUILD)/panscan.pef $(BUILD)/panmod.pef $(BUILD)/pancfg.pef
	$(REZ) -I $(RINC) -I $(BUILD) src/btpan/btpan.r \
	  -o $@ -t shlb -c cfrg --data $(BUILD)/btpan.data
	@echo "built $@"

btpan: $(BUILD)/Bluetooth-PAN.bin

probe: toolchain-check | $(BUILD)
	$(MAKE) -C src/probe RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD)

relay: toolchain-check | $(BUILD)
	$(MAKE) -C src/relay RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD)

wifictl: toolchain-check | $(BUILD)
	$(MAKE) -C src/wifictl RETRO68=$(RETRO68) BUILD=$(CURDIR)/$(BUILD)

# Host-native logic tests. The ring buffer and formatter are portable C, so they
# are the one part of this project that can actually be executed without a Mac.
# Everything else is only verified as far as "it compiles and links".
test: | $(BUILD)
	cc -std=c99 -Wall -Wno-pointer-to-int-cast -I test/hostshim \
	   -o $(BUILD)/test_log test/test_log.c
	@$(BUILD)/test_log
	@# log.c skips 'l' and 'h' length modifiers because long is 32 bits here.
	@# "%ll" is a 64-bit argument and skipping it would mis-consume exactly the
	@# way the bug that cost a boot did, so it is forbidden rather than handled.
	@# Only files that log through log.c matter; src/probe and src/relay are
	@# applications with a real C library.
	@# log.c itself is excluded: it is the formatter, and its comment explains
	@# why %ll is unsupported, which the pattern would otherwise match.
	@! grep -rn '%[0-9]*ll' --include='*.c' src/ndrv src/bcm src/common \
	   | grep -v '^src/ndrv/log.c:' \
	   || { echo "ERROR: %ll is not supported by log.c's formatter"; exit 1; }
	@echo "ok   no %ll in any file that logs through log.c"
	cc -std=c99 -Wall -o $(BUILD)/test_ringread test/test_ringread.c
	@$(BUILD)/test_ringread
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_sprom test/test_sprom.c
	@$(BUILD)/test_sprom
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_backplane test/test_backplane.c
	@$(BUILD)/test_backplane
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_core80211 \
		test/test_core80211.c src/bcm/backplane.c src/bcm/dma.c \
		src/bcm/shm.c src/bcm/frame.c src/bcm/hostflags.c
	@$(BUILD)/test_core80211
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_dma \
		test/test_dma.c src/bcm/backplane.c
	@$(BUILD)/test_dma
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_pcibus \
		test/test_pcibus.c src/bcm/backplane.c src/bcm/core80211.c \
		src/bcm/dma.c src/bcm/sprom.c src/bcm/shm.c src/bcm/hostflags.c
	@$(BUILD)/test_pcibus
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_frame test/test_frame.c
	@$(BUILD)/test_frame
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_hostflags test/test_hostflags.c
	@$(BUILD)/test_hostflags
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_coreinit test/test_coreinit.c \
		src/bcm/core80211.c src/bcm/backplane.c src/bcm/dma.c \
		src/bcm/shm.c src/bcm/hostflags.c src/bcm/initvals.c
	@$(BUILD)/test_coreinit
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_initvals test/test_initvals.c \
		src/bcm/initvals.c src/bcm/backplane.c
	@$(BUILD)/test_initvals
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_dmamem test/test_dmamem.c \
		src/bcm/dmamem.c src/bcm/dma.c src/bcm/backplane.c
	@$(BUILD)/test_dmamem
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_intr test/test_intr.c \
		src/bcm/intr.c src/bcm/backplane.c src/bcm/core80211.c \
		src/bcm/dma.c src/bcm/shm.c src/bcm/hostflags.c
	@$(BUILD)/test_intr
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_ringset test/test_ringset.c \
		src/bcm/ringset.c src/bcm/dma.c src/bcm/dmamem.c \
		src/bcm/frame.c src/bcm/backplane.c src/bcm/ether.c
	@$(BUILD)/test_ringset
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_ether test/test_ether.c
	@$(BUILD)/test_ether
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_handoff test/test_handoff.c
	@$(BUILD)/test_handoff
	@# Bluetooth File Exchange: the OBEX server and the file naming, under the
	@# sanitizers (they index buffers with lengths read from the sender).
	cc -std=c99 -Wall -Wextra -g -fsanitize=address,undefined \
		-o $(BUILD)/test_obex test/test_obex.c
	@$(BUILD)/test_obex
	cc -std=c99 -Wall -Wextra -Wno-multichar -O2 -I test/btsshim \
		-o $(BUILD)/test_btsring test/test_btsring.c -lpthread
	@$(BUILD)/test_btsring
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_synthframe test/test_synthframe.c
	@$(BUILD)/test_synthframe
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_synthbeacon test/test_synthbeacon.c
	@$(BUILD)/test_synthbeacon
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_mgmt test/test_mgmt.c \
		src/bcm/ether.c
	@$(BUILD)/test_mgmt
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_mlme test/test_mlme.c \
		src/bcm/ether.c src/bcm/mgmt.c
	@$(BUILD)/test_mlme
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_aes test/test_aes.c
	@$(BUILD)/test_aes
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_ccmp test/test_ccmp.c \
		src/bcm/aes.c
	@$(BUILD)/test_ccmp
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_sha1 test/test_sha1.c
	@$(BUILD)/test_sha1
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_aeskeywrap test/test_aeskeywrap.c
	@$(BUILD)/test_aeskeywrap
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_eapol test/test_eapol.c \
		src/bcm/sha1.c src/bcm/wcrypt.c
	@$(BUILD)/test_eapol
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_wpa test/test_wpa.c \
		src/bcm/aes.c src/bcm/ccmp.c src/bcm/ether.c src/bcm/wcrypt.c
	@$(BUILD)/test_wpa
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_wcrypt test/test_wcrypt.c src/bcm/wcrypt.c
	@$(BUILD)/test_wcrypt
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_ratectl test/test_ratectl.c
	@$(BUILD)/test_ratectl
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_wificfg test/test_wificfg.c
	@$(BUILD)/test_wificfg
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_firmware test/test_firmware.c
	@$(BUILD)/test_firmware
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_shm test/test_shm.c
	@$(BUILD)/test_shm
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_regdom test/test_regdom.c
	@$(BUILD)/test_regdom
	@# Every bug the station module was written to fix passed the module tests.
	@# This is the one that has an access point on the other end.
	cc -std=c99 -Wall -Wextra -g -fsanitize=address,undefined \
		-o $(BUILD)/test_station test/test_station.c \
		$(addprefix src/bcm/,station.c mlme.c mgmt.c eapol.c aeskeywrap.c \
		aes.c ccmp.c wpa.c wcrypt.c ether.c sha1.c ratectl.c beaconmon.c nonce.c bssage.c)
	@$(BUILD)/test_station
	@# log.c has no precision and no left-justify: "%.*s" prints itself and
	@# shifts every argument after it.
	@! grep -rnE '"[^"]*%(-|[0-9]*\.)[0-9*]*[a-z]' --include='*.c' src/ndrv src/bcm src/common \
	   | grep -vE ':[0-9]+:[[:space:]]*(/?\*)' \
	   || { echo "ERROR: log.c does not support precision or '-'"; exit 1; }
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_nonce test/test_nonce.c
	@$(BUILD)/test_nonce
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_dhcp test/test_dhcp.c
	@$(BUILD)/test_dhcp
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_beaconmon test/test_beaconmon.c
	@$(BUILD)/test_beaconmon
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_bssage test/test_bssage.c
	@$(BUILD)/test_bssage
	cc -std=c99 -Wall -Wextra -o $(BUILD)/test_bringup test/test_bringup.c \
		src/bcm/bringup.c src/bcm/firmware.c src/bcm/core80211.c \
		src/bcm/coreinit.c src/bcm/initvals.c src/bcm/shm.c src/bcm/frame.c \
		src/bcm/backplane.c src/bcm/dma.c src/bcm/hostflags.c
	@$(BUILD)/test_bringup
	@# FreeBSD's radio code through our glue, under the sanitizers: it indexes
	@# tables with numbers read from the card.
	cc -std=gnu99 -g -O1 -Wall -fsanitize=address,undefined \
		-fno-sanitize-recover=undefined -Wno-sign-compare \
		-o $(BUILD)/test_radio test/test_radio.c \
		src/bwn/if_bwn_phy_g.c src/bwn/bwn_glue.c src/bcm/chipset.c \
		src/bcm/core80211.c src/bcm/backplane.c src/bcm/dma.c src/bcm/shm.c \
		src/bcm/hostflags.c
	@$(BUILD)/test_radio
	@# The firmware container has two independent implementations -- the C parser
	@# and scripts/make-firmware.py -- and this is the only cross-check in the
	@# project with a genuinely independent witness. Fixtures are built here so
	@# the packer itself is exercised, not just the format.
	@python3 -c "import struct; \
	  u=bytes(range(256)); p=bytes(range(64,96)); iv=struct.pack('>HH',0x0100,0x1234); \
	  open('$(BUILD)/fx-ucode.fw','wb').write(struct.pack('>ccHI',b'u',b'\x01',0,len(u))+u); \
	  open('$(BUILD)/fx-pcm.fw','wb').write(struct.pack('>ccHI',b'p',b'\x01',0,len(p))+p); \
	  open('$(BUILD)/fx-iv.fw','wb').write(struct.pack('>ccHI',b'i',b'\x01',0,1)+iv)"
	@./scripts/make-firmware.py --ucode $(BUILD)/fx-ucode.fw \
	  --pcm $(BUILD)/fx-pcm.fw --initvals $(BUILD)/fx-iv.fw --rev 410 \
	  -o $(BUILD)/fx-firmware.bin >/dev/null
	cc -std=c99 -Wall -Wextra -o $(BUILD)/crosscheck_fw test/crosscheck_fw.c \
		src/bcm/firmware.c
	@$(BUILD)/crosscheck_fw $(BUILD)/fx-firmware.bin

# --------------------------------------------------------------- firmware ---
#
# The 802.11 core does nothing until microcode is running on it, and no microcode
# ships with this repository -- OpenFWWF is the user's to fetch, and blobs cut
# out of Apple's or Broadcom's drivers are not redistributable at all. So the
# container is generated from files supplied here:
#
#     make firmware UCODE=path/to/ucode5.fw PCM=path/to/pcm5.fw \
#                   INITVALS=path/to/b0g0initvals5.fw REV=410
#     make fwdriver
#
# `firmware` writes src/ndrv/fwblob.c; `fwdriver` builds a driver with it
# compiled in. A plain `make` produces a driver that loads, enumerates, allocates
# its rings and then says in one line that it has no firmware -- which is a
# diagnosis rather than a failure, and is the right default for a repository that
# cannot legally carry the blob.
UCODE    ?=
PCM      ?=
INITVALS ?=
BSINITVALS ?=
REV      ?= 0

firmware:
	@test -n "$(UCODE)" || { \
	  echo "UCODE= is required -- see scripts/make-firmware.py for where to"; \
	  echo "get OpenFWWF, which is the redistributable option."; \
	  exit 1; }
	./scripts/make-firmware.py --ucode $(UCODE) \
	  $(if $(PCM),--pcm $(PCM),) \
	  $(if $(INITVALS),--initvals $(INITVALS),) \
	  $(if $(BSINITVALS),--bs-initvals $(BSINITVALS),) \
	  --rev $(REV) -o $(BUILD)/firmware.bin --c-array src/ndrv/fwblob.c

# Build the driver with the generated blob compiled in. Separate target rather
# than automatic, so that a missing fwblob.c is an explicit choice and not a
# silent fallback to a driver that cannot start the radio.
fwdriver:
	@test -f src/ndrv/fwblob.c || { \
	  echo "src/ndrv/fwblob.c does not exist -- run 'make firmware UCODE=...' first"; \
	  exit 1; }
	@$(MAKE) FWBLOB=src/ndrv/fwblob.c MATCH='$(MATCH) -DHAVE_FWBLOB' all

clean:
	rm -rf $(BUILD)
