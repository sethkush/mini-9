/* Host tests for the host-flag table.
 *
 * These flags enable workarounds that deliberately misprogram the hardware to
 * compensate for a defect. Applying one to a part that does not have the
 * defect breaks a part that was working -- so the conditions matter more than
 * the bit values, and that is what these tests are mostly about.
 *
 * The most useful case here is the actual target: a BCM4318, G PHY, 802.11
 * core revision 9, microcode 410. If the recommender gets that wrong, it gets
 * it wrong on the only card this project will ever meet.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/hostflags.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) { printf("ok   %s\n", what); }
	else      { printf("FAIL %s\n", what); failures++; }
}

static void eqU64(const char *what, unsigned long long got,
                  unsigned long long want) {
	if (got == want) { printf("ok   %s (%llx)\n", what, got); }
	else { printf("FAIL %s: got %llx want %llx\n", what, got, want); failures++; }
}

static void prn(void *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }

/* The target part. */
static void targetCard(BcmHostFlagContext *c) {
	memset(c, 0, sizeof(*c));
	c->phyType = kBcmPhyTypeG;
	c->phyRev = 1;
	c->coreRev = 9;        /* established: BCM4318 */
	c->pciCoreRev = 10;
	c->radioRev = 8;
	c->ucodeRev = 410;     /* established: OpenFWWF */
}

