/* os9lives -- the 802.11 core bring-up sequence; see bringup.h */

#include <stddef.h>
#include <string.h>

#include "bringup.h"
#include "core80211.h"
#include "frame.h"
#include "initvals.h"
#include "shm.h"

const char *BcmBringupStepName(BcmBringupStep step) {
	switch (step) {
	case kBcmBringupResetCore:       return "reset the core";
	case kBcmBringupCheckResponding: return "check the core responds";
	case kBcmBringupAttachRadio:     return "identify the radio";
	case kBcmBringupResetPsm:        return "reset the PSM";
	case kBcmBringupClearMemory:     return "clear scratch and shared memory";
	case kBcmBringupUploadUcode:     return "upload microcode";
	case kBcmBringupUploadPcm:       return "upload PCM microcode";
	case kBcmBringupStartPsm:        return "start the PSM";
	case kBcmBringupReadUcodeRev:    return "read the microcode revision";
	case kBcmBringupGpio:            return "set up the pins";
	case kBcmBringupApplyInitvals:   return "apply initial values";
	case kBcmBringupInitRadio:       return "initialise the radio";
	case kBcmBringupCoreInit:        return "core init";
	case kBcmBringupStepCount:       break;
	}
	return "?";
}

const char *BcmBringupOutcomeName(BcmBringupOutcome outcome) {
	switch (outcome) {
	case kBcmBringupNotReached: return "not reached";
	case kBcmBringupDone:       return "done";
	case kBcmBringupSkipped:    return "skipped";
	case kBcmBringupFailed:     return "FAILED";
	}
	return "?";
}

static void mark(BcmBringupReport *r, BcmBringupStep step,
                 BcmBringupOutcome outcome) {
	r->outcome[step] = (uint8_t)outcome;
}

/* Stop the sequence at `step`. Separated out so that every failure path records
 * the same three things and cannot record two of them. */
static int stop(BcmBringupReport *r, BcmBringupStep step) {
	mark(r, step, kBcmBringupFailed);
	r->failedStep = (uint8_t)step;
	r->ok = 0;
	return 0;
}

