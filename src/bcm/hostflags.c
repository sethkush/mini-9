/* os9lives -- BCM43xx host flags; see hostflags.h */

#include <stddef.h>

#include "hostflags.h"

static const BcmHostFlagInfo gFlags[] = {
	{ kBcmHfUcodeAntDiv,        "ucode antenna diversity help", kBcmHfCallerChoice },
	{ kBcmHfSymWorkaround,      "SYM workaround",               kBcmHfIfGPhy },
	{ kBcmHfRxPullupWorkaround, "RX pullup workaround",         kBcmHfNever },
	{ kBcmHfCckPowerBoost,      "4 dB CCK power boost",         kBcmHfIfGPhyRevBelow3 },
	{ kBcmHfBtCoexistence,      "bluetooth coexistence",        kBcmHfUnknown },
	{ kBcmHfGmodeDcCanceller,   "g-mode DC canceller filter bw", kBcmHfIfGPhyRev1 },
	{ kBcmHfPaGainOfdmBoost,    "PA gain OFDM boost",           kBcmHfIfGPhyAndPactrl },
	{ kBcmHfEnableAcpr,         "enable ACPR",                  kBcmHfPerChannel },
	{ kBcmHfEnableEdcf,         "enable EDCF",                  kBcmHfIfCoreRevAbove4AndWme },
	{ kBcmHfTssiResetPsm,       "TSSI reset PSM ucode workaround", kBcmHfNever },
	{ kBcmHfNoSlowClockReq,     "disable slow clock request",   kBcmHfCallerChoice },
	{ kBcmHfAciWorkaround,      "enable ACI workaround",        kBcmHfIfGPhyAci },
	{ kBcmHfRadio2060Workaround, "2060 radio workaround",       kBcmHfIfAPhy },
	{ kBcmHfRadarWorkaround,    "radar workaround",             kBcmHfNever },
	{ kBcmHfUseDefaultKeys,     "enable use of default keys",   kBcmHfCallerChoice },
	{ kBcmHfAfterburner,        "afterburner enabled",          kBcmHfCallerChoice },
	{ kBcmHfBt4Priority,        "bluetooth 4-priority coexistence", kBcmHfNever },
	{ kBcmHfFastWakeUcode,      "fast wake-up ucode",           kBcmHfNever },
	{ kBcmHfForceVcoRecalc,     "force VCO recalculation",      kBcmHfIfRadio2050RevBelow6 },
	{ kBcmHfPciSlowClockWar,    "PCI slow clock workaround",    kBcmHfIfPciCoreRevAtMost10 },
	{ kBcmHfSkipAdjustTsf,      "skip adjust TSF",              kBcmHfCallerChoice },
	{ kBcmHf4318Tssi,           "4318 TSSI",                    kBcmHfCallerChoice },
	{ kBcmHfFlushBcmcFifo,      "flush broadcast/multicast FIFO", kBcmHfCallerChoice },
	{ kBcmHfHwPowerControl,     "enable hardware power control", kBcmHfCallerChoice },
	{ kBcmHfBtCoexAltPins,      "bluetooth coexistence alt pins", kBcmHfUnknown },
	{ kBcmHfBtCheckDuringTx,    "bluetooth check during TX",    kBcmHfNever },
	{ kBcmHfSkipCfpUpdate,      "skip CFP update",              kBcmHfCallerChoice },
	{ kBcmHfNphy40MhzWar,       "N PHY 40 MHz workaround",      kBcmHfIfNPhyRevBelow2 },
	/* THE FOUR ANTENNA-SELECTION FLAGS ARE DELIBERATELY NOT AUTOMATIC.
	 *
	 * The wiki conditions them on "ucode rev <= 12" and "ucode rev >= 13".
	 * Taken at face value against the revision this driver actually reads from
	 * SHM -- OpenFWWF reports 410 -- every card would get the MIMO antenna
	 * selection flags, on a G PHY, which has one antenna chain and no MIMO.
	 *
	 * So the two numbers are not the same scale. 351 and 410 are TX header
	 * format revisions; "rev <= 12" is counting something else. Rather than
	 * guess which, all four are marked unknown and stay out of the recommended
	 * set. Enabling a MIMO workaround on a single-chain radio is exactly the
	 * class of mistake this table exists to prevent. */
	{ kBcmHfAntSelEnable,       "antenna selection enable",     kBcmHfUnknown },
	{ kBcmHfAntSelMode,         "antenna selection mode",       kBcmHfUnknown },
	{ kBcmHfMimoAntSel,         "MIMO antenna selection",       kBcmHfUnknown },
	{ kBcmHfMimoAntSelMode,     "MIMO antenna selection mode",  kBcmHfUnknown },
	{ kBcmHfNphyMladvWar,       "N PHY MLADV workaround",       kBcmHfUnknown }
};

#define kNumFlags ((uint32_t)(sizeof(gFlags) / sizeof(gFlags[0])))

const BcmHostFlagInfo *BcmHostFlagTable(uint32_t *count) {
	if (count) *count = kNumFlags;
	return gFlags;
}

const char *BcmHostFlagName(uint64_t singleBit) {
	uint32_t i;
	for (i = 0; i < kNumFlags; i++)
		if (gFlags[i].mask == singleBit) return gFlags[i].name;
	return "unknown";
}

