/* os9lives -- 802.11 core initialisation
 *
 * The wiki's CoreInit page lists 26 steps. Seven of them are the microcode
 * upload, already in core80211.c. This file does the ones that are shared
 * memory and register writes with documented offsets, and -- just as
 * importantly -- REPORTS THE ONES IT SKIPPED.
 *
 * Why the report matters more than the code
 * -----------------------------------------
 * A partial init that silently does eleven of twenty-six steps is worse than
 * no init at all: the card half-works, and every subsequent failure has
 * nineteen possible explanations. So Bcm80211CoreInit fills in a report naming
 * exactly which steps ran, which were skipped because they are not documented
 * well enough to write, and which were skipped because the caller did not
 * supply what they need. The driver logs that inventory. When something does
 * not work on the mini, the first question -- "what did we not do?" -- has a
 * printed answer.
 *
 * Source: bcm-v4.sipsolutions.net/802.11/CoreInit and /ObjectMemory.
 * Unverified.
 */

#ifndef OS9LIVES_COREINIT_H
#define OS9LIVES_COREINIT_H

#include <stdint.h>

#include "backplane.h"
#include "core80211.h"
#include "initvals.h"

/* SCC Fast Powerup Delay, in the IHR region. The Init page says to write the
 * clock-control fast powerup delay here for core revisions above 4. */
#define kBcm80211RegSccFastPwrupDelay 0x06A8

/* The 26 steps, numbered as the wiki numbers them. Only the ones this file has
 * an opinion about are named. */
typedef enum Bcm80211InitStep {
	kBcmInitMaskInterrupts = 0,   /* 1  */
	kBcmInitPhyCalibration,       /* 2  */
	kBcmInitBackplaneTimeout,     /* 3  */
	kBcmInitGpio,                 /* 8  */
	kBcmInitInitialValues,        /* 9  */
	kBcmInitFifoSizes,            /* 10, 11 */
	kBcmInitAntennaSwap,          /* 12 */
	kBcmInitPio,                  /* 13 */
	kBcmInitInvalidateBcmcId,     /* 14 */
	kBcmInitSlotTiming,           /* 15 */
	kBcmInitFifoInterrupts,       /* 16 */
	kBcmInitMacPhyClockControl,   /* 17 */
	kBcmInitDynamicClockDelay,    /* 18 */
	kBcmInitRecordCoreRev,        /* 19 */
	kBcmInitRetryLimits,          /* 20 */
	kBcmInitMacAddress,           /* 21 */
	kBcmInitClearCrypto,          /* 22 */
	kBcmInitDmaEngines,           /* 23 */
	kBcmInitBand,                 /* 24 */
	kBcmInitQos,                  /* 25 */
	kBcmInitEnableMac,            /* 26 */

	/* Not in the wiki's list of 26. Both drivers set the contention window
	 * during core init and the MAC will not back off correctly without it, so
	 * it is done -- but numbered outside the sequence and named as an
	 * addition, so the report never implies the wiki called for it. */
	kBcmInitContentionWindow,     /* -- */
	kBcmInitStepCount
} Bcm80211InitStep;

typedef enum Bcm80211StepOutcome {
	kBcmStepDone = 0,
	kBcmStepNotDocumented,   /* the wiki does not say enough to write it */
	kBcmStepNeedsCaller,     /* documented, but the caller supplied nothing */
	kBcmStepNotApplicable,   /* this core revision or configuration */
	kBcmStepElsewhere        /* done, but by another part of the driver */
} Bcm80211StepOutcome;

typedef struct Bcm80211InitReport {
	uint8_t outcome[kBcmInitStepCount];
	uint8_t doneCount;
	uint8_t skippedCount;
} Bcm80211InitReport;

typedef struct Bcm80211InitParams {
	uint8_t  coreRev;

	/* Step 9. The per-chip blob, from disk. NULL means skip. */
	const uint8_t *initvals;
	uint32_t       initvalsLen;

	/* Step 21. Six bytes each; NULL means skip the whole step rather than
	 * program an all-zero address, which is a real (and wrong) setting. */
	const uint8_t *macAddress;
	const uint8_t *bssid;

	/* Step 20, plain limits. Zero for either is not "unset" -- zero retries
	 * is meaningful -- so a separate flag says whether they were supplied. */
	uint16_t shortRetry;
	uint16_t longRetry;
	int      havePlainRetryLimits;

	/* Step 24. A B PHY gets a larger minimum contention window. */
	int      isBPhy;

	/* Step 12. Zero means the caller has no value and the step is skipped
	 * rather than being given a zero threshold, which is a real setting. */
	uint16_t antennaSwapThreshold;

	/* Step 15. 802.11b/g slot times are 20µs long and 9µs short. Zero means
	 * skip. This goes to register 0x0684, not SHM -- see Bcm80211SetSlotTime.
	 *
	 * sifsTime is kept in the struct but no longer written. Neither driver
	 * writes SIFS at init, and SHM 0x000E is next door to the slot-time
	 * location that b43 found actively harmful to write. Left named rather
	 * than deleted so that a future reader asking "why is SIFS not set?" finds
	 * this sentence instead of nothing. */
	uint16_t slotTime;
	uint16_t sifsTime;

	/* Step 18, core rev > 4 only. BcmChipset.powerupDelay; zero means skip. */
	uint16_t fastPowerupDelay;

	/* Step 20. Fallback retry limits only -- see the note in coreinit.c. */
	uint16_t shortFallbackRetry;
	uint16_t longFallbackRetry;
	int      haveRetryLimits;
} Bcm80211InitParams;

/* Run every step this file can. Never fails as a whole: a step that cannot be
 * done is recorded, not fatal, because a caller that gets one step short is
 * better served by knowing which one than by a single false return. */
void Bcm80211CoreInit(const BcmBus *bus, uint32_t coreAddr,
                      const Bcm80211InitParams *params,
                      Bcm80211InitReport *report);

const char *Bcm80211InitStepName(Bcm80211InitStep step);
const char *Bcm80211StepOutcomeName(Bcm80211StepOutcome outcome);

typedef void (*Bcm80211InitPrintf)(void *ctx, const char *fmt, ...);
void Bcm80211DumpInitReport(const Bcm80211InitReport *report,
                            Bcm80211InitPrintf print, void *ctx);

#endif /* OS9LIVES_COREINIT_H */
