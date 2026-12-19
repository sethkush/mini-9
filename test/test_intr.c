/* Host tests for interrupt acknowledgement.
 *
 * The top half is the one piece of this driver that runs at hardware interrupt
 * level on a machine with no memory protection and no debugger, and it is not
 * observable when it goes wrong -- a lost interrupt looks like a card that
 * stopped, and a wrongly-claimed interrupt looks like a fault in someone
 * else's driver. So the sequence is asserted against a recorded access log
 * rather than by reading the code back.
 *
 * The three properties that matter, in order:
 *   1. An interrupt that is not ours changes NOTHING.
 *   2. The acknowledge writes back exactly what was read, never all-ones.
 *   3. The acknowledge happens before the mask is closed, and both happen
 *      before the caller is told to do any work.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/intr.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lx)\n", what, got);
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

/* ----------------------------------------------------------- mock --- */

typedef enum { kRead, kWrite } AccessKind;

typedef struct Access {
	AccessKind kind;
	uint32_t   reg;
	uint32_t   val;
} Access;

#define kMaxLog 64

typedef struct Mock {
	uint32_t regs[0x1000];
	Access   log[kMaxLog];
	uint32_t n;

	/* Set to make a register read back all-ones once, to model a card that
	 * vanished between two reads. */
	uint32_t deadReg;
	int      deadArmed;
} Mock;

static uint32_t mRead32(void *c, uint32_t a, uint32_t reg) {
	Mock *m = (Mock *)c;
	uint32_t v;
	(void)a;

	if (m->deadArmed && reg == m->deadReg) v = 0xFFFFFFFFUL;
	else                                   v = m->regs[reg & 0xFFF];

	if (m->n < kMaxLog) {
		m->log[m->n].kind = kRead;
		m->log[m->n].reg = reg;
		m->log[m->n].val = v;
		m->n++;
	}
	return v;
}

static void mWrite32(void *c, uint32_t a, uint32_t reg, uint32_t v) {
	Mock *m = (Mock *)c;
	(void)a;

	/* The reason registers are write-one-to-clear. Modelling them as plain
	 * storage has already produced one false pass in this project (see the note
	 * in core80211.c about starting the PSM), so they are modelled properly
	 * here from the start. */
	if (reg == kBcmIntrGenReason || reg == kBcmIntrDmaReason(0))
		m->regs[reg & 0xFFF] &= ~v;
	else
		m->regs[reg & 0xFFF] = v;

	if (m->n < kMaxLog) {
		m->log[m->n].kind = kWrite;
		m->log[m->n].reg = reg;
		m->log[m->n].val = v;
		m->n++;
	}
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

/* Index of the first access matching kind+reg, or -1. */
static int find(const Mock *m, AccessKind kind, uint32_t reg) {
	uint32_t i;
	for (i = 0; i < m->n; i++)
		if (m->log[i].kind == kind && m->log[i].reg == reg) return (int)i;
	return -1;
}

static int countWrites(const Mock *m, uint32_t reg) {
	uint32_t i;
	int n = 0;
	for (i = 0; i < m->n; i++)
		if (m->log[i].kind == kWrite && m->log[i].reg == reg) n++;
	return n;
}

/* ---------------------------------------------------------- tests --- */

static void testNotOurs(void) {
	Mock m;
	BcmBus bus;
	BcmIntrState st;

	printf("\n-- an interrupt that is not ours --\n");

	/* A bit is set in the reason register, but not one we asked about. On a
	 * shared line this is the common case. */
	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrTbtt;
	ok("a reason outside our mask is not ours",
	   !BcmIntrAcknowledge(&bus, 0, kBcm80211IntrDma, &st));
	ok("and it is not reported as a dead bus", !st.deadBus);

	/* THE assertion. Nothing may be written: no acknowledge, no mask change.
	 * Acknowledging someone else's interrupt clears a latch they were going to
	 * read, and closing our mask on their interrupt turns ours off for good. */
	eqU32("nothing at all was written",
	      (unsigned long)countWrites(&m, kBcmIntrGenReason)
	          + countWrites(&m, kBcmIntrGenMask)
	          + countWrites(&m, kBcmIntrDmaReason(0)), 0);

	/* A completely idle card. */
	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = 0;
	ok("an empty reason register is not ours",
	   !BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st));

	/* A card that is gone. All-ones is not a reason word, and claiming this
	 * interrupt would starve whatever device actually raised it. */
	mockInit(&m, &bus);
	m.deadReg = kBcmIntrGenReason;
	m.deadArmed = 1;
	ok("an all-ones reason register is not ours",
	   !BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st));
	ok("and it IS reported as a dead bus, distinctly", st.deadBus);
	eqU32("still nothing written",
	      (unsigned long)countWrites(&m, kBcmIntrGenReason)
	          + countWrites(&m, kBcmIntrGenMask), 0);
}

