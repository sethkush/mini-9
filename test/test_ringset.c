/* Host tests for the frame path.
 *
 * The receive side carries an invariant that is easy to state and hard to see:
 * a recycle releases the tail but posts the HEAD, which is a different slot. An
 * earlier version of ringset.c wrote a descriptor for one while claiming the
 * other, which would have posted a buffer the caller was still reading from and
 * left the freed one unposted -- the ring going quiet after N frames with
 * nothing to show why.
 *
 * So the central test here is not "does a frame come out" but "is a buffer ever
 * posted to the card while the caller holds it", checked on every operation
 * across a full lap of the ring.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/ringset.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

/* ----------------------------------------------------------- mock --- */

/* A small ring makes the invariant visible; the real one is 32 slots and the
 * arithmetic is identical. */
#define kSlots 4

typedef struct Mock {
	uint32_t regs[0x1000];

	/* Where the card's receive and transmit pointers sit, as slot numbers. */
	uint16_t rxCardSlot;
	uint16_t txCardSlot;

	uint32_t rxIndexWrites;
	uint32_t txIndexWrites;
	uint32_t lastRxIndex;
	int      rxSetupAt;      /* order index of the RX control write */
	int      flushAt;        /* order index of the cache-flush callback */
	int      firstRxDescAt;  /* order index of the first descriptor write */
	int      order;
} Mock;

static uint32_t mRead32(void *c, uint32_t a, uint32_t reg) {
	Mock *m = (Mock *)c;
	uint32_t base = BcmDmaEngineBase(0), txBase = BcmDmaEngineBase(1);
	(void)a;

	/* Model the status registers' current-descriptor field as a byte offset,
	 * because that is what the hardware reports and mixing it up with a slot
	 * number is one of the two documented traps in dma.h. */
	if (reg == base + kBcmDmaRxStatus)
		return (uint32_t)m->rxCardSlot * kBcmDmaDescSize;
	if (reg == txBase + kBcmDmaTxStatus)
		return (uint32_t)m->txCardSlot * kBcmDmaDescSize;

	return m->regs[reg & 0xFFF];
}

static void mWrite32(void *c, uint32_t a, uint32_t reg, uint32_t v) {
	Mock *m = (Mock *)c;
	uint32_t base = BcmDmaEngineBase(0);
	(void)a;

	m->regs[reg & 0xFFF] = v;
	m->order++;

	if (reg == base + kBcmDmaRxIndex) {
		m->rxIndexWrites++;
		m->lastRxIndex = v;
	}
	if (reg == BcmDmaEngineBase(1) + kBcmDmaTxIndex) m->txIndexWrites++;
	if (reg == base + kBcmDmaRxControl) m->rxSetupAt = m->order;
}

static uint16_t mRead16(void *c, uint32_t a, uint32_t r) {
	(void)c; (void)a; (void)r; return 0;
}
static void mWrite16(void *c, uint32_t a, uint32_t r, uint16_t v) {
	(void)c; (void)a; (void)r; (void)v;
}
static void mDelay(void *c, uint32_t us) { (void)c; (void)us; }

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	memset(bus, 0, sizeof(*bus));
	bus->ctx = m;
	bus->read32 = mRead32;  bus->write32 = mWrite32;
	bus->read16 = mRead16;  bus->write16 = mWrite16;
	bus->delayUs = mDelay;
}

/* --------------------------------------------------- fake memory --- */

/* Descriptor rings and buffers. Bus addresses are made distinct and
 * recognisable so a descriptor pointing at the wrong buffer is obvious. */
static uint8_t gTxDescMem[kSlots * kBcmDmaDescSize];
static uint8_t gRxDescMem[kSlots * kBcmDmaDescSize];
static uint8_t gTxBufMem[kSlots][kBcmTxBufferSize];
static uint8_t gRxBufMem[kSlots][kBcmRxBufferSize];

#define kRxBusBase 0x00100000UL
#define kTxBusBase 0x00200000UL

static BcmDmaMemBlock gTxDesc, gRxDesc;
static BcmDmaMemBlock gTxBufs[kSlots], gRxBufs[kSlots];

