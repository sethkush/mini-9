/* os9lives -- BCM43xx host flags
 *
 * Host flags are how the driver tells the microcode which errata to work
 * around. They live in shared memory as one wide bitfield spread across three
 * 16-bit words, and almost every bit is conditional on a PHY type, a PHY
 * revision, a core revision or a board flag. Setting one that does not apply
 * is not harmless -- these enable workarounds that deliberately misprogram the
 * hardware to compensate for a defect, so applying one to a part that does not
 * have the defect breaks a part that was working.
 *
 * That is why this is a table with an explicit condition per row rather than a
 * list of #defines and some if-statements. The conditions are the point.
 *
 * THE FIELD IS WIDER THAN THE DOCUMENTED SHM WINDOW
 * -------------------------------------------------
 * The three documented SHM words at 0x005E, 0x0060 and 0x0062 hold 48 bits,
 * but the wiki's flag list runs past bit 64 (there is a 4313 GPIO control flag
 * at bit 64). Those belong to chips far newer than anything this project
 * targets and there is no documented place to put them, so they are not
 * defined here at all. Every flag named below fits the 48 bits.
 *
 * BcmWriteHostFlags still refuses a value that will not fit rather than
 * silently dropping the top -- a dropped workaround bit is a subtle radio
 * fault, not an obvious one, and the check costs nothing.
 *
 * Source: bcm-v4.sipsolutions.net/802.11/Host Flags and /ObjectMemory.
 * Unverified.
 */

#ifndef OS9LIVES_HOSTFLAGS_H
#define OS9LIVES_HOSTFLAGS_H

#include <stdint.h>

/* Flags that fit the three documented SHM words. */
#define kBcmHostFlagsWidth   48
#define kBcmHostFlagsMax     0x0000FFFFFFFFFFFFULL

#define kBcmHfUcodeAntDiv        0x0000000000000001ULL
#define kBcmHfSymWorkaround      0x0000000000000002ULL
#define kBcmHfRxPullupWorkaround 0x0000000000000004ULL
#define kBcmHfCckPowerBoost      0x0000000000000008ULL /* 4 dB */
#define kBcmHfBtCoexistence      0x0000000000000010ULL
#define kBcmHfGmodeDcCanceller   0x0000000000000020ULL
#define kBcmHfPaGainOfdmBoost    0x0000000000000040ULL
#define kBcmHfEnableAcpr         0x0000000000000080ULL
#define kBcmHfEnableEdcf         0x0000000000000100ULL
#define kBcmHfTssiResetPsm       0x0000000000000200ULL
#define kBcmHfNoSlowClockReq     0x0000000000000400ULL
#define kBcmHfAciWorkaround      0x0000000000000800ULL
#define kBcmHfRadio2060Workaround 0x0000000000001000ULL
#define kBcmHfRadarWorkaround    0x0000000000002000ULL
#define kBcmHfUseDefaultKeys     0x0000000000004000ULL
#define kBcmHfAfterburner        0x0000000000008000ULL
#define kBcmHfBt4Priority        0x0000000000010000ULL
#define kBcmHfFastWakeUcode      0x0000000000020000ULL
#define kBcmHfForceVcoRecalc     0x0000000000040000ULL
#define kBcmHfPciSlowClockWar    0x0000000000080000ULL
#define kBcmHfSkipAdjustTsf      0x0000000000100000ULL
#define kBcmHf4318Tssi           0x0000000000200000ULL
#define kBcmHfFlushBcmcFifo      0x0000000000400000ULL
#define kBcmHfHwPowerControl     0x0000000000800000ULL
#define kBcmHfBtCoexAltPins      0x0000000001000000ULL
#define kBcmHfBtCheckDuringTx    0x0000000002000000ULL
#define kBcmHfSkipCfpUpdate      0x0000000004000000ULL
#define kBcmHfNphy40MhzWar       0x0000000008000000ULL
#define kBcmHfAntSelEnable       0x0000000010000000ULL /* ucode rev <= 12 */
#define kBcmHfAntSelMode         0x0000000020000000ULL /* ucode rev <= 12 */

/* N PHY and newer-microcode flags. Named so a dump can identify them; they are
 * never recommended -- see the note in the table about the two different
 * "revision" scales. */
#define kBcmHfMimoAntSel         0x0000000100000000ULL /* ucode rev >= 13 */
#define kBcmHfMimoAntSelMode     0x0000000200000000ULL /* ucode rev >= 13 */
#define kBcmHfNphyMladvWar       0x0000001000000000ULL

/* When a flag applies. One per row of the table; the point of the whole
 * file. */
