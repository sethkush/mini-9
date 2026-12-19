/* os9lives -- 802.11 frame path: TX header, PLCP, RX header, TX status
 *
 * What the card wants in front of a frame, and what it hands back afterwards.
 * All of it is encode/decode over byte buffers with no OS dependency, so it
 * runs under `make test` on the build host.
 *
 * A TX buffer looks like:
 *
 *     [ TX header 0x64 or 0x68 ][ PLCP 6 ][ 802.11 frame ... ]
 *
 * and an RX buffer like:
 *
 *     [ RX header 30 ][ (2 pad) ][ PLCP 6 ][ 802.11 frame ... ][ FCS 4 ]
 *
 * The RX header being 30 bytes is worth pausing on: the DMA page independently
 * says the first receive engine's frame offset "should be 30". Two separately
 * transcribed pages landing on the same number is the kind of agreement this
 * project has very little of. A test asserts it.
 *
 * THE TX HEADER DEPENDS ON THE MICROCODE, NOT THE CHIP
 * ----------------------------------------------------
 * There are two documented layouts, keyed by microcode revision: 351, and 410
 * and later. They are not the same size (0x64 vs 0x68) and fields move after
 * offset 0x3E. So the frame path cannot be finalised until the firmware
 * question is settled -- which firmware, and what revision it reports.
 *
 * That is a dependency, not a blocker: both layouts live in one table here and
 * the revision picks between them at runtime. Microcode older than 351 exists
 * and is NOT documented on the wiki; BcmTxHeaderLayout returns NULL for it
 * rather than guessing, because a wrong header layout means the card DMAs from
 * offsets that mean something else.
 *
 * Sources: bcm-v4.sipsolutions.net /802.11/TX, /RX, /TransmitStatus for
 * everything Broadcom-specific. The PLCP header itself is IEEE 802.11, not
 * Broadcom -- see the note above BcmBuildPlcp.
 */

#ifndef OS9LIVES_FRAME_H
#define OS9LIVES_FRAME_H

#include <stdint.h>

/* ------------------------------------------------------- TX header --- */

#define kBcmTxHdrSize351   0x64
#define kBcmTxHdrSize410   0x68
#define kBcmTxHdrSizeMax   0x68

#define kBcmUcodeRevMin    297   /* the first with the current register layout */
#define kBcmUcodeRev351    351
#define kBcmUcodeRev410    410
#define kBcmUcodeRev598    598   /* another layout again, and not ours */

/* Offsets shared by both layouts (everything up to 0x3E). */
#define kBcmTxMacCtlLow      0x0000  /* 2 */
#define kBcmTxMacCtlHigh     0x0002  /* 2 */
#define kBcmTxMacFrameCtl    0x0004  /* 2 */
#define kBcmTxFesTimeNormal  0x0006  /* 2 -- set to 0 */
#define kBcmTxPhyCtl         0x0008  /* 2 */
#define kBcmTxPhyCtl1        0x000A  /* 2 */
#define kBcmTxPhyCtl1Fb      0x000C  /* 2 */
#define kBcmTxPhyCtl1Rts     0x000E  /* 2 */
#define kBcmTxPhyCtl1RtsFb   0x0010  /* 2 */
#define kBcmTxPhyRates       0x0012  /* 2 */
#define kBcmTxExtraFrameType 0x0014  /* 2 */
#define kBcmTxIv             0x0016  /* 16 */
#define kBcmTxReceiverAddr   0x0026  /* 6 */
#define kBcmTxFesTimeFb      0x002C  /* 2 -- set to 0 */
#define kBcmTxRtsPlcpFb      0x002E  /* 6 */
#define kBcmTxRtsDurationFb  0x0034  /* 2 */
#define kBcmTxPlcpFb         0x0036  /* 6 */
#define kBcmTxDurationFb     0x003C  /* 2 */

/* Fields that MOVE between layouts live in this table, never inline. */
typedef struct BcmTxHeaderLayout {
	uint16_t ucodeRev;      /* the revision this layout applies from */
	uint16_t size;
	uint16_t timeoutLow;
	uint16_t timeoutHigh;
	uint16_t frameId;
	uint16_t txStatus;
	uint16_t rtsPlcp;
	uint16_t rtsFrame;
} BcmTxHeaderLayout;

/* The layout for a microcode revision, or NULL if it is not one we have a
 * documented layout for. NULL is the honest answer for microcode below 351. */
const BcmTxHeaderLayout *BcmTxHeaderLayoutFor(uint16_t ucodeRev);

/* MAC TX Control Low (0x0000) */
#define kBcmTxCtlAmic          0x8000
#define kBcmTxCtlUseRifs       0x4000
#define kBcmTxCtlLifetime      0x2000
#define kBcmTxCtlFrameburst    0x1000
#define kBcmTxCtlCtsToSelf     0x0800
#define kBcmTxCtlAmpduMask     0x0600
#define kBcmTxCtlUse40Mhz      0x0100
#define kBcmTxCtl5GhzBand      0x0080
#define kBcmTxCtlNoFcs         0x0040  /* disable FCS calculation */
#define kBcmTxCtlIgnorePmq     0x0020
#define kBcmTxCtlHwSeqNum      0x0010
#define kBcmTxCtlStartMsdu     0x0008
#define kBcmTxCtlSendRts       0x0004
#define kBcmTxCtlLongFrame     0x0002
#define kBcmTxCtlImmediateAck  0x0001

