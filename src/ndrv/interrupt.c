/* os9lives -- interrupt handler installation on Mac OS 9; see interrupt.h */

#include <string.h>

#include "interrupt.h"
#include "../bcm/core80211.h"
#include "../bcm/station.h"
#include "../bwn/radio.h"
#include "log.h"

/* ---------------------------------------------------- the two halves --- */

/* The bottom half. Secondary interrupt level: hardware interrupts are on
 * again, so this may take its time. It drains the receive ring and reaps
 * completed transmits.
 *
 * It re-enables the card's interrupts as its LAST act. Doing that first would
 * let a fresh interrupt arrive and queue a second copy of this handler while
 * this one is still running, which is precisely what the top half masked
 * interrupts to prevent. */
static OSStatus BcmSecondaryHandler(void *p1, void *p2) {
	BcmIntrContext *ctx = (BcmIntrContext *)p1;
	(void)p2;

	if (ctx == NULL) return paramErr;
	ctx->bottomHalves++;

	if (ctx->rings == NULL) {
		/* Interrupts enabled with no rings. Counted rather than ignored: it
		 * means somebody called BcmIntrEnable too early, and the frames the
		 * card is reporting are going nowhere. */
		ctx->rxNoRings++;
	} else {
		BcmRxFrame frame;
		uint32_t drained = 0;

		/* Drain the whole ring, not one frame per interrupt. The card
		 * coalesces -- one receive-done interrupt can cover several slots --
		 * and stopping after one would leave the rest sitting there until the
		 * next frame arrived to trigger another interrupt. On a quiet network
		 * that is an unbounded delay, and the ring would eventually fill and
		 * start dropping while the driver believed it was idle. */
		while (BcmRxHarvest(ctx->rings, ctx->bus, ctx->coreAddr, &frame)) {
			const uint8_t *eth = NULL;
			uint32_t ethLen = 0;

			drained++;
			if (frame.length >= 2)
				ctx->rxType[(frame.data[0] >> 2) & 3]++;
			/* Unicast data to us: retry bit, rate and 802.11 sequence number,
			 * to see whether the AP is retransmitting. type = retry << 7 |
			 * OFDM rate code (low nibble of PLCP byte 0), or 0x40 | Mbit/s
			 * for CCK. */
			if (frame.length >= 24 && (frame.data[0] & 0x0C) == 0x08 &&
			    (frame.data[4] & 1) == 0) {
				uint8_t p0 = frame.data[-6], r;
				if (frame.info.frameType == kBcmRxFrameTypeOfdm) r = p0 & 0x0F;
				else r = (uint8_t)(0x40 | (p0 == 0x0A ? 1 : p0 == 0x14 ? 2 :
				                           p0 == 0x37 ? 5 : 11));
				BcmHandoffTrace(ctx->handoff, 'W',
				    (uint8_t)(((frame.data[1] & 0x08) ? 0x80 : 0) | r),
				    (uint16_t)(BcmGetLe16(frame.data + 22) >> 4));
			}

			/* Before anything looks inside: the contents are not what was
			 * sent. */
			if (frame.info.fcsError) {
				ctx->rxBadFcs++;
				(void)BcmRxRecycle(ctx->rings, ctx->bus, ctx->coreAddr, frame.slot);
				continue;
			}

			/* Management frames (beacons, auth responses, etc.) are not
			 * Ethernet and never will be — routing them through the Ethernet
			 * converter would drop them as kBcmEtherNotData. Stage them in
			 * the management queue instead; the deferred task will parse and
			 * process them at a level where transmission is safe. */
			if (frame.length >= 2 && ctx->handoff != NULL &&
			    (BcmGetLe16(frame.data) & kBcmFcTypeMask) == kBcmFcTypeMgmt) {
				/* Signal strength travels as dBm in a signed byte, so as an
				 * unsigned one a larger number is still a stronger signal,
				 * and 0 still means unknown. */
				int dbm = BcmRadioRssiDbm(frame.info.jssi,
				    frame.info.frameType == kBcmRxFrameTypeOfdm,
				    frame.info.phyStatus3);
				if (dbm > -1)   dbm = -1;
				if (dbm < -127) dbm = -127;
				if (BcmHandoffStageEvent(ctx->handoff, kBcmEventMgmt,
				                         (uint8_t)dbm, frame.data,
				                         frame.length))
					ctx->rxMgmtStaged++;
				else
					ctx->rxMgmtFull++;
				(void)BcmRxRecycle(ctx->rings, ctx->bus, ctx->coreAddr, frame.slot);
				continue;
			}

			if (ctx->sta == NULL) {
				ctx->rxNoAddress++;
			} else if (BcmStaRxData(ctx->sta, frame.data, frame.length,
			                        ctx->rings->rxPlain,
			                        (uint32_t)sizeof(ctx->rings->rxPlain),
			                        &frame.data, &frame.length) &&
			           BcmRxToEthernet(ctx->rings, &frame, &ctx->sta->ether,
			                           &eth, &ethLen) == kBcmEtherOk) {
				ctx->rxConverted++;
				if (ethLen >= 14) {
					uint16_t et = (uint16_t)((eth[12] << 8) | eth[13]);
					if (et == 0x0800)      ctx->rxIpv4++;
					else if (et == 0x0806) ctx->rxArp++;
					else if (et == 0x888E) ctx->rxEapol++;
					else                   ctx->rxOtherType++;
					if (et == 0x0800 && ctx->dhcpXid != 0) {
						BcmDhcpReply r;
						if (BcmDhcpParseReply(eth, ethLen, ctx->dhcpXid, &r)) {
							ctx->dhcpReply = r;
							ctx->dhcpReplies++;
						}
					}
				}

				/* A copy into shared memory and nothing else -- no allocation,
				 * no OS call, no putnext -- because this runs at what Open
				 * Transport considers hardware interrupt level. A full ring
				 * drops the frame and counts it. Nothing here may wait.
				 *
				 * The WPA2 handshake goes to the driver's own handler at
				 * deferred level, where it can transmit. Everything else goes
				 * to the stack. */
				if (ctx->handoff == NULL) {
					ctx->rxNoHandoff++;
				} else if (ethLen >= 14 && eth[12] == 0x88 && eth[13] == 0x8E) {
					(void)BcmHandoffStageEvent(ctx->handoff, kBcmEventEapol, 0,
					                           eth, ethLen);
				} else if (BcmHandoffStage(ctx->handoff, eth, ethLen)) {
					ctx->rxStaged++;
					BcmHandoffTraceEth(ctx->handoff, 'R', eth, ethLen);
				}
			}
			/* Refusals need no branch here: BcmRxToEthernet has already tallied
			 * the reason in the ring set's histogram, which is where the useful
			 * form of that information lives.
			 *
			 * The slot is recycled either way. A frame nobody wants still owns a
			 * ring slot until it is given back, and that is true of a frame we
			 * refused to convert exactly as much as of one we delivered. */
			(void)BcmRxRecycle(ctx->rings, ctx->bus, ctx->coreAddr, frame.slot);
		}
		ctx->rxDrained += drained;
		BcmHandoffTrace(ctx->handoff, 'B', (uint8_t)(drained > 255 ? 255 : drained), 0);

		/* Reap transmits whether or not the interrupt mentioned them. Reaping
		 * is two register reads and it is the difference between a transmit
		 * ring that recovers and one that fills up permanently if a completion
		 * interrupt is ever missed. */
		ctx->txReaped += BcmTxReap(ctx->rings, ctx->bus, ctx->coreAddr);

		/* Drain the TX status FIFO. The microcode pushes one entry per
		 * completed transmission; reading reg 0x170 pops it. The valid bit
		 * (bit 0) is zero when the FIFO is empty. Each entry feeds the rate
		 * controller so it can climb above 1 Mbps. Capped at 64 iterations
		 * as a paranoia bound — a real FIFO is at most txSlots deep. */
		{
			uint32_t txDrain;
			for (txDrain = 0; txDrain < 64; txDrain++) {
				uint32_t s0 = ctx->bus->read32(ctx->bus->ctx, ctx->coreAddr,
				                               kBcm80211RegTxStatus0);
				uint32_t s1;
				BcmTxStatus txst;

				if ((s0 & kBcmTxStatValid) == 0) break;

				s1 = ctx->bus->read32(ctx->bus->ctx, ctx->coreAddr,
				                      kBcm80211RegTxStatus1);
				BcmDecodeTxStatus(s0, s1, &txst);
				{
					uint32_t k = ctx->txLogNext++ & 15;
					uint16_t id = txst.frameId;
					ctx->txLog0[k] = s0; ctx->txLog1[k] = s1;
					ctx->txLogFc[k] = 0xFFFF; ctx->txLogRate[k] = 0;
					if (ctx->rings != NULL && id >= 1 && id <= ctx->rings->txCount) {
						ctx->txLogFc[k] = ctx->rings->txFc[id - 1];
						ctx->txLogRate[k] = ctx->rings->txRate[id - 1];
					}
				}

				if (!txst.intermediate) {
					if (ctx->sta != NULL && ctx->sta->ready &&
					    BcmTxWasRated(ctx->rings, txst.frameId))
						RateCtlTxDone(&ctx->sta->rateCtl, txst.ackReceived);
					ctx->txStatusRead++;
					if (ctx->rings != NULL && txst.frameId >= 1 &&
					    txst.frameId <= ctx->rings->txCount &&
					    (ctx->rings->txFc[txst.frameId - 1] & 0x0C) == 0x08)
						BcmHandoffTrace(ctx->handoff, 'S',
						                (uint8_t)txst.ackReceived, txst.frameId);
					if (txst.ackReceived)
						ctx->txAcked++;
					else
						ctx->txNoAck++;
				}
			}
		}

		/* Wake the consumer ONCE, after the whole ring has been drained, not
		 * once per frame. One deferred task collects however many frames are
		 * waiting by the time it runs, so scheduling it per frame would be the
		 * same work done several times -- and scheduling is the expensive part
		 * here, not the staging.
		 *
		 * After the drain loop rather than before it for a second reason: this
		 * calls into the Open Transport fragment, and doing that with frames
		 * still sitting unharvested in the DMA ring would invite the consumer
		 * to run while we are still producing. It is safe -- the ring tolerates
		 * exactly that -- but it wastes a scheduling round on a partial batch. */
		BcmHandoffNotifyIfPending(ctx->handoff);

		/* No Open Transport consumer yet (the port is not open), so nobody
		 * would run the events: auth and assoc replies, the handshake, and
		 * the station's own timers sat in a full queue until some control
		 * call happened to drain it, and a join took minutes. This is
		 * secondary interrupt level, where ControlAtSecondary drains too. */
		if (ctx->handoff != NULL && ctx->handoff->notify == NULL)
			BcmHandoffDrainMgmt(ctx->handoff);
	}

	/* RX descriptor underflow: the card ran out of receive buffers. Not
	 * fatal — the drain loop above recycles every harvested slot, which
	 * re-posts its descriptor and advances the card's pointer. By the time
	 * we reach here, all drained slots are back in the ring. Counted so
	 * that a rising underflow counter alongside heavy traffic is visible
	 * as "the driver is too slow to keep up." */
	if (ctx->rings != NULL &&
	    (ctx->lastDma0 & kBcmDmaIrqRxDescUnderflow) != 0) {
		ctx->rxUnderflow++;
	}

	/* MAC/PHY TX errors from the general interrupt register. Not fatal, but
	 * counted: a rising txErrors counter alongside a falling ACK rate is the
	 * signature of a PHY problem (wrong channel, bad PA settings). */
	if ((ctx->lastGeneral & (kBcmIntrMacTxError | kBcmIntrPhyTxError)) != 0)
		ctx->txErrors++;

	if (ctx->fatalDma != 0) {
		ctx->fatalDma = 0;
		ctx->live = 0;
		LogPrintf("intr: DMA engine failed (rx=%08lx tx=%08lx)\n",
		          (unsigned long)ctx->lastDma0, (unsigned long)ctx->lastDma1);
		if (ctx->failed != NULL) ctx->failed();
		return noErr;
	}

	if (ctx->live) BcmIntrRearm(ctx->bus, ctx->coreAddr, ctx->generalMask);
	return noErr;
}

