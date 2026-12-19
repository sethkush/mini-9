/* os9lives -- bringing the 802.11 core to life, in order
 *
 * All the pieces have existed for a while and none of them has ever been run in
 * sequence: core80211.c can reset a core, clear its memory, stream microcode,
 * arm and stream PCM, and start the PSM; initvals.c can walk a blob; coreinit.c
 * can do the twenty-six-step init. This file is the order they go in, and the
 * decision, at each step, about whether it is safe to continue.
 *
 * Why the order is the whole content
 * ---------------------------------
 * Every step here depends on the previous one having actually worked, and on
 * this chip a failed step does not report itself -- it leaves a core that
 * answers reads with plausible values. Upload microcode to a core still in
 * reset and every write lands nowhere; the upload function returns the number
 * of words it wrote, which is the number it was asked to write, and reports
 * success. Apply initial values before the PSM is running and they go into
 * memory the microcode will clear when it starts.
 *
 * So this is a sequence with a STOP after each step, not a list of calls. The
 * project's rule about bounded waits applies with particular force: there is no
 * debugger on the target and no memory protection, so the difference between
 * "stopped at step 4 with a reason" and "hung somewhere" is the difference
 * between a diagnosis and another boot cycle.
 *
 * The one check that is worth more than all the others
 * --------------------------------------------------
 * After the PSM starts, the microcode reports its own revision through shared
 * memory. That number is the only end-to-end evidence that the right bytes
 * arrived in the right places: it is produced by code that was uploaded, read
 * back through a different mechanism than it was written, and it has a value
 * this driver can check against what the container claimed. Everything before
 * it is writes nobody has confirmed.
 *
 * A revision of 0 means no microcode is running. All-ones means the bus is not
 * answering. Both are reported distinctly, because they call for completely
 * different next moves -- and it is the same distinction Bcm80211IsResponding
 * makes, for the same reason.
 */

#ifndef OS9LIVES_BRINGUP_H
#define OS9LIVES_BRINGUP_H

#include <stdint.h>

#include "backplane.h"
#include "coreinit.h"
#include "firmware.h"

/* The steps, in execution order. Named so a log line can say where it stopped
 * without the reader counting calls in the source. */
typedef enum BcmBringupStep {
	kBcmBringupResetCore = 0,
	kBcmBringupCheckResponding,
	kBcmBringupAttachRadio,
	kBcmBringupResetPsm,
	kBcmBringupClearMemory,
	kBcmBringupUploadUcode,
	kBcmBringupUploadPcm,
	kBcmBringupStartPsm,
	kBcmBringupReadUcodeRev,
	kBcmBringupGpio,
	kBcmBringupApplyInitvals,
	kBcmBringupInitRadio,
	kBcmBringupCoreInit,
	kBcmBringupStepCount
} BcmBringupStep;

typedef enum BcmBringupOutcome {
	kBcmBringupNotReached = 0,   /* an earlier step stopped the sequence */
	kBcmBringupDone,
	kBcmBringupSkipped,          /* nothing to do: no PCM section, say */
	kBcmBringupFailed
} BcmBringupOutcome;

const char *BcmBringupStepName(BcmBringupStep step);
const char *BcmBringupOutcomeName(BcmBringupOutcome outcome);

typedef struct BcmBringupReport {
	uint8_t  outcome[kBcmBringupStepCount];

	/* Where it stopped, and whether it got all the way. `failedStep` is only
	 * meaningful when ok is 0. */
	int      ok;
	uint8_t  failedStep;

	/* What the chip said about itself. Kept even on failure, because a
	 * revision of 0 after a successful-looking upload is the single most
	 * informative thing this whole sequence can report. */
	uint32_t ucodeRev;
	uint16_t ucodePatch;
	int      busDead;          /* the revision read back as all-ones */
	int      revUnsupported;   /* real microcode, but not a revision we know */
	int      revMismatch;      /* the chip and the container disagree */

	uint32_t ucodeWords;
	uint32_t pcmWords;
	uint32_t initvalsApplied;

	Bcm80211InitReport init;
} BcmBringupReport;

/* Everything the sequence needs that it cannot work out for itself. The
 * firmware must already be parsed and valid -- this deliberately does not parse
 * it, so that a caller cannot reach the first chip write with an unvalidated
 * blob. See firmware.h on why validation has to happen first. */
typedef struct BcmBringupParams {
	const BcmFirmware *firmware;

	/* The radio's share of the sequence, as hooks so that this file does not
	 * depend on src/bwn. Any may be NULL, and then its step is skipped. The two
	 * that return int stop the sequence by returning 0. */
	int    (*attachRadio)(void *ctx);   /* core out of reset, no firmware yet */
	void   (*initGpio)(void *ctx);      /* firmware running */
	int    (*initRadio)(void *ctx);     /* initial values applied */
	void    *hookCtx;

	/* Passed through to Bcm80211CoreInit. */
	Bcm80211InitParams init;

	/* Flags for BcmCoreReset / Bcm80211CoreReset. */
	uint32_t coreFlags;
} BcmBringupParams;

/* Run the sequence. Returns 1 only if every step that was attempted succeeded
 * and the microcode reported a plausible revision.
 *
 * On failure the chip is left where it stopped, deliberately: unwinding would
 * mean resetting the core, which destroys the evidence in exactly the case
 * where the evidence is all there is. The caller should log the report and not
 * proceed to DMA.
 */
int BcmBringup(const BcmBus *bus, uint32_t coreAddr,
               const BcmBringupParams *params, BcmBringupReport *report);

typedef void (*BcmBringupPrintf)(void *ctx, const char *fmt, ...);
void BcmBringupDump(const BcmBringupReport *report,
                    BcmBringupPrintf print, void *ctx);

#endif /* OS9LIVES_BRINGUP_H */
