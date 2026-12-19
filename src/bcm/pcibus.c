/* os9lives -- a real BcmBus backed by PCI; see pcibus.h */

#include <stddef.h>

#include "pcibus.h"

void BcmPciBusInit(BcmPciBus *bus, const BcmPciOps *ops) {
	if (bus == NULL) return;

	bus->currentWindow = 0;
	bus->windowKnown = 0;
	bus->windowSwitches = 0;
	bus->windowRetries = 0;
	bus->windowFailures = 0;
	bus->wedged = 0;

	if (ops != NULL) {
		bus->ops = *ops;
	} else {
		BcmPciOps empty;
		empty.ctx = NULL;
		empty.cfgRead32 = NULL;
		empty.cfgWrite32 = NULL;
		empty.mmioRead32 = NULL;
		empty.mmioWrite32 = NULL;
		empty.mmioRead16 = NULL;
		empty.mmioWrite16 = NULL;
		empty.delayUs = NULL;
		bus->ops = empty;
	}
}

void BcmPciInvalidateWindow(BcmPciBus *bus) {
	if (bus == NULL) return;
	bus->windowKnown = 0;
}

int BcmPciSelectWindow(BcmPciBus *bus, uint32_t coreAddr) {
	uint32_t want;
	int attempt;

	if (bus == NULL) return 0;
	if (bus->ops.cfgRead32 == NULL || bus->ops.cfgWrite32 == NULL) return 0;

	/* The window is 4KB-granular, so the register takes the base of the block
	 * rather than the address being accessed. */
	want = coreAddr & ~kBcmWindowMask;

	if (bus->windowKnown && bus->currentWindow == want) return 1;

	/* Write, then read back and check, up to ten times. That is the documented
	 * procedure and it is unusual enough to be worth stating why: the window
	 * register is in config space, the access it governs is in memory space,
	 * and a driver that assumes the write landed can issue the memory access
	 * against the previous core. Reading back is what orders the two. */
	for (attempt = 0; attempt < kBcmWindowRetries; attempt++) {
		uint32_t got;

		bus->ops.cfgWrite32(bus->ops.ctx, kBcmPciCfgBar0Window, want);
		got = bus->ops.cfgRead32(bus->ops.ctx, kBcmPciCfgBar0Window);

		if (got == want) {
			bus->currentWindow = want;
			bus->windowKnown = 1;
			bus->windowSwitches++;
			return 1;
		}
		bus->windowRetries++;
		if (bus->ops.delayUs) bus->ops.delayUs(bus->ops.ctx, 10);
	}

	/* Never leave a stale belief behind after a failure: the window is now at
	 * an unknown position, and the next access must re-select rather than
	 * trust a cached value that was already proven wrong. */
	bus->windowKnown = 0;
	bus->windowFailures++;
	bus->wedged = 1;
	return 0;
}

/* --------------------------------------------------------- accessors --- */

/* On a failed window selection the read returns the floating-bus pattern
 * rather than zero.
 *
 * This is deliberate and it matters. Zero is a plausible register value --
 * a disabled core, a cleared status word, an empty mask -- so returning zero
 * would feed the sequences above a value they would act on. 0xFFFFFFFF is the
 * pattern an absent device produces, and every caller in this tree already
 * treats it as "not there": BcmDecodeCoreId yields vendor 0xFFFF, which core
 * enumeration skips, and Bcm80211IsResponding and the DMA stop path both check
 * for it explicitly. Failing into a value the callers already distrust is
 * safer than failing into one they believe. */
static uint32_t pciRead32(void *ctx, uint32_t coreAddr, uint32_t reg) {
	BcmPciBus *bus = (BcmPciBus *)ctx;

	if (bus == NULL || bus->ops.mmioRead32 == NULL) return 0xFFFFFFFFUL;
	if (!BcmPciSelectWindow(bus, coreAddr)) return 0xFFFFFFFFUL;
	return bus->ops.mmioRead32(bus->ops.ctx, reg & kBcmWindowMask);
}

static void pciWrite32(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t val) {
	BcmPciBus *bus = (BcmPciBus *)ctx;

	if (bus == NULL || bus->ops.mmioWrite32 == NULL) return;
	/* A write to the wrong core is worse than a write that does not happen,
	 * so a failed window selection drops it. */
	if (!BcmPciSelectWindow(bus, coreAddr)) return;
	bus->ops.mmioWrite32(bus->ops.ctx, reg & kBcmWindowMask, val);
}

