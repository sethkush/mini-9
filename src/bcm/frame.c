/* os9lives -- 802.11 frame path; see frame.h */

#include <stddef.h>

#include "frame.h"

/* ------------------------------------------------------- TX header --- */

/* The two documented layouts. Fields below 0x3E are identical and live as
 * #defines in the header; only the ones that MOVE are here, so that adding a
 * third microcode revision is a row rather than a hunt. */
static const BcmTxHeaderLayout gLayouts[] = {
	/* ucode  size              tmoLo   tmoHi   frameId txStatus rtsPlcp rtsFrame */
	{ 351,    kBcmTxHdrSize351, 0x0042, 0x0044, 0x0048, 0x004A,  0x004C, 0x0052 },
	{ 410,    kBcmTxHdrSize410, 0x0042, 0x0044, 0x004C, 0x004E,  0x0050, 0x0056 }
};

const BcmTxHeaderLayout *BcmTxHeaderLayoutFor(uint16_t ucodeRev) {
	/* Refused at both ends. 297 to 350 use the 351 layout; before that and from
	 * 598 on, fields are somewhere else, and a header at the wrong offsets
	 * makes the card act on garbage. */
	if (ucodeRev < kBcmUcodeRevMin || ucodeRev >= kBcmUcodeRev598) return NULL;
	if (ucodeRev < kBcmUcodeRev410) return &gLayouts[0];
	return &gLayouts[1];
}

/* ------------------------------------------------------------ rates --- */

/* CCK rates carry the SIGNAL byte in units of 100 kbit/s, which is why 11
 * Mbit/s is 0x6E (110). OFDM rates carry a 4-bit code that is not the rate at
 * all -- it is a bit pattern chosen for Hamming distance, which is why the
 * sequence looks scrambled. Both are from IEEE 802.11, not from Broadcom. */
static const BcmRate gRates[] = {
	{ kBcmRate1Mb,   0, 0x0A },
	{ kBcmRate2Mb,   0, 0x14 },
	{ kBcmRate5p5Mb, 0, 0x37 },
	{ kBcmRate11Mb,  0, 0x6E },
	{ kBcmRate6Mb,   1, 0x0B },
	{ kBcmRate9Mb,   1, 0x0F },
	{ kBcmRate12Mb,  1, 0x0A },
	{ kBcmRate18Mb,  1, 0x0E },
	{ kBcmRate24Mb,  1, 0x09 },
	{ kBcmRate36Mb,  1, 0x0D },
	{ kBcmRate48Mb,  1, 0x08 },
	{ kBcmRate54Mb,  1, 0x0C }
};

#define kNumRates ((uint32_t)(sizeof(gRates) / sizeof(gRates[0])))

const BcmRate *BcmRateFor(uint8_t bitrate) {
	uint32_t i;
	for (i = 0; i < kNumRates; i++)
		if (gRates[i].bitrate == bitrate) return &gRates[i];
	return NULL;
}

/* -------------------------------------------------------------- PLCP --- */

static int buildCckPlcp(uint8_t *plcp, const BcmRate *rate, uint16_t payloadLen) {
	uint32_t bits = (uint32_t)payloadLen * 8;
	uint32_t durationUs;
	uint8_t service = 0x04;   /* locked clocks */

	/* LENGTH is the airtime the payload will occupy, in microseconds -- not a
	 * byte count. At 1 and 2 Mbit/s the division is exact; at 5.5 and 11 it is
	 * not, so it rounds up and the remainder has to be accounted for. */
	switch (rate->bitrate) {
	case kBcmRate1Mb:   durationUs = bits; break;
	case kBcmRate2Mb:   durationUs = bits / 2; break;
	case kBcmRate5p5Mb: durationUs = (bits * 2 + 10) / 11; break;
	case kBcmRate11Mb:
		durationUs = (bits + 10) / 11;
		/* The length-extension bit exists because rounding up can add a whole
		 * extra byte of airtime; the receiver needs to know to discard it.
		 * Set when the rounded-up duration would carry 8 or more bits beyond
		 * the real payload. */
		if (durationUs * 11 >= bits + 8) service |= 0x80;
		break;
	default: return 0;
	}

	if (durationUs > 0xFFFF) return 0;

	plcp[0] = rate->plcpSignal;
	plcp[1] = service;
	plcp[2] = (uint8_t)(durationUs & 0xFF);
	plcp[3] = (uint8_t)((durationUs >> 8) & 0xFF);

	plcp[4] = 0;
	plcp[5] = 0;
	return 1;
}