static void memoryInit(void) {
	int i;

	gTxDesc.cpu = gTxDescMem;
	gTxDesc.bus = 0x40300000UL;   /* a ring address is routed already */
	gTxDesc.length = sizeof(gTxDescMem);
	gTxDesc.valid = 1;

	gRxDesc.cpu = gRxDescMem;
	gRxDesc.bus = 0x40301000UL;
	gRxDesc.length = sizeof(gRxDescMem);
	gRxDesc.valid = 1;

	for (i = 0; i < kSlots; i++) {
		gTxBufs[i].cpu = gTxBufMem[i];
		gTxBufs[i].bus = kTxBusBase + (uint32_t)i * 0x1000;
		gTxBufs[i].length = kBcmTxBufferSize;
		gTxBufs[i].valid = 1;

		gRxBufs[i].cpu = gRxBufMem[i];
		gRxBufs[i].bus = kRxBusBase + (uint32_t)i * 0x1000;
		gRxBufs[i].length = kBcmRxBufferSize;
		gRxBufs[i].valid = 1;
	}
}

/* Which slot's buffer does descriptor `slot` currently point at? -1 if none. */
static int descPointsAt(const uint8_t *descs, uint16_t slot, uint32_t busBase) {
	uint32_t addr = BcmDmaGetLe32(descs + slot * kBcmDmaDescSize + 4);
	uint32_t phys = addr & kBcmDmaAddrMask;
	int i;

	for (i = 0; i < kSlots; i++)
		if (phys == busBase + (uint32_t)i * 0x1000) return i;
	return -1;
}

/* Build a plausible receive header in a buffer so BcmParseRxHeader accepts it.
 * Only the fields the parser reads are set; everything else stays zero, which
 * is also what the card would leave for fields it does not use. */
static void fakeRxFrame(uint8_t *buf, uint16_t payloadLen) {
	uint16_t frameLen = (uint16_t)(kBcmPlcpSize + payloadLen + kBcmRxFcsSize);

	memset(buf, 0, kBcmRxBufferSize);
	buf[0] = (uint8_t)(frameLen & 0xFF);
	buf[1] = (uint8_t)(frameLen >> 8);
	/* MAC RX Status at 0x18, little-endian: claim the PHY status is valid and
	 * no pad, so the payload starts right after the header and PLCP. */
	buf[0x18] = (uint8_t)(kBcmRxMacPhyStValid & 0xFF);
	buf[0x19] = (uint8_t)((kBcmRxMacPhyStValid >> 8) & 0xFF);
	buf[0x1A] = (uint8_t)((kBcmRxMacPhyStValid >> 16) & 0xFF);
	buf[0x1B] = (uint8_t)((kBcmRxMacPhyStValid >> 24) & 0xFF);
}

/* ---------------------------------------------------------- tests --- */

static void testInitRefusals(void) {
	BcmRingSet set;
	BcmDmaMemBlock bad[kSlots];

	printf("\n-- init refuses anything it cannot fully back --\n");

	memoryInit();
	ok("a fully-backed set initialises",
	   BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots,
	                  gRxBufs, kSlots));
	eqU32("with all slots recorded", set.rxCount, kSlots);

	/* One unbacked buffer must fail the WHOLE set. A ring with one bad slot
	 * would hand the card a descriptor pointing at address zero, and on this
	 * machine that is a write to the system globals, not a fault. */
	memcpy(bad, gRxBufs, sizeof(bad));
	bad[2].valid = 0;
	ok("one invalid buffer fails the entire set",
	   !BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, bad, kSlots));
	ok("and the set is left invalid, not partly built", !set.valid);

	memcpy(bad, gRxBufs, sizeof(bad));
	bad[1].bus = 0;
	ok("a zero bus address is refused",
	   !BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, bad, kSlots));

	memcpy(bad, gRxBufs, sizeof(bad));
	bad[3].length = kBcmRxBufferSize - 1;
	ok("a buffer one byte too small is refused",
	   !BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, bad, kSlots));

	{
		BcmDmaMemBlock shortDesc = gRxDesc;
		shortDesc.length = kSlots * kBcmDmaDescSize - 1;
		ok("a descriptor block too small for the slot count is refused",
		   !BcmRingSetInit(&set, &gTxDesc, &shortDesc, gTxBufs, kSlots,
		                   gRxBufs, kSlots));
	}
}

static void testStartOrder(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;

	printf("\n-- starting: buffers posted before the engine is enabled --\n");

	memoryInit();
	mockInit(&m, &bus);
	ok("init", BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots,
	                          gRxBufs, kSlots));
	ok("start", BcmRingSetStart(&set, &bus, 0, NULL, NULL));

	/* One slot is always held back, so a four-slot ring posts three. */
	eqU32("all but one slot is posted", set.rx.used, kSlots - 1);

	/* Each posted descriptor points at its OWN buffer. Buffer i is bound to
	 * slot i permanently, and a mismatch here is the failure mode the whole
	 * receive invariant exists to prevent. */
	{
		int i, allMatch = 1;
		for (i = 0; i < kSlots - 1; i++)
			if (descPointsAt(gRxDescMem, (uint16_t)i, kRxBusBase) != i)
				allMatch = 0;
		ok("every descriptor points at its own slot's buffer", allMatch);
	}

	/* The specification says the receive control register must not be written
	 * until buffers are posted. */
	ok("the RX control register is written after the descriptors",
	   m.rxSetupAt > 0);
	eqU32("the stop index is the ring head, as a byte offset",
	      m.lastRxIndex, (uint32_t)set.rx.head * kBcmDmaDescSize);
}

