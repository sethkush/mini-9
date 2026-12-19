/* Host test for the radio port and the chip around it.
 *
 * There is no card, so this cannot say whether the radio works. What it can say
 * is that FreeBSD's code runs to completion through our glue, inside its
 * tables (this is built with the address and undefined-behaviour sanitizers),
 * without tripping any of its own checks, and that the few things the rest of
 * the driver depends on really happen: the MAC stays off until it is started,
 * suspends balance, and the channel reaches both the radio and the microcode. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/chipset.h"
#include "../src/bcm/core80211.h"
#include "../src/bwn/radio.h"

static int failures;
static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}
static void eq(const char *what, long got, long want) {
	if (got == want) printf("ok   %s (%ld)\n", what, got);
	else { printf("FAIL %s: got %ld want %ld\n", what, got, want); failures++; }
}

#define kCore BcmCoreAddress(1)

/* ChipCommon at 0, 802.11 at 1, PCI at 2. */
typedef struct Chip {
	uint32_t cc[0x400], pci[0x400];
	uint16_t reg[0x1000];
	uint16_t phy[0x1000], rf[0x1000], shm[8][0x1000];
	uint32_t objCtl, phyAddr, rfAddr;
	uint32_t tmsl;
	uint16_t phyVer;
	uint32_t rfId;
	int enables, suspends, badAccess;
	uint64_t us;
	uint32_t cfg[64];
	uint32_t noise;
} Chip;
static Chip C;

/* Measurements differ from read to read on a real card, and the calibration
 * loops look for a minimum. Anything fixed would hide half of their code. */
static uint16_t noise(void) {
	C.noise = C.noise * 1103515245u + 12345u;
	return (uint16_t)(C.noise >> 16);
}

