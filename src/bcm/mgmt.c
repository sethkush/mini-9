/* os9lives -- 802.11 management frame parsing; see mgmt.h */

#include <string.h>

#include "mgmt.h"
#include "ether.h"   /* BcmGetLe16, BcmEtherAddrLen */

/* The management frame MAC header is always 24 bytes, same as a three-address
 * data frame. Four-address management frames do not exist. */
#define kMgmtHdrLen   24

/* Fixed fields after the MAC header in a beacon/probe-response body. */
#define kTimestampLen     8
#define kBeaconIntLen     2
#define kCapInfoLen       2
#define kFixedFieldsLen   (kTimestampLen + kBeaconIntLen + kCapInfoLen)

/* Minimum frame: MAC header + fixed fields + at least one IE is optional
 * but the fixed fields are not. */
#define kMinBeaconLen     (kMgmtHdrLen + kFixedFieldsLen)

/* WPA OUI inside a vendor-specific IE. */
static const uint8_t kWpaOui[4] = { 0x00, 0x50, 0xF2, 0x01 };

/* ------------------------------------------------------------ helpers -- */

static uint32_t getBe32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* Read a 4-byte suite selector. It is stored on the wire in network order,
 * and we keep it that way — comparisons use the same encoding. */
static uint32_t getSuite(const uint8_t *p) {
	return getBe32(p);
}

/* ----------------------------------------------------- type checking -- */

int BcmMgmtIsManagement(const uint8_t *fc) {
	uint16_t w;
	if (fc == NULL) return 0;
	w = BcmGetLe16(fc);
	if ((w & kBcmFcVersionMask) != 0) return 0;
	return (w & kBcmFcTypeMask) == kBcmFcTypeMgmt;
}

uint8_t BcmMgmtSubtype(const uint8_t *fc) {
	uint16_t w = BcmGetLe16(fc);
	return (uint8_t)((w & kBcmFcSubtypeMask) >> kBcmFcSubtypeShift);
}

/* ------------------------------------------- security IE parsing -- */

/* Is `type` in a suite list? Either standard OUI; a truncated list is searched
 * as far as it goes. */
static uint8_t listHas(const uint8_t *data, uint32_t pos, uint32_t len,
                       uint16_t count, uint32_t type) {
	for (; count > 0 && pos + 4 <= len; count--, pos += 4) {
		uint32_t s = getSuite(data + pos);
		if (s == kBcmSuite(kBcmOuiRsn, type) ||
		    s == kBcmSuite(kBcmOuiWpa, type)) return 1;
	}
	return 0;
}

/* Parse either an RSN IE body (tag 48) or a WPA IE body (vendor IE with the
 * OUI+type prefix already consumed). The wire format is identical; the only
 * difference is which OUI the suite selectors carry — and that is the AP's
 * choice, not ours to validate.
 *
 * Returns 1 if the minimum fields were present. Partial parses set what they
 * found and leave the rest zeroed. */
static int parseSecurityIe(const uint8_t *data, uint32_t len,
                           BcmSecurityInfo *out) {
	uint32_t pos = 0;

	out->present = 1;

	/* Version (2). */
	if (pos + 2 > len) return 0;
	out->version = BcmGetLe16(data + pos);
	pos += 2;

	/* Group Data Cipher Suite (4). */
	if (pos + 4 > len) return 1;
	out->groupCipher = getSuite(data + pos);
	pos += 4;

	/* Pairwise Cipher Suite Count (2) + list (4 * count). */
	if (pos + 2 > len) return 1;
	out->pairwiseCount = BcmGetLe16(data + pos);
	pos += 2;
	if (out->pairwiseCount > 0 && pos + 4 <= len)
		out->pairwiseCipher = getSuite(data + pos);
	out->offersCcmp = listHas(data, pos, len, out->pairwiseCount,
	                          kBcmCipherCcmp);
	out->offersTkip = listHas(data, pos, len, out->pairwiseCount,
	                          kBcmCipherTkip);
	pos += (uint32_t)out->pairwiseCount * 4;

	/* AKM Suite Count (2) + list (4 * count). */
	if (pos + 2 > len) return 1;
	out->akmCount = BcmGetLe16(data + pos);
	pos += 2;
	if (out->akmCount > 0 && pos + 4 <= len)
		out->akmSuite = getSuite(data + pos);
	out->offersPsk = listHas(data, pos, len, out->akmCount, kBcmAkmPsk);
	out->offers8021x = listHas(data, pos, len, out->akmCount, kBcmAkm8021x);
	pos += (uint32_t)out->akmCount * 4;

	/* RSN Capabilities (2). */
	if (pos + 2 > len) return 1;
	out->capabilities = BcmGetLe16(data + pos);

	return 1;
}

/* ------------------------------------------- IE walker -- */

