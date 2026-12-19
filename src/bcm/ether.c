/* os9lives -- 802.11 <-> Ethernet translation; see ether.h for the three traps */

#include <string.h>

#include "ether.h"

/* THE ADDRESS MAPPING TABLE, from IEEE 802.11-2007 clause 7.2.2, written out
 * because it is the single thing in this file most often gotten backwards --
 * and because getting it backwards produces frames that are structurally valid
 * and are simply delivered to nobody.
 *
 *   ToDS FromDS  Addr1        Addr2        Addr3   Addr4   meaning
 *   ---- ------  -----------  -----------  ------  ------  ----------------
 *    0    0      DA           SA           BSSID   --      IBSS, peer to peer
 *    0    1      DA           BSSID        SA      --      AP -> station
 *    1    0      BSSID        SA           DA      --      station -> AP
 *    1    1      receiver     transmitter  DA      SA      WDS, four-address
 *
 * Note that addr1 is always the receiver and addr2 always the transmitter --
 * the hardware address filter works on addr1, which is why it is the BSSID and
 * not the destination on a frame we send to an AP. The destination has moved to
 * addr3, and the AP is the one that puts it back.
 */

static const uint8_t kSnapOuiRfc1042[3] = { 0x00, 0x00, 0x00 };
static const uint8_t kSnapOuiBridge[3]  = { 0x00, 0x00, 0xF8 };

#define kLlcDsap 0xAA
#define kLlcSsap 0xAA
#define kLlcCtl  0x03

const char *BcmEtherResultName(BcmEtherResult r) {
	switch (r) {
	case kBcmEtherOk:             return "ok";
	case kBcmEtherTooShort:       return "too short";
	case kBcmEtherNoRoom:         return "no room in output buffer";
	case kBcmEtherNotData:        return "not a data frame";
	case kBcmEtherBadVersion:     return "protocol version not 0";
	case kBcmEtherFragmented:     return "fragmented";
	case kBcmEtherWrongDirection: return "wrong direction";
	case kBcmEtherAmsdu:          return "A-MSDU aggregate";
	case kBcmEtherBadSnap:        return "unmappable LLC header";
	case kBcmEtherOwnFrame:       return "our own frame, relayed back";
	case kBcmEtherResultCount:    break;   /* not a result; see ether.h */
	}
	return "unknown";
}

const char *BcmAddrVerdictName(BcmAddrVerdict v) {
	switch (v) {
	case kBcmAddrOk:        return "ok";
	case kBcmAddrAllZeros:  return "all zeros";
	case kBcmAddrAllOnes:   return "all ones";
	case kBcmAddrMulticast: return "group bit set";
	}
	return "unknown";
}

BcmAddrVerdict BcmEtherCheckStationAddr(const uint8_t *mac) {
	int i, allZero = 1, allOnes = 1;

	if (mac == NULL) return kBcmAddrAllZeros;

	for (i = 0; i < kBcmEtherAddrLen; i++) {
		if (mac[i] != 0x00) allZero = 0;
		if (mac[i] != 0xFF) allOnes = 0;
	}
	if (allZero) return kBcmAddrAllZeros;
	if (allOnes) return kBcmAddrAllOnes;

	/* Bit 0 of the FIRST octet -- the group bit -- and it is bit 0 of the first
	 * byte on the wire, not the low bit of any multi-byte reading of the
	 * address. Addresses are byte sequences here, never integers, so there is
	 * no endianness to get wrong; that is exactly why they are handled as
	 * bytes throughout this file.
	 *
	 * Set means multicast, and broadcast is the all-ones special case of that
	 * (already caught above, so that a blank SPROM is reported as blank rather
	 * than as multicast -- the more specific diagnosis of the two). */
	if (mac[0] & 0x01) return kBcmAddrMulticast;

	return kBcmAddrOk;
}

/* ------------------------------------------------------------ helpers ---- */

uint16_t BcmGetBe16(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

uint16_t BcmGetLe16(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[1] << 8) | (uint16_t)p[0]);
}

void BcmPutBe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xFF);
}

void BcmPutLe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