/* The top half. HARDWARE INTERRUPT LEVEL.
 *
 * The rules here are absolute: no allocation, no Memory Manager, nothing that
 * can block or move memory, and no logging on the normal path. LogPrintf writes
 * into a preallocated static ring with no traps, so it is survivable -- but it
 * still costs time at the most expensive level in the system, so it is used
 * only for the cases that should never happen. */
static InterruptMemberNumber BcmInterruptHandler(InterruptSetMember member,
                                                 void *refCon,
                                                 UInt32 theIntCount) {
	BcmIntrContext *ctx = (BcmIntrContext *)refCon;
	BcmIntrState st;

	(void)member;
	(void)theIntCount;

	if (ctx == NULL || !ctx->live) return kIsrIsNotComplete;

	if (!BcmIntrAcknowledge(ctx->bus, ctx->coreAddr, ctx->generalMask, &st)) {
		/* Not ours. This is the common case on a shared line and it must stay
		 * cheap and silent -- the other device's interrupt rate would otherwise
		 * fill the log. Counted instead. */
		if (st.deadBus) ctx->deadBus++;
		else            ctx->spurious++;
		return kIsrIsNotComplete;
	}

	ctx->taken++;
	BcmHandoffTrace(ctx->handoff, 'P', (uint8_t)((st.dma[0] & kBcmDmaIrqRxDone) != 0),
	                (uint16_t)(st.general >> 15));
	ctx->lastGeneral = st.general;
	ctx->lastDma0 = st.dma[0];
	ctx->lastDma1 = st.dma[1];
	if (st.fatal) ctx->fatalDma++;

	/* Queue the bottom half. If queueing fails the interrupt is already
	 * acknowledged and the card's mask is already closed, so failing silently
	 * would wedge the driver with interrupts off forever -- no further
	 * interrupts, no bottom half to re-enable them. Re-arming here is the only
	 * recovery available from this level. */
	if (QueueSecondaryInterruptHandler(BcmSecondaryHandler, NULL,
	                                   ctx, NULL) != noErr) {
		ctx->queueFailed++;
		BcmIntrRearm(ctx->bus, ctx->coreAddr, ctx->generalMask);
	} else {
		ctx->queued++;
	}

	return kIsrIsComplete;
}