static void walkIes(const uint8_t *ies, uint32_t iesLen, BcmBssInfo *out) {
	uint32_t pos = 0;

	while (pos + 2 <= iesLen) {
		uint8_t tag = ies[pos];
		uint8_t len = ies[pos + 1];

		if (pos + 2 + (uint32_t)len > iesLen) {
			out->iesTruncated = 1;
			return;
		}

		switch (tag) {
		case kBcmIeTagSsid:
			if (len <= kBcmSsidMaxLen) {
				memcpy(out->ssid, ies + pos + 2, len);
				out->ssidLen = len;
				if (len == 0) {
					out->ssidHidden = 1;
				} else {
					uint8_t i, allZero = 1;
					for (i = 0; i < len; i++) {
						if (ies[pos + 2 + i] != 0) { allZero = 0; break; }
					}
					out->ssidHidden = allZero;
				}
			}
			break;

		case kBcmIeTagRates:
		{
			uint8_t i;
			for (i = 0; i < len && out->rateCount < kBcmMaxRates; i++) {
				out->rates[out->rateCount++] = ies[pos + 2 + i] & 0x7F;
			}
			break;
		}

		case kBcmIeTagExtRates:
		{
			uint8_t i;
			for (i = 0; i < len && out->rateCount < kBcmMaxRates; i++) {
				out->rates[out->rateCount++] = ies[pos + 2 + i] & 0x7F;
			}
			break;
		}

		case kBcmIeTagDsParams:
			if (len >= 1)
				out->channel = ies[pos + 2];
			break;

		case kBcmIeTagTim:
			if (len >= 4) {
				out->dtimCount = ies[pos + 2];
				out->dtimPeriod = ies[pos + 3];
				out->timPresent = 1;
			}
			break;

		case kBcmIeTagRsn:
			parseSecurityIe(ies + pos + 2, len, &out->rsn);
			break;

		case kBcmIeTagVendor:
			if (len >= 4 && memcmp(ies + pos + 2, kWpaOui, 4) == 0)
				parseSecurityIe(ies + pos + 2 + 4, len - 4, &out->wpa);
			break;

		default:
			break;
		}

		pos += 2 + (uint32_t)len;
	}
}

/* ------------------------------------------------------ main parser -- */

int BcmMgmtParseBss(const uint8_t *frame, uint32_t frameLen,
                    BcmBssInfo *out) {
	uint16_t fc;
	uint8_t subtype;
	const uint8_t *body;
	uint32_t bodyLen;

	if (frame == NULL || out == NULL) return 0;
	if (frameLen < kMinBeaconLen) return 0;

	memset(out, 0, sizeof(*out));

	fc = BcmGetLe16(frame);
	if ((fc & kBcmFcVersionMask) != 0) return 0;
	if ((fc & kBcmFcTypeMask) != kBcmFcTypeMgmt) return 0;

	subtype = (uint8_t)((fc & kBcmFcSubtypeMask) >> kBcmFcSubtypeShift);
	if (subtype != kBcmMgmtSubtypeBeacon &&
	    subtype != kBcmMgmtSubtypeProbeResp)
		return 0;

	out->subtype = subtype;

	/* MAC header addresses. For a beacon/probe-response (ToDS=0, FromDS=0):
	 *   addr1 = DA (broadcast for beacon, unicast for probe response)
	 *   addr2 = SA (the AP)
	 *   addr3 = BSSID */
	memcpy(out->srcAddr, frame + 10, kBcmEtherAddrLen);
	memcpy(out->bssid,   frame + 16, kBcmEtherAddrLen);

	/* Fixed fields. */
	body = frame + kMgmtHdrLen;
	bodyLen = frameLen - kMgmtHdrLen;

	memcpy(out->timestamp, body, kTimestampLen);
	out->beaconInterval = BcmGetLe16(body + kTimestampLen);
	out->capabilityInfo = BcmGetLe16(body + kTimestampLen + kBeaconIntLen);

	out->ess           = (out->capabilityInfo & kBcmCapEss) ? 1 : 0;
	out->ibss          = (out->capabilityInfo & kBcmCapIbss) ? 1 : 0;
	out->privacy       = (out->capabilityInfo & kBcmCapPrivacy) ? 1 : 0;
	out->shortPreamble = (out->capabilityInfo & kBcmCapShortPreamble) ? 1 : 0;
	out->shortSlotTime = (out->capabilityInfo & kBcmCapShortSlotTime) ? 1 : 0;

	/* Walk IEs. */
	if (bodyLen > kFixedFieldsLen)
		walkIes(body + kFixedFieldsLen, bodyLen - kFixedFieldsLen, out);

	return 1;
}

/* ---------------------------------------------- auth response parser -- */

#define kAuthBodyLen 6   /* algorithm 2 + txn seq 2 + status 2 */
#define kMinAuthLen  (kMgmtHdrLen + kAuthBodyLen)