int BcmBringup(const BcmBus *bus, uint32_t coreAddr,
               const BcmBringupParams *params, BcmBringupReport *report) {
	const BcmFwSection *ucode, *pcm, *ivs, *band;
	BcmUcodeInfo info;

	if (report == NULL) return 0;
	memset(report, 0, sizeof(*report));

	if (bus == NULL || params == NULL) return stop(report, kBcmBringupResetCore);

	/* The firmware must arrive already validated. Re-parsing here would be the
	 * kind of defensive duplication that hides a caller doing it wrong; refusing
	 * makes the contract enforceable. See firmware.h on why a single validation
	 * before the first write is the whole point. */
	if (params->firmware == NULL || !params->firmware->valid)
		return stop(report, kBcmBringupUploadUcode);

	ucode = BcmFwFind(params->firmware, kBcmFwSectionUcode);
	if (ucode == NULL) return stop(report, kBcmBringupUploadUcode);
	pcm = BcmFwFind(params->firmware, kBcmFwSectionPcm);
	ivs = BcmFwFind(params->firmware, kBcmFwSectionInitvals);
	band = BcmFwFind(params->firmware, kBcmFwSectionBsInitvals);

	/* --- 1. Reset the core ------------------------------------------------
	 *
	 * Everything else is meaningless without this. A core in reset accepts
	 * writes and discards them, so an upload to a core that was never taken out
	 * of reset returns the full word count and reports success -- which is the
	 * single most misleading failure available in this whole sequence. */
	Bcm80211CoreReset(bus, coreAddr, params->coreFlags);
	mark(report, kBcmBringupResetCore, kBcmBringupDone);

	/* --- 2. Does it answer? ----------------------------------------------
	 *
	 * Before writing anything. Bcm80211IsResponding distinguishes a core that
	 * is out of reset from a bus that is returning all-ones for everything,
	 * and doing that check here means a dead bus is reported as a dead bus
	 * rather than as a microcode that would not start six steps later. */
	if (!Bcm80211IsResponding(bus, coreAddr))
		return stop(report, kBcmBringupCheckResponding);
	mark(report, kBcmBringupCheckResponding, kBcmBringupDone);

	/* Before the microcode goes in: identifying some PHYs resets the core. */
	if (params->attachRadio == NULL) {
		mark(report, kBcmBringupAttachRadio, kBcmBringupSkipped);
	} else {
		if (!params->attachRadio(params->hookCtx))
			return stop(report, kBcmBringupAttachRadio);
		mark(report, kBcmBringupAttachRadio, kBcmBringupDone);
	}

	/* --- 3. PSM into reset ----------------------------------------------- */
	Bcm80211ResetPsm(bus, coreAddr);
	mark(report, kBcmBringupResetPsm, kBcmBringupDone);

	/* --- 4. Clear scratch and shared memory ------------------------------
	 *
	 * Between the PSM reset and the upload, which is where both drivers put it.
	 * Stale shared memory is worse than zeroed shared memory: the new microcode
	 * reads SHM expecting the driver's values, and whatever the previous
	 * firmware left there is a plausible-looking wrong answer. */
	Bcm80211ClearUcodeMemory(bus, coreAddr);
	mark(report, kBcmBringupClearMemory, kBcmBringupDone);

	/* --- 5. Microcode ----------------------------------------------------
	 *
	 * The word count is checked against what was asked for. That is a weak
	 * check -- the function computes it from its own loop, so it cannot detect
	 * writes that went nowhere -- and it is here only to catch the argument
	 * validation inside it refusing the section outright. The real check on
	 * this step is step 8. */
	report->ucodeWords = Bcm80211LoadMicrocodeBE(bus, coreAddr, ucode->data,
	                                             ucode->length);
	if (report->ucodeWords != BcmFwWordCount(ucode))
		return stop(report, kBcmBringupUploadUcode);
	mark(report, kBcmBringupUploadUcode, kBcmBringupDone);

	/* --- 6. PCM microcode -----------------------------------------------
	 *
	 * Optional in the container, so a missing section is skipped rather than
	 * failed -- but a section that is PRESENT and does not upload fully is a
	 * failure, because that means the blob said one thing and the loader did
	 * another. */
	if (pcm == NULL) {
		mark(report, kBcmBringupUploadPcm, kBcmBringupSkipped);
	} else {
		report->pcmWords = Bcm80211LoadPcmBE(bus, coreAddr, pcm->data,
		                                     pcm->length);
		if (report->pcmWords != BcmFwWordCount(pcm))
			return stop(report, kBcmBringupUploadPcm);
		mark(report, kBcmBringupUploadPcm, kBcmBringupDone);
	}

	/* --- 7. Start the PSM ------------------------------------------------
	 *
	 * Bounded: one second, polled every 100µs. If the microcode never raises
	 * MAC Suspended it has either not started or is not the microcode we think
	 * it is, and in both cases continuing would be writing configuration into a
	 * core that will not use it. */
	if (!Bcm80211StartPsm(bus, coreAddr))
		return stop(report, kBcmBringupStartPsm);
	mark(report, kBcmBringupStartPsm, kBcmBringupDone);

	/* --- 8. What does it say it is? --------------------------------------
	 *
	 * THE check. This is the first and only end-to-end evidence in the sequence
	 * that the right bytes reached the right places: the value is produced by
	 * code that was uploaded, read back through a different mechanism than it
	 * was written, and compared against an independent claim.
	 *
	 * The two failure shapes are kept apart because they call for opposite next
	 * moves. All-ones means the bus stopped answering -- nothing about the
	 * firmware is implicated. Zero, or an implausible value, means microcode is
	 * not running or is not what we sent. */
	Bcm80211ReadUcodeInfo(bus, coreAddr, &info);
	report->ucodeRev = info.revision;
	report->ucodePatch = info.patch;

	if (info.revision == 0xFFFF) {
		report->busDead = 1;
		return stop(report, kBcmBringupReadUcodeRev);
	}
	if (!info.plausible)
		return stop(report, kBcmBringupReadUcodeRev);
	if (BcmTxHeaderLayoutFor((uint16_t)info.revision) == NULL) {
		report->revUnsupported = 1;
		return stop(report, kBcmBringupReadUcodeRev);
	}
	mark(report, kBcmBringupReadUcodeRev, kBcmBringupDone);

	/* A disagreement between the chip and the container is recorded but NOT
	 * fatal. The chip is the authority on what is running, and a container built
	 * with a wrong claim is a build-time mistake that should be visible without
	 * stopping a bring-up that is otherwise working. It usually means the
	 * container was assembled from a different firmware version than its header
	 * says -- which would then silently select the wrong TX header layout, so it
	 * matters enough to print. */
	if (params->firmware->claimedUcodeRev != 0 &&
	    params->firmware->claimedUcodeRev != (uint16_t)info.revision)
		report->revMismatch = 1;

	if (params->initGpio == NULL) {
		mark(report, kBcmBringupGpio, kBcmBringupSkipped);
	} else {
		params->initGpio(params->hookCtx);
		mark(report, kBcmBringupGpio, kBcmBringupDone);
	}

	/* --- 9. Initial values ----------------------------------------------
	 *
	 * After the PSM is running, not before: the microcode clears parts of its
	 * own memory as it starts, so values written earlier would be lost with no
	 * indication. Apply validates the whole blob before its first write, so
	 * there is no half-applied state to reason about. */
	if (ivs == NULL) {
		mark(report, kBcmBringupApplyInitvals, kBcmBringupSkipped);
	} else {
		BcmInitvalsStats stats;
		BcmInitvalsResult r = BcmInitvalsApply(bus, coreAddr, ivs->data,
		                                       ivs->length, &stats);
		report->initvalsApplied = stats.records;
		if (r != kBcmIvOk) return stop(report, kBcmBringupApplyInitvals);

		/* The values for the 2.4 GHz band go on top of the general ones. */
		if (band != NULL) {
			r = BcmInitvalsApply(bus, coreAddr, band->data, band->length,
			                     &stats);
			report->initvalsApplied += stats.records;
			if (r != kBcmIvOk) return stop(report, kBcmBringupApplyInitvals);
		}
		mark(report, kBcmBringupApplyInitvals, kBcmBringupDone);
	}

	if (params->initRadio == NULL) {
		mark(report, kBcmBringupInitRadio, kBcmBringupSkipped);
	} else {
		if (!params->initRadio(params->hookCtx))
			return stop(report, kBcmBringupInitRadio);
		mark(report, kBcmBringupInitRadio, kBcmBringupDone);
	}

	/* --- 10. Core init --------------------------------------------------- */
	Bcm80211CoreInit(bus, coreAddr, &params->init, &report->init);
	mark(report, kBcmBringupCoreInit, kBcmBringupDone);

	report->ok = 1;
	return 1;
}

