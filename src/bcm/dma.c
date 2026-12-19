/* os9lives -- BCM43xx 32-bit DMA engine; see dma.h */

#include <stddef.h>

#include "dma.h"

int BcmDmaSupported(uint8_t coreRevision) {
	return coreRevision < 11;
}

uint32_t BcmDmaEngineBase(uint32_t index) {
	return (uint32_t)(kBcmDmaBase0 + index * kBcmDmaEngineStride);
}

/* Descriptors are written little-endian.
 *
 * The wiki gives every descriptor field as a bit mask and never says which end
 * of memory those bits live at, because every driver it was written from runs
 * on a little-endian host where the question does not arise. This one does
 * not: the PowerPC is big-endian, the PCI bus is little-endian, and the reader
 * of these words is the card rather than the CPU. So the byte order has to be
 * chosen, and choosing little-endian is the choice consistent with the card
 * being a PCI device.
 *
 * This is a guess with a reason, not a fact, and it is the single most likely
 * thing in this file to be wrong. It is confined to these two functions so
 * that being wrong is a two-line fix.
 *
 * If descriptors are rejected on real hardware -- descriptor protocol errors,
 * or byte counts that come back absurd like 0x0013 for a 4864-byte buffer --
 * try the other order here FIRST. The second thing to try is the Big Endian
 * Mode bit in MAC Control (0x00010000), which exists precisely because this
 * question has an answer that can be configured.
 *
 * Byte-at-a-time rather than a cast: the ring is host memory the card reads,
 * it may not be naturally aligned for a 32-bit store on this architecture, and
 * an unaligned store is a fault here rather than a slow path. */
void BcmDmaPutLe32(uint8_t *p, uint32_t v) {
	if (p == NULL) return;
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF);
	p[3] = (uint8_t)((v >> 24) & 0xFF);
}

