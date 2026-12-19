/* os9lives -- the frame path; see ringset.h */

#include <stddef.h>

#include "ringset.h"

/* Set by a bring-up test to see how far BcmRingSetStart gets on hardware. */
void (*BcmRingTrace)(const char *what) = NULL;
#define TRACE(w) do { if (BcmRingTrace) BcmRingTrace(w); } while (0)

/* Descriptor flags for a posted receive buffer. No start-of-frame or
 * end-of-frame: those describe a frame the DRIVER is laying out across
 * descriptors, which is a transmit concept. A receive descriptor just offers
 * space. */
#define kBcmRxDescFlags 0

static void putLe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

/* ------------------------------------------------------------ setup --- */

int BcmRingSetInit(BcmRingSet *set,
                   const BcmDmaMemBlock *txDesc, const BcmDmaMemBlock *rxDesc,
                   const BcmDmaMemBlock *txBufs, uint16_t txCount,
                   const BcmDmaMemBlock *rxBufs, uint16_t rxCount) {
	uint16_t i;

	if (set == NULL) return 0;
	{
		uint32_t z;
		for (z = 0; z < sizeof(*set); z++) ((char *)set)[z] = 0;
	}

	if (txDesc == NULL || rxDesc == NULL) return 0;
	if (txBufs == NULL || rxBufs == NULL) return 0;
	if (txCount == 0 || txCount > kBcmTxSlots) return 0;
	if (rxCount == 0 || rxCount > kBcmRxSlots) return 0;
	if (!txDesc->valid || !rxDesc->valid) return 0;

	/* Every buffer is checked before anything is built. A ring set with one
	 * unbacked slot would hand the card a descriptor pointing at address zero,
	 * and on this machine that is a write to the system globals rather than a
	 * fault. There is no partial success here. */
	for (i = 0; i < txCount; i++) {
		if (!txBufs[i].valid) return 0;
		if (txBufs[i].length < kBcmTxBufferSize) return 0;
		if (txBufs[i].bus == 0) return 0;
	}
	for (i = 0; i < rxCount; i++) {
		if (!rxBufs[i].valid) return 0;
		if (rxBufs[i].length < kBcmRxBufferSize) return 0;
		if (rxBufs[i].bus == 0) return 0;
	}

	if (txDesc->length < BcmDmaMemRingBytes(txCount)) return 0;
	if (rxDesc->length < BcmDmaMemRingBytes(rxCount)) return 0;

	/* Two engines. The microcode takes best-effort frames from engine 1's
	 * transmit half; engine 0's is the background queue. */
	if (!BcmDmaRingInit(&set->tx, BcmDmaEngineBase(kBcmDmaEngineTx),
	                    txDesc->cpu, txDesc->bus, txCount,
	                    kBcmDmaRouteClient, 1))
		return 0;
	if (!BcmDmaRingInit(&set->rx, BcmDmaEngineBase(kBcmDmaEngineRx),
	                    rxDesc->cpu, rxDesc->bus, rxCount,
	                    kBcmDmaRouteClient, 0))
		return 0;

	for (i = 0; i < txCount; i++) {
		set->txBuf[i].cpu = txBufs[i].cpu;
		set->txBuf[i].bus = txBufs[i].bus;
		set->txBuf[i].length = txBufs[i].length;
	}
	for (i = 0; i < rxCount; i++) {
		set->rxBuf[i].cpu = rxBufs[i].cpu;
		set->rxBuf[i].bus = rxBufs[i].bus;
		set->rxBuf[i].length = rxBufs[i].length;
	}

	set->txCount = txCount;
	set->rxCount = rxCount;
	set->valid = 1;
	return 1;
}

/* Offer the next slot's buffer to the card. Returns 0 if there was no slot or
 * the descriptor was refused. */