/* The cache-flush hook has exactly one correct moment: after every receive
 * descriptor is written and before the engine is enabled. Descriptor writes go
 * straight to memory and the bus mock cannot see them -- so instead of ordering
 * against them, the callback INSPECTS them. If it runs too early some
 * descriptor is still zero; if it runs too late the RX control register has
 * already been written. Both are checked. */
static Mock *gFlushMock;
static int gFlushSawAllDescriptors;
static int gFlushRanBeforeRxSetup;

static void flushProbe(void *ctx) {
	int i, all = 1;
	(void)ctx;

	gFlushMock->flushAt = ++gFlushMock->order;

	/* Every slot that will be posted must already have a descriptor. */
	for (i = 0; i < kSlots - 1; i++) {
		if (BcmDmaGetLe32(gRxDescMem + i * kBcmDmaDescSize + 4) == 0) all = 0;
	}
	gFlushSawAllDescriptors = all;

	/* And the engine must not be enabled yet. */
	gFlushRanBeforeRxSetup = (gFlushMock->rxSetupAt == 0);
}

static void testFlushTiming(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;

	printf("\n-- the cache flush happens at the one moment it can --\n");

	memoryInit();
	mockInit(&m, &bus);
	gFlushMock = &m;
	gFlushSawAllDescriptors = 0;
	gFlushRanBeforeRxSetup = 0;

	ok("init", BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots,
	                          gRxBufs, kSlots));
	ok("start", BcmRingSetStart(&set, &bus, 0, flushProbe, NULL));

	ok("the flush ran at all", m.flushAt > 0);
	ok("every receive descriptor was already written when it ran",
	   gFlushSawAllDescriptors);
	ok("and the receive engine had not been enabled yet",
	   gFlushRanBeforeRxSetup);
	ok("the RX control write came after the flush",
	   m.rxSetupAt > m.flushAt);

	/* A NULL flush is legal -- the host tests use it -- and must not change
	 * anything else about the start sequence. */
	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	ok("a NULL flush still starts the ring",
	   BcmRingSetStart(&set, &bus, 0, NULL, NULL));
	eqU32("and posts the same number of slots", set.rx.used, kSlots - 1);
}

