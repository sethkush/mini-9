/* os9lives -- crystal, clocks and PCI bridge; see chipset.h */

#include <stddef.h>
#include <string.h>

#include "chipset.h"

/* PCI configuration space of the bridge. */
#define kCfgStatusCmd  0x04
#define kCfgIntMask    0x94      /* bridge revision 6 and up */
#define kCfgGpioIn     0xB0
#define kCfgGpioOut    0xB4
#define kCfgGpioOutEn  0xB8
#define kXtalOn        0x40u
#define kPllOff        0x80u
#define kStatusSTAbort 0x08000000u   /* signalled target abort, write 1 to clear */

/* ChipCommon. */
#define kCcId          0x00
#define kCcCaps        0x04
#define kCcPllOnDelay  0xB0
#define kCcFrefDelay   0xB4
#define kCcSlowClkCtl  0xB8      /* revisions 6-9 */
#define kCcSysClkCtl   0xC0      /* revisions 10 and up */
#define kCapPwrCtl     0x00040000u
#define kCapPmu        0x10000000u

/* PCI bridge core. */
#define kPciSbToPci2   0x108
#define kPciClkRunCtl  0x014

/* The backplane's interrupt plumbing, in every core's configuration block. */
#define kSbTpsFlag     0xF18
#define kSbIntVec      0xF94

static uint32_t rd(const BcmBus *b, uint32_t a, uint32_t r) {
	return b->read32(b->ctx, a, r);
}
static void wr(const BcmBus *b, uint32_t a, uint32_t r, uint32_t v) {
	b->write32(b->ctx, a, r, v);
}
static void pause(const BcmBus *b, uint32_t us) {
	if (b->delayUs) b->delayUs(b->ctx, us);
}

/* Whether the crystal is running: one configuration-space read, nothing else. */
int BcmCrystalIsOn(const BcmPciOps *ops) {
	if (ops == NULL || ops->cfgRead32 == NULL) return 0;
	return (ops->cfgRead32(ops->ctx, kCfgGpioIn) & kXtalOn) != 0;
}

int BcmCrystalOn(const BcmPciOps *ops) {
	uint32_t out, en;

	if (ops == NULL || ops->cfgRead32 == NULL || ops->cfgWrite32 == NULL)
		return 0;
	if (ops->cfgRead32(ops->ctx, kCfgGpioIn) & kXtalOn) return 0;

	/* Crystal on with the PLL held off, wait, then release the PLL. */
	out = ops->cfgRead32(ops->ctx, kCfgGpioOut) | kXtalOn | kPllOff;
	en  = ops->cfgRead32(ops->ctx, kCfgGpioOutEn) | kXtalOn | kPllOff;
	ops->cfgWrite32(ops->ctx, kCfgGpioOut, out);
	ops->cfgWrite32(ops->ctx, kCfgGpioOutEn, en);
	if (ops->delayUs) ops->delayUs(ops->ctx, 1000);
	ops->cfgWrite32(ops->ctx, kCfgGpioOut, out & ~kPllOff);
	if (ops->delayUs) ops->delayUs(ops->ctx, 5000);

	/* Anything that touched the sleeping chip left an abort latched. The other
	 * status bits also clear on 1, so write only this one. */
	ops->cfgWrite32(ops->ctx, kCfgStatusCmd,
	    (ops->cfgRead32(ops->ctx, kCfgStatusCmd) & 0xFFFFu) | kStatusSTAbort);
	return 1;
}

int BcmCrystalOff(const BcmPciOps *ops) {
	uint32_t out, en;

	if (ops == NULL || ops->cfgRead32 == NULL || ops->cfgWrite32 == NULL)
		return 0;
	if (!(ops->cfgRead32(ops->ctx, kCfgGpioIn) & kXtalOn)) return 0;
	out = (ops->cfgRead32(ops->ctx, kCfgGpioOut) | kPllOff) & ~kXtalOn;
	en  = ops->cfgRead32(ops->ctx, kCfgGpioOutEn) | kXtalOn | kPllOff;
	ops->cfgWrite32(ops->ctx, kCfgGpioOut, out);
	ops->cfgWrite32(ops->ctx, kCfgGpioOutEn, en);
	return 1;
}

/* The slowest the "slow clock" may be running, in Hz. */
static uint32_t slowClockHz(const BcmBus *bus, uint32_t cc, uint8_t rev,
                            int fastest, int *isXtal) {
	uint32_t src, div;

	*isXtal = 1;
	if (rev >= 10) {
		if (fastest) return 20200000u;
		div = 4 * ((rd(bus, cc, kCcSysClkCtl) >> 16) + 1);
		return 19800000u / div;
	}
	src = rd(bus, cc, kCcSlowClkCtl);
	div = 4 * ((src >> 16) + 1);
	src &= 7;
	*isXtal = (src == 1);
	if (src == 0) return fastest ? 43000u / 1 : 25000u;
	if (src == 1) return (fastest ? 20200000u : 19800000u) / div;
	return (fastest ? 34000000u : 25000000u) / div;
}

