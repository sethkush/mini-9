/* os9lives -- 802.11 core initialisation; see coreinit.h */

#include <stddef.h>

#include "coreinit.h"
#include "shm.h"

static void mark(Bcm80211InitReport *r, Bcm80211InitStep step,
                 Bcm80211StepOutcome outcome) {
	if (r == NULL) return;
	r->outcome[step] = (uint8_t)outcome;
	if (outcome == kBcmStepDone) r->doneCount++;
	else                         r->skippedCount++;
}

void Bcm80211CoreInit(const BcmBus *bus, uint32_t coreAddr,
                      const Bcm80211InitParams *params,
                      Bcm80211InitReport *report) {
	Bcm80211InitParams defaults;
	int i;

	if (report != NULL) {
		for (i = 0; i < kBcmInitStepCount; i++) report->outcome[i] = 0;
		report->doneCount = 0;
		report->skippedCount = 0;
	}
	if (bus == NULL || bus->write32 == NULL) return;

	if (params == NULL) {
		for (i = 0; i < (int)sizeof(defaults); i++) ((char *)&defaults)[i] = 0;
		params = &defaults;
	}

	/* Step 1: turn off interrupts. First, and not negotiable -- everything
	 * below puts the core through states in which an interrupt would be
	 * meaningless, and on this OS an unexpected interrupt during bring-up
	 * lands in a handler that is not ready for it. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacIntrMask, 0);
	mark(report, kBcmInitMaskInterrupts, kBcmStepDone);

	/* Step 2: PHY calibration belongs to the radio code. Step 3, the backplane
	 * timeout fixup, is not described anywhere this project has read. */
	mark(report, kBcmInitPhyCalibration, kBcmStepElsewhere);
	mark(report, kBcmInitBackplaneTimeout, kBcmStepNotDocumented);

	/* Steps 4-7 are the microcode upload, in core80211.c, and must already
	 * have happened before this function is called -- everything below writes
	 * shared memory that the microcode reads. */

	/* Step 8: GPIO setup. BcmRadioGpioInit, before the initial values. */
	mark(report, kBcmInitGpio, kBcmStepElsewhere);

	/* Step 9: core-dependent initial values.
	 *
	 * There was never a table to find: it is a per-chip blob that ships with
	 * the firmware, and the driver only walks it. See initvals.h. A blob that
	 * fails to parse produces NO writes at all, and the step is recorded as
	 * needing the caller -- which is true, they gave us something unusable. */
	if (params->initvals != NULL && params->initvalsLen > 0) {
		BcmInitvalsStats st;
		BcmInitvalsResult r = BcmInitvalsApply(bus, coreAddr, params->initvals,
		                                       params->initvalsLen, &st);
		mark(report, kBcmInitInitialValues,
		     (r == kBcmIvOk) ? kBcmStepDone : kBcmStepNeedsCaller);
	} else {
		mark(report, kBcmInitInitialValues, kBcmStepNeedsCaller);
	}

	/* Steps 10 and 11: adjust FIFO sizes and check them against SHM.
	 *
	 * The interesting finding is a negative one: b43 defines the four FIFO
	 * size offsets and never writes or reads them, and bwn and bwi do not
	 * mention them at all. Three working drivers skip this step entirely, so
	 * the microcode evidently sets the sizes itself. Still recorded as skipped
	 * -- but now because it appears unnecessary rather than because nobody
	 * knows how, which is a different kind of gap and should read as one. */
	mark(report, kBcmInitFifoSizes, kBcmStepNotApplicable);

	/* Step 12: antenna swap threshold. */
	if (params->antennaSwapThreshold != 0) {
		Bcm80211ShmWrite16(bus, coreAddr, kBcmShmAntSwapThresh,
		                   params->antennaSwapThreshold);
		mark(report, kBcmInitAntennaSwap, kBcmStepDone);
	} else {
		/* Zero is a legitimate threshold, so it cannot double as "unset".
		 * Skipping is the honest reading of a caller who supplied nothing. */
		mark(report, kBcmInitAntennaSwap, kBcmStepNeedsCaller);
	}

	/* Step 13: PIO. This driver uses DMA; PIO is a separate engine it does not
	 * implement, so the step does not apply rather than being missing. */
	mark(report, kBcmInitPio, kBcmStepNotApplicable);

	/* Step 14: invalidate the last posted broadcast/multicast frame ID.
	 *
	 * The SHM table lists two candidates -- 0x00A8 "last broadcast/multicast
	 * frame ID" and 0x0108 "last posted Frame ID to the BCMC FIFO" -- and does
	 * not say which the microcode reads. Both are written.
	 *
	 * Writing both is safe in a way that picking one is not: 0xFFFF means "no
	 * valid frame" in either, so the worst case is one redundant write, while
	 * choosing wrongly leaves a stale frame ID that the microcode may act on. */
	Bcm80211ShmWrite16(bus, coreAddr, kBcmShmLastBcmcFrameIdA,
	                   kBcmShmInvalidFrameId);
	Bcm80211ShmWrite16(bus, coreAddr, kBcmShmLastBcmcFrameIdB,
	                   kBcmShmInvalidFrameId);
	mark(report, kBcmInitInvalidateBcmcId, kBcmStepDone);

	/* Step 15: slot timing.
	 *
	 * THIS STEP USED TO BE WRONG. It wrote the slot time to SHM 0x0010 and
	 * SIFS to 0x000E, which is the obvious reading of the offset table. b43
	 * writes register 0x0684 instead, and has the SHM write present but
	 * commented out with a note that changing SHM 0x0010 hurts the transmit
	 * rate on a BCM4311 -- a sibling of our chip. So the old code was not
	 * merely writing to a location the microcode ignores; it was doing the one
	 * thing a working driver deliberately stopped doing.
	 *
	 * Worth dwelling on how this would have presented: the card would have
	 * associated and passed traffic, just slowly, and nothing in this report
	 * would have pointed at slot timing. */
	if (params->slotTime != 0) {
		Bcm80211SetSlotTime(bus, coreAddr, params->slotTime);
		mark(report, kBcmInitSlotTiming, kBcmStepDone);
	} else {
		mark(report, kBcmInitSlotTiming, kBcmStepNeedsCaller);
	}

	/* Step 16: FIFO interrupts. BcmIntrEnable, when the rings are running. */
	mark(report, kBcmInitFifoInterrupts, kBcmStepElsewhere);

	/* Step 17: let the MAC drive the PHY clock. A read-modify-write, unlike
	 * the PSM control writes -- this is one bit in a register whose other bits
	 * were set by the core reset and must survive. */
	if (bus->read32 != NULL) {
		uint32_t tmsl = bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
		tmsl |= kBcm80211TmslMacPhyClkCtl;
		bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow, tmsl);
		mark(report, kBcmInitMacPhyClockControl, kBcmStepDone);
	} else {
		mark(report, kBcmInitMacPhyClockControl, kBcmStepNeedsCaller);
	}

	/* Step 18: dynamic clock control delay, core revision above 4 only. */
	if (params->coreRev <= 4) {
		mark(report, kBcmInitDynamicClockDelay, kBcmStepNotApplicable);
	} else if (params->fastPowerupDelay != 0) {
		/* A plain core register at 0x06A8, not an IHR one -- this file used to
		 * say otherwise. b43 writes it with an ordinary 16-bit register write,
		 * so no IHR enable is needed. The value comes from ChipCommon's
		 * fast-powerup-delay field, which is why it is still the caller's. */
		if (bus->write16)
			bus->write16(bus->ctx, coreAddr, kBcm80211RegPowerupDelay,
			             params->fastPowerupDelay);
		mark(report, kBcmInitDynamicClockDelay, kBcmStepDone);
	} else {
		/* The value comes from a clock-control calculation this project does
		 * not have. Naming it as the caller's to supply is more useful than
		 * calling the whole step undocumented, because the WRITE is
		 * documented -- only the number is missing. */
		mark(report, kBcmInitDynamicClockDelay, kBcmStepNeedsCaller);
	}

	/* Step 19: tell the microcode which core revision it is running on. */
	if (params->coreRev != 0) {
		Bcm80211ShmWrite16(bus, coreAddr, kBcmShmCoreRevision, params->coreRev);
		mark(report, kBcmInitRecordCoreRev, kBcmStepDone);
	} else {
		mark(report, kBcmInitRecordCoreRev, kBcmStepNeedsCaller);
	}

	/* Step 20: retry limits and rate fallback.
	 *
	 * The report used to record this as done when only half of it happened:
	 * the FALLBACK limits are in SHARED at 0x0044/0x0046, and the plain limits
	 * had no offsets in the table. They were in the wrong object -- scratch
	 * words 6 and 7, a different address space entirely. Both halves are now
	 * written and the small lie in the report is retired.
	 *
	 * The step is only `done` when both halves ran, so a caller who supplies
	 * one set and not the other is told so instead of being congratulated. */
	{
		int haveFallback = params->haveRetryLimits;
		int havePlain    = params->havePlainRetryLimits;

		if (haveFallback) {
			Bcm80211ShmWrite16(bus, coreAddr, kBcmShmShortFbRetry,
			                   params->shortFallbackRetry);
			Bcm80211ShmWrite16(bus, coreAddr, kBcmShmLongFbRetry,
			                   params->longFallbackRetry);
		}
		if (havePlain) {
			Bcm80211SetRetryLimits(bus, coreAddr, params->shortRetry,
			                       params->longRetry);
		}
		mark(report, kBcmInitRetryLimits,
		     (haveFallback && havePlain) ? kBcmStepDone : kBcmStepNeedsCaller);
	}

	/* Step 21: MAC address and BSSID.
	 *
	 * Not the RCM TA registers, which is what this file previously assumed --
	 * RCMTA holds soft receive-match addresses for pairwise keys, a different
	 * mechanism. The real path is the address filter at 0x0420/0x0422 plus a
	 * twelve-byte copy into template RAM at offset 0x20. */
	if (params->macAddress != NULL) {
		Bcm80211SetMacAddress(bus, coreAddr, params->macAddress,
		                      params->bssid);
		mark(report, kBcmInitMacAddress, kBcmStepDone);
	} else {
		/* No address is not a reason to write zeros: an all-zero filter would
		 * be a real, and wrong, configuration. */
		mark(report, kBcmInitMacAddress, kBcmStepNeedsCaller);
	}

	/* Step 22: clear the crypto engine.
	 *
	 * The worry recorded here was right -- the key table is behind a pointer
	 * in SHM, and clearing blind would scribble over whatever it references.
	 * The answer is that the pointer is a WORD address, so it doubles, and the
	 * slot count depends on the microcode revision. Bcm80211ClearKeys reads
	 * the pointer itself and refuses a zero or out-of-range one, so the bad
	 * case is a skipped step rather than a corrupted SHM. */
	if (Bcm80211ClearKeys(bus, coreAddr) > 0) {
		mark(report, kBcmInitClearCrypto, kBcmStepDone);
	} else {
		/* The key table pointer did not look like one, so the key memory holds
		 * whatever it held. */
		mark(report, kBcmInitClearCrypto, kBcmStepNeedsCaller);
	}

	/* Step 23: DMA. Implemented, but by the driver, which owns the ring memory
	 * -- this function has no business allocating it. */
	mark(report, kBcmInitDmaEngines, kBcmStepElsewhere);

	/* Steps 24 and 25: band selection and transmit queues. BcmRadioInit. */
	mark(report, kBcmInitBand, kBcmStepElsewhere);
	mark(report, kBcmInitQos, kBcmStepElsewhere);

	/* Contention window. Not one of the wiki's 26 -- see the enum. Done before
	 * the MAC comes up, like everything else that the MAC reads. */
	Bcm80211ScratchWrite16(bus, coreAddr, kBcmScratchMinContention,
	                       params->isBPhy ? kBcmMinContentionB
	                                      : kBcmMinContentionG);
	Bcm80211ScratchWrite16(bus, coreAddr, kBcmScratchMaxContention,
	                       kBcmMaxContention);
	mark(report, kBcmInitContentionWindow, kBcmStepDone);

	/* Step 26: enable the MAC. Not here. The MAC starts receiving the moment it
	 * is enabled, and the rings it would receive into do not exist yet:
	 * BcmRadioStart does this once they do. */
	mark(report, kBcmInitEnableMac, kBcmStepElsewhere);
}

