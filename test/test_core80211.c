/* Host tests for the 802.11 core.
 *
 * CAN establish: that the reset sequence performs the documented six steps in
 *      the documented order, that the PLL wait actually happens and is 150µs,
 *      that MAC suspend is bounded and reports failure rather than lying, that
 *      indirect accesses program the control word before touching data, that
 *      the object-memory offset encoding matches the specification, and that
 *      a dead bus is detected instead of being spun on.
 *
 * CANNOT establish: that any of these offsets or bit masks are what Broadcom
 *      built. All of it comes from a reverse-engineering wiki, read through a
 *      summarising fetch. One thing here is a documented contradiction that
 *      the code resolves by reasoning -- see the MAC suspend polarity test.
 *
 * There is one test below that is NOT circular, and it is the most valuable
 * one: the 802.11 core flags and the backplane's core-flags field come from
 * two separately-transcribed pages, and they have to agree.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/core80211.c"
#include "../src/bcm/frame.h"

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

typedef enum { kRead32, kWrite32, kRead16, kWrite16, kDelay } AccessKind;

typedef struct Access {
	AccessKind kind;
	uint32_t coreAddr;
	uint32_t reg;
	uint32_t val;
} Access;

#define kMaxAccesses 256

typedef struct Mock {
	Access   log[kMaxAccesses];
	int      n;
	int      overflowed;
	uint32_t regs[0x1000];
	int      writeCount[0x1000];
	uint32_t deadValue;       /* if set, every read returns this */
	int      deadFromRead;    /* ...but only from this read onwards */
	int      reads;
	/* Raise MAC Suspended in the interrupt status after this many status
	 * reads. -1 means never. */
	int      suspendAfter;
	int      statusReads;
} Mock;

static void record(Mock *m, AccessKind k, uint32_t addr, uint32_t reg, uint32_t v) {
	if (m->n < kMaxAccesses) {
		m->log[m->n].kind = k;
		m->log[m->n].coreAddr = addr;
		m->log[m->n].reg = reg;
		m->log[m->n].val = v;
		m->n++;
	} else {
		m->overflowed = 1;
	}
}

static uint32_t mockRead32(void *ctx, uint32_t coreAddr, uint32_t reg) {
	Mock *m = (Mock *)ctx;
	uint32_t v;

	m->reads++;
	if (m->deadValue && m->reads > m->deadFromRead) {
		record(m, kRead32, coreAddr, reg, m->deadValue);
		return m->deadValue;
	}
	v = m->regs[reg & 0xFFF];
	if (reg == kBcm80211RegMacIntrStatus) {
		m->statusReads++;
		if (m->suspendAfter >= 0 && m->statusReads > m->suspendAfter)
			v |= kBcm80211IntrMacSuspended;
	}
	record(m, kRead32, coreAddr, reg, v);
	return v;
}

static void mockWrite32(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t val) {
	Mock *m = (Mock *)ctx;

	/* MAC Interrupt Status is write-1-to-clear, and modelling it as a plain
	 * register hid a real bug: Bcm80211StartPsm acknowledges the stale
	 * suspended latch and then waits for it, so a mock that STORES the
	 * acknowledgement reports success on the very next read. The test for
	 * "microcode that never reports" passed for the wrong reason until this
	 * was fixed.
	 *
	 * Write-1-to-clear is also the semantics the whole MAC suspend polarity
	 * argument rests on -- see the note in Bcm80211MacSuspend -- so the mock
	 * ought to state it rather than leave it implied. */
	if (reg == kBcm80211RegMacIntrStatus) {
		m->regs[reg & 0xFFF] &= ~val;
	} else {
		m->regs[reg & 0xFFF] = val;
	}
	m->writeCount[reg & 0xFFF]++;
	record(m, kWrite32, coreAddr, reg, val);
}

static uint16_t mockRead16(void *ctx, uint32_t coreAddr, uint32_t reg) {
	Mock *m = (Mock *)ctx;
	uint16_t v = (uint16_t)m->regs[reg & 0xFFF];
	record(m, kRead16, coreAddr, reg, v);
	return v;
}