int BcmMgmtParseAuth(const uint8_t *frame, uint32_t frameLen,
                     BcmAuthInfo *out) {
	uint16_t fc;
	uint8_t subtype;
	const uint8_t *body;

	if (frame == NULL || out == NULL) return 0;
	if (frameLen < kMinAuthLen) return 0;

	memset(out, 0, sizeof(*out));

	fc = BcmGetLe16(frame);
	if ((fc & kBcmFcVersionMask) != 0) return 0;
	if ((fc & kBcmFcTypeMask) != kBcmFcTypeMgmt) return 0;

	subtype = (uint8_t)((fc & kBcmFcSubtypeMask) >> kBcmFcSubtypeShift);
	if (subtype != kBcmMgmtSubtypeAuth) return 0;

	memcpy(out->bssid, frame + 16, kBcmEtherAddrLen);

	body = frame + kMgmtHdrLen;
	out->algorithm      = BcmGetLe16(body + 0);
	out->transactionSeq = BcmGetLe16(body + 2);
	out->statusCode     = BcmGetLe16(body + 4);
	if (frameLen >= kMinAuthLen + 2 && body[6] == kBcmIeTagChallenge &&
	    kMinAuthLen + 2u + body[7] <= frameLen) {
		out->challengeLen = body[7];
		memcpy(out->challenge, body + 8, body[7]);
	}

	return 1;
}

/* ------------------------------------------- assoc response parser -- */

#define kAssocRespFixedLen 6   /* capability 2 + status 2 + AID 2 */
#define kMinAssocRespLen   (kMgmtHdrLen + kAssocRespFixedLen)

int BcmMgmtParseAssocResp(const uint8_t *frame, uint32_t frameLen,
                          BcmAssocRespInfo *out) {
	uint16_t fc;
	uint8_t subtype;
	const uint8_t *body;
	uint32_t bodyLen;

	if (frame == NULL || out == NULL) return 0;
	if (frameLen < kMinAssocRespLen) return 0;

	memset(out, 0, sizeof(*out));

	fc = BcmGetLe16(frame);
	if ((fc & kBcmFcVersionMask) != 0) return 0;
	if ((fc & kBcmFcTypeMask) != kBcmFcTypeMgmt) return 0;

	subtype = (uint8_t)((fc & kBcmFcSubtypeMask) >> kBcmFcSubtypeShift);
	if (subtype != kBcmMgmtSubtypeAssocResp &&
	    subtype != kBcmMgmtSubtypeReassocResp)
		return 0;

	memcpy(out->bssid, frame + 16, kBcmEtherAddrLen);

	body = frame + kMgmtHdrLen;
	bodyLen = frameLen - kMgmtHdrLen;

	out->capabilityInfo = BcmGetLe16(body + 0);
	out->statusCode     = BcmGetLe16(body + 2);
	out->aid            = BcmGetLe16(body + 4) & 0x3FFF;

	/* Walk IEs for supported rates. */
	if (bodyLen > kAssocRespFixedLen) {
		const uint8_t *ies = body + kAssocRespFixedLen;
		uint32_t iesLen = bodyLen - kAssocRespFixedLen;
		uint32_t pos = 0;

		while (pos + 2 <= iesLen) {
			uint8_t tag = ies[pos];
			uint8_t len = ies[pos + 1];

			if (pos + 2 + (uint32_t)len > iesLen) break;

			if ((tag == kBcmIeTagRates || tag == kBcmIeTagExtRates)) {
				uint8_t i;
				for (i = 0; i < len && out->rateCount < kBcmMaxRates; i++)
					out->rates[out->rateCount++] = ies[pos + 2 + i] & 0x7F;
			}
			pos += 2 + (uint32_t)len;
		}
	}

	return 1;
}

/* -------------------------------------------------- frame builders -- */

/* Write the common 24-byte management MAC header. Returns 24. */
static uint32_t buildMgmtHeader(uint8_t *out, uint8_t subtype,
                                const uint8_t *addr1,
                                const uint8_t *addr2,
                                const uint8_t *addr3,
                                uint16_t seq) {
	uint16_t fc, seqCtl;

	/* FC: version 0, type 0 (mgmt), subtype in bits 4-7. */
	fc = (uint16_t)((uint16_t)subtype << kBcmFcSubtypeShift);
	BcmPutLe16(out + 0, fc);
	BcmPutLe16(out + 2, 0);   /* duration */
	memcpy(out + 4,  addr1, kBcmEtherAddrLen);
	memcpy(out + 10, addr2, kBcmEtherAddrLen);
	memcpy(out + 16, addr3, kBcmEtherAddrLen);

	seqCtl = (uint16_t)((seq & kBcmSeqNumberMax) << kBcmSeqNumberShift);
	BcmPutLe16(out + 22, seqCtl);

	return kMgmtHdrLen;
}

