/* Host tests for 802.11 core initialisation.
 *
 * The unusual thing being tested here is the REPORT. A partial init that
 * silently does eleven of twenty-six steps is worse than none: the card
 * half-works and every later failure has nineteen explanations. So these
 * tests care as much about the inventory being accurate as about the writes
 * being right -- a step recorded as done that did not happen would be worse
 * than the step simply not happening.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/coreinit.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) { printf("ok   %s\n", what); }
	else      { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) { printf("ok   %s (%lx)\n", what, got); }
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

static void prn(void *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }

/* ------------------------------------------------------------- mock --- */

typedef struct Mock {
	uint32_t regs[0x1000];
	int      writeCount[0x1000];
	/* Object memory, modelled PER OBJECT. Sharing one array between shared
	 * memory and scratch would have hidden the bug this whole exercise
	 * uncovered -- the plain retry limits were being written to SHM 0x0006
	 * when they belong at scratch word 6, and with one array those are the
	 * same cell. */
	uint16_t shm[0x1000];      /* object 1, by byte offset */
	uint16_t scratch[64];      /* object 2, by word index  */
	int      scratchWritten[64];
	uint32_t lastObjControl;
	int      order[8192];
	int      nOrder;
} Mock;

static uint32_t mockObject(const Mock *m) {
	return (m->lastObjControl & kBcm80211ObjSelectMask) >>
	       kBcm80211ObjSelectShift;
}

static uint32_t mRead32(void *ctx, uint32_t a, uint32_t reg) {
	Mock *m = (Mock *)ctx; (void)a; return m->regs[reg & 0xFFF];
}
static void mWrite32(void *ctx, uint32_t a, uint32_t reg, uint32_t v) {
	Mock *m = (Mock *)ctx; (void)a;
	if (reg == kBcm80211RegMacIntrStatus) m->regs[reg & 0xFFF] &= ~v;
	else                                  m->regs[reg & 0xFFF] = v;
	m->writeCount[reg & 0xFFF]++;
	if (reg == kBcm80211RegObjectControl) m->lastObjControl = v;
	if (m->nOrder < 8192) m->order[m->nOrder++] = (int)reg;
}
static uint16_t mRead16(void *ctx, uint32_t a, uint32_t reg) {
	Mock *m = (Mock *)ctx; (void)a;

	/* Object reads have to come back out of the object arrays, not out of the
	 * data register. Clearing the key table depends on reading the key table
	 * pointer the microcode published, and a mock that echoed the last value
	 * written to the data register would hand it a plausible-looking pointer
	 * derived from an unrelated write. */
	if (reg == kBcm80211RegObjectDataLo || reg == kBcm80211RegObjectDataHi) {
		uint32_t word = m->lastObjControl & kBcm80211ObjOffsetMask;
		uint32_t obj = mockObject(m);

		if (obj == kBcm80211ObjSharedMemory) {
			uint32_t byteOff = word * 4 +
			                   (reg == kBcm80211RegObjectDataHi ? 2 : 0);
			return m->shm[byteOff & 0xFFF];
		}
		if (obj == kBcm80211ObjUcodeRegs && word < 64) return m->scratch[word];
		return 0;
	}
	return (uint16_t)m->regs[reg & 0xFFF];
}
static void mWrite16(void *ctx, uint32_t a, uint32_t reg, uint16_t v) {
	Mock *m = (Mock *)ctx; (void)a;
	m->regs[reg & 0xFFF] = v;
	m->writeCount[reg & 0xFFF]++;
	/* Model SHM: a 16-bit data write lands at the offset the control word
	 * last selected, so the tests can assert on SHM contents by offset. */
	if (reg == kBcm80211RegObjectDataLo || reg == kBcm80211RegObjectDataHi) {
		uint32_t word = m->lastObjControl & kBcm80211ObjOffsetMask;
		uint32_t obj = mockObject(m);

		if (obj == kBcm80211ObjSharedMemory) {
			uint32_t byteOff = word * 4 +
			                   (reg == kBcm80211RegObjectDataHi ? 2 : 0);
			m->shm[byteOff & 0xFFF] = v;
		} else if (obj == kBcm80211ObjUcodeRegs) {
			/* Scratch is addressed by word index, and there are only 64 of
			 * them. An index past the end is a bug in the driver, not
			 * something to wrap silently -- so it is dropped and will show up
			 * as an unwritten cell. */
			if (word < 64) {
				m->scratch[word] = v;
				m->scratchWritten[word] = 1;
			}
		}
	}
	if (m->nOrder < 8192) m->order[m->nOrder++] = (int)reg;
}
static void mDelay(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	memset(bus, 0, sizeof(*bus));
	bus->ctx = m;
	bus->read32 = mRead32;  bus->write32 = mWrite32;
	bus->read16 = mRead16;  bus->write16 = mWrite16;
	bus->delayUs = mDelay;
}