static uint16_t rd16(void *x, uint32_t core, uint32_t r) {
	(void)x;
	if (core != kCore) { C.badAccess++; return 0; }
	if (r > 0xFFE || (r & 1)) { C.badAccess++; return 0; }
	switch (r) {
	case 0x3E0: return C.phyVer;
	case 0x3FE:
		/* PHY registers that report a measurement. */
		if (C.phyAddr == 0x2D || C.phyAddr == 0x47F || C.phyAddr == 0x5F)
			return noise();
		return C.phy[C.phyAddr & 0xFFF];
	case 0x3FA: return C.rfAddr == 1 ? (uint16_t)C.rfId : C.rf[C.rfAddr & 0xFFF];
	case 0x3F8: return C.rfAddr == 1 ? (uint16_t)(C.rfId >> 16) : 0;
	case 0x50E: return 0x0480;       /* the test frame has gone out */
	case 0x690: return 0;
	case 0x164: case 0x166: {
		uint32_t obj = (C.objCtl >> 16) & 7, off = C.objCtl & 0xFFFF;
		uint32_t i = obj == 1 ? off * 2 + (r == 0x166) : off;
		return C.shm[obj][i & 0xFFF];
	}
	default: return C.reg[r];
	}
}
static void wr16(void *x, uint32_t core, uint32_t r, uint16_t v) {
	(void)x;
	if (core != kCore || r > 0xFFE || (r & 1)) { C.badAccess++; return; }
	switch (r) {
	case 0x3FC: C.phyAddr = v; break;
	case 0x3FE: C.phy[C.phyAddr & 0xFFF] = v; break;
	case 0x3F6: C.rfAddr = v; break;
	case 0x3FA: C.rf[C.rfAddr & 0xFFF] = v; break;
	case 0x164: case 0x166: {
		uint32_t obj = (C.objCtl >> 16) & 7, off = C.objCtl & 0xFFFF;
		uint32_t i = obj == 1 ? off * 2 + (r == 0x166) : off;
		C.shm[obj][i & 0xFFF] = v;
		break;
	}
	default: C.reg[r] = v;
	}
}
static uint32_t idHigh(uint32_t type, uint32_t rev) {
	return (0x4243u << 16) | (type << 4) | (rev & 0xF) | ((rev & 0x70) << 8);
}
static uint32_t rd32(void *x, uint32_t core, uint32_t r) {
	(void)x;
	if (core == BcmCoreAddress(0))
		return r == kBcmRegIdHigh ? idHigh(kBcmCoreChipCommon, 13)
		                          : C.cc[(r >> 2) & 0x3FF];
	if (core == BcmCoreAddress(2))
		return r == kBcmRegIdHigh ? idHigh(kBcmCorePci, 13)
		                          : C.pci[(r >> 2) & 0x3FF];
	if (core != kCore) return 0xFFFFFFFFu;
	if (r == kBcmRegIdHigh) return idHigh(kBcmCore80211, 9);
	if (r == kBcmRegTmStateLow) return C.tmsl;
	if (r == 0x160) return C.objCtl;
	if (r == 0x164) return (uint32_t)rd16(x, core, 0x164) |
	    (((C.objCtl >> 16) & 7) == 1 ? (uint32_t)rd16(x, core, 0x166) << 16 : 0);
	if (r == 0x170) return 0;
	if (r & 3) { C.badAccess++; return 0; }
	return (uint32_t)C.reg[r & 0xFFE] | ((uint32_t)C.reg[(r + 2) & 0xFFE] << 16);
}
static void wr32(void *x, uint32_t core, uint32_t r, uint32_t v) {
	(void)x;
	if (core == BcmCoreAddress(0)) { C.cc[(r >> 2) & 0x3FF] = v; return; }
	if (core == BcmCoreAddress(2)) { C.pci[(r >> 2) & 0x3FF] = v; return; }
	if (core != kCore || (r & 3)) { C.badAccess++; return; }
	if (r == kBcmRegTmStateLow) { C.tmsl = v; return; }
	if (r == 0x160) { C.objCtl = v; return; }
	if (r == 0x164) {
		wr16(x, core, 0x164, (uint16_t)v);
		if (((C.objCtl >> 16) & 7) == 1) wr16(x, core, 0x166, (uint16_t)(v >> 16));
		return;
	}
	if (r == 0x128) {                     /* write one to clear */
		C.reg[0x128] &= (uint16_t)~v;
		C.reg[0x12A] &= (uint16_t)~(v >> 16);
		return;
	}
	if (r == 0x120) {
		uint32_t old = C.reg[0x120] & 1;
		if ((v & 1) && !old) C.enables++;
		if (!(v & 1) && old) { C.suspends++; C.reg[0x128] |= 1; }
	}
	C.reg[r] = (uint16_t)v;
	C.reg[r + 2] = (uint16_t)(v >> 16);
}
static void delay(void *x, uint32_t us) { (void)x; C.us += us; }
static uint32_t nowMs(void *x) { (void)x; return (uint32_t)(C.us / 1000); }

static int gLogged;
static void logNone(void *x, const char *f, ...) { (void)x; (void)f; gLogged++; }

static BcmBus gBus;

static void chipReset(unsigned phyRev, unsigned rfRev) {
	memset(&C, 0, sizeof(C));
	C.noise = 1;
	C.phyVer = (uint16_t)((phyRev >= 7 ? 3u : 2u) << 12 | (2u << 8) | phyRev);
	C.rfId = (rfRev << 28) | (0x2050u << 12) | 0x17Fu;
	C.reg[0x120] = 0x0400;
	gBus.ctx = NULL;
	gBus.read32 = rd32; gBus.write32 = wr32;
	gBus.read16 = rd16; gBus.write16 = wr16;
	gBus.delayUs = delay;
}

static void config(BcmRadioConfig *c) {
	memset(c, 0, sizeof(*c));
	c->bus = &gBus;
	c->coreAddr = kCore;
	c->coreRev = 9;
	c->chipId = 0x4318;
	c->chipRev = 2;
	c->boardVendor = 0x106B;
	c->boardType = 0x4E;
	c->maxPower = 60;
	c->txPowerDbm = 20;
	c->nowMs = nowMs;
	c->log = logNone;
}