int BcmEtherNeedsBridgeTunnel(uint16_t etherType) {
	/* Only these two, and the list is closed -- 802.1H names exactly them.
	 * Resisting the urge to add "anything AppleTalk-ish" matters: AppleTalk's
	 * own DDP type (0x809B) uses RFC 1042, and only AARP uses the tunnel. */
	return (etherType == kBcmEtherTypeAarp || etherType == kBcmEtherTypeIpx);
}

/* ------------------------------------------------------- transmit side ---- */

BcmEtherResult BcmEtherToWlan(BcmEtherCtx *ctx,
                              const uint8_t *eth, uint32_t ethLen,
                              uint8_t *out, uint32_t outCap,
                              uint32_t *outLen) {
	const uint8_t *dst, *src, *payload;
	uint32_t payloadLen, need, n;
	uint16_t type, fc, seqCtl;
	int useSnap;

	if (ctx == NULL || eth == NULL || out == NULL || outLen == NULL)
		return kBcmEtherTooShort;
	if (ethLen < kBcmEtherHdrLen) return kBcmEtherTooShort;

	dst = eth;
	src = eth + kBcmEtherAddrLen;
	type = BcmGetBe16(eth + 2 * kBcmEtherAddrLen);
	payload = eth + kBcmEtherHdrLen;
	payloadLen = ethLen - kBcmEtherHdrLen;

	/* Trap 3. A value below 0x0600 is a length, which means the bytes after it
	 * are already an 802.2 LLC header. Wrapping that in another LLC/SNAP header
	 * would nest one inside the other, and the peer would strip one and find
	 * the other where it expected IP. */
	useSnap = (type >= kBcmEtherMinType);

	need = kBcmWlanHdrLen + (useSnap ? kBcmSnapHdrLen : 0) + payloadLen;
	if (need > outCap) return kBcmEtherNoRoom;

	/* Frame control. Little-endian -- trap 1.
	 *
	 * Version 0, type data, subtype 0. QoS is never GENERATED here: sending a
	 * QoS data frame commits to a traffic-identifier field and to the AP's
	 * admission control, and there is nothing to gain from it on a driver whose
	 * microcode implements neither RTS/CTS nor block-ack. */
	fc = kBcmFcTypeData;
	if (ctx->ap)          fc |= kBcmFcFromDs;
	else if (!ctx->adhoc) fc |= kBcmFcToDs;
	if (ctx->protect) fc |= kBcmFcProtected;
	BcmPutLe16(out + 0, fc);

	/* Duration/ID. Left zero: the microcode computes and overwrites it, which
	 * it must, because the correct value depends on the rate the hardware
	 * finally chooses after any fallback -- a number not known here. */
	BcmPutLe16(out + 2, 0);

	if (ctx->ap) {
		/* Row 2: access point to station. Only our own frames come this
		 * way, so SA is us; relayed ones are built by the station code. */
		memcpy(out + 4,  dst,         kBcmEtherAddrLen);   /* addr1 = DA    */
		memcpy(out + 10, ctx->bssid,  kBcmEtherAddrLen);   /* addr2 = BSSID */
		memcpy(out + 16, ctx->self,   kBcmEtherAddrLen);   /* addr3 = SA    */
	} else if (ctx->adhoc) {
		/* Row 1 of the table: no distribution system in an IBSS. */
		memcpy(out + 4,  dst,         kBcmEtherAddrLen);   /* addr1 = DA    */
		memcpy(out + 10, ctx->self,   kBcmEtherAddrLen);   /* addr2 = SA    */
		memcpy(out + 16, ctx->bssid,  kBcmEtherAddrLen);   /* addr3 = BSSID */
	} else {
		/* Row 3: station to AP. addr1 is the BSSID because addr1 is the
		 * RECEIVER, and the receiver of this frame is the access point. */
		memcpy(out + 4,  ctx->bssid,  kBcmEtherAddrLen);   /* addr1 = BSSID */
		memcpy(out + 10, ctx->self,   kBcmEtherAddrLen);   /* addr2 = SA    */
		memcpy(out + 16, dst,         kBcmEtherAddrLen);   /* addr3 = DA    */
	}
	(void)src;   /* deliberately unused; see the header on addr2 */

	/* Sequence control: fragment number 0, sequence number in the high 12 bits.
	 * Little-endian again. */
	seqCtl = (uint16_t)((ctx->seq & kBcmSeqNumberMax) << kBcmSeqNumberShift);
	BcmPutLe16(out + 22, seqCtl);

	n = kBcmWlanHdrLen;

	if (useSnap) {
		const uint8_t *oui = BcmEtherNeedsBridgeTunnel(type) ? kSnapOuiBridge
		                                                     : kSnapOuiRfc1042;
		out[n + 0] = kLlcDsap;
		out[n + 1] = kLlcSsap;
		out[n + 2] = kLlcCtl;
		memcpy(out + n + 3, oui, 3);
		/* Big-endian, unlike everything above it in this same header. Trap 1. */
		BcmPutBe16(out + n + 6, type);
		n += kBcmSnapHdrLen;
	}

	if (payloadLen > 0) memcpy(out + n, payload, payloadLen);
	n += payloadLen;

	/* Only now. A refused frame must not consume a sequence number: a gap in
	 * the sequence space looks to a receiver like a lost frame, and it would
	 * provoke duplicate-detection and block-ack behaviour we did not cause. */
	ctx->seq = (uint16_t)((ctx->seq + 1) & kBcmSeqNumberMax);

	*outLen = n;
	return kBcmEtherOk;
}