static uint16_t pciRead16(void *ctx, uint32_t coreAddr, uint32_t reg) {
	BcmPciBus *bus = (BcmPciBus *)ctx;

	if (bus == NULL || bus->ops.mmioRead16 == NULL) return 0xFFFF;
	if (!BcmPciSelectWindow(bus, coreAddr)) return 0xFFFF;
	return bus->ops.mmioRead16(bus->ops.ctx, reg & kBcmWindowMask);
}

static void pciWrite16(void *ctx, uint32_t coreAddr, uint32_t reg, uint16_t val) {
	BcmPciBus *bus = (BcmPciBus *)ctx;

	if (bus == NULL || bus->ops.mmioWrite16 == NULL) return;
	if (!BcmPciSelectWindow(bus, coreAddr)) return;
	bus->ops.mmioWrite16(bus->ops.ctx, reg & kBcmWindowMask, val);
}

static void pciDelay(void *ctx, uint32_t us) {
	BcmPciBus *bus = (BcmPciBus *)ctx;

	if (bus == NULL || bus->ops.delayUs == NULL) return;
	bus->ops.delayUs(bus->ops.ctx, us);
}

void BcmPciBusBind(BcmPciBus *bus, BcmBus *out) {
	if (out == NULL) return;

	out->ctx = bus;
	out->read32 = pciRead32;
	out->write32 = pciWrite32;
	out->read16 = pciRead16;
	out->write16 = pciWrite16;
	out->delayUs = pciDelay;
}

/* -------------------------------------------------------------- SPROM --- */

uint32_t BcmPciReadSprom(BcmPciBus *bus, uint32_t windowOffset,
                         uint16_t *words, uint32_t nwords) {
	uint32_t i;

	if (bus == NULL || words == NULL) return 0;
	if (bus->ops.mmioRead16 == NULL) return 0;

	/* No window selection here, and that is not an oversight: the SPROM is not
	 * behind the core window. It lives at a fixed offset in BAR0 above the 4KB
	 * the window occupies, which is why it can be read before any core has
	 * been identified -- and why it is the first thing worth reading. */
	for (i = 0; i < nwords; i++) {
		words[i] = bus->ops.mmioRead16(bus->ops.ctx,
		                               windowOffset + i * sizeof(uint16_t));
	}
	return nwords;
}

/* --------------------------------------------------------- byte order --- */

BcmByteOrder BcmPciCheckByteOrder(BcmPciBus *bus, uint32_t coreAddr) {
	uint32_t idHigh, swapped;

	if (bus == NULL || bus->ops.mmioRead32 == NULL) return kBcmByteOrderUnknown;
	if (!BcmPciSelectWindow(bus, coreAddr)) return kBcmByteOrderUnknown;

	idHigh = bus->ops.mmioRead32(bus->ops.ctx, kBcmRegIdHigh & kBcmWindowMask);

	/* An absent device reads all-ones, whose vendor field is 0xFFFF either way
	 * round. That is not a byte-order answer, and reporting it as one would
	 * send someone flipping accessors to fix a card that is not there. */
	if (idHigh == 0xFFFFFFFFUL || idHigh == 0) return kBcmByteOrderUnknown;

	if (((idHigh & kBcmIdHighVendorMask) >> kBcmIdHighVendorShift)
	        == kBcmVendorBroadcom)
		return kBcmByteOrderOk;

	swapped = ((idHigh & 0x000000FFUL) << 24) | ((idHigh & 0x0000FF00UL) << 8) |
	          ((idHigh & 0x00FF0000UL) >> 8)  | ((idHigh & 0xFF000000UL) >> 24);

	if (((swapped & kBcmIdHighVendorMask) >> kBcmIdHighVendorShift)
	        == kBcmVendorBroadcom)
		return kBcmByteOrderSwapped;

	return kBcmByteOrderUnknown;
}

const char *BcmByteOrderName(BcmByteOrder order) {
	switch (order) {
	case kBcmByteOrderOk:      return "correct";
	case kBcmByteOrderSwapped: return "SWAPPED -- flip the MMIO accessors";
	default:                   return "unknown -- chip not answering";
	}
}