static void run(unsigned phyRev, unsigned rfRev, int calibrated) {
	BcmRadioConfig c;
	char what[80];
	int i, ch, bad = 0;
	uint16_t tuned[15];

	printf("\n-- PHY rev %u, radio rev %u, %s --\n", phyRev, rfRev,
	       calibrated ? "calibrated" : "no calibration");
	chipReset(phyRev, rfRev);
	config(&c);
	if (calibrated) {
		c.pa0b0 = 0x16AB; c.pa0b1 = -1466; c.pa0b2 = -322;
		c.idleTssi = 62; c.boardFlags = 0x000A; c.boardRev = 0x41;
	}
	ok("attaches", BcmRadioAttach(&c));
	ok("the MAC is off", C.enables == 0);
	C.reg[0x688] = 0x0004;
	C.shm[1][0x5E / 2] |= 0x0100;
	BcmRadioGpioInit();
	ok("initialises", BcmRadioInit());
	eq("nothing turned the MAC on", C.enables, 0);
	/* OpenFWWF has no QoS and stalls with it on. */
	ok("QoS is off, in both places", !(C.reg[0x688] & 4) &&
	   !(C.shm[1][0x5E / 2] & 0x0100));
	BcmRadioStart();
	eq("start does, once", C.enables, 1);

	for (ch = 1; ch <= 14; ch++) {
		if (!BcmRadioSetChannel((uint8_t)ch)) bad++;
		tuned[ch] = C.reg[0x3F0];
		if (C.shm[1][0xA0 / 2] != ch) bad++;       /* the microcode's copy */
		if (BcmRadioChannel() != ch) bad++;
		if (ch > 1 && tuned[ch] == tuned[ch - 1]) bad++;
		if (!(C.reg[0x120] & 1)) bad++;            /* left running */
	}
	eq("all 14 channels reach the radio and the microcode", bad, 0);
	ok("channel 0 and 15 are refused",
	   !BcmRadioSetChannel(0) && !BcmRadioSetChannel(15));
	eq("every suspend is undone", C.enables - C.suspends, 1);

	/* Half an hour, so that calibration entries expire and are replaced. */
	for (i = 0; i < 120; i++) {
		C.us += 15000000u;
		BcmRadioPeriodic();
	}
	eq("half an hour of upkeep leaves the MAC running", C.reg[0x120] & 1, 1);
	ok("nested suspends work", BcmRadioSuspendMac() && BcmRadioSuspendMac());
	BcmRadioResumeMac();
	eq("still stopped after one resume", C.reg[0x120] & 1, 0);
	BcmRadioResumeMac();
	eq("running after two", C.reg[0x120] & 1, 1);

	BcmRadioStop();
	eq("stop stops it", C.reg[0x120] & 1, 0);
	snprintf(what, sizeof(what), "no internal check failed");
	eq(what, (long)BcmRadioFaults(), 0);
	eq("no access outside the core's registers", C.badAccess, 0);

	/* What happens after a DMA error: everything again. */
	ok("it comes up a second time", BcmRadioAttach(&c) && BcmRadioInit());
	BcmRadioStart();
	BcmRadioStop();
	eq("cleanly", (long)BcmRadioFaults(), 0);
}

static void refusals(void) {
	BcmRadioConfig c;
	printf("\n-- what it refuses --\n");
	chipReset(7, 8); config(&c);
	C.phyVer = 0x2007 | (4 << 8);                /* an N PHY */
	ok("another PHY type", !BcmRadioAttach(&c));
	chipReset(7, 8); config(&c);
	C.rfId = (8u << 28) | (0x2060u << 12) | 0x17F;
	ok("another radio", !BcmRadioAttach(&c));
	chipReset(4, 8); config(&c);
	ok("a PHY revision it has no tables for", !BcmRadioAttach(&c));
	ok("and then nothing else does anything", !BcmRadioInit() &&
	   !BcmRadioSetChannel(6) && BcmRadioRssiDbm(0, 1, 0) < 0);
}

static void rssi(void) {
	BcmRadioConfig c;
	printf("\n-- signal strength --\n");
	chipReset(7, 8); config(&c);
	(void)BcmRadioAttach(&c);
	/* By hand from bwn_rx_rssi_calc: -50 * 73 / 64 = -57, less 3. */
	eq("OFDM, raw 206 (-50)", BcmRadioRssiDbm(206, 1, 0), -60);
	eq("with the adjustment bit", BcmRadioRssiDbm(206, 1, 0x400), -32);
	/* (31 - 10) * -149 / 128 = -24, less 68. */
	eq("CCK, raw 10", BcmRadioRssiDbm(10, 0, 0), -92);
}