/* Append an IE. Returns bytes written (2 + len). */
static uint32_t appendIe(uint8_t *out, uint8_t tag,
                         const uint8_t *data, uint8_t len) {
	out[0] = tag;
	out[1] = len;
	if (len > 0 && data != NULL)
		memcpy(out + 2, data, len);
	return 2 + (uint32_t)len;
}

static const uint8_t kBroadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

uint32_t BcmMgmtBuildProbeReq(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, uint16_t seq,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount) {
	uint32_t pos;
	uint32_t need;
	uint8_t mainRates, extRates;

	if (out == NULL || srcAddr == NULL) return 0;
	if (ssidLen > kBcmSsidMaxLen) return 0;

	mainRates = (rateCount > 8) ? 8 : rateCount;
	extRates = (rateCount > 8) ? (rateCount - 8) : 0;

	need = kMgmtHdrLen + 2 + ssidLen + 2 + mainRates;
	if (extRates > 0) need += 2 + extRates;
	if (need > outCap) return 0;

	pos = buildMgmtHeader(out, kBcmMgmtSubtypeProbeReq,
	                      kBroadcast, srcAddr, kBroadcast, seq);

	pos += appendIe(out + pos, kBcmIeTagSsid, ssid, ssidLen);
	pos += appendIe(out + pos, kBcmIeTagRates, rates, mainRates);
	if (extRates > 0)
		pos += appendIe(out + pos, kBcmIeTagExtRates,
		                rates + mainRates, extRates);

	return pos;
}

uint32_t BcmMgmtBuildIbssBeacon(uint8_t *out, uint32_t outCap, uint8_t subtype,
                                const uint8_t *da, const uint8_t *self,
                                const uint8_t *bssid, uint16_t seq,
                                uint16_t intervalTu, int privacy,
                                const uint8_t *ssid, uint8_t ssidLen,
                                const uint8_t *rates, uint8_t rateCount,
                                uint8_t channel) {
	uint8_t r[14], i, mainRates, extRates;
	static const uint8_t atim[2] = { 0, 0 };
	uint32_t pos, need;

	if (out == NULL || self == NULL || bssid == NULL) return 0;
	if (ssidLen > kBcmSsidMaxLen || rateCount > sizeof(r)) return 0;
	if (da == NULL) da = kBroadcast;
	for (i = 0; i < rateCount; i++)
		r[i] = (uint8_t)((rates[i] & 0x7F) | (i < 4 ? 0x80 : 0));
	mainRates = (rateCount > 8) ? 8 : rateCount;
	extRates = (uint8_t)(rateCount - mainRates);

	need = kMgmtHdrLen + 12 + 2 + ssidLen + 2 + mainRates + 3 + 4;
	if (extRates > 0) need += 2 + extRates;
	if (need > outCap) return 0;

	pos = buildMgmtHeader(out, subtype, da, self, bssid, seq);
	memset(out + pos, 0, 8);                       pos += 8;   /* timestamp */
	BcmPutLe16(out + pos, intervalTu);             pos += 2;
	BcmPutLe16(out + pos, (uint16_t)(kBcmCapIbss | kBcmCapShortPreamble |
	                                 (privacy ? kBcmCapPrivacy : 0))); pos += 2;
	pos += appendIe(out + pos, kBcmIeTagSsid, ssid, ssidLen);
	pos += appendIe(out + pos, kBcmIeTagRates, r, mainRates);
	pos += appendIe(out + pos, kBcmIeTagDsParams, &channel, 1);
	pos += appendIe(out + pos, kBcmIeTagIbssParams, atim, 2);
	if (extRates > 0)
		pos += appendIe(out + pos, kBcmIeTagExtRates, r + mainRates, extRates);
	return pos;
}

/* The rates element(s): the CCK four basic, at most eight in the first. */
static uint32_t appendRates(uint8_t *p, const uint8_t *rates, uint8_t n) {
	uint8_t r[14], i, main;
	uint32_t pos = 0;
	if (n > sizeof(r)) n = sizeof(r);
	for (i = 0; i < n; i++)
		r[i] = (uint8_t)((rates[i] & 0x7F) | (i < 4 ? 0x80 : 0));
	main = n > 8 ? 8 : n;
	pos += appendIe(p + pos, kBcmIeTagRates, r, main);
	if (n > main) pos += appendIe(p + pos, kBcmIeTagExtRates, r + main, (uint8_t)(n - main));
	return pos;
}

