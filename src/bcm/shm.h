/* os9lives -- BCM43xx shared memory offsets
 *
 * SHM is 4096 bytes reached indirectly through the object-memory window (see
 * Bcm80211ShmRead16). It is where the microcode and the driver leave notes for
 * each other: the microcode reports its own revision and build date here, and
 * the driver writes the core revision, FIFO sizes, channel and rate tables
 * back for the microcode to read.
 *
 * One table, as everywhere in src/bcm, so a contradiction from hardware is a
 * one-line change.
 *
 * Source: bcm-v4.sipsolutions.net/802.11/ObjectMemory. Unverified.
 */

#ifndef OS9LIVES_SHM_H
#define OS9LIVES_SHM_H

#include <stdint.h>

/* ------------------------------------------- microcode soft registers --- */

/* The revision is one 16-bit word and the patch level is the next. This file
 * once joined them into a 32-bit revision, which no real firmware could pass:
 * revision 410 patch 2160 came out as 26871920 and was refused. FreeBSD and the
 * firmware itself agree on two separate words. */
#define kBcmShmUcodeRev       0x0000
#define kBcmShmUcodePatch     0x0002
#define kBcmShmUcodeDate      0x0004  /* year:4 month:4 day:8 */
#define kBcmShmUcodeTime      0x0006  /* hour:5 minute:6 second:5 */
#define kBcmShmUcodeDebugCode 0x0040
#define kBcmShmMaxBurstFrames 0x0080
#define kBcmShmPreWakeupUs    0x0094
#define kBcmShmPreTbttUs      0x0096

/* ----------------------------------------------------- misc variables --- */

#define kBcmShmSifsTime       0x000E
#define kBcmShmSlotTime       0x0010
#define kBcmShmDtimPeriod     0x0012
#define kBcmShmCoreRevision   0x0016  /* the DRIVER writes this one */
#define kBcmShmRxPadOffset    0x0034
#define kBcmShmPhyVersion     0x0050
#define kBcmShmPhyType        0x0052
#define kBcmShmAntSwapThresh  0x005C
#define kBcmShmHostFlagsLow   0x005E
#define kBcmShmHostFlagsMid   0x0060
#define kBcmShmHostFlagsHigh  0x0062
#define kBcmShmRadarRegister  0x0066
#define kBcmShmPhyNoiseAfterTx 0x006E
#define kBcmShmCurrentChannel 0x00A0
#define kBcmShmLastBcmcFrameIdA 0x00A8
#define kBcmShmLastBcmcFrameIdB 0x0108

/* Core init says to invalidate the last posted broadcast/multicast frame ID
 * by writing 0xFFFF. The SHM table lists TWO offsets that could be it --
 * 0x00A8 "last broadcast/multicast frame ID" and 0x0108 "last posted Frame ID
 * to the broadcast/multicast (BCMC) FIFO". Which one the microcode reads is
 * not established. Both are named above rather than one being picked.
 *
 * Driver evidence, added later: b43 defines only 0x0108, as SH_BCMCFIFOID.
 * That is a point in favour of B but not proof against A -- b43 has no reason
 * to name a location it never touches. Both are still written; 0xFFFF is inert
 * in either, so the cost of the extra write is one bus cycle. */
#define kBcmShmInvalidFrameId 0xFFFF

/* TX FIFO sizes, two FIFOs packed per word. */
#define kBcmShmTxFifoSize01   0x0098
#define kBcmShmTxFifoSize23   0x009A
#define kBcmShmTxFifoSize45   0x009C
#define kBcmShmTxFifoSize67   0x009E  /* always 0 */

/* Rate tables. The values here are WORD-addressed pointers, not byte offsets,
 * which is a second address unit inside a subsystem that already has one. */
#define kBcmShmOfdmDirectMap  0x01C0
#define kBcmShmOfdmBasicMap   0x01E0
#define kBcmShmCckDirectMap   0x0200
#define kBcmShmCckBasicMap    0x0220