uint32_t BcmDmaGetLe32(const uint8_t *p) {
	if (p == NULL) return 0;
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ------------------------------------------------------------ rings --- */

int BcmDmaRingInit(BcmDmaRing *ring, uint32_t engineBase, uint8_t *descs,
                   uint32_t descBusAddr, uint16_t numSlots, uint8_t routing,
                   int isTx) {
	uint32_t i;

	if (ring == NULL) return 0;
	ring->valid = 0;

	if (descs == NULL) return 0;
	if (numSlots == 0 || numSlots > kBcmDmaMaxSlots) return 0;

	/* The card is given descBusAddr and walks from there. If that address is
	 * not 4K-aligned the card reads descriptors from somewhere else entirely,
	 * and on a machine with no memory protection the first symptom is
	 * unrelated corruption. Refuse rather than proceed. */
	if (descBusAddr & (kBcmDmaRingAlign - 1)) return 0;

	/* The ring must not exceed one page. numSlots is already capped, but the
	 * check is written against the byte count because that is the actual
	 * constraint and the cap is a consequence of it. */
	if ((uint32_t)numSlots * kBcmDmaDescSize > kBcmDmaMaxRingBytes) return 0;

	if (routing > (kBcmDmaRoutingMask >> kBcmDmaRoutingShift)) return 0;

	ring->engineBase = engineBase;
	ring->descs = descs;
	ring->descBusAddr = descBusAddr;
	ring->numSlots = numSlots;
	ring->head = 0;
	ring->tail = 0;
	ring->used = 0;
	ring->routing = routing;
	ring->isTx = (uint8_t)(isTx ? 1 : 0);

	/* Zero the ring before the card is ever pointed at it. A descriptor left
	 * holding whatever was in that page previously is a buffer address the
	 * card will happily write to. */
	for (i = 0; i < (uint32_t)numSlots * kBcmDmaDescSize; i++) descs[i] = 0;

	/* The last slot carries End Of Table, which is what makes the ring a ring
	 * rather than a run off the end of the page. */
	BcmDmaPutLe32(descs + ((uint32_t)(numSlots - 1) * kBcmDmaDescSize),
	              kBcmDmaCtlEndOfTable);

	ring->valid = 1;
	return 1;
}

int BcmDmaSetDescriptor(BcmDmaRing *ring, uint16_t slot, uint32_t bufBusAddr,
                        uint16_t length, uint32_t flags) {
	uint8_t *d;
	uint32_t ctl, addr;

	if (ring == NULL || !ring->valid) return 0;
	if (slot >= ring->numSlots) return 0;
	if (length > kBcmDmaCtlByteCountMask) return 0;

	/* End Of Table belongs to the ring's geometry, not to a caller's frame.
	 * A caller that sets it on a middle slot truncates the ring silently, so
	 * it is refused rather than masked off. */
	if (flags & kBcmDmaCtlEndOfTable) return 0;

	/* The address field is 30 bits; the top two are routing. An address that
	 * does not fit would otherwise have its high bits reinterpreted as a
	 * routing mode, which is a spectacular way to corrupt memory. */
	if (bufBusAddr & ~kBcmDmaAddrMask) return 0;

	d = ring->descs + ((uint32_t)slot * kBcmDmaDescSize);

	ctl = (uint32_t)length & kBcmDmaCtlByteCountMask;
	ctl |= flags & (kBcmDmaCtlIrqOnDone | kBcmDmaCtlEndOfFrame |
	                kBcmDmaCtlStartOfFrame | kBcmDmaCtlAddrExtMask);
	if (slot == ring->numSlots - 1) ctl |= kBcmDmaCtlEndOfTable;

	addr = (bufBusAddr & kBcmDmaAddrMask) |
	       (((uint32_t)ring->routing << kBcmDmaRoutingShift) & kBcmDmaRoutingMask);

	/* Address first, then control.
	 *
	 * The control word is what the card looks at to decide a descriptor is
	 * worth reading, so it must not become valid before the address it refers
	 * to has been stored. On a ring the card is already walking, the reverse
	 * order is a race that only shows up under load. */
	BcmDmaPutLe32(d + 4, addr);
	BcmDmaPutLe32(d, ctl);
	return 1;
}

uint16_t BcmDmaNextSlot(const BcmDmaRing *ring, uint16_t slot) {
	if (ring == NULL || ring->numSlots == 0) return 0;
	return (uint16_t)((slot + 1) % ring->numSlots);
}

uint16_t BcmDmaFreeSlots(const BcmDmaRing *ring) {
	if (ring == NULL || !ring->valid) return 0;

	/* One slot is always held back. A ring whose head has caught its tail is
	 * indistinguishable from an empty one, and the card is the other party to
	 * that ambiguity -- it would read a full ring as having nothing to do. */
	if (ring->used >= ring->numSlots - 1) return 0;
	return (uint16_t)(ring->numSlots - 1 - ring->used);
}

int BcmDmaClaimSlot(BcmDmaRing *ring, uint16_t *slot) {
	if (ring == NULL || !ring->valid || slot == NULL) return 0;
	if (BcmDmaFreeSlots(ring) == 0) return 0;

	*slot = ring->head;
	ring->head = BcmDmaNextSlot(ring, ring->head);
	ring->used++;
	return 1;
}

int BcmDmaReleaseSlot(BcmDmaRing *ring) {
	if (ring == NULL || !ring->valid || ring->used == 0) return 0;
	ring->tail = BcmDmaNextSlot(ring, ring->tail);
	ring->used--;
	return 1;
}

/* ----------------------------------------------------- programming --- */

void BcmDmaTxSetup(const BcmBus *bus, uint32_t coreAddr, const BcmDmaRing *ring) {
	if (bus == NULL || bus->write32 == NULL) return;
	if (ring == NULL || !ring->valid) return;

	/* Enable first, then the ring address -- the order the specification
	 * gives. */
	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaTxControl,
	             kBcmDmaTxCtlEnable | kBcmDmaTxCtlParityDisable);
	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaTxRingAddr,
	             ring->descBusAddr);
}