void BcmIntrSetRings(BcmIntrContext *ctx, BcmRingSet *rings,
                     struct BcmStation *sta, BcmHandoff *handoff) {
	if (ctx == NULL) return;
	ctx->rings = rings;
	ctx->sta = sta;
	ctx->handoff = handoff;
}

/* ------------------------------------------------------- installation --- */

OSStatus BcmIntrInstall(BcmIntrContext *ctx, RegEntryID *node,
                        const BcmBus *bus, uint32_t coreAddr,
                        uint32_t generalMask) {
	ISTProperty ist;
	RegPropertyValueSize size = sizeof(ist);
	OSStatus err;

	if (ctx == NULL || node == NULL || bus == NULL) return paramErr;

	memset(ctx, 0, sizeof(*ctx));
	ctx->bus = bus;
	ctx->coreAddr = coreAddr;
	ctx->generalMask = generalMask;

	/* Mac OS 9 gives a PCI driver a position in an interrupt tree, not an IRQ
	 * number. The position arrives as a property on our own Name Registry node.
	 * A device with no driver-ist property cannot be interrupt-driven at all,
	 * which is worth saying plainly rather than failing three calls later. */
	err = RegistryPropertyGet(node, kISTPropertyName, &ist, &size);
	if (err != noErr) {
		LogPrintf("intr: no \"%s\" property on our node (%ld)"
		          " -- cannot take interrupts\n",
		          kISTPropertyName, (long)err);
		return err;
	}
	if (size < sizeof(InterruptSetMember)) {
		LogPrintf("intr: driver-ist is %ld bytes, too short\n", (long)size);
		return paramErr;
	}

	ctx->member = ist[kISTChipInterruptSource];
	LogPrintf("intr: chip source is set %08lx member %ld\n",
	          (unsigned long)ctx->member.setID, (long)ctx->member.member);

	/* Save what is there now. Two reasons, and the second is the important
	 * one: uninstalling has to put the previous handler back, AND the enabler
	 * and disabler that come back here are the platform's -- they are what
	 * actually manipulate the interrupt controller. Passing them straight back
	 * to InstallInterruptFunctions keeps them, where passing NULL relies on an
	 * "unchanged" convention this project has not verified. */
	err = GetInterruptFunctions(ctx->member.setID, ctx->member.member,
	                            &ctx->priorRefCon, &ctx->priorHandler,
	                            &ctx->priorEnabler, &ctx->priorDisabler);
	if (err != noErr) {
		LogPrintf("intr: GetInterruptFunctions failed (%ld)\n", (long)err);
		return err;
	}

	err = InstallInterruptFunctions(ctx->member.setID, ctx->member.member,
	                                ctx, BcmInterruptHandler,
	                                ctx->priorEnabler, ctx->priorDisabler);
	if (err != noErr) {
		LogPrintf("intr: InstallInterruptFunctions failed (%ld)\n", (long)err);
		return err;
	}

	ctx->installed = 1;
	LogPrintf("intr: handler installed, chip interrupts still masked\n");
	return noErr;
}