/* Crypto. */
#define kBcmShmDefaultIvLoc   0x003C
#define kBcmShmNumSoftRxAddrs 0x003E  /* max 8 */
#define kBcmShmKeyTablePtr    0x0056
#define kBcmShmTkipPhase1Keys 0x02E0  /* 14-byte entries, indexed by key */
#define kBcmShmKeyIndexAlgo   0x05D4
#define kBcmShmPsmTaMatch     0x05F4  /* 48 bytes, core rev < 5 only */

/* Retry limits and beacon/probe templates. */
#define kBcmShmBeacon0TmplLen 0x0018
#define kBcmShmBeacon1TmplLen 0x001A
#define kBcmShmBeaconTsfOffset 0x001C
#define kBcmShmTimPosition    0x001E
#define kBcmShmAckCtsPhyCtl   0x0022
#define kBcmShmShortFbRetry   0x0044
#define kBcmShmLongFbRetry    0x0046
#define kBcmShmProbeRespSsidLen 0x0048
#define kBcmShmProbeRespTmplLen 0x004A
#define kBcmShmBeaconPhyCtl   0x0054
#define kBcmShmProbeRespMaxTime 0x0074
#define kBcmShmProbeRespSsid  0x0160
#define kBcmShmProbeRespPhyCtl 0x0188

/* --------------------------------------------------- scratch memory --- */
/* Object 2, the microcode's 64 16-bit scratch registers -- a DIFFERENT address
 * space from shared memory, and small. Offsets here are word indices into it,
 * not byte offsets into SHM, so 0x0006 below and 0x0006 above are unrelated
 * locations. The retry limits in particular are easy to put in the wrong one:
 * SHM 0x0044/0x0046 are the FALLBACK limits, scratch 6/7 are the plain ones.
 *
 * Source: b43 b43.h "SHM_SCRATCH offsets", independently confirmed by FreeBSD
 * bwn if_bwnreg.h BWN_SCRATCH_*. Both give the same four values. */
#define kBcmScratchMinContention  0x0003
#define kBcmScratchMaxContention  0x0004
#define kBcmScratchCurContention  0x0005
#define kBcmScratchShortRetry     0x0006
#define kBcmScratchLongRetry      0x0007
#define kBcmScratchDtimCount      0x0008
#define kBcmScratchBeacon0TmplLen 0x0015
#define kBcmScratchBeacon1TmplLen 0x0016
#define kBcmScratchShortFbThresh  0x0017
#define kBcmScratchLongFbThresh   0x0018

/* The retry limits are 4-bit counters in hardware. b43 clamps to 0xF before
 * writing, with the comment that a larger value overflows the chip-internal
 * counter -- so the clamp is a hardware constraint, not defensive coding. */
#define kBcmRetryLimitMax         0x000F
#define kBcmDefaultShortRetry     7
#define kBcmDefaultLongRetry      4

/* Fallback retry limits, in SHARED, and the values both drivers write. */
#define kBcmDefaultShortFbRetry   3
#define kBcmDefaultLongFbRetry    2

/* Contention window defaults: 0x1F minimum for a B PHY, 0xF otherwise. */
#define kBcmMinContentionB        0x001F
#define kBcmMinContentionG        0x000F
#define kBcmMaxContention         0x03FF

/* ------------------------------------------------- microcode identity --- */

typedef struct BcmUcodeInfo {
	uint32_t revision;
	uint16_t patch;
	uint16_t rawDate;
	uint16_t rawTime;
	uint8_t  year;        /* 4 bits as stored -- see the note in shm.c */
	uint8_t  month;
	uint8_t  day;
	uint8_t  hour;
	uint8_t  minute;
	uint8_t  second;
	int      plausible;   /* does this look like microcode at all? */
} BcmUcodeInfo;

/* Split the raw SHM words into a BcmUcodeInfo. Pure arithmetic; the reading
 * is in core80211.c because that is where the bus lives. */
void BcmDecodeUcodeInfo(uint16_t rev, uint16_t patch,
                        uint16_t date, uint16_t time, BcmUcodeInfo *out);

#endif /* OS9LIVES_SHM_H */