/* MAC TX Control High (0x0002) */
#define kBcmTxCtlHiUseFallback 0x1000
#define kBcmTxCtlHiKeyIdxMask  0x0FF0
#define kBcmTxCtlHiKeyIdxShift 4
#define kBcmTxCtlHiSecAlgMask  0x0007

/* PHY TX Control (0x0008) */
#define kBcmPhyCtlEncodingMask 0x0003
#define kBcmPhyCtlShortPre     0x0010
#define kBcmPhyCtlAntennaMask  0x03C0
#define kBcmPhyCtlAntennaShift 6
#define kBcmPhyCtlTxPowerMask  0xFC00
#define kBcmPhyCtlTxPowerShift 10

#define kBcmEncodingCck        0
#define kBcmEncodingOfdm       1
#define kBcmEncodingEwc        2
#define kBcmEncodingN          3

#define kBcmAntenna0           0
#define kBcmAntenna1           1
#define kBcmAntennaAuto        3

/* PHY Rates (0x0012) */
#define kBcmPhyRateMask        0x00FF
#define kBcmPhyRateRtsMask     0xFF00
#define kBcmPhyRateRtsShift    8

/* Extra Frame Types (0x0014) */
#define kBcmExtraFbEncodingMask 0x0003
#define kBcmExtraRtsEncodingMask 0x000C
#define kBcmExtraRtsEncodingShift 2
#define kBcmExtraRtsFbMask     0x0030
#define kBcmExtraRtsFbShift    4
#define kBcmExtraChannelMask   0xFF00
#define kBcmExtraChannelShift  8
/* ORed into the channel radio code, then compared against SHM 0x00A0 by the
 * microcode to catch a channel mismatch. */
#define kBcmExtraChan5Ghz      0x100
#define kBcmExtraChan40Mhz     0x200

/* ------------------------------------------------------------ rates --- */

/* One row per 802.11b/g rate. `bitrate` is in units of 500 kbit/s, which is
 * how 802.11 itself expresses rates. */
typedef struct BcmRate {
	uint8_t bitrate;      /* units of 500 kbit/s: 2 == 1 Mbit/s */
	uint8_t isOfdm;
	uint8_t plcpSignal;   /* CCK: the SIGNAL byte. OFDM: the 4-bit RATE code. */
} BcmRate;

#define kBcmRate1Mb    2
#define kBcmRate2Mb    4
#define kBcmRate5p5Mb  11
#define kBcmRate11Mb   22
#define kBcmRate6Mb    12
#define kBcmRate9Mb    18
#define kBcmRate12Mb   24
#define kBcmRate18Mb   36
#define kBcmRate24Mb   48
#define kBcmRate36Mb   72
#define kBcmRate48Mb   96
#define kBcmRate54Mb   108

const BcmRate *BcmRateFor(uint8_t bitrate);

/* -------------------------------------------------------------- PLCP --- */

#define kBcmPlcpSize 6

/* Build the 6-byte PLCP header for a frame of `payloadLen` bytes at `bitrate`.
 *
 * PROVENANCE, because it differs from everything else in src/bcm: the PLCP
 * header is defined by IEEE 802.11 itself, not by Broadcom, and the wiki does
 * not document how to build one. So this is written from the published
 * standard rather than from the reverse-engineering wiki -- which makes it the
 * one part of this file with a normative source rather than an inferred one.
 *
 * `frameLen` is the frame as transmitted, so it INCLUDES the 4-byte FCS the
 * card appends. The CRC, the OFDM parity and the preamble are the hardware's:
 * FreeBSD leaves all three alone and so does this. A short preamble is asked
 * for in the PHY control word, not here.
 *
 * Returns 1 on success, 0 for an unknown rate. */
int BcmBuildPlcp(uint8_t *plcp, uint8_t bitrate, uint16_t frameLen);

/* ------------------------------------------------------- RX header --- */

#define kBcmRxHdrSize      30   /* agrees with the DMA page's frame offset */
#define kBcmRxPadSize      2
#define kBcmRxFcsSize      4

/* PHY RX Status 0 */
#define kBcmRxPhy0AntMask      0xF000
#define kBcmRxPhy0GainControl  0x4000
#define kBcmRxPhy0PlcpHdrBad   0x0200
#define kBcmRxPhy0PlcpViolation 0x0100
#define kBcmRxPhy0ShortPreamble 0x0080
#define kBcmRxPhy0CrsLostCck   0x0040
#define kBcmRxPhy0GphyAntenna  0x0020
#define kBcmRxPhy0UnsupportedRate 0x0010
#define kBcmRxPhy0ClipCount    0x000C
#define kBcmRxPhy0FrameTypeMask 0x0003