static int buildOfdmPlcp(uint8_t *plcp, const BcmRate *rate, uint16_t payloadLen) {
	uint32_t signal;

	/* The OFDM SIGNAL field is 24 bits: RATE(4) reserved(1) LENGTH(12)
	 * parity(1) tail(6). LENGTH here IS a byte count, unlike CCK's microseconds
	 * -- a difference that is easy to carry across by accident. */
	if (payloadLen > 0x0FFF) return 0;

	signal = ((uint32_t)rate->plcpSignal & 0xF) |
	         ((uint32_t)payloadLen << 5);

	plcp[0] = (uint8_t)(signal & 0xFF);
	plcp[1] = (uint8_t)((signal >> 8) & 0xFF);
	plcp[2] = (uint8_t)((signal >> 16) & 0xFF);
	plcp[3] = 0;
	plcp[4] = 0;
	plcp[5] = 0;
	return 1;
}

int BcmBuildPlcp(uint8_t *plcp, uint8_t bitrate, uint16_t frameLen) {
	const BcmRate *rate;

	if (plcp == NULL) return 0;
	rate = BcmRateFor(bitrate);
	if (rate == NULL) return 0;

	if (rate->isOfdm) return buildOfdmPlcp(plcp, rate, frameLen);
	return buildCckPlcp(plcp, rate, frameLen);
}

/* ------------------------------------------------------- RX header --- */

/* The RX header's 16-bit fields are little-endian, like the descriptors. Same
 * reasoning and the same caveat: see BcmDmaPutLe32 in dma.c. Unlike the
 * descriptors, this one has a partial self-check -- a frame length that is
 * absurd in one byte order and sensible in the other is a strong hint, which
 * is why payloadLength is computed and zeroed when it does not make sense. */