static int postRxSlot(BcmRingSet *set) {
	uint16_t slot;
	int i;

	/* Claim FIRST, then write the descriptor for the slot the claim returned.
	 * Never the other way round, and never for a slot chosen by the caller. */
	if (!BcmDmaClaimSlot(&set->rx, &slot)) {
		set->rxPostFailed++;
		return 0;
	}

	/* The card writes the header last, and only where there is a frame. A
	 * buffer still holding an old header looks like the old frame again. */
	for (i = 0; i < kBcmRxHdrSize; i++) set->rxBuf[slot].cpu[i] = 0;

	if (!BcmDmaSetDescriptor(&set->rx, slot, set->rxBuf[slot].bus,
	                         (uint16_t)kBcmRxBufferSize, kBcmRxDescFlags)) {
		/* Undo the claim rather than leaving a slot the card owns with a
		 * descriptor that was not written. */
		set->rx.head = slot;
		set->rx.used--;
		set->rxPostFailed++;
		return 0;
	}
	return 1;
}

int BcmRingSetStart(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                    BcmRingFlush flush, void *flushCtx) {
	if (set == NULL || !set->valid || bus == NULL) return 0;

	/* From the beginning, whether or not these rings have run before: after a
	 * core reset both engines start again at slot 0. */
	set->tx.head = set->tx.tail = set->tx.used = 0;
	set->rx.head = set->rx.tail = set->rx.used = 0;
	set->rxSkip = 0;

	TRACE("tx engine setup");
	BcmDmaTxSetup(bus, coreAddr, &set->tx);
	TRACE("tx engine set up; posting rx buffers");

	/* Every buffer is posted before the receive engine is enabled, because an
	 * enabled engine reads whatever the ring holds at that moment. All or
	 * nothing: a partly filled ring is a bug in the memory it was given. */
	while (BcmDmaFreeSlots(&set->rx) > 0)
		if (!postRxSlot(set)) return 0;

	/* THE cache-coherency point. Every receive descriptor has now been written
	 * by the CPU and the engine is about to read them. There is exactly one
	 * correct place for this and it is here, which is why the hook exists
	 * rather than the caller flushing before or after the call. NULL is fine
	 * for the host tests; on hardware it is a bug. */
	if (flush != NULL) flush(flushCtx);

	TRACE("rx buffers posted; rx engine setup");
	BcmDmaRxSetup(bus, coreAddr, &set->rx, kBcmDmaRxFrameOffset);
	TRACE("rx engine set up; advancing rx");
	BcmDmaRxAdvance(bus, coreAddr, &set->rx, set->rx.head);
	TRACE("rx advanced");
	return 1;
}

/* --------------------------------------------------------- receiving --- */

/* THE RECEIVE INVARIANT, which is subtle enough to state before the code.
 *
 * Buffer i is permanently bound to slot i -- descriptors are rewritten, never
 * the pairing. The ring is a strict circular queue: the card fills slots in
 * order from `tail`, and the driver re-offers slots in order at `head`.
 *
 * That means a recycle does NOT re-post the buffer whose frame was just
 * consumed. It releases `tail` (the slot the caller finished with) and posts
 * `head` (a slot whose buffer was freed one recycle earlier). The two are
 * different slots, and an earlier version of this file wrote a descriptor for
 * one while claiming the other -- which would have posted a buffer the caller
 * was still reading from, and left the freed one unposted. The ring would have
 * gone quiet after N frames with nothing to show why.
 *
 * The pairing works out because the ring starts with one slot deliberately
 * unposted (BcmDmaFreeSlots always holds one back), so there is always exactly
 * one free buffer available to post: the "hole". Recycling moves the hole
 * forward by one. Trace it on a four-slot ring and it is obvious; reason about
 * it in the abstract and it is not, which is why the tests walk it explicitly.
 *
 * A consequence worth naming: recycles must happen in harvest order. The
 * caller is a single bottom half draining a queue, so they do, but a future
 * caller that reordered them would break this quietly.
 */
static int postNextRxSlot(BcmRingSet *set, const BcmBus *bus,
                          uint32_t coreAddr) {
	if (!postRxSlot(set)) return 0;
	if (set->descFlush != NULL) set->descFlush(set->descFlushCtx);
	BcmDmaRxAdvance(bus, coreAddr, &set->rx, set->rx.head);
	return 1;
}

/* Release the tail and post the next slot. One function for both the caller's
 * recycle and the internal drop path, so that a frame the caller never sees is
 * returned by exactly the same code as one it does. A separate drop path is how
 * a ring quietly leaks slots over hours. */
static int recycleTail(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr) {
	if (!BcmDmaReleaseSlot(&set->rx)) return 0;
	return postNextRxSlot(set, bus, coreAddr);
}