const char *BcmHfConditionName(BcmHfCondition c) {
	switch (c) {
	case kBcmHfAlways:                 return "always";
	case kBcmHfNever:                  return "off";
	case kBcmHfUnknown:                return "unknown";
	case kBcmHfIfGPhy:                 return "G PHY";
	case kBcmHfIfGPhyRevBelow3:        return "G PHY rev < 3";
	case kBcmHfIfGPhyRev1:             return "G PHY rev 1";
	case kBcmHfIfGPhyAndPactrl:        return "G PHY with BFL_PACTRL";
	case kBcmHfIfGPhyAci:              return "G PHY with ACI";
	case kBcmHfIfAPhy:                 return "A PHY";
	case kBcmHfIfNPhyRevBelow2:        return "N PHY rev < 2";
	case kBcmHfIfCoreRevAbove4AndWme:  return "core rev > 4 with WME";
	case kBcmHfIfPciCoreRevAtMost10:   return "PCI core rev <= 10";
	case kBcmHfIfRadio2050RevBelow6:   return "2050 radio rev < 6";
	case kBcmHfIfUcodeRevAtMost12:     return "ucode rev <= 12";
	case kBcmHfIfUcodeRevAtLeast13:    return "ucode rev >= 13";
	case kBcmHfPerChannel:             return "per channel";
	case kBcmHfCallerChoice:           return "caller's choice";
	default:                           return "?";
	}
}

int BcmHostFlagApplies(const BcmHostFlagInfo *flag,
                       const BcmHostFlagContext *ctx) {
	if (flag == NULL || ctx == NULL) return 0;

	switch (flag->condition) {
	case kBcmHfAlways:
		return 1;

	/* "Off", "unknown", per-channel and caller's-choice all return 0 here, but
	 * for different reasons, and the distinction is kept in the table rather
	 * than collapsed. "Off" means the specification says not to use it;
	 * "unknown" means nobody established when it applies; per-channel and
	 * caller's-choice mean this function is the wrong place to decide. Only
	 * the last two are things a caller may legitimately OR in afterwards. */
	case kBcmHfNever:
	case kBcmHfUnknown:
	case kBcmHfPerChannel:
	case kBcmHfCallerChoice:
		return 0;

	case kBcmHfIfGPhy:
		return ctx->phyType == kBcmPhyTypeG;
	case kBcmHfIfGPhyRevBelow3:
		return ctx->phyType == kBcmPhyTypeG && ctx->phyRev < 3;
	case kBcmHfIfGPhyRev1:
		return ctx->phyType == kBcmPhyTypeG && ctx->phyRev == 1;
	case kBcmHfIfGPhyAndPactrl:
		return ctx->phyType == kBcmPhyTypeG && ctx->boardPactrl;
	case kBcmHfIfGPhyAci:
		return ctx->phyType == kBcmPhyTypeG && ctx->gphyAci;
	case kBcmHfIfAPhy:
		return ctx->phyType == kBcmPhyTypeA;
	case kBcmHfIfNPhyRevBelow2:
		return ctx->phyType == kBcmPhyTypeN && ctx->phyRev < 2;
	case kBcmHfIfCoreRevAbove4AndWme:
		return ctx->coreRev > 4 && ctx->wmeEnabled;
	case kBcmHfIfPciCoreRevAtMost10:
		return ctx->pciCoreRev <= 10;
	case kBcmHfIfRadio2050RevBelow6:
		return ctx->radioRev < 6;
	case kBcmHfIfUcodeRevAtMost12:
		return ctx->ucodeRev <= 12;
	case kBcmHfIfUcodeRevAtLeast13:
		return ctx->ucodeRev >= 13;
	default:
		return 0;
	}
}

uint64_t BcmRecommendedHostFlags(const BcmHostFlagContext *ctx) {
	uint64_t flags = 0;
	uint32_t i;

	if (ctx == NULL) return 0;
	for (i = 0; i < kNumFlags; i++)
		if (BcmHostFlagApplies(&gFlags[i], ctx)) flags |= gFlags[i].mask;
	return flags;
}

/* --------------------------------------------------------- SHM words --- */

void BcmHostFlagsToWords(uint64_t flags, uint16_t *lo, uint16_t *mid,
                         uint16_t *hi) {
	if (lo)  *lo  = (uint16_t)(flags & 0xFFFF);
	if (mid) *mid = (uint16_t)((flags >> 16) & 0xFFFF);
	if (hi)  *hi  = (uint16_t)((flags >> 32) & 0xFFFF);
}

uint64_t BcmHostFlagsFromWords(uint16_t lo, uint16_t mid, uint16_t hi) {
	return (uint64_t)lo | ((uint64_t)mid << 16) | ((uint64_t)hi << 32);
}

int BcmHostFlagsFit(uint64_t flags) {
	return (flags & ~kBcmHostFlagsMax) == 0;
}

void BcmDumpHostFlags(uint64_t flags, BcmHostFlagPrintf print, void *ctx) {
	uint32_t i;

	if (print == NULL) return;

	print(ctx, "hostflags: %08x%08x%s\n",
	      (uint32_t)(flags >> 32), (uint32_t)(flags & 0xFFFFFFFFUL),
	      BcmHostFlagsFit(flags) ? "" : " -- TOO WIDE FOR SHM");

	for (i = 0; i < kNumFlags; i++) {
		if (flags & gFlags[i].mask)
			print(ctx, "hostflags:   %s (%s)\n", gFlags[i].name,
			      BcmHfConditionName(gFlags[i].condition));
	}

	/* Anything set that is not in the table is worth saying out loud: it is
	 * either a flag nobody transcribed or a value that arrived corrupted. */
	{
		uint64_t known = 0;
		for (i = 0; i < kNumFlags; i++) known |= gFlags[i].mask;
		if (flags & ~known)
			print(ctx, "hostflags:   plus %08x%08x NOT IN THE TABLE\n",
			      (uint32_t)((flags & ~known) >> 32),
			      (uint32_t)((flags & ~known) & 0xFFFFFFFFUL));
	}
}