int main(void) {
	printf("Host flag tests\n\n");

	/* --- the table itself ---------------------------------------------- */
	{
		uint32_t n, i, j;
		const BcmHostFlagInfo *t = BcmHostFlagTable(&n);
		int dupes = 0, notSingleBit = 0, tooWide = 0;

		ok("the table is not empty", n > 0);
		for (i = 0; i < n; i++) {
			/* Every mask must be exactly one bit: a two-bit "flag" would mean
			 * two workarounds enabled by one table row. */
			if (t[i].mask == 0 || (t[i].mask & (t[i].mask - 1))) notSingleBit = 1;
			if (!BcmHostFlagsFit(t[i].mask)) tooWide = 1;
			for (j = i + 1; j < n; j++)
				if (t[i].mask == t[j].mask) dupes = 1;
		}
		ok("every mask is a single bit", !notSingleBit);
		ok("no two rows claim the same bit", !dupes);
		/* Anything past bit 47 could never be written, so it has no business
		 * being in the table at all. */
		ok("every flag in the table fits the 48-bit SHM window", !tooWide);

		ok("flags are named", strcmp(BcmHostFlagName(kBcmHfSymWorkaround),
		                             "SYM workaround") == 0);
		ok("an unlisted bit is named, not hidden",
		   strcmp(BcmHostFlagName(0x4000000000000000ULL), "unknown") == 0);
		ok("conditions are named",
		   strcmp(BcmHfConditionName(kBcmHfIfGPhy), "G PHY") == 0);
	}

	/* --- the target card ------------------------------------------------- */
	{
		BcmHostFlagContext c;
		uint64_t f;

		targetCard(&c);
		f = BcmRecommendedHostFlags(&c);

		ok("the SYM workaround applies to a G PHY", (f & kBcmHfSymWorkaround) != 0);
		ok("so does the 4 dB CCK power boost at PHY rev 1",
		   (f & kBcmHfCckPowerBoost) != 0);
		ok("and the g-mode DC canceller at PHY rev exactly 1",
		   (f & kBcmHfGmodeDcCanceller) != 0);
		ok("the PCI slow clock workaround applies at PCI core rev 10",
		   (f & kBcmHfPciSlowClockWar) != 0);

		/* The one this table exists to prevent. MIMO antenna selection on a
		 * single-chain G PHY would be nonsense, and a naive reading of the
		 * wiki's "ucode rev >= 13" against microcode 410 would set it. */
		ok("MIMO antenna selection is NOT set on a G PHY with microcode 410",
		   (f & kBcmHfMimoAntSel) == 0);
		ok("nor its mode bit", (f & kBcmHfMimoAntSelMode) == 0);
		ok("nor the older antenna-selection pair",
		   (f & (kBcmHfAntSelEnable | kBcmHfAntSelMode)) == 0);

		/* Nothing belonging to another PHY. */
		ok("no A PHY radio workaround", (f & kBcmHfRadio2060Workaround) == 0);
		ok("no N PHY 40 MHz workaround", (f & kBcmHfNphy40MhzWar) == 0);

		/* Nothing the specification says is off. */
		ok("nothing marked off is set",
		   (f & (kBcmHfRxPullupWorkaround | kBcmHfTssiResetPsm |
		         kBcmHfRadarWorkaround | kBcmHf4318Tssi |
		         kBcmHfBtCheckDuringTx | kBcmHfFastWakeUcode)) == 0);

		/* The 4318 TSSI flag is named for our exact chip and is still
		 * documented as off. Worth its own assertion so nobody "helpfully"
		 * turns it on because the name matches. */
		ok("the flag named 4318 TSSI is off even on a 4318",
		   (f & kBcmHf4318Tssi) == 0);

		/* Policy is not errata: the recommender must not decide these. */
		ok("afterburner is left to the caller", (f & kBcmHfAfterburner) == 0);
		ok("ACPR is left to the caller, being per-channel",
		   (f & kBcmHfEnableAcpr) == 0);
		ok("hardware power control is left to the caller",
		   (f & kBcmHfHwPowerControl) == 0);

		ok("the recommended set fits SHM", BcmHostFlagsFit(f));
	}

	/* --- conditions actually discriminate --------------------------------- */
	{
		BcmHostFlagContext c;

		/* PHY revision 3 loses the CCK boost; revision 2 keeps it. */
		targetCard(&c); c.phyRev = 3;
		ok("PHY rev 3 does not get the CCK power boost",
		   (BcmRecommendedHostFlags(&c) & kBcmHfCckPowerBoost) == 0);
		targetCard(&c); c.phyRev = 2;
		ok("PHY rev 2 does", (BcmRecommendedHostFlags(&c) & kBcmHfCckPowerBoost) != 0);
		/* ...but the DC canceller is rev 1 exactly, not "below 3". */
		ok("PHY rev 2 does NOT get the rev-1-only DC canceller",
		   (BcmRecommendedHostFlags(&c) & kBcmHfGmodeDcCanceller) == 0);

		/* PCI core rev 11 is past the slow-clock erratum. */
		targetCard(&c); c.pciCoreRev = 11;
		ok("PCI core rev 11 does not get the slow clock workaround",
		   (BcmRecommendedHostFlags(&c) & kBcmHfPciSlowClockWar) == 0);

		/* EDCF needs both a new enough core and WME actually enabled. */
		targetCard(&c);
		ok("EDCF is off without WME",
		   (BcmRecommendedHostFlags(&c) & kBcmHfEnableEdcf) == 0);
		c.wmeEnabled = 1;
		ok("EDCF is on with WME on core rev 9",
		   (BcmRecommendedHostFlags(&c) & kBcmHfEnableEdcf) != 0);
		c.coreRev = 4;
		ok("but not on core rev 4",
		   (BcmRecommendedHostFlags(&c) & kBcmHfEnableEdcf) == 0);

		/* Board flag gates the PA gain boost. */
		targetCard(&c);
		ok("PA gain OFDM boost is off without BFL_PACTRL",
		   (BcmRecommendedHostFlags(&c) & kBcmHfPaGainOfdmBoost) == 0);
		c.boardPactrl = 1;
		ok("and on with it",
		   (BcmRecommendedHostFlags(&c) & kBcmHfPaGainOfdmBoost) != 0);

		/* An A PHY gets its own flag and none of the G ones. */
		targetCard(&c); c.phyType = kBcmPhyTypeA;
		{
			uint64_t f = BcmRecommendedHostFlags(&c);
			ok("an A PHY gets the 2060 radio workaround",
			   (f & kBcmHfRadio2060Workaround) != 0);
			ok("and none of the G PHY ones",
			   (f & (kBcmHfSymWorkaround | kBcmHfCckPowerBoost |
			         kBcmHfGmodeDcCanceller)) == 0);
		}

		/* An unknown PHY must get no PHY-conditional flags at all rather than
		 * defaulting into somebody's. */
		targetCard(&c); c.phyType = kBcmPhyTypeUnknown;
		{
			uint64_t f = BcmRecommendedHostFlags(&c);
			ok("an unknown PHY gets no PHY-specific workarounds",
			   (f & (kBcmHfSymWorkaround | kBcmHfCckPowerBoost |
			         kBcmHfGmodeDcCanceller | kBcmHfRadio2060Workaround |
			         kBcmHfNphy40MhzWar)) == 0);
		}
	}

	/* --- SHM word packing -------------------------------------------------- */
	{
		uint16_t lo, mid, hi;

		BcmHostFlagsToWords(0x0000AAAABBBBCCCCULL, &lo, &mid, &hi);
		eqU64("low word", lo, 0xCCCC);
		eqU64("middle word", mid, 0xBBBB);
		eqU64("high word", hi, 0xAAAA);
		eqU64("and it round-trips",
		      BcmHostFlagsFromWords(lo, mid, hi), 0x0000AAAABBBBCCCCULL);

		ok("a 48-bit value fits", BcmHostFlagsFit(kBcmHostFlagsMax));
		ok("one bit more does not", !BcmHostFlagsFit(kBcmHostFlagsMax + 1));
		ok("and a 4313-era flag at bit 64 certainly does not",
		   !BcmHostFlagsFit(0x8000000000000000ULL));

		BcmHostFlagsToWords(0, NULL, NULL, NULL);
		ok("NULL outputs do not crash", 1);
	}

	/* --- dumping ------------------------------------------------------------ */
	BcmDumpHostFlags(kBcmHfSymWorkaround | kBcmHfCckPowerBoost, prn, NULL);
	BcmDumpHostFlags(0x0000400000000000ULL, prn, NULL);  /* not in the table */
	BcmDumpHostFlags(0, NULL, NULL);
	ok("dumping does not crash, including on unlisted bits", 1);

	/* --- defensive ----------------------------------------------------------- */
	eqU64("a NULL context recommends nothing", BcmRecommendedHostFlags(NULL), 0);
	ok("a NULL flag does not crash", !BcmHostFlagApplies(NULL, NULL));

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