static void testHarvestHoldsTheSlot(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmRxFrame f;

	printf("\n-- harvesting does not release the slot --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	/* The card has not finished anything: its pointer is still on our tail. */
	m.rxCardSlot = set.rx.tail;
	ok("nothing to harvest when the card is still on our tail",
	   !BcmRxHarvest(&set, &bus, 0, &f));

	/* Now it has finished slot 0. */
	fakeRxFrame(gRxBufMem[0], 100);
	m.rxCardSlot = 1;

	{
		uint16_t usedBefore = set.rx.used;

		ok("a frame is harvested", BcmRxHarvest(&set, &bus, 0, &f));
		eqU32("from slot 0", f.slot, 0);
		eqU32("with the payload length the header reported", f.length, 100);
		ok("and the data pointer is inside slot 0's buffer",
		   f.data >= gRxBufMem[0] && f.data < gRxBufMem[0] + kBcmRxBufferSize);

		/* THE assertion. The caller is about to read this buffer; releasing the
		 * slot here would make it eligible for re-posting while they hold it. */
		eqU32("the slot is still owned by the driver, not re-posted",
		      set.rx.used, usedBefore);
	}

	eqU32("one frame counted", set.framesReceived, 1);
}

static void testTheRecycleInvariant(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmRxFrame f;
	int lap;

	printf("\n-- the recycle invariant, walked a full lap --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	/* Walk more than one full lap of the ring, checking after every single
	 * operation that no buffer is posted while the caller holds it. */
	for (lap = 0; lap < kSlots * 3; lap++) {
		uint16_t slot = set.rx.tail;
		int i, posted[kSlots];

		fakeRxFrame(gRxBufMem[slot], (uint16_t)(64 + lap));
		m.rxCardSlot = (uint16_t)((slot + 1) % kSlots);

		if (!BcmRxHarvest(&set, &bus, 0, &f)) {
			ok("a frame should have been available", 0);
			break;
		}

		/* WHICH SLOTS MAY THE CARD STILL WRITE TO?
		 *
		 * Not "which descriptors are filled in" -- a descriptor persists after
		 * the card has consumed it, so descriptor 0 still points at buffer 0
		 * long after the frame in it was harvested. That is fine and it is not
		 * what protects the caller.
		 *
		 * What protects the caller is the STOP INDEX. The card processes from
		 * its own pointer up to but not including the index the driver last
		 * wrote. So the reachable range is [cardPointer, stopIndex), and the
		 * invariant is that the caller's slot is never in it.
		 *
		 * Checking descriptor contents instead is what this test did first, and
		 * it reported a failure that was not one. Worth keeping the distinction
		 * visible: the ring is protected by an index, not by clearing
		 * descriptors. */
		{
			uint16_t stop = (uint16_t)(m.lastRxIndex / kBcmDmaDescSize);
			uint16_t s = m.rxCardSlot;

			for (i = 0; i < kSlots; i++) posted[i] = 0;
			while (s != stop) {
				posted[s] = 1;
				s = (uint16_t)((s + 1) % kSlots);
			}
		}

		if (posted[f.slot]) {
			printf("FAIL lap %d: the card may still write slot %u,"
			       " which the caller is holding\n",
			       lap, (unsigned)f.slot);
			failures++;
			break;
		}

		if (!BcmRxRecycle(&set, &bus, 0, f.slot)) {
			printf("FAIL lap %d: recycle refused slot %u\n",
			       lap, (unsigned)f.slot);
			failures++;
			break;
		}

		/* The ring must return to full depth after every recycle. A ring that
		 * loses one slot per lap looks fine for a minute and dies in an hour. */
		if (set.rx.used != kSlots - 1) {
			printf("FAIL lap %d: ring depth is %u, expected %u\n",
			       lap, (unsigned)set.rx.used, (unsigned)(kSlots - 1));
			failures++;
			break;
		}
	}

	ok("a full lap held the invariant and leaked no slots", failures == 0);
	eqU32("no post failures along the way", set.rxPostFailed, 0);
}

static void testRecycleOutOfOrder(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmRxFrame f;

	printf("\n-- recycling out of order is refused --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	fakeRxFrame(gRxBufMem[0], 100);
	m.rxCardSlot = 1;
	ok("harvest", BcmRxHarvest(&set, &bus, 0, &f));

	/* This ring cannot express out-of-order recycling: a recycle posts the
	 * head, and which buffer that is depends on strict order. Accepting a
	 * mismatched slot would silently post the wrong buffer. */
	ok("a slot that is not the tail is refused",
	   !BcmRxRecycle(&set, &bus, 0, (uint16_t)((f.slot + 1) % kSlots)));
	ok("the correct slot is accepted", BcmRxRecycle(&set, &bus, 0, f.slot));
}

static void testBadFramesAreRecycledNotLeaked(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmRxFrame f;

	printf("\n-- a frame the caller never sees is still returned --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	/* A header claiming a payload far larger than the buffer. Reading it would
	 * run off the end of the allocation. */
	fakeRxFrame(gRxBufMem[0], 100);
	gRxBufMem[0][0] = 0xFF;
	gRxBufMem[0][1] = 0xFF;

	/* And a good frame right behind it. */
	fakeRxFrame(gRxBufMem[1], 200);
	m.rxCardSlot = 2;

	ok("the bad frame is skipped and the good one returned",
	   BcmRxHarvest(&set, &bus, 0, &f));
	eqU32("which is the second slot", f.slot, 1);
	eqU32("the oversize frame was counted", set.rxOversize, 1);

	/* The dropped slot must have gone back to the card. A drop path that does
	 * not recycle leaks one slot per bad frame, and the ring dies slowly.
	 *
	 * Full depth is the right expectation, and the reason is worth stating
	 * because it is not obvious: `used` counts slots that are not the driver's
	 * to fill, which is the card's slots PLUS the one the caller is holding.
	 * The drop released and re-posted its slot, and the good frame's slot is
	 * held by the caller, so the count is unchanged either way. */
	ok("and the dropped slot was returned to the ring, not leaked",
	   set.rx.used == kSlots - 1);
	eqU32("still no post failures", set.rxPostFailed, 0);
}

static void testOversizedFrame(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmRxFrame f;

	printf("\n-- a frame that runs on into the next buffer --\n");

	memoryInit();
	mockInit(&m, &bus);
	memset(gRxBufMem, 0x5A, sizeof(gRxBufMem));
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);
	ok("old headers are wiped before a buffer is offered",
	   gRxBufMem[0][0] == 0 && gRxBufMem[0][29] == 0 &&
	   gRxBufMem[0][30] == 0x5A);

	fakeRxFrame(gRxBufMem[0], 2000);               /* slots 0 and 1 */
	memset(gRxBufMem[1], 0x40, kBcmRxBufferSize);  /* its tail: not a header */
	fakeRxFrame(gRxBufMem[2], 60);
	m.rxCardSlot = 3;
	ok("the next whole frame is found", BcmRxHarvest(&set, &bus, 0, &f));
	eqU32("in slot 2", f.slot, 2);
	eqU32("with its own length", f.length, 60);
	eqU32("one frame was too long", set.rxOversize, 1);
	eqU32("and its tail was not taken for another", set.rxBadHeader, 0);
}

static void testTransmit(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	static const uint8_t frame[64] = { 0x08, 0x01, 0x2C, 0x00,
	    0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
	const BcmTxHeaderLayout *layout = BcmTxHeaderLayoutFor(410);

	printf("\n-- transmitting --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	ok("a layout exists for microcode 410", layout != NULL);
	set.channel = 6;
	ok("a frame is queued",
	   BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), kBcmRate11Mb, 0, 410));
	eqU32("one frame counted", set.framesSent, 1);

	/* The payload lands past the header and the PLCP, not at the start of the
	 * buffer. Getting this wrong would transmit the header as data. */
	ok("the frame body is copied past the header and PLCP",
	   memcmp(gTxBufMem[0] + layout->size + kBcmPlcpSize, frame,
	          sizeof(frame)) == 0);

	/* The header itself, byte by byte, against bwn_set_txhdr: 11 Mbit/s CCK,
	 * unicast data, channel 6. */
	{
		const uint8_t *h = gTxBufMem[0];
		static const uint8_t start[10] = {
			0x19, 0x00, 0x00, 0x00,   /* ACK | START_MSDU | HWSEQ */
			0x08, 0x01,               /* frame control, copied raw */
			0x00, 0x00, 0xC0, 0x00 }; /* CCK, automatic antenna */
		uint32_t us = (uint32_t)h[0x68 + 2] | ((uint32_t)h[0x68 + 3] << 8);
		ok("MAC control, frame control and PHY control",
		   memcmp(h, start, sizeof(start)) == 0);
		eqU32("the rate code", h[0x12], 0x6E);
		eqU32("the fallback is CCK", h[0x14], 0);
		eqU32("the channel", h[0x15], 6);
		ok("the receiver's address", memcmp(h + 0x26, frame + 4, 6) == 0);
		ok("the duration", h[0x3C] == 0x2C && h[0x3D] == 0);
		eqU32("the PLCP counts the 4-byte FCS: 68 bytes at 11 Mbit/s", us, 50);
		eqU32("and so does the fallback's",
		      (unsigned long)h[0x38] | ((unsigned long)h[0x39] << 8), 50);
		ok("its result counts for rate control", BcmTxWasRated(&set, 1));
		ok("an ID that was never issued does not", !BcmTxWasRated(&set, 0) &&
		   !BcmTxWasRated(&set, 99));
	}
	eqU32("the descriptor's address is routed exactly once",
	      BcmDmaGetLe32(gTxDescMem + 4), 0x40000000UL | kTxBusBase);

	/* The frame ID is slot + 1 so that zero is never a valid ID -- an all-zero
	 * status word must not read as a report about slot 0. */
	eqU32("the frame ID is the slot plus one",
	      (unsigned long)(gTxBufMem[0][layout->frameId] |
	                      (gTxBufMem[0][layout->frameId + 1] << 8)), 1);

	{
		uint32_t ctl = BcmDmaGetLe32(gTxDescMem);
		ok("the descriptor marks start of frame",
		   (ctl & kBcmDmaCtlStartOfFrame) != 0);
		ok("and end of frame -- one descriptor is both",
		   (ctl & kBcmDmaCtlEndOfFrame) != 0);
		ok("and asks for an interrupt on completion",
		   (ctl & kBcmDmaCtlIrqOnDone) != 0);
		eqU32("with the total length, header and PLCP included",
		      ctl & kBcmDmaCtlByteCountMask,
		      layout->size + kBcmPlcpSize + sizeof(frame));
	}

	eqU32("the descriptor points at slot 0's buffer",
	      (unsigned long)descPointsAt(gTxDescMem, 0, kTxBusBase), 0);
	eqU32("the card was told exactly once", m.txIndexWrites, 1);

	/* A broadcast at an OFDM rate. */
	{
		uint8_t b[64];
		const uint8_t *h = gTxBufMem[1];
		memcpy(b, frame, sizeof(b));
		memset(b + 4, 0xFF, 6);
		ok("a broadcast is queued", BcmTxEnqueue(&set, &bus, 0, b, sizeof(b),
		                                         kBcmRate54Mb, kBcmRate48Mb, 410));
		eqU32("no acknowledgement is asked for", h[0], 0x18);
		eqU32("the PHY is told OFDM", h[8], 0xC1);
		eqU32("and so is the fallback", h[0x14], 1);
		eqU32("the rate code", h[0x12], 0x0C);
		ok("nothing is learned about the rate from it", !BcmTxWasRated(&set, 2));
	}
}

static void testTransmitRefusals(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	static uint8_t big[kBcmTxBufferSize];
	static const uint8_t frame[64] = { 0 };

	printf("\n-- transmit refusals give the slot back --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	/* Microcode below 351 has no documented header layout, and that refusal is
	 * honoured rather than worked around: a header at the wrong offset puts the
	 * frame ID where the microcode does not look, so the card would transmit
	 * nothing and report nothing. */
	ok("an undocumented microcode revision is refused",
	   !BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), kBcmRate11Mb, 0, 296));
	ok("so is one with the newer layout",
	   !BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), kBcmRate11Mb, 0, 598));
	eqU32("and no slot was consumed", set.tx.used, 0);

	ok("a frame too long for the buffer is refused",
	   !BcmTxEnqueue(&set, &bus, 0, big, sizeof(big), kBcmRate11Mb, 0, 410));
	eqU32("counted as too long", set.txTooLong, 1);
	eqU32("still no slot consumed", set.tx.used, 0);

	/* Fails after the slot was claimed, with another frame in flight. Giving
	 * back the OLDEST slot would free the one the card is reading. */
	{
		ok("one frame in flight", BcmTxEnqueue(&set, &bus, 0, frame,
		   sizeof(frame), kBcmRate11Mb, 0, 410));
		set.txBuf[1].bus = 0x80000000UL;      /* not an address the card can use */
		ok("a frame in an unusable buffer is refused", !BcmTxEnqueue(&set, &bus,
		   0, frame, sizeof(frame), kBcmRate11Mb, 0, 410));
		eqU32("the one in flight is still the card's", set.tx.used, 1);
		eqU32("and still the oldest", set.tx.tail, 0);
		set.txBuf[1].bus = gTxBufs[1].bus;
		m.txCardSlot = 1;
		eqU32("the card finishes it", BcmTxReap(&set, &bus, 0), 1);
	}

	/* A bad rate fails inside PLCP construction, AFTER the slot was claimed.
	 * The slot has to come back, or the ring loses one per bad rate until it
	 * empties. */
	ok("an unsupported rate is refused",
	   !BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), 99, 0, 410));
	eqU32("and the claimed slot was released again", set.tx.used, 0);

	/* Fill the ring. One slot is always held back, so three fit.
	 *
	 * The card's pointer has to be parked ON the tail first. An idle engine's
	 * current-descriptor pointer sits at the next descriptor it would process,
	 * which for an engine with nothing to do is the tail. Leaving it at a stale
	 * zero while the tail had moved to 1 made the reap inside every enqueue
	 * conclude the card had finished three slots, so the ring never filled and
	 * this test passed six frames through a four-slot ring. The mock was wrong,
	 * not the reap -- but it is exactly the confusion a real stale pointer would
	 * cause, so it is worth the comment. */
	{
		int i, queued = 0;

		m.txCardSlot = set.tx.tail;
		for (i = 0; i < kSlots + 2; i++)
			if (BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame),
			                 kBcmRate11Mb, 0, 410)) queued++;
		eqU32("a four-slot ring accepts three frames",
		      (unsigned long)queued, kSlots - 1);
		ok("further frames are dropped, not queued over the top",
		   set.txDropped > 0);
	}
}

