/* Host tests for the 32-bit DMA engine.
 *
 * CAN establish: that descriptors are laid out where the code says and in the
 *      byte order the code chose, that ring arithmetic wraps correctly and
 *      never lets head lap tail, that the geometry checks refuse rings the
 *      card would mis-walk, that slot numbers convert to the byte offsets the
 *      index registers want, that engines are stopped under a bound, and that
 *      an absent engine is not mistaken for a stuck one.
 *
 * CANNOT establish: the byte order itself. That is the one decision here with
 *      no supporting evidence from the specification at all -- it is inferred
 *      from the card being a PCI device. These tests pin down what the code
 *      does so that flipping it is a two-line change with a test that moves
 *      with it; they cannot tell you the card agrees.
 *
 * The ring-geometry tests are worth more than usual. A misaligned or oversized
 * ring does not produce a wrong answer, it produces a card writing to host
 * memory nobody allocated -- and on Mac OS 9 that surfaces as corruption
 * somewhere unrelated, hours later.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/dma.c"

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

typedef struct Mock {
	uint32_t regs[0x1000];
	int      writeCount[0x1000];
	int      readCount[0x1000];
	int      reads;
	int      delays;
	/* Engines at or above this index read as an absent (all-ones) block. */
	int      enginesPresent;
	/* If set, engines never report Disabled. */
	int      neverStops;
	uint32_t lastWriteReg;
	uint32_t lastWriteVal;
} Mock;

static int engineOf(uint32_t reg) {
	if (reg < kBcmDmaBase0) return -1;
	return (int)((reg - kBcmDmaBase0) / kBcmDmaEngineStride);
}

static uint32_t mockRead32(void *ctx, uint32_t coreAddr, uint32_t reg) {
	Mock *m = (Mock *)ctx;
	int e = engineOf(reg);

	(void)coreAddr;
	m->reads++;
	m->readCount[reg & 0xFFF]++;
	if (e >= 0 && e < kBcmDmaNumEngines && e >= m->enginesPresent)
		return 0xFFFFFFFFUL;
	return m->regs[reg & 0xFFF];
}

static void mockWrite32(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t val) {
	Mock *m = (Mock *)ctx;
	uint32_t off = reg - kBcmDmaBase0;

	(void)coreAddr;
	m->regs[reg & 0xFFF] = val;
	m->writeCount[reg & 0xFFF]++;
	m->lastWriteReg = reg;
	m->lastWriteVal = val;

	/* Model the engine: clearing Enable drops the state to Disabled, unless
	 * this mock is pretending the engine is wedged. */
	if (!m->neverStops && reg >= kBcmDmaBase0) {
		uint32_t within = off % kBcmDmaEngineStride;
		uint32_t base = reg - within;

		if (within == kBcmDmaTxControl && !(val & kBcmDmaTxCtlEnable))
			m->regs[(base + kBcmDmaTxStatus) & 0xFFF] = 0;
		if (within == kBcmDmaRxControl && !(val & kBcmDmaRxCtlEnable))
			m->regs[(base + kBcmDmaRxStatus) & 0xFFF] = 0;
	}
}

static void mockDelay(void *ctx, uint32_t us) {
	(void)us;
	((Mock *)ctx)->delays++;
}

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	memset(bus, 0, sizeof(*bus));
	m->enginesPresent = kBcmDmaNumEngines;
	bus->ctx = m;
	bus->read32 = mockRead32;
	bus->write32 = mockWrite32;
	bus->delayUs = mockDelay;
}

/* A page-aligned ring buffer. */
static uint8_t gRingStore[kBcmDmaMaxRingBytes * 2];
static uint8_t *alignedRing(void) {
	uintptr_t p = (uintptr_t)gRingStore;
	p = (p + kBcmDmaRingAlign - 1) & ~(uintptr_t)(kBcmDmaRingAlign - 1);
	return (uint8_t *)p;
}

