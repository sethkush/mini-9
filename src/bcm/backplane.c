/* os9lives -- Sonics SiliconBackplane; see backplane.h */

#include <stddef.h>

#include "backplane.h"

void BcmDecodeCoreId(uint32_t idHigh, BcmCoreId *out) {
	if (out == NULL) return;

	out->vendor = (uint16_t)((idHigh & kBcmIdHighVendorMask) >> kBcmIdHighVendorShift);
	out->coreType = (uint16_t)((idHigh & kBcmIdHighCoreMask) >> kBcmIdHighCoreShift);
	/* The revision is split. The high part is not simply shifted into place: the
	 * documented rule is to shift the extension field right by 8 and OR it with
	 * the low nibble, which puts the extension at bits 4-6 of the result. */
	out->revision = (uint8_t)(((idHigh & kBcmIdHighRevHiMask) >> 8) |
	                          (idHigh & kBcmIdHighRevLoMask));
}

const char *BcmCoreTypeName(uint16_t coreType) {
	switch (coreType) {
	case kBcmCoreChipCommon:  return "ChipCommon";
	case kBcmCorePci:         return "PCI";
	case kBcmCoreMips:        return "MIPS";
	case kBcmCore80211:       return "802.11";
	case kBcmCoreMips3302:    return "MIPS 3302";
	case kBcmCoreUsb20Host:   return "USB 2.0 host";
	case kBcmCoreUsb20Dev:    return "USB 2.0 device";
	case kBcmCoreGigEthernet: return "gigabit ethernet";
	case kBcmCorePcie:        return "PCI Express";
	default:                  return "unknown";
	}
}

void BcmReadCoreId(const BcmBus *bus, uint32_t coreAddr, BcmCoreId *out) {
	if (bus == NULL || bus->read32 == NULL || out == NULL) return;
	BcmDecodeCoreId(bus->read32(bus->ctx, coreAddr, kBcmRegIdHigh), out);
}

uint32_t BcmCoreCount(const BcmBus *bus, uint32_t max) {
	BcmCoreId id;
	uint32_t chipId, n = 0;

	if (bus == NULL || bus->read32 == NULL) return 0;
	BcmReadCoreId(bus, BcmCoreAddress(0), &id);
	if (id.vendor != kBcmVendorBroadcom || id.coreType != kBcmCoreChipCommon)
		return 1;                       /* no ChipCommon: only slot 0 is known */
	chipId = bus->read32(bus->ctx, BcmCoreAddress(0), 0x0000);   /* CHIPCO_CHIPID */
	if (id.revision >= 4)
		n = (chipId >> 24) & 0xF;       /* SSB_CHIPCO_NRCORESMASK */
	if (n == 0) {
		switch (chipId & 0xFFFF) {      /* ssb's chipid_to_nrcores */
		case 0x5380: n = 7; break;
		case 0x4710: case 0x4610: case 0x4704: n = 9; break;
		case 0x4310: n = 8; break;
		case 0x4307: case 0x4301: n = 5; break;
		case 0x4306: n = 6; break;
		case 0x4402: n = 3; break;
		default: n = 1; break;
		}
	}
	return n > max ? max : n;
}

int BcmCoreIsEnabled(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t tmsl;

	if (bus == NULL || bus->read32 == NULL) return 0;
	tmsl = bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);

	/* Enabled means clocked and not held in reset. Checking only the reset bit
	 * would call an unclocked core enabled. */
	return (tmsl & (kBcmTmslClock | kBcmTmslReset)) == kBcmTmslClock;
}

/* Which reject bit applies depends on the backplane revision in ID Low. */
static uint32_t rejectBit(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t idLow = bus->read32(bus->ctx, coreAddr, kBcmRegIdLow);
	uint32_t sbRev = (idLow & kBcmIdLowSbRevMask) >> kBcmIdLowSbRevShift;

	return (sbRev >= kBcmSbRev23) ? kBcmTmslReject23 : kBcmTmslReject22;
}

void BcmCoreDisable(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags) {
	uint32_t reject;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;

	/* Already in reset: nothing to do, and repeating the sequence on a core
	 * that is already down is a good way to hang waiting for a bit that will
	 * never change. */
	if (bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow) & kBcmTmslReset) {
		return;
	}

	reject = rejectBit(bus, coreAddr);

	/* Reject new transactions, then wait for the core to go idle before cutting
	 * its clock -- pulling the clock from a core mid-transaction is how the
	 * backplane wedges.
	 *
	 * NOTE: the wiki's Backplane page says only "disable the core first" and
	 * leaves the detail to the reader; this sequence is the conservative
	 * reading and is one of the more likely things here to need correcting
	 * against real silicon. The bounded spin below is deliberate -- an
	 * unbounded wait on a bit that never clears would hang a machine with no
	 * memory protection and no debugger. */
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow, reject);
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);

	{
		int spins;
		for (spins = 0; spins < 1000; spins++) {
			if (!(bus->read32(bus->ctx, coreAddr, kBcmRegTmStateHigh) & kBcmTmshBusy))
				break;
			if (bus->delayUs) bus->delayUs(bus->ctx, 10);
		}
	}

	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow,
	             reject | kBcmTmslReset | kBcmTmslClock | kBcmTmslForceGClk |
	             (coreFlags & kBcmTmslCoreFlags));
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);

	/* Now hold it in reset with the clocks off. */
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow,
	             reject | kBcmTmslReset | (coreFlags & kBcmTmslCoreFlags));
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);
}

void BcmCoreReset(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags) {
	uint32_t tmsh, imstate;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;

	/* Step 1: the core must be down before it can be brought up. */
	BcmCoreDisable(bus, coreAddr, coreFlags);

	/* Step 2: clocks on, force gated clocks on, and reset asserted, together
	 * with whatever core-specific flags the caller wants latched. The dummy
	 * read is in the specification and is not redundant: it flushes the posted
	 * write before the delay, so the delay actually follows the write reaching
	 * the chip rather than merely leaving the CPU. */
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow,
	             kBcmTmslForceGClk | kBcmTmslClock | kBcmTmslReset |
	             (coreFlags & kBcmTmslCoreFlags));
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);

	/* Step 3: clear a latched S Error, if any. */
	tmsh = bus->read32(bus->ctx, coreAddr, kBcmRegTmStateHigh);
	if (tmsh & kBcmTmshSError) {
		bus->write32(bus->ctx, coreAddr, kBcmRegTmStateHigh, 0);
	}

	/* Step 4: clear latched in-band error and timeout. */
	imstate = bus->read32(bus->ctx, coreAddr, kBcmRegImState);
	if (imstate & (kBcmImsInbandError | kBcmImsTimeout)) {
		bus->write32(bus->ctx, coreAddr, kBcmRegImState,
		             imstate & ~(kBcmImsInbandError | kBcmImsTimeout));
	}

	/* Step 5: release reset, clocks still forced on. */
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow,
	             kBcmTmslForceGClk | kBcmTmslClock |
	             (coreFlags & kBcmTmslCoreFlags));
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);

	/* Step 6: stop forcing the gated clocks; normal clock gating resumes. */
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow,
	             kBcmTmslClock | (coreFlags & kBcmTmslCoreFlags));
	if (bus->delayUs) bus->delayUs(bus->ctx, 1);
}