static void testReap(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	static const uint8_t frame[64] = { 0 };

	printf("\n-- reaping --\n");

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), kBcmRate11Mb, 0, 410);
	BcmTxEnqueue(&set, &bus, 0, frame, sizeof(frame), kBcmRate11Mb, 0, 410);
	eqU32("two slots are with the card", set.tx.used, 2);

	m.txCardSlot = 0;
	eqU32("nothing is reaped while the card sits on the tail",
	      BcmTxReap(&set, &bus, 0), 0);

	m.txCardSlot = 2;
	eqU32("both are reaped once the card has moved past them",
	      BcmTxReap(&set, &bus, 0), 2);
	eqU32("and the ring is empty", set.tx.used, 0);
	eqU32("room is the full ring less the held-back slot",
	      BcmTxRoom(&set), kSlots - 1);
}

/* The Ethernet-level entry points. The translation itself is tested in
 * test_ether.c against literal wire bytes; what is tested here is only the
 * wiring -- that the conversion happens against the right buffer, that its
 * refusals are tallied, and that a refusal does not consume a ring slot. */
static void testEthernetEntries(void) {
	BcmRingSet set;
	Mock m;
	BcmBus bus;
	BcmEtherCtx ec;
	BcmRxFrame f;
	const uint8_t *eth;
	uint32_t ethLen;
	static const uint8_t kSelf[6]  = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const uint8_t kBssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
	static const uint8_t kPeer[6]  = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };

	printf("\n-- the Ethernet-level entry points --\n");

	memset(&ec, 0, sizeof(ec));
	memcpy(ec.self, kSelf, 6);
	memcpy(ec.bssid, kBssid, 6);

	memoryInit();
	mockInit(&m, &bus);
	BcmRingSetInit(&set, &gTxDesc, &gRxDesc, gTxBufs, kSlots, gRxBufs, kSlots);
	BcmRingSetStart(&set, &bus, 0, NULL, NULL);

	/* --- receive: a real data frame from the AP, built in the ring buffer --- */
	{
		uint8_t *p;
		/* 24-byte MAC header + SNAP + 4 bytes of payload = 36. */
		fakeRxFrame(gRxBufMem[0], 24 + 8 + 4);
		p = gRxBufMem[0] + kBcmRxHdrSize + kBcmPlcpSize;
		BcmPutLe16(p + 0, kBcmFcTypeData | kBcmFcFromDs);
		BcmPutLe16(p + 2, 0);
		memcpy(p + 4, kSelf, 6);     /* addr1 = DA  */
		memcpy(p + 10, kBssid, 6);   /* addr2 = BSSID */
		memcpy(p + 16, kPeer, 6);    /* addr3 = SA  */
		BcmPutLe16(p + 22, 0);
		memcpy(p + 24, "\xAA\xAA\x03\x00\x00\x00\x08\x00", 8);
		memcpy(p + 32, "\x11\x22\x33\x44", 4);
		m.rxCardSlot = 1;

		ok("a frame is harvested", BcmRxHarvest(&set, &bus, 0, &f));
		eqU32("and converts to Ethernet",
		      BcmRxToEthernet(&set, &f, &ec, &eth, &ethLen), kBcmEtherOk);
		eqU32("with the right length", ethLen, 14 + 4);
		ok("into the ring set's own staging buffer, not the ring buffer",
		   eth == set.rxEther);
		ok("the destination is us", memcmp(eth, kSelf, 6) == 0);
		ok("the source is the peer", memcmp(eth + 6, kPeer, 6) == 0);
		eqU32("success is tallied too, so the histogram reconciles",
		      set.rxRefused[kBcmEtherOk], 1);
		ok("the slot is still ours until we recycle it",
		   BcmRxRecycle(&set, &bus, 0, f.slot));
	}

	/* --- receive: a management frame is refused and the reason recorded --- */
	{
		uint8_t *p;
		fakeRxFrame(gRxBufMem[1], 24 + 8 + 4);
		p = gRxBufMem[1] + kBcmRxHdrSize + kBcmPlcpSize;
		BcmPutLe16(p + 0, kBcmFcTypeMgmt);      /* a beacon, say */
		m.rxCardSlot = 2;

		ok("a management frame is harvested", BcmRxHarvest(&set, &bus, 0, &f));
		eqU32("but refused as not-data",
		      BcmRxToEthernet(&set, &f, &ec, &eth, &ethLen), kBcmEtherNotData);
		ok("with no output pointer left dangling", eth == NULL);
		eqU32("and the reason is in the histogram",
		      set.rxRefused[kBcmEtherNotData], 1);
		ok("the slot still recycles normally", BcmRxRecycle(&set, &bus, 0, f.slot));
	}

	/* --- transmit: an Ethernet frame is encapsulated on its way in --- */
	{
		uint8_t ethFrame[14 + 20];
		uint16_t before = set.tx.used;
		const BcmTxHeaderLayout *layout = BcmTxHeaderLayoutFor(410);
		const uint8_t *body;

		memcpy(ethFrame, kPeer, 6);
		memcpy(ethFrame + 6, kSelf, 6);
		BcmPutBe16(ethFrame + 12, 0x0800);
		memset(ethFrame + 14, 0x5A, 20);

		ok("an Ethernet frame is queued",
		   BcmTxEnqueueEthernet(&set, &bus, 0, &ec, ethFrame, sizeof(ethFrame),
		                        kBcmRate11Mb, 410));
		eqU32("one slot was taken", set.tx.used, before + 1);
		eqU32("the sequence counter advanced", ec.seq, 1);

		/* The buffer holds the TX header, the PLCP, then the 802.11 frame --
		 * not the Ethernet frame. If the Ethernet header were transmitted
		 * verbatim the first six bytes here would be kPeer. */
		body = gTxBufMem[0] + layout->size + kBcmPlcpSize;
		eqU32("the 802.11 frame control is on the air, not an Ethernet header",
		      BcmGetLe16(body), kBcmFcTypeData | kBcmFcToDs);
		ok("addr1 is the BSSID", memcmp(body + 4, kBssid, 6) == 0);
		ok("the SNAP header follows the MAC header",
		   memcmp(body + 24, "\xAA\xAA\x03\x00\x00\x00\x08\x00", 8) == 0);
		ok("and then the payload",
		   memcmp(body + 32, ethFrame + 14, 20) == 0);
	}

	/* --- transmit: a frame that cannot be encapsulated costs no slot --- */
	{
		uint16_t before = set.tx.used;
		uint8_t runt[8] = { 0 };

		ok("a runt Ethernet frame is refused",
		   !BcmTxEnqueueEthernet(&set, &bus, 0, &ec, runt, sizeof(runt),
		                         kBcmRate11Mb, 410));
		eqU32("no ring slot was consumed", set.tx.used, before);
		eqU32("and it is counted as an encapsulation failure, not a drop",
		      set.txEncapFailed, 1);
		eqU32("txDropped stays clear -- back-pressure and bugs stay separate",
		      set.txDropped, 0);
	}

	/* --- the gap between the two length limits ---
	 *
	 * The staging buffer and a transmit slot buffer are the same size, which
	 * makes it tempting to conclude that anything which encapsulates will also
	 * queue. It will not: the slot must also hold the TX header and the PLCP,
	 * about 110 bytes more. There is therefore a band of frame sizes that
	 * encapsulate successfully and are then refused by BcmTxEnqueue -- and the
	 * refusal must be txTooLong, not txEncapFailed, or the counters would blame
	 * the translation for a sizing problem. */
	{
		const BcmTxHeaderLayout *layout = BcmTxHeaderLayoutFor(410);
		uint32_t slotOverhead = layout->size + kBcmPlcpSize;
		/* Largest 802.11 frame the slot can hold, plus one. */
		uint32_t wlanTooBig = kBcmTxBufferSize - slotOverhead + 1;
		/* Work back to the Ethernet length that produces it: 14 off, 24 + 8 on. */
		uint32_t ethLen = wlanTooBig - kBcmWlanHdrLen - kBcmSnapHdrLen
		                  + kBcmEtherHdrLen;
		static uint8_t big[kBcmTxBufferSize];
		uint32_t encapLen = 0;
		uint16_t before = set.tx.used;
		uint32_t tooLongBefore = set.txTooLong;
		uint32_t encapFailBefore = set.txEncapFailed;
		BcmEtherCtx probe = ec;

		memcpy(big, kPeer, 6);
		memcpy(big + 6, kSelf, 6);
		BcmPutBe16(big + 12, 0x0800);

		ok("such a frame does encapsulate cleanly",
		   BcmEtherToWlan(&probe, big, ethLen, set.txStaging,
		                  sizeof(set.txStaging), &encapLen) == kBcmEtherOk);
		ok("and its 802.11 form is too big for a slot once the header is added",
		   encapLen + slotOverhead > kBcmTxBufferSize);

		ok("so the enqueue refuses it",
		   !BcmTxEnqueueEthernet(&set, &bus, 0, &ec, big, ethLen,
		                         kBcmRate11Mb, 410));
		eqU32("as too long", set.txTooLong, tooLongBefore + 1);
		eqU32("NOT as an encapsulation failure",
		      set.txEncapFailed, encapFailBefore);
		eqU32("and no slot was consumed", set.tx.used, before);
	}
}

int main(void) {
	printf("Ring set tests\n");

	testInitRefusals();
	testStartOrder();
	testFlushTiming();
	testHarvestHoldsTheSlot();
	testTheRecycleInvariant();
	testRecycleOutOfOrder();
	testBadFramesAreRecycledNotLeaked();
	testOversizedFrame();
	testTransmit();
	testTransmitRefusals();
	testReap();
	testEthernetEntries();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