static uint32_t cfgRd(void *x, uint8_t o) { (void)x; return C.cfg[o >> 2]; }
static uint32_t gCfgLog[8][2];
static int gCfgN;
static void cfgWr(void *x, uint8_t o, uint32_t v) {
	(void)x;
	if (gCfgN < 8) { gCfgLog[gCfgN][0] = o; gCfgLog[gCfgN++][1] = v; }
	C.cfg[o >> 2] = v;
}

static void chipset(void) {
	BcmPciOps ops;
	BcmChipset cs;

	printf("\n-- crystal, clocks, bridge --\n");
	memset(&ops, 0, sizeof(ops));
	ops.cfgRead32 = cfgRd; ops.cfgWrite32 = cfgWr; ops.delayUs = delay;

	chipReset(7, 8);
	C.cfg[0x04 >> 2] = 0x22100006;
	ok("a crystal that is off is turned on", BcmCrystalOn(&ops));
	ok("PLL held off first", gCfgLog[0][0] == 0xB4 && gCfgLog[0][1] == 0xC0 &&
	   gCfgLog[1][0] == 0xB8 && gCfgLog[1][1] == 0xC0);
	ok("then released", gCfgLog[2][0] == 0xB4 && gCfgLog[2][1] == 0x40);
	eq("the command register is kept and one status bit cleared",
	   (long)gCfgLog[3][1], 0x08000006);
	eq("six milliseconds", (long)C.us, 6000);
	C.cfg[0xB0 >> 2] = 0x40;
	ok("one that is on is left alone", !BcmCrystalOn(&ops) && gCfgN == 4);

	C.cc[0] = 0x00224318;              /* chip 4318, revision 2, package 2 */
	C.cc[1] = 0x00040000;              /* clock control, no PMU */
	BcmChipsetInit(&gBus, 16, &cs);
	eq("chip", cs.chipId, 0x4318);
	eq("revision", cs.chipRev, 2);
	eq("package", cs.chipPkg, 2);
	eq("ChipCommon revision", cs.ccRev, 13);
	eq("PCI core revision", cs.pciRev, 13);
	/* ChipCommon 13: slow clock is 19.8 MHz / (4 * (4 + 1)) = 990 kHz, so
	 * 150 us is 149 ticks, 200 us is 198, and the core's own allowance is
	 * (149 + 2) ticks, 153 us. */
	eq("slow clock divider", (long)(C.cc[0xC0 / 4] >> 16), 4);
	eq("PLL delay", (long)C.cc[0xB0 / 4], 149);
	eq("reference delay", (long)C.cc[0xB4 / 4], 198);
	eq("power-up delay", cs.powerupDelay, 153);
	ok("the fast clock is held on", cs.clockForced && (C.cc[0xC0 / 4] & 0x10));

	BcmBridgeInit(&gBus, &cs);
	eq("burst, prefetch, read multiple", (long)C.pci[0x108 / 4], 0x2C);
	ok("the core's interrupt is let through",
	   BcmRouteInterrupt(&gBus, &ops, &cs, 1));
	eq("as bit 9", (long)C.cfg[0x94 >> 2], 0x200);
	cs.pciRev = 5;
	ok("old bridges have the mask elsewhere",
	   BcmRouteInterrupt(&gBus, &ops, &cs, 1) && C.pci[0xF94 / 4] == 1);
}

int main(void) {
	static const unsigned kinds[][2] = {
		{ 1, 2 }, { 2, 2 }, { 2, 5 }, { 6, 8 }, { 7, 8 }, { 8, 8 }, { 9, 8 } };
	unsigned i;
	printf("Radio and chipset tests\n");
	for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
		run(kinds[i][0], kinds[i][1], 0);
		run(kinds[i][0], kinds[i][1], 1);
	}
	refusals();
	rssi();
	chipset();
	printf("\n%s (%d)\n", failures ? "FAILED" : "all passed", failures);
	return failures ? 1 : 0;
}