/* The interrupt controller's side. Installing a handler does not unmask the
 * source: the platform's enabler must be called, or the card's line stays
 * masked at the controller and the handler never runs. On the mini that is
 * exactly what happened (2026-12-12): the card raised DMA and TX-OK
 * interrupts, frames sat in the receive ring, and `taken` and `spurious`
 * both stayed at 0. Call this once the chip-side setup is done. */
void BcmIntrControllerEnable(BcmIntrContext *ctx) {
	if (ctx == NULL || !ctx->installed || ctx->priorEnabler == NULL) return;
	ctx->priorEnabler(ctx->member, ctx->priorRefCon);
	ctx->controllerEnabled = 1;
}

OSStatus BcmIntrUninstall(BcmIntrContext *ctx) {
	OSStatus err;

	if (ctx == NULL) return paramErr;
	if (!ctx->installed) return noErr;
	ctx->live = 0;

	/* Mask at the CHIP first, and in this order. Removing the handler while
	 * the card can still raise its line leaves the platform dispatching to
	 * whatever was there before -- a handler belonging to code that has no idea
	 * this card exists, which will not acknowledge it, so the line stays
	 * asserted and the machine takes that interrupt forever. */
	BcmIntrDisable(ctx->bus, ctx->coreAddr);
	if (ctx->controllerEnabled && ctx->priorDisabler != NULL) {
		(void)ctx->priorDisabler(ctx->member, ctx->priorRefCon);
		ctx->controllerEnabled = 0;
	}

	err = InstallInterruptFunctions(ctx->member.setID, ctx->member.member,
	                                ctx->priorRefCon, ctx->priorHandler,
	                                ctx->priorEnabler, ctx->priorDisabler);
	if (err != noErr)
		LogPrintf("intr: could not restore the previous handler (%ld)\n",
		          (long)err);

	ctx->installed = 0;
	BcmIntrLogCounters(ctx);
	return err;
}

