/* Host tests for the PCI-backed BcmBus.
 *
 * This is the code that runs on EVERY register access in the driver. If the
 * window logic is subtly wrong, every sequence built on top of it reads
 * plausible values from the wrong core -- a failure that does not announce
 * itself, and that no amount of staring at the sequences would find.
 *
 * CAN establish: that the window is programmed before the access it governs,
 *      that the read-back retry loop is bounded and matches the documented
 *      count, that caching never serves a stale window, that a failed
 *      selection fails into a value the callers already distrust rather than
 *      a plausible one, and that the SPROM is read without disturbing the
 *      window at all.
 *
 * CANNOT establish: that config offset 0x80 is the window register, or that
 *      writing a backplane address to it is what selects a core. Both come
 *      from the wiki.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/pcibus.c"

/* The last two sections drive the real sequences through this bus, which is
 * the only place in the tree where the layers actually meet. */
#include "../src/bcm/core80211.h"
#include "../src/bcm/sprom.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) { printf("ok   %s\n", what); }
	else      { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) { printf("ok   %s (%lx)\n", what, got); }
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

/* ------------------------------------------------------------- mock --- */

typedef enum { kCfgR, kCfgW, kMmioR32, kMmioW32, kMmioR16, kMmioW16 } Kind;

typedef struct Access { Kind kind; uint32_t off; uint32_t val; } Access;

#define kMaxAccesses 256

typedef struct Mock {
	Access   log[kMaxAccesses];
	int      n;
	uint32_t cfg[256];
	uint32_t mmio[0x2000];
	int      delays;
	/* Refuse to latch the window this many more times, to exercise retries. */
	int      refuseWindow;
	/* Never latch it at all. */
	int      windowDead;
	/* Return a chosen value for ID High, for the byte-order check. */
	int      forceIdHigh;
	uint32_t idHigh;
} Mock;

static void rec(Mock *m, Kind k, uint32_t off, uint32_t val) {
	if (m->n < kMaxAccesses) {
		m->log[m->n].kind = k;
		m->log[m->n].off = off;
		m->log[m->n].val = val;
		m->n++;
	}
}

static uint32_t cfgRead32(void *ctx, uint8_t off) {
	Mock *m = (Mock *)ctx;
	uint32_t v = m->cfg[off];
	rec(m, kCfgR, off, v);
	return v;
}

static void cfgWrite32(void *ctx, uint8_t off, uint32_t val) {
	Mock *m = (Mock *)ctx;

	rec(m, kCfgW, off, val);
	if (off == kBcmPciCfgBar0Window) {
		if (m->windowDead) return;              /* write never sticks */
		if (m->refuseWindow > 0) { m->refuseWindow--; return; }
	}
	m->cfg[off] = val;
}

static uint32_t mmioRead32(void *ctx, uint32_t off) {
	Mock *m = (Mock *)ctx;
	/* Model the window: what appears at BAR0+off depends on which core is
	 * selected. Encode both so a wrong-window read is visible. */
	uint32_t v;
	if (m->forceIdHigh && (off & kBcmWindowMask) == kBcmRegIdHigh) {
		v = m->idHigh;
	} else {
		v = (m->cfg[kBcmPciCfgBar0Window] & ~kBcmWindowMask) |
		    (off & kBcmWindowMask);
	}
	rec(m, kMmioR32, off, v);
	return v;
}

static void mmioWrite32(void *ctx, uint32_t off, uint32_t val) {
	Mock *m = (Mock *)ctx;
	rec(m, kMmioW32, off, val);
	m->mmio[off & 0x1FFF] = val;
}

static uint16_t mmioRead16(void *ctx, uint32_t off) {
	Mock *m = (Mock *)ctx;
	uint16_t v = (uint16_t)m->mmio[off & 0x1FFF];
	rec(m, kMmioR16, off, v);
	return v;
}

static void mmioWrite16(void *ctx, uint32_t off, uint16_t val) {
	Mock *m = (Mock *)ctx;
	rec(m, kMmioW16, off, val);
	m->mmio[off & 0x1FFF] = val;
}

static void mockDelay(void *ctx, uint32_t us) {
	(void)us;
	((Mock *)ctx)->delays++;
}