uint32_t BcmMgmtBuildApBeacon(uint8_t *out, uint32_t outCap, uint8_t subtype,
                              const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                              uint16_t intervalTu, int privacy,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount,
                              uint8_t channel) {
	static const uint8_t tim[4] = { 0, 1, 0, 0 };   /* DTIM count, period, ctl, bitmap */
	static const uint8_t erp[1] = { 0 };            /* no 802.11b-only stations */
	uint32_t pos;
	if (out == NULL || bssid == NULL || ssidLen > kBcmSsidMaxLen || rateCount > 14) return 0;
	if (outCap < kMgmtHdrLen + 12u + 2 + ssidLen + 2 + 8 + 2 + 6 + 3 + 6 + 3) return 0;
	if (da == NULL) da = kBroadcast;
	pos = buildMgmtHeader(out, subtype, da, bssid, bssid, seq);
	memset(out + pos, 0, 8);                       pos += 8;   /* timestamp */
	BcmPutLe16(out + pos, intervalTu);             pos += 2;
	BcmPutLe16(out + pos, (uint16_t)(kBcmCapEss | kBcmCapShortPreamble |
	                                 (privacy ? kBcmCapPrivacy : 0))); pos += 2;
	pos += appendIe(out + pos, kBcmIeTagSsid, ssid, ssidLen);
	{
		/* Rates, then DS parameters, TIM and ERP between the two rate
		 * elements, in the order the standard lists them. */
		uint8_t r[14], i, main = rateCount > 8 ? 8 : rateCount;
		for (i = 0; i < rateCount; i++)
			r[i] = (uint8_t)((rates[i] & 0x7F) | (i < 4 ? 0x80 : 0));
		pos += appendIe(out + pos, kBcmIeTagRates, r, main);
		pos += appendIe(out + pos, kBcmIeTagDsParams, &channel, 1);
		if (subtype == kBcmMgmtSubtypeBeacon) pos += appendIe(out + pos, kBcmIeTagTim, tim, 4);
		pos += appendIe(out + pos, kBcmIeTagErp, erp, 1);
		if (rateCount > main)
			pos += appendIe(out + pos, kBcmIeTagExtRates, r + main, (uint8_t)(rateCount - main));
	}
	return pos;
}

uint32_t BcmMgmtBuildAuthReply(uint8_t *out, uint32_t outCap,
                               const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                               uint16_t algorithm, uint16_t transactionSeq,
                               uint16_t status, const uint8_t *challenge,
                               uint8_t challengeLen) {
	uint32_t pos;
	if (out == NULL || da == NULL || bssid == NULL) return 0;
	if (outCap < kMgmtHdrLen + kAuthBodyLen + 2u + challengeLen) return 0;
	pos = buildMgmtHeader(out, kBcmMgmtSubtypeAuth, da, bssid, bssid, seq);
	BcmPutLe16(out + pos, algorithm);      pos += 2;
	BcmPutLe16(out + pos, transactionSeq); pos += 2;
	BcmPutLe16(out + pos, status);         pos += 2;
	if (challenge != NULL && challengeLen)
		pos += appendIe(out + pos, kBcmIeTagChallenge, challenge, challengeLen);
	return pos;
}

uint32_t BcmMgmtBuildAssocResp(uint8_t *out, uint32_t outCap, uint8_t subtype,
                               const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                               uint16_t capability, uint16_t status, uint16_t aid,
                               const uint8_t *rates, uint8_t rateCount) {
	uint32_t pos;
	if (out == NULL || da == NULL || bssid == NULL || rateCount > 14) return 0;
	if (outCap < kMgmtHdrLen + 6u + 4 + rateCount) return 0;
	pos = buildMgmtHeader(out, subtype, da, bssid, bssid, seq);
	BcmPutLe16(out + pos, capability);              pos += 2;
	BcmPutLe16(out + pos, status);                  pos += 2;
	BcmPutLe16(out + pos, (uint16_t)(aid | 0xC000)); pos += 2;
	pos += appendRates(out + pos, rates, rateCount);
	return pos;
}

uint32_t BcmMgmtBuildAuth(uint8_t *out, uint32_t outCap,
                          const uint8_t *srcAddr, const uint8_t *bssid,
                          uint16_t seq, uint16_t algorithm,
                          uint16_t transactionSeq) {
	uint32_t pos;

	if (out == NULL || srcAddr == NULL || bssid == NULL) return 0;
	if (outCap < kMgmtHdrLen + kAuthBodyLen) return 0;

	pos = buildMgmtHeader(out, kBcmMgmtSubtypeAuth,
	                      bssid, srcAddr, bssid, seq);

	BcmPutLe16(out + pos, algorithm);      pos += 2;
	BcmPutLe16(out + pos, transactionSeq); pos += 2;
	BcmPutLe16(out + pos, 0);              pos += 2;  /* status = success */

	return pos;
}