const char *Bcm80211InitStepName(Bcm80211InitStep step) {
	switch (step) {
	case kBcmInitMaskInterrupts:     return "1 mask interrupts";
	case kBcmInitPhyCalibration:     return "2 initial PHY calibration";
	case kBcmInitBackplaneTimeout:   return "3 backplane timeout fixup";
	case kBcmInitGpio:               return "8 GPIO setup";
	case kBcmInitInitialValues:      return "9 core-dependent initial values";
	case kBcmInitFifoSizes:          return "10/11 FIFO sizes";
	case kBcmInitAntennaSwap:        return "12 antenna swap threshold";
	case kBcmInitPio:                return "13 PIO";
	case kBcmInitInvalidateBcmcId:   return "14 invalidate BCMC frame ID";
	case kBcmInitSlotTiming:         return "15 slot timing";
	case kBcmInitFifoInterrupts:     return "16 FIFO interrupts";
	case kBcmInitMacPhyClockControl: return "17 MAC/PHY clock control";
	case kBcmInitDynamicClockDelay:  return "18 dynamic clock delay";
	case kBcmInitRecordCoreRev:      return "19 record core revision";
	case kBcmInitRetryLimits:        return "20 retry limits";
	case kBcmInitMacAddress:         return "21 MAC address and BSSID";
	case kBcmInitClearCrypto:        return "22 clear crypto engine";
	case kBcmInitDmaEngines:         return "23 DMA engines";
	case kBcmInitBand:               return "24 band";
	case kBcmInitQos:                return "25 QoS";
	case kBcmInitEnableMac:          return "26 enable MAC";
	case kBcmInitContentionWindow:   return "-- contention window (not in the 26)";
	default:                         return "?";
	}
}