/* A two-record initvals blob: 16-bit 0xBEEF to 0x0300, 32-bit 1 to 0x0304. */
static const uint8_t gInitvals[] = {
	0x03, 0x00, 0xBE, 0xEF,
	0x83, 0x04, 0x00, 0x00, 0x00, 0x01
};
static const uint8_t gMac[6]   = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t gBssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };

static void fullParams(Bcm80211InitParams *p) {
	memset(p, 0, sizeof(*p));
	p->coreRev = 9;              /* the BCM4318 */
	p->antennaSwapThreshold = 0x1234;
	p->slotTime = 20;            /* 802.11b/g long slot */
	p->sifsTime = 10;
	p->fastPowerupDelay = 0x55;
	p->shortFallbackRetry = 3;
	p->longFallbackRetry = 2;
	p->haveRetryLimits = 1;
	p->shortRetry = 7;
	p->longRetry = 4;
	p->havePlainRetryLimits = 1;
	p->initvals = gInitvals;
	p->initvalsLen = sizeof(gInitvals);
	p->macAddress = gMac;
	p->bssid = gBssid;
}

int main(void) {
	Mock m;
	BcmBus bus;
	Bcm80211InitParams p;
	Bcm80211InitReport r;

	printf("Core init tests\n\n");

	/* --- a fully-supplied init ---------------------------------------- */
	mockInit(&m, &bus);
	/* The microcode publishes the key table's location as a WORD address, so
	 * 0x00C0 here means byte 0x0180 -- well clear of the driver's own SHM
	 * variables, which is what a real firmware would also arrange. */
	m.shm[kBcmShmKeyTablePtr] = 0x00C0;
	fullParams(&p);
	Bcm80211CoreInit(&bus, 0, &p, &r);

	/* Step 1 first, and it must actually be first: everything after puts the
	 * core through states where an interrupt would be meaningless. */
	eqU32("interrupts are masked", m.regs[kBcm80211RegMacIntrMask], 0);
	eqU32("the very first write is the interrupt mask",
	      (unsigned long)m.order[0], kBcm80211RegMacIntrMask);
	eqU32("step 1 is done", r.outcome[kBcmInitMaskInterrupts], kBcmStepDone);

	eqU32("antenna swap threshold reaches SHM", m.shm[kBcmShmAntSwapThresh],
	      0x1234);
	/* Slot time goes to register 0x0684 as 510 + slot, NOT to SHM 0x0010.
	 * Both halves of that are asserted, because the SHM write is the thing
	 * b43 found actively harmful on a BCM4311 -- a sibling of our chip -- and
	 * a regression to it would cost transmit rate without breaking anything
	 * visibly enough to notice. */
	eqU32("slot time reaches the IFS register, biased by 510",
	      m.regs[kBcm80211RegIfsSlot], 510 + 20);
	eqU32("and SHM 0x0010 is left alone", m.shm[kBcmShmSlotTime], 0);
	eqU32("SIFS is not written either", m.shm[kBcmShmSifsTime], 0);
	eqU32("core revision is recorded for the microcode",
	      m.shm[kBcmShmCoreRevision], 9);
	eqU32("short fallback retry", m.shm[kBcmShmShortFbRetry], 3);
	eqU32("long fallback retry", m.shm[kBcmShmLongFbRetry], 2);

	/* The plain retry limits live in SCRATCH, a different object. This pair of
	 * assertions is the whole reason the mock models objects separately: with
	 * one array, "scratch word 6" and "SHM byte 6" are indistinguishable, and
	 * the old code writing to the wrong one would still have passed. */
	eqU32("short retry limit is in scratch word 6",
	      m.scratch[kBcmScratchShortRetry], 7);
	eqU32("long retry limit is in scratch word 7",
	      m.scratch[kBcmScratchLongRetry], 4);
	eqU32("and NOT in shared memory at the same numeric offset",
	      m.shm[kBcmScratchShortRetry], 0);

	/* Retry limits are 4-bit counters; anything larger overflows them. */
	eqU32("contention window minimum, G PHY",
	      m.scratch[kBcmScratchMinContention], kBcmMinContentionG);
	eqU32("contention window maximum",
	      m.scratch[kBcmScratchMaxContention], kBcmMaxContention);

	/* Step 9: the initvals blob was walked and both records reached the bus. */
	eqU32("initvals 16-bit record", m.regs[0x0300], 0xBEEF);
	eqU32("initvals 32-bit record", m.regs[0x0304], 1);

	/* Step 21: address filter slots, then twelve bytes of template RAM. */
	eqU32("the address filter was programmed twice, self and BSSID",
	      (unsigned long)m.writeCount[kBcm80211RegMacFilterCtl], 2);
	eqU32("with three data writes each",
	      (unsigned long)m.writeCount[kBcm80211RegMacFilterData], 6);
	eqU32("and template RAM took three words",
	      (unsigned long)m.writeCount[kBcm80211RegRamData], 3);
	eqU32("the last template word is at 0x28",
	      m.regs[kBcm80211RegRamControl], 0x28);

	/* Step 22: the key table was cleared where the pointer said, and the
	 * pointer itself -- SHM 0x0056 -- survived, which it would not have if the
	 * word-address doubling were missing and the clear started from byte
	 * 0x00C0 instead of 0x0180. */
	eqU32("the key table pointer is still intact after clearing",
	      m.shm[kBcmShmKeyTablePtr], 0x00C0);
	eqU32("the RCMTA slot count was published",
	      m.regs[kBcm80211RegRcmtaCount], kBcm80211PairwiseKeys);

	/* Step 14: both candidate offsets are invalidated, because the wiki lists
	 * two and does not say which the microcode reads. 0xFFFF means "no valid
	 * frame" in either, so writing both is safe and choosing is not. */
	eqU32("BCMC frame ID invalidated at 0x00A8",
	      m.shm[kBcmShmLastBcmcFrameIdA], 0xFFFF);
	eqU32("and at 0x0108 too", m.shm[kBcmShmLastBcmcFrameIdB], 0xFFFF);

	/* Step 17 is a read-modify-write, unlike the PSM control writes: the other
	 * bits were set by the core reset and must survive. */
	ok("MAC/PHY clock control is set",
	   (m.regs[kBcmRegTmStateLow] & kBcm80211TmslMacPhyClkCtl) != 0);

	eqU32("the fast powerup delay reaches its IHR register",
	      m.regs[kBcm80211RegSccFastPwrupDelay], 0x55);

	/* The radio is set up after this, with the MAC off; BcmRadioStart turns it
	 * on when the rings are ready. */
	ok("the MAC is left off",
	   (m.regs[kBcm80211RegMacControl] & kBcm80211MacCtlEnabled) == 0);

	/* --- the report is the point ---------------------------------------- */
	{
		int i, done = 0, skipped = 0;
		for (i = 0; i < kBcmInitStepCount; i++) {
			if (r.outcome[i] == kBcmStepDone) done++;
			else skipped++;
		}
		eqU32("the done count matches the outcomes", r.doneCount, (unsigned)done);
		eqU32("and so does the skipped count", r.skippedCount, (unsigned)skipped);
		eqU32("every step has an outcome recorded",
		      (unsigned long)(done + skipped), kBcmInitStepCount);
	}

	/* Steps that genuinely are not documented must say so, not quietly pass.
	 * If any of these ever flips to "done" without a wiki page behind it,
	 * something was invented. */
	eqU32("PHY calibration is done elsewhere",
	      r.outcome[kBcmInitPhyCalibration], kBcmStepElsewhere);
	eqU32("the backplane timeout fixup is reported as undocumented",
	      r.outcome[kBcmInitBackplaneTimeout], kBcmStepNotDocumented);
	eqU32("GPIO is done elsewhere",
	      r.outcome[kBcmInitGpio], kBcmStepElsewhere);

	/* These four USED to be asserted as undocumented. Each was resolved by
	 * reading b43 and bwn, and each flip is deliberate -- the assertions are
	 * inverted rather than deleted so that the change is visible in the diff
	 * and cannot happen again by accident. */
	eqU32("the initial values are now applied from the caller's blob",
	      r.outcome[kBcmInitInitialValues], kBcmStepDone);
	eqU32("the MAC address goes through the address filter",
	      r.outcome[kBcmInitMacAddress], kBcmStepDone);
	eqU32("the crypto engine is cleared",
	      r.outcome[kBcmInitClearCrypto], kBcmStepDone);

	/* FIFO sizes moved the other way: three working drivers never touch them,
	 * so the step is skipped as unnecessary rather than as unknown. The
	 * distinction is the whole point of having five outcomes. */
	eqU32("FIFO sizes are skipped as unnecessary, not as unknown",
	      r.outcome[kBcmInitFifoSizes], kBcmStepNotApplicable);

	/* And steps skipped for a different reason must be distinguishable from
	 * those -- "we chose not to" is not "nobody knows how". */
	eqU32("PIO is not applicable, not undocumented",
	      r.outcome[kBcmInitPio], kBcmStepNotApplicable);
	eqU32("QoS is done elsewhere", r.outcome[kBcmInitQos], kBcmStepElsewhere);
	eqU32("DMA is done elsewhere", r.outcome[kBcmInitDmaEngines],
	      kBcmStepElsewhere);

	/* --- an init with nothing supplied ------------------------------------ */
	mockInit(&m, &bus);
	memset(&p, 0, sizeof(p));
	Bcm80211CoreInit(&bus, 0, &p, &r);

	eqU32("no antenna threshold means the step is the caller's fault, not the wiki's",
	      r.outcome[kBcmInitAntennaSwap], kBcmStepNeedsCaller);
	eqU32("and no slot timing likewise",
	      r.outcome[kBcmInitSlotTiming], kBcmStepNeedsCaller);
	eqU32("and no core revision", r.outcome[kBcmInitRecordCoreRev],
	      kBcmStepNeedsCaller);
	eqU32("and no retry limits", r.outcome[kBcmInitRetryLimits],
	      kBcmStepNeedsCaller);
	/* Zero is a real antenna threshold, so it must not be written as if the
	 * caller had asked for it. */
	eqU32("nothing was written to the antenna threshold",
	      (unsigned long)m.shm[kBcmShmAntSwapThresh], 0);

	/* Core rev 0-4 does not have dynamic clock control at all -- a different
	 * thing from the caller not supplying a delay. */
	eqU32("core rev 0 makes the clock delay not applicable",
	      r.outcome[kBcmInitDynamicClockDelay], kBcmStepNotApplicable);

	mockInit(&m, &bus);
	memset(&p, 0, sizeof(p));
	p.coreRev = 9;
	Bcm80211CoreInit(&bus, 0, &p, &r);
	eqU32("but on core rev 9 it is the caller's to supply",
	      r.outcome[kBcmInitDynamicClockDelay], kBcmStepNeedsCaller);
	eqU32("and nothing was written to the IHR register",
	      (unsigned long)m.writeCount[kBcm80211RegSccFastPwrupDelay], 0);

	/* Steps that need nothing from the caller still run. */
	eqU32("interrupts are still masked", r.outcome[kBcmInitMaskInterrupts],
	      kBcmStepDone);
	eqU32("the BCMC frame ID is still invalidated",
	      r.outcome[kBcmInitInvalidateBcmcId], kBcmStepDone);
	eqU32("and enabling the MAC is still left to the radio",
	      r.outcome[kBcmInitEnableMac], kBcmStepElsewhere);

	/* --- naming ------------------------------------------------------------- */
	ok("steps are named with their wiki numbers",
	   strncmp(Bcm80211InitStepName(kBcmInitEnableMac), "26", 2) == 0);
	ok("skipped outcomes are loud in a log",
	   strstr(Bcm80211StepOutcomeName(kBcmStepNotDocumented), "SKIPPED") != NULL);
	ok("but 'not applicable' is not shouted",
	   strstr(Bcm80211StepOutcomeName(kBcmStepNotApplicable), "SKIPPED") == NULL);
	ok("an out-of-range step is named, not read past",
	   strcmp(Bcm80211InitStepName((Bcm80211InitStep)999), "?") == 0);

	/* --- defensive ----------------------------------------------------------- */
	Bcm80211CoreInit(NULL, 0, &p, &r);
	eqU32("a NULL bus leaves the report cleared", r.doneCount, 0);
	Bcm80211CoreInit(&bus, 0, NULL, &r);
	ok("NULL params behave as an empty set", r.skippedCount > 0);
	Bcm80211CoreInit(&bus, 0, &p, NULL);
	Bcm80211DumpInitReport(&r, prn, NULL);
	Bcm80211DumpInitReport(NULL, prn, NULL);
	ok("NULL report and NULL printer do not crash", 1);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