typedef enum BcmHfCondition {
	kBcmHfAlways = 0,
	kBcmHfNever,             /* documented as "off" -- listed, never set */
	kBcmHfUnknown,           /* documented as unknown; treated as never */
	kBcmHfIfGPhy,
	kBcmHfIfGPhyRevBelow3,
	kBcmHfIfGPhyRev1,
	kBcmHfIfGPhyAndPactrl,   /* G PHY and the board's BFL_PACTRL flag */
	kBcmHfIfGPhyAci,
	kBcmHfIfAPhy,
	kBcmHfIfNPhyRevBelow2,
	kBcmHfIfCoreRevAbove4AndWme,
	kBcmHfIfPciCoreRevAtMost10,
	kBcmHfIfRadio2050RevBelow6,
	/* Documented, but no row uses them: see the antenna-selection note in
	 * hostflags.c. Kept because the conditions are real, and whoever resolves
	 * which revision scale they count will want them. */
	kBcmHfIfUcodeRevAtMost12,
	kBcmHfIfUcodeRevAtLeast13,
	kBcmHfPerChannel,        /* caller decides; not set by the recommender */
	kBcmHfCallerChoice       /* policy, not errata -- caller decides */
} BcmHfCondition;

typedef struct BcmHostFlagInfo {
	uint64_t       mask;
	const char    *name;
	BcmHfCondition condition;
} BcmHostFlagInfo;

/* What the recommender needs to know about the part in front of it. */
typedef struct BcmHostFlagContext {
	uint8_t  phyType;        /* kBcmPhyType* below */
	uint8_t  phyRev;
	uint8_t  coreRev;
	uint8_t  pciCoreRev;
	uint8_t  radioRev;
	uint16_t ucodeRev;
	int      boardPactrl;    /* the board's BFL_PACTRL flag */
	int      gphyAci;        /* adjacent-channel interference workaround wanted */
	int      wmeEnabled;
} BcmHostFlagContext;

/* PHY types as this code labels them.
 *
 * These are OUR numbering, not the chip's. SHM 0x0052 holds a PHY type but the
 * wiki page that would give its encoding has not been read, so nothing here
 * pretends to know what value means what. Whoever wires SHM 0x0052 up to this
 * has to establish that mapping first, and these constants deliberately do not
 * look like plausible hardware values so that a missing translation shows up
 * as nonsense rather than as an almost-right answer.
 *
 * PARTIAL UPDATE: the PHY VERSION REGISTER's encoding is now known and lives in
 * phy.h as kBcmPhyVerType* (A=0, B=1, G=2, N=4, ...). That is NOT automatically
 * the encoding SHM 0x0052 uses, and the two must not be conflated without
 * evidence -- but it is the obvious first thing to test the mapping against.
 *
 * The names below deliberately do not collide with phy.h's. An earlier draft of
 * phy.h defined kBcmPhyTypeG as the hardware value 2 and the compiler caught
 * the redefinition, which is exactly the accident this comment's original
 * author was guarding against. */
#define kBcmPhyTypeUnknown 0x80
#define kBcmPhyTypeA       0x81
#define kBcmPhyTypeB       0x82
#define kBcmPhyTypeG       0x83
#define kBcmPhyTypeN       0x84

/* The whole table, for dumps and for tests. */
const BcmHostFlagInfo *BcmHostFlagTable(uint32_t *count);
const char *BcmHostFlagName(uint64_t singleBit);
const char *BcmHfConditionName(BcmHfCondition c);

/* Does one flag apply to this part? */
int BcmHostFlagApplies(const BcmHostFlagInfo *flag,
                       const BcmHostFlagContext *ctx);

/* Every flag whose condition this part satisfies. Flags marked per-channel or
 * caller-choice are NOT included: they are policy rather than errata, and the
 * caller ORs them in knowing why. */
uint64_t BcmRecommendedHostFlags(const BcmHostFlagContext *ctx);

/* Split a 48-bit value into the three SHM words and back. */
void     BcmHostFlagsToWords(uint64_t flags, uint16_t *lo, uint16_t *mid,
                             uint16_t *hi);
uint64_t BcmHostFlagsFromWords(uint16_t lo, uint16_t mid, uint16_t hi);

/* Would this value survive being written? */
int BcmHostFlagsFit(uint64_t flags);

typedef void (*BcmHostFlagPrintf)(void *ctx, const char *fmt, ...);
void BcmDumpHostFlags(uint64_t flags, BcmHostFlagPrintf print, void *ctx);

#endif /* OS9LIVES_HOSTFLAGS_H */