const char *Bcm80211StepOutcomeName(Bcm80211StepOutcome outcome) {
	switch (outcome) {
	case kBcmStepDone:          return "done";
	case kBcmStepNotDocumented: return "SKIPPED, not documented";
	case kBcmStepNeedsCaller:   return "SKIPPED, caller supplied nothing";
	case kBcmStepNotApplicable: return "not applicable";
	case kBcmStepElsewhere:     return "done elsewhere";
	default:                    return "?";
	}
}

void Bcm80211DumpInitReport(const Bcm80211InitReport *report,
                            Bcm80211InitPrintf print, void *ctx) {
	int i;

	if (report == NULL || print == NULL) return;

	print(ctx, "coreinit: %u steps done, %u skipped\n",
	      (unsigned)report->doneCount, (unsigned)report->skippedCount);

	/* Everything, not just the failures. A step that ran is as much a part of
	 * the answer to "what state is this chip in" as one that did not. */
	for (i = 0; i < kBcmInitStepCount; i++) {
		/* Plain %s, no field width: the driver's log formatter supports
		 * zero-padded widths but not left justification, and a left-justified %34s would
		 * come out as the literal text. */
		print(ctx, "coreinit:   %s: %s\n",
		      Bcm80211InitStepName((Bcm80211InitStep)i),
		      Bcm80211StepOutcomeName((Bcm80211StepOutcome)report->outcome[i]));
	}
}