static uint16_t getLe16(const uint8_t *p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

int BcmParseRxHeader(const uint8_t *buf, uint32_t len, BcmRxInfo *out) {
	uint32_t overhead;

	if (buf == NULL || out == NULL) return 0;
	if (len < kBcmRxHdrSize) return 0;

	out->frameLength = getLe16(buf + 0);
	/* buf + 2 is documented as unused padding. */
	out->phyStatus0 = getLe16(buf + 4);
	out->phyStatus1 = getLe16(buf + 6);
	out->phyStatus2 = getLe16(buf + 8);
	out->phyStatus3 = getLe16(buf + 10);
	out->macStatus  = (uint32_t)getLe16(buf + 12) |
	                  ((uint32_t)getLe16(buf + 14) << 16);
	out->macTime    = getLe16(buf + 16);
	out->channelWord = getLe16(buf + 18);

	/* Bytes 20-29 are inside the 30-byte header but are not described by the
	 * wiki's field table, which stops at index 9. Left alone rather than
	 * invented -- if something turns out to live there, this is where it goes. */

	out->frameType = (uint8_t)(out->phyStatus0 & kBcmRxPhy0FrameTypeMask);
	out->shortPreamble = (out->phyStatus0 & kBcmRxPhy0ShortPreamble) ? 1 : 0;
	out->plcpBad = (out->phyStatus0 &
	                (kBcmRxPhy0PlcpHdrBad | kBcmRxPhy0PlcpViolation)) ? 1 : 0;

	out->padPresent = (out->macStatus & kBcmRxMacPadPresent) ? 1 : 0;
	out->fcsError = (out->macStatus & kBcmRxMacFcsError) ? 1 : 0;
	out->decryptError = (out->macStatus & kBcmRxMacDecryptError) ? 1 : 0;

	out->channel = (uint8_t)((out->channelWord & kBcmRxChanIdMask) >>
	                         kBcmRxChanIdShift);
	out->jssi = (uint8_t)(out->phyStatus1 & kBcmRxPhy1JssiMask);

	/* Where the 802.11 frame actually starts. Type 2 inserts two pad bytes
	 * before the PLCP so that the IP header lands 4-byte aligned. */
	out->payloadOffset = (uint16_t)(kBcmRxHdrSize +
	                                (out->padPresent ? kBcmRxPadSize : 0) +
	                                kBcmPlcpSize);

	/* frameLength excludes the RX header but includes the pad, the PLCP and
	 * the trailing FCS. Anything that does not leave room for all three is not
	 * a length we can act on -- reported as zero rather than as a huge number
	 * that a caller would turn into a buffer overrun. */
	overhead = (uint32_t)(out->padPresent ? kBcmRxPadSize : 0) +
	           kBcmPlcpSize + kBcmRxFcsSize;
	if (out->frameLength > overhead) {
		out->payloadLength = (uint16_t)(out->frameLength - overhead);
	} else {
		out->payloadLength = 0;
	}

	/* And it must fit in the buffer we were actually handed. */
	if ((uint32_t)kBcmRxHdrSize + out->frameLength > len) {
		out->payloadLength = 0;
	}
	return 1;
}

/* -------------------------------------------------------- TX status --- */

void BcmDecodeTxStatus(uint32_t reg170, uint32_t reg174, BcmTxStatus *out) {
	uint16_t status;

	if (out == NULL) return;

	status = (uint16_t)(reg170 & 0xFFFF);
	out->frameId = (uint16_t)((reg170 >> 16) & 0xFFFF);
	out->valid = (status & kBcmTxStatValid) ? 1 : 0;
	out->ackReceived = (status & kBcmTxStatAckReceived) ? 1 : 0;
	out->intermediate = (status & kBcmTxStatIntermediate) ? 1 : 0;
	out->frameCount = (uint8_t)((status & kBcmTxStatFrameCountMask) >>
	                            kBcmTxStatFrameCountShift);
	out->rtsCount = (uint8_t)((status & kBcmTxStatRtsCountMask) >>
	                          kBcmTxStatRtsCountShift);
	out->suppressReason = (uint8_t)((status & kBcmTxStatSuppressMask) >>
	                                kBcmTxStatSuppressShift);
	out->sequence = (uint16_t)(reg174 & 0xFFFF);
	out->phyStatus = (uint8_t)((reg174 >> 16) & 0xFF);
}

const char *BcmSuppressReasonName(uint8_t reason) {
	switch (reason) {
	case kBcmSuppressNone:             return "none";
	case kBcmSuppressPmq:              return "PMQ entry";
	case kBcmSuppressFlush:            return "flush requested";
	case kBcmSuppressPrevFrag:         return "previous fragment failed";
	case kBcmSuppressChannelMismatch:  return "channel mismatch";
	case kBcmSuppressLifetime:         return "lifetime expired";
	case kBcmSuppressUnderflow:        return "buffer underflow";
	case kBcmSuppressAfterburnerNack:  return "afterburner NACK";
	default:                           return "unknown";
	}
}

/* ------------------------------------------------------------ dumps --- */

static const char *frameTypeName(uint8_t t) {
	switch (t) {
	case kBcmRxFrameTypeCck:  return "CCK";
	case kBcmRxFrameTypeOfdm: return "OFDM";
	case kBcmRxFrameTypePreN: return "pre-N";
	default:                  return "N";
	}
}

void BcmDumpRxInfo(const BcmRxInfo *info, BcmFramePrintf print, void *ctx) {
	if (info == NULL || print == NULL) return;

	print(ctx, "rx: len=%u %s ch=%u jssi=%u%s%s%s%s\n",
	      (unsigned)info->frameLength, frameTypeName(info->frameType),
	      (unsigned)info->channel, (unsigned)info->jssi,
	      info->shortPreamble ? " short-pre" : "",
	      info->padPresent ? " padded" : "",
	      info->fcsError ? " FCS-ERROR" : "",
	      info->plcpBad ? " PLCP-BAD" : "");
	print(ctx, "rx:   phy0=%04x phy1=%04x mac=%08x payload=+%u/%u\n",
	      info->phyStatus0, info->phyStatus1, info->macStatus,
	      (unsigned)info->payloadOffset, (unsigned)info->payloadLength);
}

void BcmDumpTxStatus(const BcmTxStatus *st, BcmFramePrintf print, void *ctx) {
	if (st == NULL || print == NULL) return;

	print(ctx, "txst: id=%04x%s%s tries=%u rts=%u seq=%u%s%s\n",
	      st->frameId,
	      st->valid ? "" : " INVALID",
	      st->ackReceived ? " acked" : " no-ack",
	      (unsigned)st->frameCount, (unsigned)st->rtsCount,
	      (unsigned)st->sequence,
	      st->intermediate ? " intermediate" : "",
	      st->suppressReason ? " suppressed:" : "");
	if (st->suppressReason)
		print(ctx, "txst:   %s\n", BcmSuppressReasonName(st->suppressReason));
}