uint32_t BcmMgmtBuildAuthChallenge(uint8_t *out, uint32_t outCap,
                                   const uint8_t *srcAddr, const uint8_t *bssid,
                                   uint16_t seq, const uint8_t *challenge,
                                   uint8_t challengeLen) {
	uint32_t pos;
	if (out == NULL || srcAddr == NULL || bssid == NULL || challenge == NULL) return 0;
	if (outCap < kMgmtHdrLen + kAuthBodyLen + 2u + challengeLen) return 0;
	pos = buildMgmtHeader(out, kBcmMgmtSubtypeAuth, bssid, srcAddr, bssid, seq);
	BcmPutLe16(out + pos, kBcmAuthAlgoShared); pos += 2;
	BcmPutLe16(out + pos, 3);                  pos += 2;
	BcmPutLe16(out + pos, 0);                  pos += 2;
	pos += appendIe(out + pos, kBcmIeTagChallenge, challenge, challengeLen);
	return pos;
}

static int groupOk(uint32_t suite, uint32_t oui) {
	return suite == kBcmSuite(oui, kBcmCipherCcmp) || suite == kBcmSuite(oui, kBcmCipherTkip) ||
	       suite == kBcmSuite(oui, kBcmCipherWep40) || suite == kBcmSuite(oui, kBcmCipherWep104);
}

static uint8_t putSuite(uint8_t *p, uint32_t suite) {
	p[0] = (uint8_t)(suite >> 24); p[1] = (uint8_t)(suite >> 16);
	p[2] = (uint8_t)(suite >> 8);  p[3] = (uint8_t)suite;
	return 4;
}

static int choosePsk(const BcmSecurityInfo *s, uint32_t oui, int wpa1, BcmSecChoice *out) {
	uint8_t *p = out->ie, n = 0;
	if (!s->present || !s->offersPsk || !groupOk(s->groupCipher, oui) ||
	    !(s->offersCcmp || s->offersTkip)) return 0;
	if (!wpa1 && (s->capabilities & kBcmRsnCapPmfRequired)) return 0;
	out->kind = kBcmSecKindPsk;
	out->wpa1 = (uint8_t)wpa1;
	out->pairwise = s->offersCcmp ? kBcmCipherCcmp : kBcmCipherTkip;
	out->group = (uint8_t)(s->groupCipher & 0xFF);
	if (wpa1) {
		p[n++] = kBcmIeTagVendor; n++;
		n += putSuite(p + n, kBcmSuite(kBcmOuiWpa, 1));
	} else {
		p[n++] = kBcmIeTagRsn; n++;
	}
	p[n++] = 1; p[n++] = 0;                                  /* version 1 */
	n += putSuite(p + n, s->groupCipher);
	p[n++] = 1; p[n++] = 0;
	n += putSuite(p + n, kBcmSuite(oui, out->pairwise));
	p[n++] = 1; p[n++] = 0;
	n += putSuite(p + n, kBcmSuite(oui, kBcmAkmPsk));
	if (!wpa1) { p[n++] = 0; p[n++] = 0; }                   /* capabilities */
	p[1] = (uint8_t)(n - 2);
	out->ieLen = n;
	return 1;
}

BcmSecKind BcmMgmtChooseSecurity(const BcmBssInfo *bss, BcmSecChoice *out) {
	memset(out, 0, sizeof(*out));
	if (choosePsk(&bss->rsn, kBcmOuiRsn, 0, out)) return out->kind;
	if (choosePsk(&bss->wpa, kBcmOuiWpa, 1, out)) return out->kind;
	if (bss->rsn.present || bss->wpa.present) {
		const BcmSecurityInfo *s = bss->rsn.present ? &bss->rsn : &bss->wpa;
		out->kind = s->offers8021x ? kBcmSecKind8021x : kBcmSecKindUnsupported;
		return out->kind;
	}
	out->kind = bss->privacy ? kBcmSecKindWep : kBcmSecKindOpen;
	return out->kind;
}

uint32_t BcmMgmtBuildAssocReq(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, const uint8_t *bssid,
                              uint16_t seq,
                              uint16_t capability, uint16_t listenInterval,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount,
                              const uint8_t *rsnIe, uint8_t rsnIeLen) {
	uint32_t pos, need;
	uint8_t mainRates, extRates;

	if (out == NULL || srcAddr == NULL || bssid == NULL) return 0;
	if (ssidLen > kBcmSsidMaxLen) return 0;

	mainRates = (rateCount > 8) ? 8 : rateCount;
	extRates = (rateCount > 8) ? (rateCount - 8) : 0;

	need = kMgmtHdrLen + 4 + 2 + ssidLen + 2 + mainRates;
	if (extRates > 0) need += 2 + extRates;
	if (rsnIe != NULL) need += rsnIeLen;
	if (need > outCap) return 0;

	pos = buildMgmtHeader(out, kBcmMgmtSubtypeAssocReq,
	                      bssid, srcAddr, bssid, seq);

	BcmPutLe16(out + pos, capability);     pos += 2;
	BcmPutLe16(out + pos, listenInterval); pos += 2;

	pos += appendIe(out + pos, kBcmIeTagSsid, ssid, ssidLen);
	pos += appendIe(out + pos, kBcmIeTagRates, rates, mainRates);
	if (extRates > 0)
		pos += appendIe(out + pos, kBcmIeTagExtRates,
		                rates + mainRates, extRates);

	if (rsnIe != NULL && rsnIeLen > 0)
		{ memcpy(out + pos, rsnIe, rsnIeLen); pos += rsnIeLen; }

	return pos;
}