static void mockInit(Mock *m, BcmPciBus *bus) {
	BcmPciOps ops;

	memset(m, 0, sizeof(*m));
	ops.ctx = m;
	ops.cfgRead32 = cfgRead32;
	ops.cfgWrite32 = cfgWrite32;
	ops.mmioRead32 = mmioRead32;
	ops.mmioWrite32 = mmioWrite32;
	ops.mmioRead16 = mmioRead16;
	ops.mmioWrite16 = mmioWrite16;
	ops.delayUs = mockDelay;
	BcmPciBusInit(bus, &ops);
}

static int countKind(const Mock *m, Kind k, uint32_t off) {
	int i, c = 0;
	for (i = 0; i < m->n; i++)
		if (m->log[i].kind == k && m->log[i].off == off) c++;
	return c;
}

int main(void) {
	Mock m;
	BcmPciBus pci;
	BcmBus bus;

	printf("PCI bus tests\n\n");

	/* --- selecting a window ------------------------------------------------ */
	mockInit(&m, &pci);
	ok("selecting a core window succeeds",
	   BcmPciSelectWindow(&pci, BcmCoreAddress(3)));
	eqU32("the backplane address of the core is written to config 0x80",
	      m.cfg[kBcmPciCfgBar0Window], 0x18003000);
	eqU32("and it was read back to check", (unsigned long)countKind(&m, kCfgR,
	      kBcmPciCfgBar0Window), 1);
	eqU32("one switch counted", pci.windowSwitches, 1);
	eqU32("no retries needed", pci.windowRetries, 0);

	/* The register takes the base of the 4KB block, not the exact address. */
	mockInit(&m, &pci);
	BcmPciSelectWindow(&pci, BcmCoreAddress(3) + 0x0FF8);
	eqU32("an address inside a core still selects that core's block",
	      m.cfg[kBcmPciCfgBar0Window], 0x18003000);

	/* --- caching ------------------------------------------------------------ */
	mockInit(&m, &pci);
	BcmPciSelectWindow(&pci, BcmCoreAddress(3));
	BcmPciSelectWindow(&pci, BcmCoreAddress(3));
	BcmPciSelectWindow(&pci, BcmCoreAddress(3));
	eqU32("re-selecting the same window costs nothing",
	      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window), 1);
	BcmPciSelectWindow(&pci, BcmCoreAddress(4));
	eqU32("but a different core does program it",
	      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window), 2);

	/* A cache that cannot be invalidated is a bug waiting for the first chip
	 * reset. */
	mockInit(&m, &pci);
	BcmPciSelectWindow(&pci, BcmCoreAddress(3));
	BcmPciInvalidateWindow(&pci);
	BcmPciSelectWindow(&pci, BcmCoreAddress(3));
	eqU32("after invalidation the window is programmed again",
	      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window), 2);

	/* --- retries -------------------------------------------------------------- */
	mockInit(&m, &pci);
	m.refuseWindow = 3;
	ok("a window that takes a few attempts still succeeds",
	   BcmPciSelectWindow(&pci, BcmCoreAddress(2)));
	eqU32("three retries counted", pci.windowRetries, 3);
	eqU32("and four writes were issued in total",
	      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window), 4);
	ok("the bus is not marked wedged", !pci.wedged);

	mockInit(&m, &pci);
	m.windowDead = 1;
	ok("a window that never latches fails", !BcmPciSelectWindow(&pci, BcmCoreAddress(2)));
	eqU32("after exactly the documented number of attempts",
	      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window),
	      kBcmWindowRetries);
	eqU32("one failure counted", pci.windowFailures, 1);
	ok("and the bus is marked wedged", pci.wedged);
	/* A failed selection must not leave a cached belief behind: the window is
	 * now at an unknown position and the next access has to re-select. */
	ok("the cached window is dropped after a failure", !pci.windowKnown);

	/* --- accesses go through the window --------------------------------------- */
	mockInit(&m, &pci);
	BcmPciBusBind(&pci, &bus);
	{
		/* The mock returns window|offset, so a correct read proves the window
		 * was in the right place when the access happened -- not merely that
		 * a write to 0x80 occurred at some point. */
		uint32_t v = bus.read32(bus.ctx, BcmCoreAddress(5), kBcmRegIdHigh);
		eqU32("a read reflects the core that was selected for it",
		      v, 0x18005000 | kBcmRegIdHigh);
	}
	{
		int i, wIdx = -1, rIdx = -1;
		for (i = 0; i < m.n; i++) {
			if (m.log[i].kind == kCfgW && m.log[i].off == kBcmPciCfgBar0Window
			    && wIdx < 0) wIdx = i;
			if (m.log[i].kind == kMmioR32 && rIdx < 0) rIdx = i;
		}
		ok("the window is programmed strictly before the access it governs",
		   wIdx >= 0 && rIdx > wIdx);
	}

	/* Switching cores mid-sequence must actually move the window. */
	mockInit(&m, &pci);
	BcmPciBusBind(&pci, &bus);
	eqU32("core 1 read", bus.read32(bus.ctx, BcmCoreAddress(1), 0x10),
	      0x18001010);
	eqU32("core 7 read moves the window", bus.read32(bus.ctx, BcmCoreAddress(7), 0x10),
	      0x18007010);
	eqU32("back to core 1 moves it again", bus.read32(bus.ctx, BcmCoreAddress(1), 0x10),
	      0x18001010);

	/* Register offsets are masked to the window, never allowed to run into the
	 * next block. */
	mockInit(&m, &pci);
	BcmPciBusBind(&pci, &bus);
	bus.write32(bus.ctx, BcmCoreAddress(0), 0x1234, 0xAA);
	{
		int i, found = -1;
		for (i = 0; i < m.n; i++) if (m.log[i].kind == kMmioW32) found = i;
		ok("an out-of-window offset is masked, not passed through", found >= 0);
		if (found >= 0)
			eqU32("to stay inside the 4KB window", m.log[found].off, 0x234);
	}

	/* --- failing safely --------------------------------------------------------- */
	mockInit(&m, &pci);
	m.windowDead = 1;
	BcmPciBusBind(&pci, &bus);
	{
		uint32_t v = bus.read32(bus.ctx, BcmCoreAddress(2), kBcmRegIdHigh);
		BcmCoreId id;

		/* Not zero. Zero is a plausible register value that callers would act
		 * on; the floating-bus pattern is one they already distrust. */
		eqU32("a read through a wedged window returns the absent-device pattern",
		      v, 0xFFFFFFFFUL);
		BcmDecodeCoreId(v, &id);
		eqU32("which decodes to a vendor core enumeration will skip",
		      id.vendor, 0xFFFF);
		ok("and is not Broadcom", id.vendor != kBcmVendorBroadcom);
	}
	eqU32("a 16-bit read fails the same way",
	      bus.read16(bus.ctx, BcmCoreAddress(2), 0x3E0), 0xFFFF);

	/* A write to the wrong core is worse than no write at all. */
	mockInit(&m, &pci);
	m.windowDead = 1;
	BcmPciBusBind(&pci, &bus);
	bus.write32(bus.ctx, BcmCoreAddress(2), 0x100, 0xDEAD);
	eqU32("a write through a wedged window is dropped, not misdirected",
	      (unsigned long)countKind(&m, kMmioW32, 0x100), 0);

	/* --- the bus works with the real sequences ----------------------------------- */
	/* Not a unit test of pcibus so much as proof the layers actually join:
	 * core enumeration, written against a mock bus weeks ago, running through
	 * the real window logic. */
	mockInit(&m, &pci);
	BcmPciBusBind(&pci, &bus);
	{
		Bcm80211Core core;
		/* Nothing in this mock answers as Broadcom, so enumeration must come
		 * back empty rather than latching onto window|offset noise. */
		ok("core enumeration over the real bus finds nothing in an empty chip",
		   !Bcm80211FindCore(&bus, 4, &core));
		ok("and it did not wedge the bus getting there", !pci.wedged);
	}

	/* --- SPROM ---------------------------------------------------------------- */
	mockInit(&m, &pci);
	{
		uint16_t words[8];
		uint32_t i, n;

		for (i = 0; i < 8; i++) m.mmio[(kBcmSpromWindowLow + i * 2) & 0x1FFF]
		                            = (uint16_t)(0x1000 + i);
		n = BcmPciReadSprom(&pci, kBcmSpromWindowLow, words, 8);
		eqU32("all requested words are read", n, 8);
		eqU32("first word", words[0], 0x1000);
		eqU32("words are 16-bit and consecutive", words[1], 0x1001);
		eqU32("last word", words[7], 0x1007);
		/* The SPROM is not behind the core window, which is what lets it be
		 * read before any core has been identified. */
		eqU32("reading the SPROM does not touch the window register",
		      (unsigned long)countKind(&m, kCfgW, kBcmPciCfgBar0Window), 0);
	}

	/* The decoder and the reader have never met before now. */
	mockInit(&m, &pci);
	{
		uint16_t words[kSpromMaxWords];
		SpromInfo info;
		uint32_t i;

		for (i = 0; i < kSpromSizeR123 / 2; i++)
			m.mmio[(kBcmSpromWindowLow + i * 2) & 0x1FFF] = 0xFFFF;
		BcmPciReadSprom(&pci, kBcmSpromWindowLow, words, kSpromSizeR123 / 2);
		ok("an unprogrammed SPROM read through the bus decodes",
		   SpromDecode(words, kSpromSizeR123 / 2, &info));
		ok("and is recognised as blank rather than decoded as garbage",
		   info.blank);
	}

	/* --- byte order self-check ---------------------------------------------------- */
	/* The chip identifies its own byte order: Broadcom's backplane vendor ID is
	 * 0x4243, "BC" in ASCII, and ASCII read backwards is unmistakable. This is
	 * what turns the MMIO byte-order decision from a guess into something the
	 * driver settles at boot -- unlike the descriptor byte order in dma.c,
	 * where no such marker exists. */
	{
		uint32_t correct = 0x42430000UL | (kBcmCore80211 << 4) | 5;
		uint32_t swapped = ((correct & 0x000000FFUL) << 24) |
		                   ((correct & 0x0000FF00UL) << 8)  |
		                   ((correct & 0x00FF0000UL) >> 8)  |
		                   ((correct & 0xFF000000UL) >> 24);

		mockInit(&m, &pci);
		m.forceIdHigh = 1;
		m.idHigh = correct;
		eqU32("a vendor field reading 0x4243 means the accessors are correct",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)), kBcmByteOrderOk);

		mockInit(&m, &pci);
		m.forceIdHigh = 1;
		m.idHigh = swapped;
		eqU32("the same value byte-reversed is detected as swapped",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)),
		      kBcmByteOrderSwapped);

		/* An absent device reads all-ones, whose vendor field is 0xFFFF in
		 * either direction. Calling that a byte-order fault would send someone
		 * flipping accessors to fix a card that is not plugged in. */
		mockInit(&m, &pci);
		m.forceIdHigh = 1;
		m.idHigh = 0xFFFFFFFFUL;
		eqU32("an absent device is unknown, not a byte-order fault",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)),
		      kBcmByteOrderUnknown);

		mockInit(&m, &pci);
		m.forceIdHigh = 1;
		m.idHigh = 0;
		eqU32("an all-zero read is unknown too",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)),
		      kBcmByteOrderUnknown);

		mockInit(&m, &pci);
		m.forceIdHigh = 1;
		m.idHigh = 0x12345678UL;
		eqU32("a value that is Broadcom in neither order is unknown",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)),
		      kBcmByteOrderUnknown);

		/* A wedged window must not be reported as a byte-order verdict. */
		mockInit(&m, &pci);
		m.windowDead = 1;
		eqU32("a wedged window yields unknown rather than a verdict",
		      BcmPciCheckByteOrder(&pci, BcmCoreAddress(0)),
		      kBcmByteOrderUnknown);

		ok("the swapped verdict names the fix",
		   strstr(BcmByteOrderName(kBcmByteOrderSwapped), "flip") != NULL);
	}

	/* --- defensive -------------------------------------------------------------- */
	BcmPciBusInit(&pci, NULL);
	ok("a bus with no ops does not crash", !BcmPciSelectWindow(&pci, 0));
	BcmPciBusBind(&pci, &bus);
	eqU32("and reads from it return the absent pattern",
	      bus.read32(bus.ctx, 0, 0), 0xFFFFFFFFUL);
	bus.write32(bus.ctx, 0, 0, 0);
	bus.delayUs(bus.ctx, 1);
	ok("writes and delays through it are no-ops", 1);
	BcmPciBusInit(NULL, NULL);
	BcmPciInvalidateWindow(NULL);
	BcmPciBusBind(&pci, NULL);
	eqU32("NULL arguments are refused", BcmPciReadSprom(NULL, 0, NULL, 4), 0);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