static void testAcknowledgeExactly(void) {
	Mock m;
	BcmBus bus;
	BcmIntrState st;

	printf("\n-- acknowledging exactly what was read --\n");

	mockInit(&m, &bus);
	/* Two bits we want, plus one we do not. */
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma | kBcmIntrMacTxError |
	                            kBcm80211IntrTbtt;
	m.regs[kBcmIntrDmaReason(0)] = kBcmDmaIrqRxDone;

	ok("it is ours", BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st));
	eqU32("the reported reason is masked to what we asked for",
	      st.general, kBcm80211IntrDma | kBcmIntrMacTxError);

	{
		int ack = find(&m, kWrite, kBcmIntrGenReason);
		ok("the reason register was acknowledged", ack >= 0);
		eqU32("with exactly the bits that were read, masked",
		      m.log[ack].val, kBcm80211IntrDma | kBcmIntrMacTxError);

		/* Writing all-ones would be the obvious shortcut and it is a bug: bits
		 * arriving between the read and the write would be cleared without ever
		 * having been seen. On the receive path that is a frame in the ring
		 * that nobody is told about, and a driver waiting forever for an
		 * interrupt that already happened. */
		ok("NOT all-ones -- that would clear unseen bits",
		   m.log[ack].val != 0xFFFFFFFFUL);

		/* The unmasked bit must survive: it belongs to a source we did not ask
		 * about, and clearing it would discard someone else's event. */
		ok("a reason bit outside our mask is left latched",
		   (m.regs[kBcmIntrGenReason] & kBcm80211IntrTbtt) != 0);
	}

	eqU32("the DMA reason was acknowledged too",
	      m.log[find(&m, kWrite, kBcmIntrDmaReason(0))].val, kBcmDmaIrqRxDone);
	eqU32("and reported", st.dma[0], kBcmDmaIrqRxDone);
	ok("receive-done is not fatal", !st.fatal);
}

static void testOrdering(void) {
	Mock m;
	BcmBus bus;
	BcmIntrState st;
	int readReason, ackReason, closeMask;

	printf("\n-- ordering --\n");

	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma;
	m.regs[kBcmIntrDmaReason(0)] = kBcmDmaIrqRxDone;
	(void)BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st);

	readReason = find(&m, kRead, kBcmIntrGenReason);
	ackReason  = find(&m, kWrite, kBcmIntrGenReason);
	closeMask  = find(&m, kWrite, kBcmIntrGenMask);

	ok("the reason is read first", readReason >= 0);
	ok("acknowledged after being read", ackReason > readReason);

	/* The mask is closed AFTER the acknowledge. The other order would leave a
	 * window in which the card can re-raise an interrupt that is then masked
	 * off unacknowledged -- the line stays asserted and the machine spins. */
	ok("the mask is closed after the acknowledge", closeMask > ackReason);
	eqU32("and it is closed to zero", m.log[closeMask].val, 0);
	eqU32("the mask is written exactly once",
	      (unsigned long)countWrites(&m, kBcmIntrGenMask), 1);
}