static uint32_t ceilDiv(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

static void clocksInit(const BcmBus *bus, uint32_t cc, BcmChipset *cs) {
	uint32_t hz, pllUs = 150, v;
	int xtal;

	/* Revision 10 is listed as having no working clock request, 20 and up have
	 * a PMU or nothing to control, and below 6 the bridge does the job. */
	if (!(cs->ccCaps & kCapPwrCtl) || (cs->ccCaps & kCapPmu)) return;
	if (cs->ccRev < 6 || cs->ccRev >= 20) return;

	if (cs->ccRev >= 10)            /* slow clock to 1 MHz */
		wr(bus, cc, kCcSysClkCtl,
		   (rd(bus, cc, kCcSysClkCtl) & 0xFFFFu) | (4u << 16));

	hz = slowClockHz(bus, cc, cs->ccRev, cs->ccRev < 10, &xtal);
	if (!xtal) pllUs += 1000;       /* the crystal has to start first */
	/* In kHz so the product fits 32 bits. Rounded up, as a delay should be. */
	wr(bus, cc, kCcPllOnDelay, ceilDiv(ceilDiv(hz, 1000) * pllUs, 1000));
	wr(bus, cc, kCcFrefDelay,  ceilDiv(ceilDiv(hz, 1000) * 200, 1000));

	/* How long the core must allow for the fast clock to come back. */
	hz = slowClockHz(bus, cc, cs->ccRev, 0, &xtal);
	v = rd(bus, cc, kCcPllOnDelay) & 0xFFFFu;
	{
		uint64_t us = ((uint64_t)(v + 2) * 1000000u + (hz - 1)) / hz;
		cs->powerupDelay = us > 0xFFFF ? 0xFFFF : (uint16_t)us;
	}

	/* Hold the fast clock. A desktop gains nothing from letting it sleep, and
	 * a register access while it sleeps is one more thing that can go wrong. */
	if (cs->ccRev >= 10) {
		if (cs->ccRev != 10) {
			wr(bus, cc, kCcSysClkCtl, rd(bus, cc, kCcSysClkCtl) | 0x10u);
			cs->clockForced = 1;
		}
	} else {
		v = rd(bus, cc, kCcSlowClkCtl) & ~(0x2000u | 0x0800u | 0x1000u);
		wr(bus, cc, kCcSlowClkCtl, v | 0x1000u);
		cs->clockForced = 1;
	}
	pause(bus, 150);
}

void BcmChipsetInit(const BcmBus *bus, uint32_t maxCores, BcmChipset *out) {
	uint32_t cc = BcmCoreAddress(0), v, i;
	BcmCoreId id;

	if (out == NULL) return;
	memset(out, 0, sizeof(*out));
	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;

	for (i = 0; i < maxCores; i++) {
		BcmReadCoreId(bus, BcmCoreAddress(i), &id);
		if (id.vendor == kBcmVendorBroadcom && id.coreType == kBcmCorePci) {
			out->pciAddr = BcmCoreAddress(i);
			out->pciRev = id.revision;
			break;
		}
	}

	/* Chips before ChipCommon existed have something else at index 0. */
	BcmReadCoreId(bus, cc, &id);
	if (id.vendor != kBcmVendorBroadcom || id.coreType != kBcmCoreChipCommon)
		return;
	out->ccRev = id.revision;
	v = rd(bus, cc, kCcId);
	out->chipId  = (uint16_t)(v & 0xFFFF);
	out->chipRev = (uint8_t)((v >> 16) & 0xF);
	out->chipPkg = (uint8_t)((v >> 20) & 0xF);
	out->ccCaps = rd(bus, cc, kCcCaps);
	clocksInit(bus, cc, out);
}

void BcmBridgeInit(const BcmBus *bus, const BcmChipset *cs) {
	uint32_t v;

	if (bus == NULL || cs == NULL || cs->pciAddr == 0) return;

	/* Prefetch and burst for the card's reads and writes of our memory, and
	 * read-multiple where the bridge has it. */
	v = rd(bus, cs->pciAddr, kPciSbToPci2) | 0x4u | 0x8u;
	if (cs->pciRev >= 11) v |= 0x20u;
	wr(bus, cs->pciAddr, kPciSbToPci2, v);
	if (cs->pciRev >= 11)
		wr(bus, cs->pciAddr, kPciClkRunCtl,
		   rd(bus, cs->pciAddr, kPciClkRunCtl) | 0x8000u);
}

int BcmRouteInterrupt(const BcmBus *bus, const BcmPciOps *ops,
                      const BcmChipset *cs, uint32_t coreIndex) {
	if (bus == NULL || ops == NULL || cs == NULL) return 0;

	if (cs->pciAddr != 0 && cs->pciRev < 6) {
		/* Old bridges: a mask in the bridge core, one bit per core flag. */
		uint32_t flag = rd(bus, BcmCoreAddress(coreIndex), kSbTpsFlag) & 0x3F;
		if (flag > 31) return 0;
		wr(bus, cs->pciAddr, kSbIntVec,
		   rd(bus, cs->pciAddr, kSbIntVec) | (1u << flag));
		return 1;
	}
	if (coreIndex > 7) return 0;    /* the mask has room for eight cores */
	if (ops->cfgRead32 == NULL || ops->cfgWrite32 == NULL) return 0;
	ops->cfgWrite32(ops->ctx, kCfgIntMask,
	    ops->cfgRead32(ops->ctx, kCfgIntMask) | (0x100u << coreIndex));
	return 1;
}