int BcmRxHarvest(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 BcmRxFrame *out) {
	if (set == NULL || !set->valid || bus == NULL || out == NULL) return 0;

	/* Loops rather than returning on the first slot, because a frame that fails
	 * to decode is dropped internally and the caller is entitled to the next
	 * good one instead of a zero return that looks like an empty ring. */
	while (set->rx.used > 0) {
		uint16_t card = BcmDmaRxCurrentSlot(bus, coreAddr, &set->rx);
		uint16_t slot = set->rx.tail;
		const uint8_t *buf = set->rxBuf[slot].cpu;

		/* The card's pointer sitting on our tail means it has not finished that
		 * slot. Everything from tail up to the card's pointer is done. */
		if (card == slot) return 0;

		/* The rest of a frame too long for one buffer. */
		if (set->rxSkip > 0) {
			set->rxSkip--;
			(void)recycleTail(set, bus, coreAddr);
			continue;
		}

		/* The slot is NOT released here. The caller is about to read out of
		 * this buffer, and releasing it would make it eligible for re-posting
		 * while they hold it. BcmRxRecycle is what releases it. */
		if (!BcmParseRxHeader(buf, set->rxBuf[slot].length, &out->info)) {
			set->rxBadHeader++;
			(void)recycleTail(set, bus, coreAddr);
			continue;
		}

		/* A frame longer than a buffer runs on into the following slots, and
		 * those hold no header of their own. */
		if ((uint32_t)kBcmRxHdrSize + out->info.frameLength > kBcmRxBufferSize) {
			uint32_t bytes = (uint32_t)kBcmRxHdrSize + out->info.frameLength;
			uint32_t slots = (bytes + kBcmRxBufferSize - 1) / kBcmRxBufferSize;
			if (slots < set->rxCount) set->rxSkip = (uint16_t)(slots - 1);
			set->rxOversize++;
			(void)recycleTail(set, bus, coreAddr);
			continue;
		}

		/* The card reports the length; it is not to be trusted against the
		 * buffer it was written into. A reported length longer than the buffer
		 * means either a hardware fault or a frame-offset misconfiguration, and
		 * in both cases reading that many bytes reads past the allocation. */
		if ((uint32_t)out->info.payloadOffset + out->info.payloadLength
		        > set->rxBuf[slot].length ||
		    out->info.payloadLength == 0) {
			set->rxOversize++;
			(void)recycleTail(set, bus, coreAddr);
			continue;
		}

		out->data = buf + out->info.payloadOffset;
		out->length = out->info.payloadLength;
		out->slot = slot;
		set->framesReceived++;
		return 1;
	}

	return 0;
}

int BcmRxRecycle(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 uint16_t slot) {
	if (set == NULL || !set->valid || bus == NULL) return 0;

	/* The slot is checked against the tail rather than used as an index. It is
	 * the caller asserting which frame they are done with, and a mismatch means
	 * they recycled out of order -- which this ring cannot express. Refusing is
	 * better than accepting it and silently posting the wrong buffer. */
	if (slot != set->rx.tail) return 0;

	return recycleTail(set, bus, coreAddr);
}

/* ------------------------------------------------------ transmitting --- */

/* Give back the slot just claimed. Not BcmDmaReleaseSlot, which frees the
 * OLDEST slot: with frames in flight that one still belongs to the card. */
static void unclaimTx(BcmRingSet *set, uint16_t slot) {
	set->tx.head = slot;
	set->tx.used--;
}

int BcmTxWasRated(const BcmRingSet *set, uint16_t frameId) {
	if (set == NULL || frameId == 0 || frameId > set->txCount) return 0;
	return set->txRated[frameId - 1];
}