static void testFatalDma(void) {
	Mock m;
	BcmBus bus;
	BcmIntrState st;

	printf("\n-- fatal versus recoverable DMA errors --\n");

	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma;
	m.regs[kBcmIntrDmaReason(0)] = kBcmDmaIrqFatalMask & 0x00000400UL;
	ok("it is ours", BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st));
	ok("a fatal bit is reported as fatal", st.fatal);

	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma;
	m.regs[kBcmIntrDmaReason(1)] = 0x00000800UL;
	ok("an error on the transmit engine is seen too",
	   BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st) && st.fatal);
	eqU32("and acknowledged", m.log[find(&m, kWrite, kBcmIntrDmaReason(1))].val,
	      0x800);

	/* Descriptor underflow means the driver was too slow to post buffers, not
	 * that the engine broke. Treating it as fatal would reset the engine every
	 * time the machine was briefly busy. */
	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma;
	m.regs[kBcmIntrDmaReason(0)] = kBcmDmaIrqRxDescUnderflow;
	(void)BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st);
	ok("descriptor underflow is NOT fatal", !st.fatal);
	ok("but it is reported", (st.dma[0] & kBcmDmaIrqRxDescUnderflow) != 0);

	ok("the fatal test agrees when called directly",
	   BcmIntrDmaIsFatal(kBcmDmaIrqFatalMask));
	ok("and on a clean word", !BcmIntrDmaIsFatal(0));
	ok("and on receive-done alone", !BcmIntrDmaIsFatal(kBcmDmaIrqRxDone));
}

static void testDmaRegisterGoneMidHandler(void) {
	Mock m;
	BcmBus bus;
	BcmIntrState st;

	printf("\n-- the card vanishing between two reads --\n");

	/* The general register answers, the DMA one reads all-ones. The interrupt
	 * IS ours and still has to be acknowledged; what must not happen is
	 * inventing fatal DMA bits out of a floating bus and resetting an engine
	 * that was fine. */
	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = kBcm80211IntrDma;
	m.deadReg = kBcmIntrDmaReason(0);
	m.deadArmed = 1;

	ok("still ours", BcmIntrAcknowledge(&bus, 0, kBcmIntrWanted, &st));
	eqU32("no DMA reason is invented from a floating bus", st.dma[0], 0);
	ok("and nothing is called fatal", !st.fatal);
	eqU32("the DMA reason register is not written either",
	      (unsigned long)countWrites(&m, kBcmIntrDmaReason(0)), 0);
	ok("the general reason was still acknowledged",
	   find(&m, kWrite, kBcmIntrGenReason) >= 0);
}

static void testEnableDisable(void) {
	Mock m;
	BcmBus bus;
	int clearReason, setMask;

	printf("\n-- enabling and disabling --\n");

	mockInit(&m, &bus);
	m.regs[kBcmIntrGenReason] = 0xFFFFFFFFUL;   /* a pile of stale latches */
	BcmIntrEnable(&bus, 0, kBcmIntrWanted, kBcmDmaIrqMaskEngine0,
	              kBcmDmaIrqMaskTxOnly);
	eqU32("the transmit engine reports errors", m.regs[kBcmIntrDmaMask(1)],
	      kBcmDmaIrqMaskTxOnly);

	clearReason = find(&m, kWrite, kBcmIntrGenReason);
	setMask = find(&m, kWrite, kBcmIntrGenMask);

	/* Stale reasons are cleared before the mask opens. Here all-ones IS the
	 * right value to write -- nothing has been read that could be lost, and
	 * the point is to discard everything latched since reset, including the MAC
	 * Suspended bit that starting the microcode raises. */
	ok("stale latches are cleared first", clearReason >= 0);
	eqU32("with all-ones, which is safe here", m.log[clearReason].val,
	      0xFFFFFFFFUL);
	eqU32("and they really are cleared", m.regs[kBcmIntrGenReason], 0);

	/* The general mask is the master switch and must open last. */
	ok("the general mask is opened after the DMA mask is set",
	   setMask > find(&m, kWrite, kBcmIntrDmaMask(0)));
	eqU32("to the requested mask", m.log[setMask].val, kBcmIntrWanted);

	mockInit(&m, &bus);
	m.regs[kBcmIntrGenMask] = kBcmIntrWanted;
	BcmIntrDisable(&bus, 0);
	eqU32("disable closes the general mask", m.regs[kBcmIntrGenMask], 0);

	/* The read-back is what makes "interrupts are off" true rather than merely
	 * requested: the read cannot complete until the write ahead of it has. */
	ok("and reads it back to flush the write",
	   find(&m, kRead, kBcmIntrGenMask) > find(&m, kWrite, kBcmIntrGenMask));
}

