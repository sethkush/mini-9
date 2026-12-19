/* Host tests for backplane core enumeration and reset.
 *
 * The reset sequence is an ordered series of writes, dummy reads and delays.
 * Order is the whole point of it, and order is exactly what cannot be checked
 * by reading the code back to yourself. So the bus is a mock that records every
 * access, and the tests assert on the transcript.
 *
 * As with the SPROM tests: this establishes that we perform the sequence the
 * specification describes, not that the specification is right or that a
 * BCM4318 will accept it. The chip gets a vote and has not cast it.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/backplane.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) { printf("ok   %s\n", what); }
	else      { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) { printf("ok   %s (%lx)\n", what, got); }
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

/* ------------------------------------------------------------- the mock --- */

typedef enum { kRead, kWrite, kDelay } AccessKind;

typedef struct Access {
	AccessKind kind;
	uint32_t reg;
	uint32_t val;
} Access;

#define kMaxAccesses 128

typedef struct Mock {
	Access  log[kMaxAccesses];
	int     n;
	uint32_t regs[0x1000];  /* indexed by register offset */
	/* Write counts kept separately from the log, which is bounded: the
	 * never-goes-idle test spins a thousand times and would otherwise push the
	 * writes it is checking for off the end. That mattered -- it produced a
	 * failure that looked like a driver bug and was a mock bug. */
	int     writeCount[0x1000];
	int     busyReadsLeft;  /* make TmStateHigh report busy this many times */
} Mock;

static void record(Mock *m, AccessKind k, uint32_t reg, uint32_t val) {
	if (m->n < kMaxAccesses) {
		m->log[m->n].kind = k;
		m->log[m->n].reg = reg;
		m->log[m->n].val = val;
		m->n++;
	}
}

static uint32_t mockRead(void *ctx, uint32_t coreAddr, uint32_t reg) {
	Mock *m = (Mock *)ctx;
	uint32_t v;

	(void)coreAddr;
	v = m->regs[reg & 0xFFF];
	if (reg == kBcmRegTmStateHigh && m->busyReadsLeft > 0) {
		m->busyReadsLeft--;
		v |= kBcmTmshBusy;
	}
	record(m, kRead, reg, v);
	return v;
}

static void mockWrite(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t val) {
	Mock *m = (Mock *)ctx;
	(void)coreAddr;
	m->regs[reg & 0xFFF] = val;
	m->writeCount[reg & 0xFFF]++;
	record(m, kWrite, reg, val);
}

static void mockDelay(void *ctx, uint32_t us) {
	record((Mock *)ctx, kDelay, 0, us);
}

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	/* Zero the bus too, not just the mock: BcmBus grew 16-bit accessors for
	 * the 802.11 core, and backplane.c never calls them. Leaving them as stack
	 * garbage would be a fault waiting for the first line of code that did. */
	memset(bus, 0, sizeof(*bus));
	bus->ctx = m;
	bus->read32 = mockRead;
	bus->write32 = mockWrite;
	bus->delayUs = mockDelay;
}

/* Index of the nth write to a given register, or -1. */
static int nthWrite(const Mock *m, uint32_t reg, int n) {
	int i, seen = 0;
	for (i = 0; i < m->n; i++) {
		if (m->log[i].kind == kWrite && m->log[i].reg == reg) {
			if (seen == n) return i;
			seen++;
		}
	}
	return -1;
}

static int countWrites(const Mock *m, uint32_t reg) {
	return m->writeCount[reg & 0xFFF];
}