/* -------------------------------------------------------- receive side ---- */

BcmEtherResult BcmWlanToEther(const BcmEtherCtx *ctx,
                              const uint8_t *wlan, uint32_t wlanLen,
                              uint8_t *out, uint32_t outCap,
                              uint32_t *outLen) {
	uint16_t fc, seqCtl, subtype, type;
	uint32_t hdrLen, bodyLen;
	const uint8_t *body, *da, *sa;
	int toDs, fromDs, useSnap;

	if (ctx == NULL || wlan == NULL || out == NULL || outLen == NULL)
		return kBcmEtherTooShort;
	if (wlanLen < kBcmWlanHdrLen) return kBcmEtherTooShort;

	fc = BcmGetLe16(wlan + 0);

	/* Version first. A non-zero protocol version means the rest of the header
	 * is not laid out the way this code reads it, so no other check on it is
	 * meaningful -- including the type check below. */
	if ((fc & kBcmFcVersionMask) != 0) return kBcmEtherBadVersion;

	if ((fc & kBcmFcTypeMask) != kBcmFcTypeData) return kBcmEtherNotData;

	subtype = (uint16_t)((fc & kBcmFcSubtypeMask) >> kBcmFcSubtypeShift);

	/* Null-function data frames (subtype 4) carry no payload at all; they are a
	 * power-management signal. Reported as not-data rather than as a runt,
	 * because "we received a lot of nulls" is a meaningful observation and "we
	 * received a lot of truncated frames" is a misleading one. */
	if ((subtype & 0x4) != 0) return kBcmEtherNotData;

	hdrLen = kBcmWlanHdrLen;
	if ((subtype & kBcmFcSubtypeQosData) != 0) {
		hdrLen += kBcmQosCtlLen;
		/* Checked before the pointer is used, not after: a 24-byte QoS frame is
		 * malformed, and computing wlan + 26 to find out would already have read
		 * past the buffer. */
		if (wlanLen < hdrLen) return kBcmEtherTooShort;

		/* A-MSDU present is bit 7 of the QoS control field. Such a frame carries
		 * several subframes, each with its own length and its own destination,
		 * behind one MAC header. Refused rather than deaggregated: reading the
		 * first subframe and calling it the whole frame would deliver one packet
		 * and silently discard the rest, which presents as random packet loss
		 * under load and nothing at all when idle. */
		if ((BcmGetLe16(wlan + kBcmWlanHdrLen) & 0x0080) != 0)
			return kBcmEtherAmsdu;
	}

	/* Fragmentation. Both halves must be checked: more-frags marks every
	 * fragment but the last, so the LAST fragment of a series has it clear and
	 * is caught only by its non-zero fragment number. Checking one and not the
	 * other would let the tail of every fragmented frame through as if it were
	 * a whole frame -- garbage delivered upward with no complaint. */
	seqCtl = BcmGetLe16(wlan + 22);
	if ((fc & kBcmFcMoreFrags) != 0 || (seqCtl & kBcmSeqFragMask) != 0)
		return kBcmEtherFragmented;

	toDs = (fc & kBcmFcToDs) != 0;
	fromDs = (fc & kBcmFcFromDs) != 0;

	if (toDs && fromDs) {
		/* Row 4: four-address WDS. The header is 30 bytes, not 24, and the
		 * addresses mean different things. Refused rather than misread. */
		return kBcmEtherWrongDirection;
	}
	if (toDs) {
		/* Row 3: a frame on its way TO an access point. We are not one. Seeing
		 * these means the hardware filter is passing traffic addressed to other
		 * stations -- promiscuous mode, or a filter that was never programmed.
		 * Either way it is not ours to deliver. */
		return kBcmEtherWrongDirection;
	}

	if (fromDs) {
		da = wlan + 4;    /* addr1 */
		sa = wlan + 16;   /* addr3 */
	} else {
		da = wlan + 4;    /* addr1 */
		sa = wlan + 10;   /* addr2 */
	}

	/* An access point relays every broadcast and multicast it is sent to
	 * all its stations -- the sender included. Ours come back with our own
	 * address as the source, and must go no further: AppleTalk took its own
	 * AARP probes for another Mac holding the address, and tried address
	 * after address (thousands) with the Mac stuck until it was done. */
	if (memcmp(sa, ctx->self, kBcmEtherAddrLen) == 0) return kBcmEtherOwnFrame;

	body = wlan + hdrLen;
	bodyLen = wlanLen - hdrLen;

	/* A protected frame still has its IV and its MIC in place: this driver does
	 * no decryption, so handing the ciphertext upward would deliver noise. It
	 * is a direction to fail rather than a shape to accept. */
	if ((fc & kBcmFcProtected) != 0) return kBcmEtherBadSnap;

	/* Decide whether an LLC/SNAP shim is present and strip it if so. The test
	 * is the LLC header itself, not an assumption: an 802.2 frame that is not
	 * SNAP-encapsulated is legal and has to survive as an 802.3 frame. */
	useSnap = 0;
	type = 0;
	if (bodyLen >= kBcmSnapHdrLen &&
	    body[0] == kLlcDsap && body[1] == kLlcSsap && body[2] == kLlcCtl) {
		/* Either OUI maps back to the same place: the Ethernet type that
		 * follows it. The OUI told the *sender* which encapsulation to use; on
		 * receive both unwrap identically, which is why there is no branch on
		 * it here beyond accepting both. */
		if (memcmp(body + 3, kSnapOuiRfc1042, 3) == 0 ||
		    memcmp(body + 3, kSnapOuiBridge, 3) == 0) {
			type = BcmGetBe16(body + 6);
			useSnap = 1;
		}
		/* SNAP with some other organisation's OUI -- AppleTalk's DDP is
		 * 08:00:07 -- has no Ethernet II form: it goes up as the 802.3 frame
		 * it is on a cable, LLC and SNAP header kept, length in the type
		 * field (below), for a client bound to that SNAP. */
	}

	if (useSnap) {
		body += kBcmSnapHdrLen;
		bodyLen -= kBcmSnapHdrLen;
	} else {
		/* No SNAP: rebuild an 802.3 frame, where the type field carries the
		 * payload length. Refuse a length that would land at or above 0x0600
		 * and therefore read as a type -- there is no way to express it. */
		if (bodyLen >= kBcmEtherMinType) return kBcmEtherBadSnap;
		type = (uint16_t)bodyLen;
	}

	if (kBcmEtherHdrLen + bodyLen > outCap) return kBcmEtherNoRoom;

	memcpy(out, da, kBcmEtherAddrLen);
	memcpy(out + kBcmEtherAddrLen, sa, kBcmEtherAddrLen);
	BcmPutBe16(out + 2 * kBcmEtherAddrLen, type);
	if (bodyLen > 0) memcpy(out + kBcmEtherHdrLen, body, bodyLen);

	*outLen = kBcmEtherHdrLen + bodyLen;
	return kBcmEtherOk;
}