void BcmDmaRxSetup(const BcmBus *bus, uint32_t coreAddr, const BcmDmaRing *ring,
                   uint8_t frameOffset) {
	uint32_t ctl;

	if (bus == NULL || bus->write32 == NULL) return;
	if (ring == NULL || !ring->valid) return;

	/* The frame offset field is seven bits at bit 1, so it holds 0-127 and
	 * the value is shifted rather than stored raw. */
	ctl = kBcmDmaRxCtlEnable | kBcmDmaRxCtlParityDisable |
	      (((uint32_t)frameOffset << kBcmDmaRxCtlFrameOffShift) &
	       kBcmDmaRxCtlFrameOffMask);

	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaRxControl, ctl);
	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaRxRingAddr,
	             ring->descBusAddr);
}

/* The index registers hold byte offsets, not slot numbers. See dma.h. */
static uint32_t slotToByteOffset(const BcmDmaRing *ring, uint16_t slot) {
	(void)ring;
	return (uint32_t)slot * kBcmDmaDescSize;
}

void BcmDmaTxAdvance(const BcmBus *bus, uint32_t coreAddr,
                     const BcmDmaRing *ring, uint16_t slot) {
	if (bus == NULL || bus->write32 == NULL) return;
	if (ring == NULL || !ring->valid || slot >= ring->numSlots) return;

	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaTxIndex,
	             slotToByteOffset(ring, slot));
}

void BcmDmaRxAdvance(const BcmBus *bus, uint32_t coreAddr,
                     const BcmDmaRing *ring, uint16_t slot) {
	if (bus == NULL || bus->write32 == NULL) return;
	if (ring == NULL || !ring->valid || slot >= ring->numSlots) return;

	bus->write32(bus->ctx, coreAddr, ring->engineBase + kBcmDmaRxIndex,
	             slotToByteOffset(ring, slot));
}

static uint16_t currentSlot(const BcmBus *bus, uint32_t coreAddr,
                            const BcmDmaRing *ring, uint32_t statusReg) {
	uint32_t st;

	if (bus == NULL || bus->read32 == NULL) return 0;
	if (ring == NULL || !ring->valid) return 0;

	st = bus->read32(bus->ctx, coreAddr, ring->engineBase + statusReg);
	return (uint16_t)((st & kBcmDmaStatusCurDescMask) / kBcmDmaDescSize);
}

uint16_t BcmDmaTxCurrentSlot(const BcmBus *bus, uint32_t coreAddr,
                             const BcmDmaRing *ring) {
	return currentSlot(bus, coreAddr, ring, kBcmDmaTxStatus);
}

uint16_t BcmDmaRxCurrentSlot(const BcmBus *bus, uint32_t coreAddr,
                             const BcmDmaRing *ring) {
	return currentSlot(bus, coreAddr, ring, kBcmDmaRxStatus);
}

/* ---------------------------------------------------------- status --- */

uint32_t BcmDmaState(uint32_t status) {
	return (status & kBcmDmaStatusStateMask) >> kBcmDmaStatusStateShift;
}

uint32_t BcmDmaError(uint32_t status) {
	return (status & kBcmDmaStatusErrorMask) >> kBcmDmaStatusErrorShift;
}

const char *BcmDmaStateName(uint32_t state) {
	switch (state) {
	case kBcmDmaStateDisabled:    return "disabled";
	case kBcmDmaStateActive:      return "active";
	case kBcmDmaStateIdleWait:    return "idle wait";
	case kBcmDmaStateStopped:     return "stopped";
	case kBcmDmaStateSuspendPend: return "suspend pending";
	default:                      return "unknown";
	}
}

const char *BcmDmaErrorName(uint32_t error, int isTx) {
	switch (error) {
	case kBcmDmaErrNone:          return "none";
	case kBcmDmaErrDescProtocol:  return "descriptor protocol error";
	case kBcmDmaErrFifo:          return isTx ? "data FIFO underrun"
	                                          : "data FIFO overflow";
	case kBcmDmaErrBusBuffer:     return isTx ? "bus error reading buffer"
	                                          : "bus error writing buffer";
	case kBcmDmaErrBusDescriptor: return "bus error on descriptor access";
	default:                      return "unknown";
	}
}