int main(void) {
	Mock m;
	BcmBus bus;
	BcmCoreId id;

	printf("Backplane tests\n\n");

	/* --- core addressing ---------------------------------------------- */
	eqU32("core 0 sits at the backplane base", BcmCoreAddress(0), 0x18000000);
	eqU32("cores are 4KB apart", BcmCoreAddress(1), 0x18001000);
	eqU32("core 5", BcmCoreAddress(5), 0x18005000);

	/* --- ID High decoding ---------------------------------------------- */
	/* Broadcom vendor, 802.11 core, revision 5 in the low nibble. */
	BcmDecodeCoreId(0x42430000UL | (kBcmCore80211 << 4) | 0x5, &id);
	eqU32("vendor decodes as Broadcom", id.vendor, kBcmVendorBroadcom);
	eqU32("core type decodes as 802.11", id.coreType, kBcmCore80211);
	eqU32("revision decodes", id.revision, 5);

	/* The core-type mask has a hole at bits 12-14, which the revision extension
	 * occupies. If the mask were 0xFFF0 the extension would corrupt the core
	 * type -- so set the extension and check the type is unchanged. */
	BcmDecodeCoreId(0x42430000UL | 0x7000 | (kBcmCore80211 << 4) | 0x5, &id);
	eqU32("revision extension does not leak into the core type",
	      id.coreType, kBcmCore80211);
	eqU32("split revision recombines as (ext >> 8) | low", id.revision,
	      (0x7000 >> 8) | 0x5);

	BcmDecodeCoreId(0x42430000UL | (kBcmCoreChipCommon << 4), &id);
	eqU32("ChipCommon", id.coreType, kBcmCoreChipCommon);
	ok("names are readable", strcmp(BcmCoreTypeName(kBcmCore80211), "802.11") == 0);
	ok("unknown cores are named, not hidden",
	   strcmp(BcmCoreTypeName(0x123), "unknown") == 0);

	/* --- enabled/disabled ---------------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslClock;
	ok("clocked and out of reset is enabled", BcmCoreIsEnabled(&bus, 0));
	m.regs[kBcmRegTmStateLow] = kBcmTmslClock | kBcmTmslReset;
	ok("held in reset is not enabled", !BcmCoreIsEnabled(&bus, 0));
	m.regs[kBcmRegTmStateLow] = 0;
	ok("unclocked is not enabled", !BcmCoreIsEnabled(&bus, 0));

	/* --- reject bit follows the backplane revision ---------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegIdLow] = 0;                        /* sb rev <= 2.2 */
	BcmCoreDisable(&bus, 0, 0);
	{
		int i = nthWrite(&m, kBcmRegTmStateLow, 0);
		ok("first disable write happened", i >= 0);
		if (i >= 0)
			eqU32("rev <= 2.2 uses reject bit 0x02", m.log[i].val, kBcmTmslReject22);
	}

	mockInit(&m, &bus);
	m.regs[kBcmRegIdLow] = (uint32_t)kBcmSbRev23 << kBcmIdLowSbRevShift;
	BcmCoreDisable(&bus, 0, 0);
	{
		int i = nthWrite(&m, kBcmRegTmStateLow, 0);
		if (i >= 0)
			eqU32("rev 2.3+ uses reject bit 0x04", m.log[i].val, kBcmTmslReject23);
	}

	/* --- disabling an already-reset core is a no-op ---------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	BcmCoreDisable(&bus, 0, 0);
	eqU32("a core already in reset is left alone",
	      (unsigned long)countWrites(&m, kBcmRegTmStateLow), 0);

	/* --- the busy wait is bounded ---------------------------------------- */
	mockInit(&m, &bus);
	m.busyReadsLeft = 1000000;   /* never goes idle */
	BcmCoreDisable(&bus, 0, 0);
	ok("a core that never goes idle does not hang the machine", 1);
	ok("and the sequence still completes", countWrites(&m, kBcmRegTmStateLow) >= 2);

	/* --- the full reset sequence ------------------------------------------ */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;   /* start from disabled */
	BcmCoreReset(&bus, 0, 0);
	{
		int a = nthWrite(&m, kBcmRegTmStateLow, 0);
		int b = nthWrite(&m, kBcmRegTmStateLow, 1);
		int c = nthWrite(&m, kBcmRegTmStateLow, 2);

		eqU32("reset writes TmStateLow three times",
		      (unsigned long)countWrites(&m, kBcmRegTmStateLow), 3);

		if (a >= 0) eqU32("step 2: force-gated-clocks + clock + reset",
		                  m.log[a].val,
		                  kBcmTmslForceGClk | kBcmTmslClock | kBcmTmslReset);
		if (b >= 0) eqU32("step 5: reset released, clocks still forced",
		                  m.log[b].val, kBcmTmslForceGClk | kBcmTmslClock);
		if (c >= 0) eqU32("step 6: clock only", m.log[c].val, kBcmTmslClock);

		ok("the steps are in order", a >= 0 && b > a && c > b);

		/* The dummy read after each write is in the specification: it flushes
		 * the posted write so the delay follows the write reaching the chip. */
		if (a >= 0)
			ok("step 2's write is followed by a read of the same register",
			   a + 1 < m.n && m.log[a+1].kind == kRead &&
			   m.log[a+1].reg == kBcmRegTmStateLow);
		if (a >= 0)
			ok("and then a delay",
			   a + 2 < m.n && m.log[a+2].kind == kDelay);
	}

	/* --- latched errors are cleared --------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	m.regs[kBcmRegTmStateHigh] = kBcmTmshSError;
	m.regs[kBcmRegImState] = kBcmImsInbandError | kBcmImsTimeout | 0x5;
	BcmCoreReset(&bus, 0, 0);
	{
		int i = nthWrite(&m, kBcmRegTmStateHigh, 0);
		int j = nthWrite(&m, kBcmRegImState, 0);
		ok("a latched S Error is cleared", i >= 0);
		if (i >= 0) eqU32("by writing zero", m.log[i].val, 0);
		ok("latched in-band error / timeout are cleared", j >= 0);
		if (j >= 0)
			eqU32("leaving the other bits alone", m.log[j].val, 0x5);
	}

	/* --- clean core: nothing spurious ------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	BcmCoreReset(&bus, 0, 0);
	eqU32("no S Error write when none was latched",
	      (unsigned long)countWrites(&m, kBcmRegTmStateHigh), 0);
	eqU32("no IM State write when nothing was latched",
	      (unsigned long)countWrites(&m, kBcmRegImState), 0);

	/* --- core-specific flags survive the sequence -------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	BcmCoreReset(&bus, 0, 0x000C0000UL);
	{
		int c = nthWrite(&m, kBcmRegTmStateLow, 2);
		if (c >= 0)
			eqU32("core flags are still set in the final write",
			      m.log[c].val, kBcmTmslClock | 0x000C0000UL);
	}

	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	BcmCoreReset(&bus, 0, 0xFFFFFFFFUL);
	{
		int c = nthWrite(&m, kBcmRegTmStateLow, 2);
		if (c >= 0)
			eqU32("caller flags cannot scribble outside the core-flags field",
			      m.log[c].val, kBcmTmslClock | kBcmTmslCoreFlags);
	}

	/* --- defensive ---------------------------------------------------------- */
	BcmCoreReset(NULL, 0, 0);
	BcmDecodeCoreId(0, NULL);
	BcmReadCoreId(NULL, 0, &id);
	ok("NULL bus and NULL outputs do not crash", 1);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