/* Deauth and disassoc frames share the same body: a single 2-byte reason
 * code after the 24-byte MAC header. Only the subtype differs. */
static uint32_t buildReasonFrame(uint8_t *out, uint32_t outCap,
                                 const uint8_t *srcAddr, const uint8_t *bssid,
                                 uint16_t seq, uint16_t reason,
                                 uint8_t subtype) {
	uint32_t pos = 0;

	if (out == NULL || srcAddr == NULL || bssid == NULL) return 0;
	if (outCap < 26) return 0;

	/* Frame control: management, subtype. */
	BcmPutLe16(out + pos, (uint16_t)(kBcmFcTypeMgmt |
	           ((uint16_t)subtype << kBcmFcSubtypeShift)));
	pos += 2;

	BcmPutLe16(out + pos, 0); pos += 2; /* duration */

	memcpy(out + pos, bssid, 6); pos += 6;   /* addr1 = DA = BSSID */
	memcpy(out + pos, srcAddr, 6); pos += 6;  /* addr2 = SA */
	memcpy(out + pos, bssid, 6); pos += 6;    /* addr3 = BSSID */

	BcmPutLe16(out + pos, (uint16_t)(seq << 4)); pos += 2; /* seq ctl */

	BcmPutLe16(out + pos, reason); pos += 2;

	return pos;
}

uint32_t BcmMgmtBuildDeauth(uint8_t *out, uint32_t outCap,
                            const uint8_t *srcAddr, const uint8_t *bssid,
                            uint16_t seq, uint16_t reason) {
	return buildReasonFrame(out, outCap, srcAddr, bssid, seq, reason,
	                        kBcmMgmtSubtypeDeauth);
}

uint32_t BcmMgmtBuildDisassoc(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, const uint8_t *bssid,
                              uint16_t seq, uint16_t reason) {
	return buildReasonFrame(out, outCap, srcAddr, bssid, seq, reason,
	                        kBcmMgmtSubtypeDisassoc);
}

/* --------------------------------------------------- BSS scan list -- */

void BcmBssListClear(BcmBssList *list) {
	if (list == NULL) return;
	memset(list, 0, sizeof(*list));
}

int BcmBssListUpdate(BcmBssList *list, const BcmBssInfo *bss) {
	uint8_t i;

	if (list == NULL || bss == NULL) return 0;

	for (i = 0; i < list->count; i++) {
		if (memcmp(list->entries[i].bssid, bss->bssid, 6) == 0) {
			/* A hidden network's beacon names nothing (an empty SSID, or
			 * zeros); a probe response to a directed probe names it. Keep
			 * the name once learned, or the next beacon would blank it and
			 * a join would ask for "" -- and be refused. */
			uint8_t k, oldLen = list->entries[i].ssidLen, named = 0;
			uint8_t oldSsid[kBcmSsidMaxLen];
			for (k = 0; k < bss->ssidLen && k < kBcmSsidMaxLen; k++) if (bss->ssid[k]) named = 1;
			memcpy(oldSsid, list->entries[i].ssid, sizeof(oldSsid));
			list->entries[i] = *bss;
			if (!named && oldLen) {
				memcpy(list->entries[i].ssid, oldSsid, sizeof(oldSsid));
				list->entries[i].ssidLen = oldLen;
			}
			return 1;
		}
	}

	if (list->count >= kBcmMaxBssEntries) return 0;

	list->entries[list->count] = *bss;
	list->count++;
	return 1;
}

const BcmBssInfo *BcmBssListFind(const BcmBssList *list,
                                 const uint8_t *bssid) {
	uint8_t i;

	if (list == NULL || bssid == NULL) return NULL;

	for (i = 0; i < list->count; i++) {
		if (memcmp(list->entries[i].bssid, bssid, 6) == 0)
			return &list->entries[i];
	}
	return NULL;
}

uint8_t BcmBssListCount(const BcmBssList *list) {
	if (list == NULL) return 0;
	return list->count;
}

/* -------------------------------------------------- human-readable -- */