/* -------------------------------------------------------- stopping --- */

static int stopDirection(const BcmBus *bus, uint32_t coreAddr,
                         uint32_t ctlReg, uint32_t statusReg) {
	int i;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return 0;

	/* An absent engine reads as the floating bus, and has nothing to stop. */
	if (bus->read32(bus->ctx, coreAddr, ctlReg) == 0xFFFFFFFFUL) return 1;

	bus->write32(bus->ctx, coreAddr, ctlReg, 0);

	for (i = 0; i < kBcmDmaStopPolls; i++) {
		uint32_t st = bus->read32(bus->ctx, coreAddr, statusReg);

		if (st == 0xFFFFFFFFUL) return 1;
		if (BcmDmaState(st) == kBcmDmaStateDisabled) return 1;
		if (bus->delayUs) bus->delayUs(bus->ctx, kBcmDmaStopPollUs);
	}
	return 0;
}

int BcmDmaStopTx(const BcmBus *bus, uint32_t coreAddr, uint32_t engineBase) {
	int i;

	if (bus == NULL || bus->read32 == NULL) return 0;

	/* Let a frame in progress finish first, if it will. */
	for (i = 0; i < kBcmDmaStopPolls; i++) {
		uint32_t st = bus->read32(bus->ctx, coreAddr,
		                          engineBase + kBcmDmaTxStatus);
		uint32_t state = BcmDmaState(st);
		if (st == 0xFFFFFFFFUL || state == kBcmDmaStateDisabled ||
		    state == kBcmDmaStateIdleWait || state == kBcmDmaStateStopped)
			break;
		if (bus->delayUs) bus->delayUs(bus->ctx, kBcmDmaStopPollUs);
	}
	return stopDirection(bus, coreAddr, engineBase + kBcmDmaTxControl,
	                     engineBase + kBcmDmaTxStatus);
}

int BcmDmaStopRx(const BcmBus *bus, uint32_t coreAddr, uint32_t engineBase) {
	return stopDirection(bus, coreAddr, engineBase + kBcmDmaRxControl,
	                     engineBase + kBcmDmaRxStatus);
}

/* Set by a bring-up test: called with each step of BcmDmaStopAllEngines. */
void (*BcmDmaTrace)(const char *what, uint32_t engine, uint32_t value) = NULL;
#define DTRACE(w, e, v) do { if (BcmDmaTrace) BcmDmaTrace((w), (e), (v)); } while (0)

int BcmDmaStopAllEngines(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t i;
	int allStopped = 1;

	/* All of them, not only the two in use: an engine left running across a
	 * core reset keeps writing into memory that is about to be reused. */
	for (i = 0; i < kBcmDmaNumEngines; i++) {
		uint32_t base = BcmDmaEngineBase(i);

		/* Both directions attempted even if one fails: the point is to leave
		 * as little running as possible, and an early return would leave the
		 * remaining engines untouched. */
		if (BcmDmaTrace && bus && bus->read32)
			DTRACE("tx status", i, bus->read32(bus->ctx, coreAddr, base + kBcmDmaTxStatus));
		if (!BcmDmaStopTx(bus, coreAddr, base)) allStopped = 0;
		DTRACE("tx stopped", i, 0);
		/* Only controller 0 has a receive half on the cores we drive (b43:
		 * rx ring 3 exists only before core rev 5, and we never start it).
		 * On the mini's BCM4306 (core rev 5) reading controller 1's receive
		 * status hung the Mac solid (2026-12-12): an absent engine does NOT
		 * read as the floating bus. */
		if (i != 0) continue;
		if (BcmDmaTrace && bus && bus->read32)
			DTRACE("rx status", i, bus->read32(bus->ctx, coreAddr, base + kBcmDmaRxStatus));
		if (!BcmDmaStopRx(bus, coreAddr, base)) allStopped = 0;
		DTRACE("rx stopped", i, 0);
	}
	return allStopped;
}