int BcmTxEnqueue(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 const uint8_t *frame, uint32_t length, uint8_t rate,
                 uint8_t fallbackRate, uint32_t ucodeRev) {
	const BcmTxHeaderLayout *layout;
	const BcmRate *rt, *fb;
	uint16_t macCtl, phyCtl, fc, air;
	int group;
	uint16_t slot;
	uint8_t *buf;
	uint32_t total;
	uint32_t i;

	if (set == NULL || !set->valid || bus == NULL || frame == NULL) return 0;
	/* Anything shorter has no receiver address to copy. */
	if (length < 10) return 0;

	rt = BcmRateFor(rate);
	if (rt == NULL) return 0;
	fb = fallbackRate ? BcmRateFor(fallbackRate) : rt;
	if (fb == NULL) fb = rt;

	/* NULL for an undocumented microcode revision, and that refusal is
	 * honoured rather than worked around: a transmit header at the wrong offset
	 * puts the frame ID and status fields somewhere the microcode does not read,
	 * and the card would transmit nothing while reporting nothing. */
	layout = ucodeRev > 0xFFFF ? NULL : BcmTxHeaderLayoutFor((uint16_t)ucodeRev);
	if (layout == NULL) return 0;

	total = layout->size + kBcmPlcpSize + length;
	if (total > kBcmTxBufferSize) {
		set->txTooLong++;
		return 0;
	}

	/* Reap before checking for room. A ring that looks full often is not --
	 * the card has finished with slots nobody has reclaimed yet -- and dropping
	 * a frame that a single reap would have made room for is a packet loss
	 * caused entirely by bookkeeping. */
	(void)BcmTxReap(set, bus, coreAddr);

	if (!BcmDmaClaimSlot(&set->tx, &slot)) {
		set->txDropped++;
		return 0;
	}

	buf = set->txBuf[slot].cpu;

	/* Zero the header. Every field this driver does not set must read as zero,
	 * and several of them -- the frame-elapsed-time fields, the fallback PLCP,
	 * the IV -- are documented as "set to 0" rather than being ignored. */
	for (i = 0; i < layout->size; i++) buf[i] = 0;

	/* Follows bwn_set_txhdr in FreeBSD's if_bwn.c. The card numbers the frames
	 * itself, and waits for an acknowledgement only of one addressed to a
	 * single station. No RTS/CTS and no hardware crypto: OpenFWWF has neither. */
	fc = (uint16_t)(frame[0] | ((uint16_t)frame[1] << 8));
	group = (frame[4] & 0x01) != 0;
	macCtl = kBcmTxCtlHwSeqNum | kBcmTxCtlStartMsdu;
	if (!group) macCtl |= kBcmTxCtlImmediateAck;
	putLe16(buf + kBcmTxMacCtlLow, macCtl);

	buf[kBcmTxMacFrameCtl]     = frame[0];
	buf[kBcmTxMacFrameCtl + 1] = frame[1];

	phyCtl = (uint16_t)((rt->isOfdm ? kBcmEncodingOfdm : kBcmEncodingCck) |
	                    (kBcmAntennaAuto << kBcmPhyCtlAntennaShift));
	putLe16(buf + kBcmTxPhyCtl, phyCtl);
	buf[kBcmTxPhyRates] = rt->plcpSignal;

	/* The microcode compares the channel with the one it was tuned to and
	 * discards the frame if they differ. */
	buf[kBcmTxExtraFrameType] = fb->isOfdm ? kBcmEncodingOfdm : kBcmEncodingCck;
	buf[kBcmTxExtraFrameType + 1] = set->channel;

	for (i = 0; i < 6; i++) buf[kBcmTxReceiverAddr + i] = frame[4 + i];
	buf[kBcmTxDurationFb]     = frame[2];
	buf[kBcmTxDurationFb + 1] = frame[3];

	/* The frame ID identifies this transmission in the status report that comes
	 * back. Slot number plus one, so that zero never appears as a valid ID and
	 * an all-zero status word cannot be mistaken for a report about slot 0. */
	putLe16(buf + layout->frameId, (uint16_t)(slot + 1));

	/* What goes on the air is the frame and the 4-byte FCS the card adds. */
	air = (uint16_t)(length + kBcmRxFcsSize);
	if (!BcmBuildPlcp(buf + layout->size, rt->bitrate, air) ||
	    !BcmBuildPlcp(buf + kBcmTxPlcpFb, fb->bitrate, air)) {
		unclaimTx(set, slot);
		return 0;
	}

	/* Only a unicast data frame says anything about the rate: a broadcast is
	 * never acknowledged, and management frames do not use the rate. */
	set->txFc[slot] = fc;
	set->txRate[slot] = rt->bitrate;
	set->txRated[slot] = (uint8_t)(!group &&
	    (fc & kBcmFcTypeMask) == kBcmFcTypeData && rt->bitrate != 0);

	for (i = 0; i < length; i++)
		buf[layout->size + kBcmPlcpSize + i] = frame[i];

	/* One descriptor, so it is both the start and the end of the frame. */
	if (!BcmDmaSetDescriptor(&set->tx, slot, set->txBuf[slot].bus,
	                         (uint16_t)total,
	                         kBcmDmaCtlStartOfFrame | kBcmDmaCtlEndOfFrame |
	                         kBcmDmaCtlIrqOnDone)) {
		unclaimTx(set, slot);
		return 0;
	}

	if (set->descFlush != NULL) set->descFlush(set->descFlushCtx);

	/* The descriptor is complete before the card is told about it. Advancing
	 * the index first would let the engine read a descriptor that is still
	 * being written. */
	BcmDmaTxAdvance(bus, coreAddr, &set->tx, set->tx.head);
	set->framesSent++;
	return 1;
}