static void testDescribe(void) {
	char buf[160];

	printf("\n-- decoding for the log --\n");

	BcmIntrDescribe(kBcm80211IntrDma, buf, sizeof(buf));
	ok("a single bit names itself", strcmp(buf, "dma") == 0);

	BcmIntrDescribe(0, buf, sizeof(buf));
	ok("nothing set says so", strcmp(buf, "none") == 0);

	BcmIntrDescribe(kBcm80211IntrMacSuspended | kBcm80211IntrDma,
	                buf, sizeof(buf));
	ok("two bits are space-separated in bit order",
	   strcmp(buf, "mac-suspended dma") == 0);

	/* An unnamed bit is reported as a hex residue, not dropped. A driver that
	 * silently discards interrupt bits it does not recognise cannot answer the
	 * one question worth asking during bring-up. */
	BcmIntrDescribe(kBcm80211IntrDma | 0x00400000UL, buf, sizeof(buf));
	ok("an unknown bit shows up as a residue",
	   strcmp(buf, "dma +400000") == 0);

	BcmIntrDescribe(0x00400000UL, buf, sizeof(buf));
	ok("a residue alone still prints", strcmp(buf, "+400000") == 0);

	/* Truncation must not run off the end. This buffer lives on the stack of a
	 * driver with no memory protection. */
	{
		char tiny[6];
		BcmIntrDescribe(kBcm80211IntrMacSuspended | kBcm80211IntrDma,
		                tiny, sizeof(tiny));
		ok("a short buffer is truncated, not overrun",
		   strlen(tiny) < sizeof(tiny));

		BcmIntrDescribe(kBcm80211IntrDma, tiny, 1);
		ok("a one-byte buffer gets an empty string", tiny[0] == '\0');
	}
}

static void testTheWantedMask(void) {
	printf("\n-- what we ask to be interrupted about --\n");

	/* TBTT and beacon interrupts fire constantly in an infrastructure network
	 * and nothing here handles them. An interrupt whose handler does nothing is
	 * pure cost at the most expensive level in the system. */
	ok("TBTT is deliberately not wanted",
	   (kBcmIntrWanted & kBcm80211IntrTbtt) == 0);
	ok("nor beacon templates",
	   (kBcmIntrWanted & kBcm80211IntrBeaconTemplate) == 0);

	/* Errors are wanted even though nothing acts on them yet: an error that
	 * arrives and is never reported is indistinguishable from silence. */
	ok("MAC transmit errors are wanted",
	   (kBcmIntrWanted & kBcmIntrMacTxError) != 0);
	ok("PHY transmit errors are wanted",
	   (kBcmIntrWanted & kBcmIntrPhyTxError) != 0);
	ok("MAC-suspended is not: the radio code polls for it",
	   (kBcmIntrWanted & kBcm80211IntrMacSuspended) == 0);
	ok("DMA is wanted", (kBcmIntrWanted & kBcm80211IntrDma) != 0);

	/* The per-engine masks are copied from b43 and their asymmetry is not
	 * explained there. What can be checked is that they are consistent with
	 * the bit definitions they are built from. */
	eqU32("engine 0's mask is fatal | underflow | rx-done",
	      kBcmDmaIrqMaskEngine0,
	      kBcmDmaIrqFatalMask | kBcmDmaIrqRxDescUnderflow | kBcmDmaIrqRxDone);
	eqU32("the TX-only mask is exactly the fatal bits",
	      kBcmDmaIrqMaskTxOnly, kBcmDmaIrqFatalMask);
	eqU32("and the RX variant adds only receive-done",
	      kBcmDmaIrqMaskRxAlso, kBcmDmaIrqFatalMask | kBcmDmaIrqRxDone);
}

int main(void) {
	printf("Interrupt tests\n");

	testNotOurs();
	testAcknowledgeExactly();
	testOrdering();
	testFatalDma();
	testDmaRegisterGoneMidHandler();
	testEnableDisable();
	testDescribe();
	testTheWantedMask();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