int main(void) {
	Mock m;
	BcmBus bus;
	BcmDmaRing ring;
	uint8_t *descs = alignedRing();

	printf("DMA engine tests\n\n");

	/* --- engine geometry -------------------------------------------------- */
	eqU32("engine 0 is at 0x200", BcmDmaEngineBase(0), 0x200);
	eqU32("engines are 0x20 apart", BcmDmaEngineBase(1), 0x220);
	eqU32("there are six, the last at 0x2A0",
	      BcmDmaEngineBase(kBcmDmaNumEngines - 1), 0x2A0);

	ok("core revision 9 uses the 32-bit engine", BcmDmaSupported(9));
	ok("core revision 10 does too", BcmDmaSupported(10));
	ok("core revision 11 does not", !BcmDmaSupported(11));

	/* --- byte order --------------------------------------------------------- */
	{
		uint8_t b[4];
		BcmDmaPutLe32(b, 0x11223344UL);
		eqU32("least significant byte goes first", b[0], 0x44);
		eqU32("then the next", b[1], 0x33);
		eqU32("then the next", b[2], 0x22);
		eqU32("most significant byte last", b[3], 0x11);
		eqU32("and it round-trips", BcmDmaGetLe32(b), 0x11223344UL);
		/* On this build host the result may coincide with a plain cast. That
		 * is exactly why the bytes are checked individually -- the test has to
		 * mean the same thing when it runs on the big-endian target. */
	}

	/* --- ring init: the geometry the card depends on ------------------------ */
	ok("a well-formed ring initialises",
	   BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, kBcmDmaRouteClient, 1));
	ok("and is marked valid", ring.valid);
	eqU32("slots recorded", ring.numSlots, 64);
	eqU32("head starts at zero", ring.head, 0);
	eqU32("used starts at zero", ring.used, 0);

	/* The last descriptor must carry End Of Table or the card walks off the
	 * end of the page. */
	eqU32("the last slot is marked End Of Table",
	      BcmDmaGetLe32(descs + 63 * kBcmDmaDescSize) & kBcmDmaCtlEndOfTable,
	      kBcmDmaCtlEndOfTable);
	eqU32("and no earlier slot is",
	      BcmDmaGetLe32(descs + 62 * kBcmDmaDescSize) & kBcmDmaCtlEndOfTable, 0);

	/* Ring memory must be cleared before the card sees it: a stale descriptor
	 * is a buffer address the card will write to. */
	{
		int i, dirty = 0;
		for (i = 0; i < 63 * kBcmDmaDescSize; i++) if (descs[i]) dirty = 1;
		ok("all other descriptor bytes are zeroed", !dirty);
	}

	/* Rings the card would mis-walk are refused, not accepted-and-hoped-for. */
	ok("a misaligned ring address is refused",
	   !BcmDmaRingInit(&ring, 0x200, descs, 0x10000004, 64, 0, 1));
	ok("and leaves the ring invalid", !ring.valid);
	ok("a ring larger than one page is refused",
	   !BcmDmaRingInit(&ring, 0x200, descs, 0x10000000,
	                   kBcmDmaMaxSlots + 1, 0, 1));
	ok("exactly one page is allowed",
	   BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, kBcmDmaMaxSlots, 0, 1));
	ok("a zero-slot ring is refused",
	   !BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 0, 0, 1));
	ok("a NULL descriptor pointer is refused",
	   !BcmDmaRingInit(&ring, 0x200, NULL, 0x10000000, 64, 0, 1));
	ok("a routing value that would not fit its two bits is refused",
	   !BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, 4, 1));

	/* --- descriptors --------------------------------------------------------- */
	BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, kBcmDmaRouteClient, 1);
	ok("a descriptor is written",
	   BcmDmaSetDescriptor(&ring, 3, 0x01234560, 1500,
	                       kBcmDmaCtlStartOfFrame | kBcmDmaCtlEndOfFrame |
	                       kBcmDmaCtlIrqOnDone));
	{
		uint32_t ctl = BcmDmaGetLe32(descs + 3 * kBcmDmaDescSize);
		uint32_t addr = BcmDmaGetLe32(descs + 3 * kBcmDmaDescSize + 4);

		eqU32("byte count lands in the low 13 bits",
		      ctl & kBcmDmaCtlByteCountMask, 1500);
		ok("start of frame is set", (ctl & kBcmDmaCtlStartOfFrame) != 0);
		ok("end of frame is set", (ctl & kBcmDmaCtlEndOfFrame) != 0);
		ok("interrupt on completion is set", (ctl & kBcmDmaCtlIrqOnDone) != 0);
		ok("End Of Table is NOT set on a middle slot",
		   (ctl & kBcmDmaCtlEndOfTable) == 0);
		eqU32("the buffer address is in the low 30 bits",
		      addr & kBcmDmaAddrMask, 0x01234560);
		eqU32("and the ring's routing mode is in the top two",
		      (addr & kBcmDmaRoutingMask) >> kBcmDmaRoutingShift,
		      kBcmDmaRouteClient);
	}

	/* Client-mode routing must produce the 1GB window base. The routing value
	 * and the window size come from different lines of the same table, and
	 * 1 << 30 == 0x40000000 == 1GB is them agreeing. */
	eqU32("client routing sets exactly bit 30",
	      (uint32_t)kBcmDmaRouteClient << kBcmDmaRoutingShift, 0x40000000UL);

	/* The last slot keeps End Of Table even when a caller writes over it. */
	BcmDmaSetDescriptor(&ring, 63, 0x2000, 100, kBcmDmaCtlStartOfFrame);
	eqU32("writing the last slot preserves End Of Table",
	      BcmDmaGetLe32(descs + 63 * kBcmDmaDescSize) & kBcmDmaCtlEndOfTable,
	      kBcmDmaCtlEndOfTable);

	ok("a slot past the end is refused",
	   !BcmDmaSetDescriptor(&ring, 64, 0x2000, 100, 0));
	ok("a length that would not fit the byte-count field is refused",
	   !BcmDmaSetDescriptor(&ring, 1, 0x2000,
	                        (uint16_t)(kBcmDmaCtlByteCountMask + 1), 0));
	ok("the largest legal length is accepted",
	   BcmDmaSetDescriptor(&ring, 1, 0x2000, kBcmDmaCtlByteCountMask, 0));
	/* An address with bits above 30 set would have them read as a routing
	 * mode. Silently masking would point the card at the wrong memory. */
	ok("an address that overlaps the routing bits is refused",
	   !BcmDmaSetDescriptor(&ring, 1, 0x40000000UL, 100, 0));
	ok("a caller may not set End Of Table itself",
	   !BcmDmaSetDescriptor(&ring, 1, 0x2000, 100, kBcmDmaCtlEndOfTable));

	/* --- ring arithmetic ------------------------------------------------------ */
	BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 4, 0, 1);
	eqU32("next slot advances", BcmDmaNextSlot(&ring, 0), 1);
	eqU32("and wraps at the end", BcmDmaNextSlot(&ring, 3), 0);

	/* One slot is always held back: a full ring must not look empty, because
	 * head == tail is how the card is told there is nothing to do. */
	eqU32("a 4-slot ring offers 3 slots", BcmDmaFreeSlots(&ring), 3);
	{
		uint16_t s;
		ok("claim 1", BcmDmaClaimSlot(&ring, &s));  eqU32("gives slot 0", s, 0);
		ok("claim 2", BcmDmaClaimSlot(&ring, &s));  eqU32("gives slot 1", s, 1);
		ok("claim 3", BcmDmaClaimSlot(&ring, &s));  eqU32("gives slot 2", s, 2);
		eqU32("the ring is now full", BcmDmaFreeSlots(&ring), 0);
		ok("a fourth claim is refused rather than lapping the tail",
		   !BcmDmaClaimSlot(&ring, &s));
		eqU32("head did not move past the refusal", ring.head, 3);

		ok("releasing one frees a slot", BcmDmaReleaseSlot(&ring));
		eqU32("and it is available again", BcmDmaFreeSlots(&ring), 1);
		eqU32("tail advanced", ring.tail, 1);
		ok("claim after release", BcmDmaClaimSlot(&ring, &s));
		eqU32("wraps around to slot 3", s, 3);

		ok("releasing more than was claimed is refused",
		   BcmDmaReleaseSlot(&ring) && BcmDmaReleaseSlot(&ring) &&
		   BcmDmaReleaseSlot(&ring) && !BcmDmaReleaseSlot(&ring));
		eqU32("and used lands back at zero, not below it", ring.used, 0);
	}

	/* --- programming the engine ----------------------------------------------- */
	mockInit(&m, &bus);
	BcmDmaRingInit(&ring, 0x220, descs, 0x10000000, 64, kBcmDmaRouteClient, 1);
	BcmDmaTxSetup(&bus, 0, &ring);
	eqU32("TX enable is written to the engine's control register",
	      m.regs[0x220 + kBcmDmaTxControl],
	      kBcmDmaTxCtlEnable | kBcmDmaTxCtlParityDisable);
	eqU32("the ring's BUS address is given to the card, not its CPU address",
	      m.regs[0x220 + kBcmDmaTxRingAddr], 0x10000000);
	eqU32("and nothing was written to a different engine",
	      (unsigned long)m.writeCount[0x200 + kBcmDmaTxControl], 0);

	mockInit(&m, &bus);
	BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, 0, 0);
	BcmDmaRxSetup(&bus, 0, &ring, kBcmDmaRxFrameOffset);
	{
		uint32_t ctl = m.regs[0x200 + kBcmDmaRxControl];
		ok("RX enable is set", (ctl & kBcmDmaRxCtlEnable) != 0);
		/* The frame offset field starts at bit 1, so 30 must appear as 60. */
		eqU32("the frame offset is shifted into its field, not stored raw",
		      (ctl & kBcmDmaRxCtlFrameOffMask) >> kBcmDmaRxCtlFrameOffShift, 30);
		eqU32("which is 0x3C in the register", ctl & kBcmDmaRxCtlFrameOffMask, 0x3C);
	}

	/* Index registers take byte offsets. This is the inference from dma.h and
	 * it is the most consequential thing here after byte order. */
	mockInit(&m, &bus);
	BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, 0, 1);
	BcmDmaTxAdvance(&bus, 0, &ring, 5);
	eqU32("the TX index register gets a BYTE offset, not a slot number",
	      m.regs[0x200 + kBcmDmaTxIndex], 5 * kBcmDmaDescSize);
	BcmDmaRxAdvance(&bus, 0, &ring, 7);
	eqU32("and so does the RX index register",
	      m.regs[0x200 + kBcmDmaRxIndex], 7 * kBcmDmaDescSize);
	/* The largest offset a full 512-slot ring can produce must still fit the
	 * 12-bit pointer field, or the inference is wrong. */
	eqU32("a full ring's last byte offset still fits the 12-bit field",
	      ((kBcmDmaMaxSlots - 1) * kBcmDmaDescSize) & ~kBcmDmaStatusCurDescMask,
	      0);
	ok("advancing past the end of the ring is refused",
	   (BcmDmaTxAdvance(&bus, 0, &ring, 64),
	    m.regs[0x200 + kBcmDmaTxIndex] == 5 * kBcmDmaDescSize));

	/* Reading the card's pointer converts the other way. */
	mockInit(&m, &bus);
	BcmDmaRingInit(&ring, 0x200, descs, 0x10000000, 64, 0, 1);
	m.regs[0x200 + kBcmDmaTxStatus] = (9 * kBcmDmaDescSize) |
	                                  (kBcmDmaStateActive << kBcmDmaStatusStateShift);
	eqU32("the current slot is the byte offset divided back down",
	      BcmDmaTxCurrentSlot(&bus, 0, &ring), 9);

	/* --- status decoding -------------------------------------------------------- */
	{
		uint32_t st = (kBcmDmaStateStopped << kBcmDmaStatusStateShift) |
		              (kBcmDmaErrBusBuffer << kBcmDmaStatusErrorShift) | 0x18;
		eqU32("state decodes", BcmDmaState(st), kBcmDmaStateStopped);
		eqU32("error decodes", BcmDmaError(st), kBcmDmaErrBusBuffer);
		ok("states are named", strcmp(BcmDmaStateName(kBcmDmaStateActive),
		                              "active") == 0);
		ok("unknown states are named, not hidden",
		   strcmp(BcmDmaStateName(9), "unknown") == 0);
		/* Error 2 and 3 mean different things in each direction, and a log
		 * that says the wrong one sends you looking the wrong way. */
		ok("TX FIFO error reads as an underrun",
		   strcmp(BcmDmaErrorName(kBcmDmaErrFifo, 1),
		          "data FIFO underrun") == 0);
		ok("RX FIFO error reads as an overflow",
		   strcmp(BcmDmaErrorName(kBcmDmaErrFifo, 0),
		          "data FIFO overflow") == 0);
	}

	/* --- stopping engines -------------------------------------------------------- */
	mockInit(&m, &bus);
	m.regs[0x200 + kBcmDmaTxControl] = kBcmDmaTxCtlEnable;
	m.regs[0x200 + kBcmDmaTxStatus] = kBcmDmaStateActive << kBcmDmaStatusStateShift;
	ok("a running TX engine stops", BcmDmaStopTx(&bus, 0, 0x200));
	eqU32("by clearing its enable bit",
	      m.regs[0x200 + kBcmDmaTxControl] & kBcmDmaTxCtlEnable, 0);

	/* A wedged engine must be reported, not waited on forever. */
	mockInit(&m, &bus);
	m.neverStops = 1;
	m.regs[0x200 + kBcmDmaTxStatus] = kBcmDmaStateActive << kBcmDmaStatusStateShift;
	ok("an engine that never disables returns failure",
	   !BcmDmaStopTx(&bus, 0, 0x200));
	eqU32("after one bounded wait for the frame and one for the engine",
	      (unsigned long)m.delays, 2 * kBcmDmaStopPolls);

	/* Absent engines are the normal case -- the specification says only five
	 * are physically attached. They must not be mistaken for wedged ones, or
	 * every core reset on every card would report failure. */
	mockInit(&m, &bus);
	m.enginesPresent = 0;
	ok("an absent engine reports stopped, not stuck",
	   BcmDmaStopTx(&bus, 0, 0x200));
	eqU32("and is not polled at all", (unsigned long)m.delays, 0);

	mockInit(&m, &bus);
	m.enginesPresent = 5;   /* the documented number physically attached */
	ok("stopping all engines succeeds with only five attached",
	   BcmDmaStopAllEngines(&bus, 0));
	{
		int i, missed = 0, touched = 0;
		for (i = 0; i < 5; i++) {
			uint32_t b = BcmDmaEngineBase(i);
			if (!m.writeCount[b + kBcmDmaTxControl]) missed = 1;
			if (i > 0 && (m.writeCount[b + kBcmDmaRxControl] || m.readCount[b + kBcmDmaRxStatus])) touched = 1;
		}
		ok("every attached engine's transmit half was stopped", !missed);
		ok("and controller 0's receive half",
		   m.writeCount[BcmDmaEngineBase(0) + kBcmDmaRxControl] > 0);
		/* On the mini's BCM4306 (core rev 5) a read of controller 1's receive
		 * status hung the Mac: only controller 0 has a receive half. */
		ok("no other receive half is touched at all", !touched);
	}

	/* One wedged engine must not stop the others being shut down. */
	mockInit(&m, &bus);
	m.neverStops = 1;
	m.regs[0x240 + kBcmDmaTxStatus] = kBcmDmaStateActive << kBcmDmaStatusStateShift;
	ok("a wedged engine makes the whole stop report failure",
	   !BcmDmaStopAllEngines(&bus, 0));
	ok("but the later engines were still shut down",
	   m.writeCount[0x2A0 + kBcmDmaTxControl] > 0);

	/* --- defensive ---------------------------------------------------------------- */
	ok("a NULL ring is refused", !BcmDmaRingInit(NULL, 0, descs, 0, 4, 0, 1));
	ok("setting a descriptor on an invalid ring is refused",
	   (memset(&ring, 0, sizeof(ring)),
	    !BcmDmaSetDescriptor(&ring, 0, 0x1000, 10, 0)));
	ok("claiming from an invalid ring is refused",
	   !BcmDmaClaimSlot(&ring, &(uint16_t){0}));
	eqU32("free slots on an invalid ring is zero, not garbage",
	      BcmDmaFreeSlots(&ring), 0);
	BcmDmaTxSetup(NULL, 0, &ring);
	ok("a NULL bus does not crash", !BcmDmaStopTx(NULL, 0, 0x200));
	eqU32("nor does reading a slot through one",
	      BcmDmaTxCurrentSlot(NULL, 0, &ring), 0);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