uint32_t BcmTxReap(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr) {
	uint32_t reaped = 0;

	if (set == NULL || !set->valid || bus == NULL) return 0;

	while (set->tx.used > 0) {
		uint16_t card = BcmDmaTxCurrentSlot(bus, coreAddr, &set->tx);

		if (card == set->tx.tail) break;
		BcmDmaReleaseSlot(&set->tx);
		reaped++;
	}
	return reaped;
}

uint16_t BcmTxRoom(const BcmRingSet *set) {
	if (set == NULL || !set->valid) return 0;
	return BcmDmaFreeSlots(&set->tx);
}

/* ------------------------------------------- the Ethernet-level entries --- */

BcmEtherResult BcmRxToEthernet(BcmRingSet *set, const BcmRxFrame *frame,
                               const BcmEtherCtx *ectx,
                               const uint8_t **out, uint32_t *outLen) {
	BcmEtherResult r;

	if (set == NULL || frame == NULL || ectx == NULL ||
	    out == NULL || outLen == NULL)
		return kBcmEtherTooShort;

	r = BcmWlanToEther(ectx, frame->data, frame->length,
	                   set->rxEther, (uint32_t)sizeof(set->rxEther), outLen);

	/* Tallied whatever the answer, including success, so that the histogram and
	 * framesReceived can be reconciled: if they ever disagree, a frame left the
	 * ring by a path nobody wrote down. */
	if ((unsigned)r < (unsigned)kBcmEtherResultCount) set->rxRefused[r]++;

	if (r != kBcmEtherOk) {
		*out = NULL;
		*outLen = 0;
		return r;
	}

	*out = set->rxEther;
	return kBcmEtherOk;
}

int BcmTxEnqueueEthernet(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                         BcmEtherCtx *ectx, const uint8_t *eth, uint32_t ethLen,
                         uint8_t rate, uint32_t ucodeRev) {
	uint32_t wlanLen = 0;
	BcmEtherResult r;

	if (set == NULL || !set->valid || ectx == NULL || eth == NULL) return 0;

	/* Encapsulate into the ring set's own staging buffer -- not the stack; see
	 * the note on the member.
	 *
	 * The staging buffer is the same size as a transmit slot buffer, but that
	 * does NOT mean a frame which fits here will fit there: the slot has to hold
	 * the TX header and the PLCP as well, some 110 bytes more. So the check
	 * below is not the only one that matters -- BcmTxEnqueue applies the real
	 * one against the slot, and a frame between the two limits is refused there
	 * as txTooLong rather than here. Said explicitly because the two buffers
	 * being the same size makes the wrong conclusion the natural one. */
	r = BcmEtherToWlan(ectx, eth, ethLen, set->txStaging,
	                   (uint32_t)sizeof(set->txStaging), &wlanLen);
	if (r != kBcmEtherOk) {
		/* Counted separately from txDropped. A frame we could not ENCAPSULATE is
		 * a different failure from a frame there was no room for: the first is a
		 * bug or a malformed request from above, the second is ordinary
		 * back-pressure, and conflating them would hide the bug inside a
		 * statistic that is expected to be non-zero. */
		set->txEncapFailed++;
		return 0;
	}

	return BcmTxEnqueue(set, bus, coreAddr, set->txStaging, wlanLen,
	                    rate, 0, ucodeRev);
}