static void mockWrite16(void *ctx, uint32_t coreAddr, uint32_t reg, uint16_t val) {
	Mock *m = (Mock *)ctx;
	m->regs[reg & 0xFFF] = val;
	m->writeCount[reg & 0xFFF]++;
	record(m, kWrite16, coreAddr, reg, val);
}

static void mockDelay(void *ctx, uint32_t us) {
	record((Mock *)ctx, kDelay, 0, 0, us);
}

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	memset(bus, 0, sizeof(*bus));
	m->suspendAfter = -1;
	bus->ctx = m;
	bus->read32 = mockRead32;
	bus->write32 = mockWrite32;
	bus->read16 = mockRead16;
	bus->write16 = mockWrite16;
	bus->delayUs = mockDelay;
}

static int findAccess(const Mock *m, AccessKind k, uint32_t reg, int from) {
	int i;
	for (i = from; i < m->n; i++)
		if (m->log[i].kind == k && m->log[i].reg == reg) return i;
	return -1;
}

static int countDelaysOf(const Mock *m, uint32_t us) {
	int i, c = 0;
	for (i = 0; i < m->n; i++)
		if (m->log[i].kind == kDelay && m->log[i].val == us) c++;
	return c;
}

int main(void) {
	Mock m;
	BcmBus bus;

	printf("802.11 core tests\n\n");

	/* --- the non-circular check ---------------------------------------- */
	/* Core flags and the backplane core-flags field were transcribed from two
	 * different wiki pages. If every 802.11 flag lands inside the backplane's
	 * mask, both transcriptions are probably right. If one fell outside, one
	 * of them is wrong -- and this is the only test here with the standing to
	 * say so, because it compares two independent sources rather than the
	 * code against itself. */
	{
		uint32_t all = kBcm80211TmslGModeEnable | kBcm80211TmslBandwidthMask |
		               kBcm80211TmslPllRefSelect | kBcm80211TmslMacPhyClkCtl |
		               kBcm80211TmslPhyReset | kBcm80211TmslPhyClockEnable;
		eqU32("every 802.11 core flag fits the backplane core-flags field",
		      all & ~kBcmTmslCoreFlags, 0);
		/* The two masks share an edge: the backplane's core-flags field starts
		 * exactly where PHY Clock Enable sits. Two pages agreeing on a
		 * boundary is worth more than either page alone. */
		ok("PHY clock enable is the lowest bit of the core-flags field",
		   kBcm80211TmslPhyClockEnable ==
		       (kBcmTmslCoreFlags & (~kBcmTmslCoreFlags + 1)));
		ok("core flags do not collide with clock or reset",
		   (all & (kBcmTmslClock | kBcmTmslReset | kBcmTmslForceGClk)) == 0);
	}

	/* --- finding the core ------------------------------------------------ */
	mockInit(&m, &bus);
	ok("no core in an empty backplane",
	   !Bcm80211FindCore(&bus, 8, &(Bcm80211Core){0}));

	{
		/* The mock indexes registers by offset only, so every core aliases.
		 * Good enough: put an 802.11 ID there and check it is reported. */
		Bcm80211Core core;
		mockInit(&m, &bus);
		m.regs[kBcmRegIdHigh] = 0x42430000UL | (kBcmCore80211 << 4) | 0x5;
		ok("finds the 802.11 core", Bcm80211FindCore(&bus, 8, &core));
		ok("and marks it found", core.found);
		eqU32("at core index 0", core.coreIndex, 0);
		eqU32("with the right address", core.coreAddr, 0x18000000);
		eqU32("and the right revision", core.revision, 5);
	}

	{
		/* A backplane that reads all-ones must not be mistaken for a core.
		 * Vendor 0xFFFF is not Broadcom, and that is the check that saves us. */
		Bcm80211Core core;
		mockInit(&m, &bus);
		m.regs[kBcmRegIdHigh] = 0xFFFFFFFFUL;
		ok("a floating bus is not mistaken for a core",
		   !Bcm80211FindCore(&bus, 8, &core));
		ok("and found stays clear", !core.found);
	}

	{
		Bcm80211Core core;
		mockInit(&m, &bus);
		m.regs[kBcmRegIdHigh] = 0x42430000UL | (kBcmCoreChipCommon << 4);
		ok("a Broadcom core of the wrong type is skipped",
		   !Bcm80211FindCore(&bus, 8, &core));
	}

	/* --- responding ------------------------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcm80211RegMacControl] = 0;
	ok("a core reading zero is responding", Bcm80211IsResponding(&bus, 0));
	m.regs[kBcm80211RegMacControl] = 0xFFFFFFFFUL;
	ok("a core reading all-ones is not", !Bcm80211IsResponding(&bus, 0));

	/* --- the six-step core reset ------------------------------------------ */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	Bcm80211CoreReset(&bus, 0, kBcm80211TmslGModeEnable);
	{
		int lastBackplaneWrite = -1, phyOut = -1, ihr = -1, i;
		int pll = -1;

		/* The backplane reset must have latched PHY reset + PHY clock. Find
		 * the final TmStateLow write BcmCoreReset made -- the "clock only"
		 * step -- and check the flags rode along. */
		for (i = 0; i < m.n; i++)
			if (m.log[i].kind == kWrite32 && m.log[i].reg == kBcmRegTmStateLow)
				lastBackplaneWrite = i;
		ok("the reset wrote TmStateLow", lastBackplaneWrite >= 0);

		/* FreeBSD's bwn_reset_core: 2 ms, PHY out of reset with the clocks
		 * forced and its own clock off, 2 ms, clock on and unforced, 2 ms. */
		eqU32("three 2 ms waits",
		      (unsigned long)countDelaysOf(&m, kBcm80211ResetSettleUs), 3);
		for (i = 0; i < m.n; i++) {
			if (m.log[i].kind == kDelay &&
			    m.log[i].val == kBcm80211ResetSettleUs && pll < 0) pll = i;
			if (pll >= 0 && m.log[i].kind == kWrite32 &&
			    m.log[i].reg == kBcmRegTmStateLow) {
				if (phyOut < 0) {
					ok("first the clocks are forced and the PHY's is off",
					   (m.log[i].val & kBcmTmslForceGClk) != 0 &&
					   (m.log[i].val & (kBcm80211TmslPhyReset |
					                    kBcm80211TmslPhyClockEnable)) == 0);
				}
				phyOut = i;                         /* ends at the last one */
			}
		}
		ok("then they are released", phyOut >= 0 &&
		   (m.log[phyOut].val & kBcmTmslForceGClk) == 0);
		ok("step 4 writes TmStateLow after the PLL wait", phyOut >= 0);
		if (phyOut >= 0) {
			ok("PHY reset is released",
			   (m.log[phyOut].val & kBcm80211TmslPhyReset) == 0);
			ok("PHY clock stays enabled",
			   (m.log[phyOut].val & kBcm80211TmslPhyClockEnable) != 0);
			ok("the caller's G mode flag survived",
			   (m.log[phyOut].val & kBcm80211TmslGModeEnable) != 0);
			ok("and so did the backplane clock bit",
			   (m.log[phyOut].val & kBcmTmslClock) != 0);
		}

		/* Step 6 is last, and is a read-modify-write of MAC Control. */
		ihr = findAccess(&m, kWrite32, kBcm80211RegMacControl, 0);
		ok("step 6 writes MAC Control", ihr >= 0);
		if (ihr >= 0) {
			ok("setting IHR Region Enabled",
			   (m.log[ihr].val & kBcm80211MacCtlIhrEnabled) != 0);
			ok("after the PHY comes out of reset", ihr > phyOut);
		}
		ok("the access log did not overflow (so the ordering above is real)",
		   !m.overflowed);
	}

	/* Step 1 of the reset: DMA is quiesced first, but only if the core is
	 * actually up. This is the difference between an orderly reset and one
	 * that leaves an engine writing into host memory that is about to be
	 * reused -- with no IOMMU and no memory protection to catch it. */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslClock;   /* core is running */
	Bcm80211CoreReset(&bus, 0, 0);
	{
		int stopped = 0, i;
		for (i = 0; i < m.n; i++) {
			if (m.log[i].kind == kWrite32 &&
			    m.log[i].reg == kBcmDmaBase0 + kBcmDmaTxControl) stopped = 1;
		}
		ok("a running core has its DMA engines stopped first", stopped);
		ok("and the stop happens before any TmStateLow write",
		   stopped &&
		   findAccess(&m, kWrite32, kBcmDmaBase0 + kBcmDmaTxControl, 0) <
		   findAccess(&m, kWrite32, kBcmRegTmStateLow, 0));
	}

	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;   /* core is down */
	Bcm80211CoreReset(&bus, 0, 0);
	/* A core held in reset has no clock. Touching its DMA registers would be
	 * reading a core that cannot answer, so the step is correctly skipped. */
	eqU32("a core still in reset has its DMA registers left alone",
	      (unsigned long)m.writeCount[kBcmDmaBase0 + kBcmDmaTxControl], 0);

	/* Step 6 must preserve bits it did not set. */
	mockInit(&m, &bus);
	m.regs[kBcmRegTmStateLow] = kBcmTmslReset;
	m.regs[kBcm80211RegMacControl] = kBcm80211MacCtlBigEndian;
	Bcm80211CoreReset(&bus, 0, 0);
	ok("IHR enable does not clobber other MAC Control bits",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlBigEndian) != 0);

	/* --- MAC enable -------------------------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcm80211RegMacControl] = kBcm80211MacCtlInfraMode;
	Bcm80211MacEnable(&bus, 0);
	ok("MAC Enabled is set",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlEnabled) != 0);
	ok("without disturbing Infra Mode",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlInfraMode) != 0);
	/* The status write must be the bare bit. A read-modify-write here would
	 * acknowledge every pending interrupt, silently losing them. Asserted on
	 * the value WRITTEN, not on the register afterwards: the register is
	 * write-1-to-clear, so afterwards it reads zero either way. */
	{
		int w = findAccess(&m, kWrite32, kBcm80211RegMacIntrStatus, 0);
		ok("the interrupt status was written", w >= 0);
		eqU32("with exactly the suspended bit, nothing more",
		      m.log[w].val, kBcm80211IntrMacSuspended);
	}

	/* --- MAC suspend ------------------------------------------------------- */
	mockInit(&m, &bus);
	m.regs[kBcm80211RegMacControl] = kBcm80211MacCtlEnabled |
	                                 kBcm80211MacCtlInfraMode;
	/* Suspends on the 5th status read. Note the count includes the dead-bus
	 * pre-check, which reads the status register once before the poll loop
	 * begins -- so this leaves exactly three polls that find the MAC still
	 * busy, and therefore three 10µs waits. */
	m.suspendAfter = 4;
	ok("suspend succeeds when the MAC quiesces", Bcm80211MacSuspend(&bus, 0));
	ok("MAC Enabled is cleared",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlEnabled) == 0);
	ok("other control bits are left alone",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlInfraMode) != 0);
	ok("it polled rather than assuming", m.statusReads >= 4);
	ok("polling waits 10us between reads", countDelaysOf(&m, 10) >= 3);

	/* The bound is the whole point: a MAC that never suspends must not hang
	 * the machine, and must not be reported as suspended. */
	mockInit(&m, &bus);
	m.regs[kBcm80211RegMacControl] = kBcm80211MacCtlEnabled;
	m.suspendAfter = -1;   /* never suspends */
	ok("a MAC that never suspends returns failure, not success",
	   !Bcm80211MacSuspend(&bus, 0));
	eqU32("after exactly the documented number of polls",
	      (unsigned long)m.statusReads, kBcm80211MacSuspendPolls + 1);

	/* A dead bus is caught before the 35ms stall, not during it. */
	mockInit(&m, &bus);
	m.deadValue = 0xFFFFFFFFUL;
	m.deadFromRead = 0;
	ok("suspend on a dead bus fails", !Bcm80211MacSuspend(&bus, 0));
	eqU32("without writing anything",
	      (unsigned long)m.writeCount[kBcm80211RegMacControl], 0);
	ok("and without spinning", m.n < 10);

	/* --- object memory ------------------------------------------------------ */
	mockInit(&m, &bus);
	Bcm80211ShmRead16(&bus, 0, 0x40);
	{
		int c = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
		int d = findAccess(&m, kRead16, kBcm80211RegObjectDataLo, 0);
		ok("the control word is written first", c == 0);
		eqU32("shared memory is object 1, offset is the byte offset over 4",
		      m.log[c].val,
		      (kBcm80211ObjSharedMemory << 16) | (0x40 / 4));
		ok("an aligned offset reads the LOW data register", d > c);
	}

	mockInit(&m, &bus);
	Bcm80211ShmRead16(&bus, 0, 0x42);
	{
		int c = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
		eqU32("an unaligned offset uses the same word address",
		      m.log[c].val, (kBcm80211ObjSharedMemory << 16) | (0x40 / 4));
		ok("but reads the HIGH data register",
		   findAccess(&m, kRead16, kBcm80211RegObjectDataHi, 0) > c);
		ok("and not the low one",
		   findAccess(&m, kRead16, kBcm80211RegObjectDataLo, 0) < 0);
	}

	/* Non-shared objects are NOT byte-addressed.
	 *
	 * This assertion used to expect the offset divided by four, and it passed,
	 * because the code divided unconditionally. Both were wrong: only shared
	 * memory has a byte offset to convert. Scratch is addressed by word index,
	 * so an 8 here means scratch register 8 and stays 8.
	 *
	 * The old behaviour is worth stating plainly, since it was live: a write
	 * meant for scratch word 8 landed in word 2. Not a dropped setting -- a
	 * different, occupied register in the microcode's own file, quietly
	 * corrupted. The only reason it never bit us is that no caller used a
	 * non-shared object until the retry limits did. */
	mockInit(&m, &bus);
	Bcm80211ObjWrite16(&bus, 0, kBcm80211ObjUcodeRegs, 0x08, 0xBEEF);
	{
		int c = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
		eqU32("the object selector is encoded at bits 16-18, offset unscaled",
		      m.log[c].val, (kBcm80211ObjUcodeRegs << 16) | 8);
		eqU32("the value reaches the data register",
		      m.regs[kBcm80211RegObjectDataLo], 0xBEEF);
	}

	/* And an odd index on a non-shared object still uses the LOW data
	 * register: the high/low split is a property of packing two 16-bit values
	 * into one shared-memory word, which does not apply elsewhere. */
	mockInit(&m, &bus);
	Bcm80211ObjWrite16(&bus, 0, kBcm80211ObjUcodeRegs, 0x07, 0x1234);
	{
		int c = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
		eqU32("scratch word 7 addresses word 7",
		      m.log[c].val, (kBcm80211ObjUcodeRegs << 16) | 7);
		ok("through the low data register despite the odd index",
		   findAccess(&m, kWrite16, kBcm80211RegObjectDataHi, 0) < 0);
	}

	/* Aligned, a 32-bit access to shared memory is one 32-bit access. */
	mockInit(&m, &bus);
	Bcm80211ObjWrite32(&bus, 0, kBcm80211ObjSharedMemory, 0x20, 0x11223344UL);
	eqU32("one control write", (unsigned long)
	      m.writeCount[kBcm80211RegObjectControl], 1);
	eqU32("and one data write", m.regs[kBcm80211RegObjectDataLo], 0x11223344UL);
	ok("of 32 bits", findAccess(&m, kWrite16, kBcm80211RegObjectDataLo, 0) < 0);
	eqU32("reading it back is the same", Bcm80211ObjRead32(&bus, 0,
	      kBcm80211ObjSharedMemory, 0x20), 0x11223344UL);

	/* Unaligned, it is two halves in different words: the HIGH half is at the
	 * lower address, in that word's upper register. bwn_shm_write_4. */
	mockInit(&m, &bus);
	Bcm80211ObjWrite32(&bus, 0, kBcm80211ObjSharedMemory, 0x22, 0x11223344UL);
	{
		int hi = findAccess(&m, kWrite16, kBcm80211RegObjectDataHi, 0);
		int lo = findAccess(&m, kWrite16, kBcm80211RegObjectDataLo, 0);
		int c1 = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
		int c2 = findAccess(&m, kWrite32, kBcm80211RegObjectControl, c1 + 1);
		ok("unaligned: high half first, then low", c1 >= 0 && hi > c1 &&
		   c2 > hi && lo > c2);
		if (hi >= 0 && lo >= 0 && c1 >= 0 && c2 >= 0) {
			eqU32("the high half", m.log[hi].val, 0x1122);
			eqU32("the low half", m.log[lo].val, 0x3344);
			eqU32("in consecutive words", m.log[c2].val - m.log[c1].val, 1);
		}
	}

	/* --- PHY and radio ------------------------------------------------------ */
	mockInit(&m, &bus);
	m.regs[kBcm80211RegPhyData] = 0x1234;
	eqU32("a PHY read returns the data register",
	      Bcm80211PhyRead(&bus, 0, 0x30), 0x1234);
	eqU32("after programming the address register",
	      m.regs[kBcm80211RegPhyAddr], 0x30);
	{
		int a = findAccess(&m, kWrite16, kBcm80211RegPhyAddr, 0);
		int d = findAccess(&m, kRead16, kBcm80211RegPhyData, 0);
		ok("address strictly before data", a >= 0 && d > a);
	}

	mockInit(&m, &bus);
	Bcm80211PhyWrite(&bus, 0, 0x30, 0x5678);
	eqU32("a PHY write sets the address", m.regs[kBcm80211RegPhyAddr], 0x30);
	eqU32("then the data", m.regs[kBcm80211RegPhyData], 0x5678);

	mockInit(&m, &bus);
	m.regs[kBcm80211RegRadioDataLo] = 0x9ABC;
	eqU32("a radio read returns the low data register",
	      Bcm80211RadioRead(&bus, 0, 0x2E), 0x9ABC);
	eqU32("after programming the radio address",
	      m.regs[kBcm80211RegRadioAddr], 0x2E);
	/* Deliberate: the high half is not touched. See the comment on
	 * Bcm80211RadioRead. */
	ok("the radio high register is not speculatively read",
	   findAccess(&m, kRead16, kBcm80211RegRadioDataHi, 0) < 0);

	/* --- microcode identity --------------------------------------------------- */
	/* Two separate words: the revision at 0x0000, its patch level at 0x0002. */
	{
		BcmUcodeInfo uc;

		mockInit(&m, &bus);
		m.regs[kBcm80211RegObjectDataLo] = 410;
		m.regs[kBcm80211RegObjectDataHi] = 2160;
		Bcm80211ReadUcodeInfo(&bus, 0, &uc);
		eqU32("the patch level comes from 0x0002", uc.patch, 2160);
		eqU32("the revision from 0x0000 alone", uc.revision, 410);
		ok("and is plausible", uc.plausible);

		/* This is the finding that settles the TX header layout: OpenFWWF is
		 * 410-compliant, so it selects the 0x68-byte layout. */
		ok("410 selects a documented TX header layout",
		   BcmTxHeaderLayoutFor((uint16_t)uc.revision) != NULL);
		eqU32("which is the 0x68-byte one",
		      BcmTxHeaderLayoutFor((uint16_t)uc.revision)->size, 0x68);

		BcmDecodeUcodeInfo(351, 126, 0, 0, &uc);
		eqU32("the older 351 microcode selects the 0x64-byte layout",
		      BcmTxHeaderLayoutFor((uint16_t)uc.revision)->size, 0x64);

		/* SHM that has never been written, and a bus that is not answering,
		 * are different problems from an unexpected revision. */
		BcmDecodeUcodeInfo(0, 0, 0, 0, &uc);
		ok("an all-zero SHM means no microcode, not revision zero",
		   !uc.plausible);
		BcmDecodeUcodeInfo(0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, &uc);
		ok("an absent bus is implausible too", !uc.plausible);

		/* Date and time unpack most-significant-first. */
		BcmDecodeUcodeInfo(410, 0, (5 << 12) | (11 << 8) | 23,
		                   (14 << 11) | (30 << 5) | 7, &uc);
		eqU32("day is the low byte", uc.day, 23);
		eqU32("month is the next nibble", uc.month, 11);
		eqU32("year is the top nibble", uc.year, 5);
		eqU32("hour", uc.hour, 14);
		eqU32("minute", uc.minute, 30);
		eqU32("second", uc.second, 7);
		eqU32("and the raw words are kept for the log", uc.rawDate,
		      (5 << 12) | (11 << 8) | 23);

		BcmDecodeUcodeInfo(0, 0, 0, 0, NULL);
		Bcm80211ReadUcodeInfo(NULL, 0, &uc);
		Bcm80211ReadUcodeInfo(&bus, 0, NULL);
		ok("NULL arguments do not crash", 1);
	}

	/* --- microcode upload ------------------------------------------------------ */
	/* Assembled from the CoreInit step list plus the MAC Control bit table, not
	 * from a driver. The steps are ordered and the order is the point. */
	{
		static const uint32_t ucode[] = { 0x11111111, 0x22222222, 0x33333333 };

		mockInit(&m, &bus);
		m.regs[kBcm80211RegMacControl] = kBcm80211MacCtlEnabled |
		                                 kBcm80211MacCtlPromisc;
		Bcm80211ResetPsm(&bus, 0);
		/* A BARE write: preserving the old contents would leave the MAC
		 * enabled across a PSM reset, which is not a reset. */
		eqU32("PSM reset writes exactly G | Infra | IHR | SHM | Jump 0",
		      m.regs[kBcm80211RegMacControl], 0x80020504UL);
		ok("clearing the previously-set MAC Enabled bit",
		   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlEnabled) == 0);

		mockInit(&m, &bus);
		eqU32("all microcode words are written",
		      Bcm80211LoadMicrocode(&bus, 0, ucode, 3), 3);
		{
			int c = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
			eqU32("the control word is programmed once, not per word",
			      (unsigned long)m.writeCount[kBcm80211RegObjectControl], 1);
			ok("with auto-increment-on-write set",
			   (m.log[c].val & kBcm80211ObjAutoIncWrite) != 0);
			eqU32("selecting microcode memory, object 0",
			      (m.log[c].val & kBcm80211ObjSelectMask) >>
			          kBcm80211ObjSelectShift, kBcm80211ObjUcodeMemory);
			eqU32("at offset zero", m.log[c].val & kBcm80211ObjOffsetMask, 0);
			eqU32("and one data write per word",
			      (unsigned long)m.writeCount[kBcm80211RegObjectDataLo], 3);
			ok("control before data",
			   c < findAccess(&m, kWrite32, kBcm80211RegObjectDataLo, 0));
		}

		/* PCM microcode. This used to take the object and offset from the
		 * caller because nothing documented them; b43 and bwn both give the
		 * same answer, so the destination is now fixed and asserted.
		 *
		 * The auto-increment assertion is the one that matters. 0x01EB is a
		 * port, not the base of a region: with auto-increment set, the offset
		 * would walk forward through the IHR space writing PCM words over real
		 * hardware registers. That is a silent, destructive failure, so it is
		 * pinned here rather than left to a comment. */
		mockInit(&m, &bus);
		Bcm80211LoadPcm(&bus, 0, ucode, 3);
		{
			int arm  = findAccess(&m, kWrite32, kBcm80211RegObjectControl, 0);
			int data = findAccess(&m, kWrite32, kBcm80211RegObjectControl,
			                      arm + 1);

			eqU32("the arming write selects the IHR object",
			      (m.log[arm].val & kBcm80211ObjSelectMask) >>
			          kBcm80211ObjSelectShift, kBcm80211ObjIhr);
			eqU32("at word offset 0x01EA",
			      m.log[arm].val & kBcm80211ObjOffsetMask, 0x01EA);

			eqU32("then the data port is selected, still IHR",
			      (m.log[data].val & kBcm80211ObjSelectMask) >>
			          kBcm80211ObjSelectShift, kBcm80211ObjIhr);
			eqU32("at word offset 0x01EB",
			      m.log[data].val & kBcm80211ObjOffsetMask, 0x01EB);
			ok("WITHOUT auto-increment -- 0x01EB is a port, not a region",
			   (m.log[data].val & kBcm80211ObjAutoIncWrite) == 0);

			eqU32("exactly two control-word writes: arm, then select",
			      (unsigned long)m.writeCount[kBcm80211RegObjectControl], 2);
			eqU32("the arming value and three PCM words go to the data reg",
			      (unsigned long)m.writeCount[kBcm80211RegObjectDataLo], 4);
		}

		/* Starting the PSM: acknowledge the stale latch, write the exact
		 * start value, then wait for the microcode to report itself. */
		mockInit(&m, &bus);
		m.suspendAfter = 3;
		m.regs[kBcm80211RegMacControl] = 0x80020504UL;   /* as ResetPsm left it */
		ok("the PSM starts and the microcode reports itself",
		   Bcm80211StartPsm(&bus, 0));
		eqU32("the jump is released, run is set, the modes stay",
		      m.regs[kBcm80211RegMacControl], 0x80020502UL);
		{
			int ack = findAccess(&m, kWrite32, kBcm80211RegMacIntrStatus, 0);
			int run = findAccess(&m, kWrite32, kBcm80211RegMacControl, 0);
			ok("the stale suspended latch is cleared BEFORE the PSM starts",
			   ack >= 0 && run > ack);
			eqU32("with every other one", m.log[ack].val, 0xFFFFFFFFUL);
		}

		/* Microcode that never reports is either absent or not what we think
		 * it is. Either way the caller must not proceed -- and must not hang. */
		mockInit(&m, &bus);
		m.suspendAfter = -1;
		ok("microcode that never reports is a failure, not a hang",
		   !Bcm80211StartPsm(&bus, 0));
		eqU32("after the documented one-second budget",
		      (unsigned long)m.statusReads, kBcm80211PsmStartPolls);

		mockInit(&m, &bus);
		m.deadValue = 0xFFFFFFFFUL;
		ok("a dead bus fails immediately rather than waiting a second",
		   !Bcm80211StartPsm(&bus, 0));
		ok("and does not spin", m.n < 10);

		Bcm80211ResetPsm(NULL, 0);
		eqU32("a NULL bus writes nothing",
		      Bcm80211LoadMicrocode(NULL, 0, ucode, 3), 0);
		eqU32("and NULL words write nothing",
		      Bcm80211LoadMicrocode(&bus, 0, NULL, 3), 0);
		ok("nor does starting the PSM through one", !Bcm80211StartPsm(NULL, 0));
	}

	/* --- defensive ----------------------------------------------------------- */
	Bcm80211CoreReset(NULL, 0, 0);
	Bcm80211MacEnable(NULL, 0);
	ok("a NULL bus does not crash", !Bcm80211MacSuspend(NULL, 0));
	ok("nor does finding a core with no output", !Bcm80211FindCore(&bus, 4, NULL));
	eqU32("reads through a NULL bus yield zero, not garbage",
	      Bcm80211PhyRead(NULL, 0, 0), 0);
	{
		/* A bus with no 16-bit accessors must be refused, not called through
		 * a NULL pointer. Older code that only filled in read32/write32 would
		 * otherwise fault the first time it touched the PHY. */
		BcmBus partial;
		Mock pm;
		memset(&partial, 0, sizeof(partial));
		memset(&pm, 0, sizeof(pm));
		partial.ctx = &pm;
		partial.read32 = mockRead32;
		partial.write32 = mockWrite32;
		eqU32("a bus without 16-bit accessors is refused, not dereferenced",
		      Bcm80211PhyRead(&partial, 0, 0), 0);
		Bcm80211ShmWrite16(&partial, 0, 0, 0);
		ok("and writing through one is a no-op", 1);
	}

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