const char *BcmMgmtSubtypeName(uint8_t subtype) {
	switch (subtype) {
	case kBcmMgmtSubtypeAssocReq:    return "assoc-req";
	case kBcmMgmtSubtypeAssocResp:   return "assoc-resp";
	case kBcmMgmtSubtypeReassocReq:  return "reassoc-req";
	case kBcmMgmtSubtypeReassocResp: return "reassoc-resp";
	case kBcmMgmtSubtypeProbeReq:    return "probe-req";
	case kBcmMgmtSubtypeProbeResp:   return "probe-resp";
	case kBcmMgmtSubtypeBeacon:      return "beacon";
	case kBcmMgmtSubtypeAtim:        return "atim";
	case kBcmMgmtSubtypeDisassoc:    return "disassoc";
	case kBcmMgmtSubtypeAuth:        return "auth";
	case kBcmMgmtSubtypeDeauth:      return "deauth";
	default:                         return "unknown";
	}
}

const char *BcmMgmtCipherName(uint32_t suite) {
	uint8_t type = (uint8_t)(suite & 0xFF);
	uint32_t oui = suite & 0xFFFFFF00UL;

	if (oui != kBcmOuiRsn && oui != kBcmOuiWpa) return "vendor";

	switch (type) {
	case kBcmCipherUseGroup: return "group";
	case kBcmCipherWep40:    return "WEP-40";
	case kBcmCipherTkip:     return "TKIP";
	case kBcmCipherCcmp:     return "CCMP";
	case kBcmCipherWep104:   return "WEP-104";
	default:                 return "unknown";
	}
}

const char *BcmMgmtAkmName(uint32_t suite) {
	uint8_t type = (uint8_t)(suite & 0xFF);
	uint32_t oui = suite & 0xFFFFFF00UL;

	if (oui != kBcmOuiRsn && oui != kBcmOuiWpa) return "vendor";

	switch (type) {
	case kBcmAkm8021x: return "802.1X";
	case kBcmAkmPsk:   return "PSK";
	default:           return "unknown";
	}
}

const uint8_t kBcmMgmtRsnIe[kBcmMgmtRsnIeLen] = {
	48, 20,                  /* tag, length */
	0x01, 0x00,              /* version 1 */
	0x00, 0x0F, 0xAC, 0x04,  /* group: CCMP */
	0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,   /* pairwise: CCMP */
	0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02,   /* key management: PSK */
	0x00, 0x00               /* capabilities */
};

BcmSecClass BcmMgmtSecurityClass(const BcmBssInfo *bss) {
	if (!bss->rsn.present) {
		if (bss->wpa.present) return kBcmSecWpa1;
		return bss->privacy ? kBcmSecWep : kBcmSecOpen;
	}
	if (!bss->rsn.offersPsk) return kBcmSecEnterprise;
	if (!bss->rsn.offersCcmp ||
	    bss->rsn.groupCipher != kBcmSuite(kBcmOuiRsn, kBcmCipherCcmp))
		return kBcmSecTkip;
	if (bss->rsn.capabilities & kBcmRsnCapPmfRequired)
		return kBcmSecPmfRequired;
	return kBcmSecWpa2Psk;
}

const char *BcmSecClassName(BcmSecClass c) {
	switch (c) {
	case kBcmSecOpen:        return "open";
	case kBcmSecWpa2Psk:     return "WPA2-PSK";
	case kBcmSecWep:         return "WEP";
	case kBcmSecWpa1:        return "WPA1";
	case kBcmSecTkip:        return "WPA2-TKIP";
	case kBcmSecEnterprise:  return "WPA2-Ent/WPA3";
	case kBcmSecPmfRequired: return "PMF required";
	}
	return "unknown";
}

const char *BcmMgmtStatusName(uint16_t status) {
	switch (status) {
	case kBcmStatusSuccess:               return "success";
	case kBcmStatusUnspecifiedFailure:     return "unspecified failure";
	case kBcmStatusCapabilitiesUnsupported: return "capabilities unsupported";
	case kBcmStatusReassocDenied:          return "reassociation denied";
	case kBcmStatusAssocDenied:            return "association denied";
	case kBcmStatusAlgoUnsupported:        return "algorithm unsupported";
	case kBcmStatusInvalidAuthSeq:         return "invalid auth sequence";
	case kBcmStatusChallengeFailure:       return "challenge failure";
	case kBcmStatusApFull:                 return "AP full";
	case kBcmStatusRateUnsupported:        return "rate unsupported";
	default:                               return "unknown";
	}
}

int BcmTimHasUnicast(const uint8_t *timBitmap, uint8_t bitmapLen,
                     uint8_t bitmapOffset, uint16_t aid) {
	uint16_t aidBit;
	uint8_t  byteIndex, bitIndex;

	if (timBitmap == NULL || bitmapLen == 0) return 0;
	if (aid == 0 || aid > 2007) return 0;

	aidBit = aid & 0x3FFF;
	byteIndex = (uint8_t)(aidBit / 8);
	bitIndex = (uint8_t)(aidBit & 7);

	if (byteIndex < bitmapOffset) return 0;
	byteIndex -= bitmapOffset;

	if (byteIndex >= bitmapLen) return 0;
	return (timBitmap[byteIndex] >> bitIndex) & 1;
}