void BcmBringupDump(const BcmBringupReport *report,
                    BcmBringupPrintf print, void *ctx) {
	unsigned i;

	if (print == NULL || report == NULL) return;

	print(ctx, "bringup: %s\n", report->ok ? "SUCCEEDED"
	                                       : "stopped before completion");

	for (i = 0; i < (unsigned)kBcmBringupStepCount; i++) {
		print(ctx, "bringup:  %2u %s: %s\n", i + 1,
		      BcmBringupStepName((BcmBringupStep)i),
		      BcmBringupOutcomeName((BcmBringupOutcome)report->outcome[i]));
	}

	print(ctx, "bringup: microcode %u words, PCM %u words, %u initval records\n",
	      (unsigned)report->ucodeWords, (unsigned)report->pcmWords,
	      (unsigned)report->initvalsApplied);

	if (report->busDead) {
		print(ctx, "bringup: the microcode revision read back as all-ones --"
		           " the BUS stopped answering, not the firmware\n");
	} else {
		print(ctx, "bringup: microcode reports revision %u (patch %u)\n",
		      (unsigned)report->ucodeRev, (unsigned)report->ucodePatch);
	}

	if (report->revUnsupported)
		print(ctx, "bringup: that revision is not supported -- 297 to 597 are\n");

	if (report->revMismatch)
		print(ctx, "bringup: WARNING the container claimed a different"
		           " microcode revision -- the TX header layout may be wrong\n");

	if (!report->ok)
		print(ctx, "bringup: stopped at step %u, %s\n",
		      (unsigned)report->failedStep + 1,
		      BcmBringupStepName((BcmBringupStep)report->failedStep));
}