void BcmIntrLogCounters(const BcmIntrContext *ctx) {
	char names[128];

	if (ctx == NULL) return;

	LogPrintf("intr: taken=%u spurious=%u deadbus=%u\n",
	          (unsigned)ctx->taken, (unsigned)ctx->spurious,
	          (unsigned)ctx->deadBus);
	LogPrintf("intr: queued=%u queue-failed=%u bottom-halves=%u bad-fcs=%u\n",
	          (unsigned)ctx->queued, (unsigned)ctx->queueFailed,
	          (unsigned)ctx->bottomHalves, (unsigned)ctx->rxBadFcs);

	/* Decoded, not just hex. During bring-up this line is the whole answer to
	 * "is the card doing anything at all". */
	BcmIntrDescribe(ctx->lastGeneral, names, sizeof(names));
	LogPrintf("intr: last general=%08lx [%s] dma0=%08lx\n",
	          (unsigned long)ctx->lastGeneral, names,
	          (unsigned long)ctx->lastDma0);
	LogPrintf("intr: rx-drained=%u tx-reaped=%u no-rings=%u\n",
	          (unsigned)ctx->rxDrained, (unsigned)ctx->txReaped,
	          (unsigned)ctx->rxNoRings);
	LogPrintf("intr: rx-converted=%u no-address=%u staged=%u no-handoff=%u\n",
	          (unsigned)ctx->rxConverted, (unsigned)ctx->rxNoAddress,
	          (unsigned)ctx->rxStaged, (unsigned)ctx->rxNoHandoff);
	LogPrintf("intr: rx-mgmt-staged=%u rx-underflow=%u tx-errors=%u\n",
	          (unsigned)ctx->rxMgmtStaged, (unsigned)ctx->rxUnderflow,
	          (unsigned)ctx->txErrors);
	LogPrintf("intr: tx-status=%u acked=%u no-ack=%u\n",
	          (unsigned)ctx->txStatusRead, (unsigned)ctx->txAcked,
	          (unsigned)ctx->txNoAck);
	/* The handoff's own counters, which are the consumer's side of the same
	 * story. Printed here rather than from the OT module because this is the
	 * fragment that gets asked for a status dump, and because the interesting
	 * comparison is against rxStaged directly above: staged but never delivered
	 * means the notify hook is not reaching a deferred task. */
	if (ctx->handoff != NULL) {
		LogPrintf("intr: handoff staged=%u delivered=%u dropped=%u"
		          " oversize=%u notifies=%u\n",
		          (unsigned)ctx->handoff->rxStaged,
		          (unsigned)ctx->handoff->rxDelivered,
		          (unsigned)ctx->handoff->rxDropped,
		          (unsigned)ctx->handoff->rxOversize,
		          (unsigned)ctx->handoff->notifyCalls);
		LogPrintf("intr: mgmt staged=%u delivered=%u dropped=%u\n",
		          (unsigned)ctx->handoff->mgmtStaged,
		          (unsigned)ctx->handoff->mgmtDelivered,
		          (unsigned)ctx->handoff->mgmtDropped);
	}

	/* The refusal histogram, and only the non-zero entries -- a line of zeros
	 * is noise, but "1400 frames refused as not-data" during bring-up is the
	 * whole answer to why nothing reached the stack. */
	if (ctx->rings != NULL) {
		unsigned i;
		for (i = 0; i < (unsigned)kBcmEtherResultCount; i++) {
			if (ctx->rings->rxRefused[i] == 0) continue;
			LogPrintf("intr:   rx %s: %u\n",
			          BcmEtherResultName((BcmEtherResult)i),
			          (unsigned)ctx->rings->rxRefused[i]);
		}
		if (ctx->rings->txEncapFailed)
			LogPrintf("intr:   tx encapsulation failures: %u\n",
			          (unsigned)ctx->rings->txEncapFailed);
	}

	/* A shared line with zero spurious interrupts is suspicious, not clean:
	 * it suggests the "was it ours" test is saying yes too readily, which
	 * starves whatever else is on the line. Worth saying out loud, because the
	 * damage shows up in another driver. */
	if (ctx->taken > 0 && ctx->spurious == 0)
		LogPrintf("intr: NOTE zero spurious interrupts -- if this line is"
		          " shared, check the ownership test\n");
}