#define kBcmRxFrameTypeCck  0
#define kBcmRxFrameTypeOfdm 1
#define kBcmRxFrameTypePreN 2
#define kBcmRxFrameTypeStdN 3

/* PHY RX Status 1, legacy PHY */
#define kBcmRxPhy1SignalQualityMask 0xFF00
#define kBcmRxPhy1SignalQualityShift 8
#define kBcmRxPhy1JssiMask     0x00FF

/* MAC RX Status, 32-bit */
#define kBcmRxMacPhyStValid    0x01000000UL
#define kBcmRxMacTkipMicError  0x00100000UL
#define kBcmRxMacTkipMicTried  0x00080000UL
#define kBcmRxMacAggTypeMask   0x00060000UL
#define kBcmRxMacAmsdu         0x00010000UL
#define kBcmRxMacBeaconSent    0x00008000UL
#define kBcmRxMacKeyIdxMask    0x000007E0UL
#define kBcmRxMacKeyIdxShift   5
#define kBcmRxMacDecryptError  0x00000010UL
#define kBcmRxMacDecryptTried  0x00000008UL
#define kBcmRxMacPadPresent    0x00000004UL  /* the Type 2 layout */
#define kBcmRxMacResponseTx    0x00000002UL
#define kBcmRxMacFcsError      0x00000001UL

/* RX Channel word */
#define kBcmRxChan40Mhz        0x1000
#define kBcmRxChan5Ghz         0x0800
#define kBcmRxChanIdMask       0x07F8
#define kBcmRxChanIdShift      3
#define kBcmRxChanPhyTypeMask  0x0007

typedef struct BcmRxInfo {
	uint16_t frameLength;    /* as reported, excluding the RX header */
	uint16_t phyStatus0;
	uint16_t phyStatus1;
	uint16_t phyStatus2;
	uint16_t phyStatus3;
	uint32_t macStatus;
	uint16_t macTime;
	uint16_t channelWord;

	/* Decoded conveniences. */
	uint8_t  frameType;      /* kBcmRxFrameType* */
	uint8_t  shortPreamble;
	uint8_t  padPresent;     /* Type 2: two pad bytes before the PLCP */
	uint8_t  fcsError;
	uint8_t  decryptError;
	uint8_t  plcpBad;
	uint8_t  channel;
	uint8_t  jssi;           /* legacy PHY signal strength proxy */
	uint16_t payloadOffset;  /* from the start of the buffer to the 802.11 frame */
	uint16_t payloadLength;  /* frameLength less PLCP, pad and FCS; 0 if absurd */
} BcmRxInfo;

/* Parse an RX header. `len` is how many bytes are actually there, so a short
 * or truncated buffer is refused rather than read past. Returns 1 on success.
 *
 * Never rejects a frame for having an error flag set -- that is the caller's
 * decision, and during bring-up a frame with a bad FCS is still evidence that
 * the receiver works. */
int BcmParseRxHeader(const uint8_t *buf, uint32_t len, BcmRxInfo *out);

/* -------------------------------------------------------- TX status --- */

#define kBcmTxStatFrameCountMask 0xF000
#define kBcmTxStatFrameCountShift 12
#define kBcmTxStatRtsCountMask   0x0F00
#define kBcmTxStatRtsCountShift  8
#define kBcmTxStatPmIndicated    0x0080
#define kBcmTxStatIntermediate   0x0040
#define kBcmTxStatIsAmpdu        0x0020
#define kBcmTxStatSuppressMask   0x001C
#define kBcmTxStatSuppressShift  2
#define kBcmTxStatAckReceived    0x0002
#define kBcmTxStatValid          0x0001

#define kBcmSuppressNone       0
#define kBcmSuppressPmq        1
#define kBcmSuppressFlush      2
#define kBcmSuppressPrevFrag   3
#define kBcmSuppressChannelMismatch 4
#define kBcmSuppressLifetime   5
#define kBcmSuppressUnderflow  6
#define kBcmSuppressAfterburnerNack 7

typedef struct BcmTxStatus {
	uint16_t frameId;        /* the cookie written into the TX header */
	uint8_t  valid;
	uint8_t  ackReceived;
	uint8_t  intermediate;
	uint8_t  frameCount;
	uint8_t  rtsCount;
	uint8_t  suppressReason;
	uint16_t sequence;
	uint8_t  phyStatus;
} BcmTxStatus;

/* Decode the pair of status registers (0x170, 0x174). */
void BcmDecodeTxStatus(uint32_t reg170, uint32_t reg174, BcmTxStatus *out);

const char *BcmSuppressReasonName(uint8_t reason);

/* ------------------------------------------------------------ dumps --- */

typedef void (*BcmFramePrintf)(void *ctx, const char *fmt, ...);

void BcmDumpRxInfo(const BcmRxInfo *info, BcmFramePrintf print, void *ctx);
void BcmDumpTxStatus(const BcmTxStatus *st, BcmFramePrintf print, void *ctx);

#endif /* OS9LIVES_FRAME_H */
