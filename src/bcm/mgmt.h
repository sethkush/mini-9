/* os9lives -- 802.11 management frame parsing
 *
 * Beacons and probe responses carry everything the driver needs to decide
 * whether to join a BSS: the SSID, supported rates, channel, security
 * posture, and the BSSID itself. This file extracts all of it from the raw
 * 802.11 frame, purely over byte buffers with no OS dependency.
 *
 * THE INFORMATION ELEMENT FORMAT
 * ------------------------------
 * After the fixed fields, the body is a sequence of (tag, length, data)
 * triplets. The format is the same for every management frame type; only
 * which tags are present differs. The walker runs once and dispatches by tag,
 * which means an unknown tag costs one bounds check and a skip -- no table of
 * "expected" tags, so future IEs do not cause a parse failure.
 *
 * A malformed IE (one whose declared length overruns the frame) terminates
 * the walk. Everything already parsed is kept, and `iesTruncated` is set so
 * the caller can distinguish "the AP sent no RSN IE" from "the RSN IE was
 * past a corrupt length field".
 *
 * WHY THE SECURITY DETAIL IS INLINE
 * ----------------------------------
 * The RSN and WPA IEs each carry a list of cipher suites and AKM suites.
 * Storing only "WPA2 present" would force the scanner to re-parse the IE
 * later when it needs to know whether the network is PSK or 802.1X. Storing
 * the first pairwise cipher and the first AKM covers every home and small-
 * office network (which advertise one of each), and the raw IE pointer is
 * available for anything exotic.
 *
 * Sources: IEEE 802.11-2007 clauses 7.2.3 (beacon body), 7.3.2 (IEs),
 * 7.3.2.25 (RSN IE). WPA uses a vendor-specific IE with Microsoft's OUI
 * (00:50:F2) and type 1, documented in WPA specification v3.1.
 */

#ifndef OS9LIVES_MGMT_H
#define OS9LIVES_MGMT_H

#include <stdint.h>

/* -------------------------------------------------- management subtypes -- */

#define kBcmMgmtSubtypeAssocReq    0
#define kBcmMgmtSubtypeAssocResp   1
#define kBcmMgmtSubtypeReassocReq  2
#define kBcmMgmtSubtypeReassocResp 3
#define kBcmMgmtSubtypeProbeReq    4
#define kBcmMgmtSubtypeProbeResp   5
#define kBcmMgmtSubtypeBeacon      8
#define kBcmMgmtSubtypeAtim        9
#define kBcmMgmtSubtypeDisassoc    10
#define kBcmMgmtSubtypeAuth        11
#define kBcmMgmtSubtypeDeauth      12

/* -------------------------------------------------- IE tags we care about -- */

#define kBcmIeTagSsid             0
#define kBcmIeTagRates            1
#define kBcmIeTagDsParams         3
#define kBcmIeTagTim              5
#define kBcmIeTagRsn              48
#define kBcmIeTagExtRates         50
#define kBcmIeTagVendor           221

/* ----------------------------------------------- capability information -- */

#define kBcmCapEss            0x0001
#define kBcmCapIbss           0x0002
#define kBcmCapPrivacy        0x0010
#define kBcmCapShortPreamble  0x0020
#define kBcmCapPbcc           0x0040
#define kBcmCapChannelAgility 0x0080
#define kBcmCapShortSlotTime  0x0400
#define kBcmCapDsssOfdm       0x2000

/* ---------------------------------------- cipher and AKM suite selectors -- */

/* The suite selector is 4 bytes: 3 OUI + 1 type. Stored as a uint32_t in
 * network byte order so that comparisons are one operation. */

#define kBcmOuiRsn       0x000FAC00UL   /* 00:0F:AC, type in low byte */
#define kBcmOuiWpa       0x0050F200UL   /* 00:50:F2, type in low byte */

#define kBcmCipherUseGroup  0
#define kBcmCipherWep40     1
#define kBcmCipherTkip      2
#define kBcmCipherCcmp      4
#define kBcmCipherWep104    5

#define kBcmAkm8021x        1
#define kBcmAkmPsk           2

/* Build a suite selector from OUI base and type. */
#define kBcmSuite(oui, type) ((oui) | (uint32_t)(type))

/* --------------------------------------------------------- parsed BSS -- */

#define kBcmSsidMaxLen     32
#define kBcmMaxRates       16

typedef struct BcmSecurityInfo {
	uint8_t  present;           /* IE was found */
	uint16_t version;
	uint32_t groupCipher;       /* suite selector, network order */
	uint16_t pairwiseCount;
	uint32_t pairwiseCipher;    /* first suite selector */
	uint16_t akmCount;
	uint32_t akmSuite;          /* first suite selector */
	uint16_t capabilities;
	/* Found ANYWHERE in the lists. An AP in WPA2/WPA3 or TKIP/CCMP mixed mode
	 * offers several, and the first is not necessarily the one we can use. */
	uint8_t  offersCcmp;
	uint8_t  offersTkip;
	uint8_t  offersPsk;
	uint8_t  offers8021x;
} BcmSecurityInfo;

typedef struct BcmBssInfo {
	/* From the MAC header. */
	uint8_t  bssid[6];
	uint8_t  srcAddr[6];

	/* Management subtype that produced this. */
	uint8_t  subtype;

	/* Fixed fields. */
	uint8_t  timestamp[8];      /* raw TSF, little-endian */
	uint16_t beaconInterval;    /* TU (1024 us) */
	uint16_t capabilityInfo;

	/* Decoded capability bits. */
	uint8_t  ess;
	uint8_t  ibss;
	uint8_t  privacy;
	uint8_t  shortPreamble;
	uint8_t  shortSlotTime;

	/* SSID. */
	uint8_t  ssid[kBcmSsidMaxLen];
	uint8_t  ssidLen;
	uint8_t  ssidHidden;        /* zero-length or all-zero SSID */

	/* Channel from DS Parameter Set IE. 0 if absent. */
	uint8_t  channel;

	/* Supported rates, in 500 kbps units, BSS-basic bit stripped. */
	uint8_t  rates[kBcmMaxRates];
	uint8_t  rateCount;

	/* TIM (Traffic Indication Map) from beacons. */
	uint8_t  dtimCount;         /* beacons until next DTIM */
	uint8_t  dtimPeriod;        /* DTIM interval in beacon periods */
	uint8_t  timPresent;        /* TIM IE was found in this beacon */

	/* Security. */
	BcmSecurityInfo rsn;        /* IE 48: RSN / WPA2 */
	BcmSecurityInfo wpa;        /* IE 221 with 00:50:F2:01: WPA1 */

	/* Signal quality. Updated from the RX header when the caller has it. */
	uint8_t  jssi;              /* raw JSSI from last received frame */

	/* Parse quality. */
	uint8_t  iesTruncated;      /* a malformed IE cut the walk short */
} BcmBssInfo;

/* ----------------------------------------------- can we join this one? -- */

typedef enum BcmSecClass {
	kBcmSecOpen = 0,
	kBcmSecWpa2Psk,       /* RSN, CCMP pairwise and group, PSK: what we do */
	kBcmSecWep,
	kBcmSecWpa1,          /* WPA1 only */
	kBcmSecTkip,          /* RSN, but broadcast (or everything) is TKIP/WEP */
	kBcmSecEnterprise,    /* RSN without a PSK option: 802.1X, or WPA3-only */
	kBcmSecPmfRequired    /* RSN that insists on 802.11w */
} BcmSecClass;

BcmSecClass BcmMgmtSecurityClass(const BcmBssInfo *bss);
const char *BcmSecClassName(BcmSecClass c);

/* The RSN IE we send, in the association request and again in EAPOL message 2:
 * CCMP group, CCMP pairwise, PSK. */
#define kBcmMgmtRsnIeLen 22
extern const uint8_t kBcmMgmtRsnIe[kBcmMgmtRsnIeLen];

#define kBcmRsnCapPmfRequired 0x0040

/* ------------------------------------------------------ frame parsing -- */

/* Is this frame a management frame? Check before calling the parser. The
 * frame control word is the first two bytes, little-endian. */
int BcmMgmtIsManagement(const uint8_t *fc);

/* Extract the management subtype from a frame-control word. */
uint8_t BcmMgmtSubtype(const uint8_t *fc);

/* Parse a beacon or probe response into a BcmBssInfo.
 *
 * `frame` starts at the 802.11 MAC header (frame control). `frameLen` is the
 * total length excluding the FCS (which BcmParseRxHeader already subtracted).
 *
 * Returns 1 on success, 0 if the frame is too short for the fixed fields or
 * is not a beacon/probe-response. Partial IE parsing (iesTruncated) is still
 * a success -- the fixed fields and everything before the bad IE are valid. */
int BcmMgmtParseBss(const uint8_t *frame, uint32_t frameLen,
                    BcmBssInfo *out);

/* ----------------------------------------- auth and assoc response parsing -- */

/* 802.11 authentication algorithm numbers. */
#define kBcmAuthAlgoOpen       0
#define kBcmAuthAlgoSharedKey  1

/* 802.11 status codes (the ones this driver will encounter). */
#define kBcmStatusSuccess               0
#define kBcmStatusUnspecifiedFailure     1
#define kBcmStatusCapabilitiesUnsupported 10
#define kBcmStatusReassocDenied         11
#define kBcmStatusAssocDenied           12
#define kBcmStatusAlgoUnsupported       13
#define kBcmStatusInvalidAuthSeq        14
#define kBcmStatusChallengeFailure      15
#define kBcmStatusApFull                17
#define kBcmStatusRateUnsupported       18

#define kBcmAuthAlgoShared   1
#define kBcmIeTagChallenge   16

typedef struct BcmAuthInfo {
	uint8_t  bssid[6];         /* addr3 */
	uint16_t algorithm;
	uint16_t transactionSeq;
	uint16_t statusCode;
	uint8_t  challenge[253];   /* shared key, message 2: text to send back encrypted */
	uint8_t  challengeLen;
} BcmAuthInfo;

/* Parse an authentication frame. Returns 1 on success. */
int BcmMgmtParseAuth(const uint8_t *frame, uint32_t frameLen,
                     BcmAuthInfo *out);

typedef struct BcmAssocRespInfo {
	uint8_t  bssid[6];         /* addr3 */
	uint16_t capabilityInfo;
	uint16_t statusCode;
	uint16_t aid;              /* bits 0-13 only; 14-15 stripped */
	uint8_t  rates[kBcmMaxRates];
	uint8_t  rateCount;
} BcmAssocRespInfo;

/* Parse an association response or reassociation response. Returns 1 on
 * success. */
int BcmMgmtParseAssocResp(const uint8_t *frame, uint32_t frameLen,
                          BcmAssocRespInfo *out);

/* --------------------------------------------------- frame builders -- */

/* Build a probe request. A NULL or zero-length SSID means broadcast probe
 * (wildcard SSID IE with length 0). `rates` and `rateCount` are in 500 kbps
 * units with the BSS-basic bit already stripped; the builder sets it on the
 * first four (the mandatory CCK rates) if present.
 *
 * Returns the frame length, or 0 if the buffer is too small. */
uint32_t BcmMgmtBuildProbeReq(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, uint16_t seq,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount);

/* Build the beacon (subtype kBcmMgmtSubtypeBeacon, to broadcast) or a probe
 * response (kBcmMgmtSubtypeProbeResp, to `da`) of an IBSS we run: open, the
 * given rates (the first four, the CCK ones, marked basic), DS parameters and
 * an IBSS parameter set with no ATIM window. The timestamp is left zero: the
 * microcode writes the TSF into beacons it sends from the template.
 * Returns the frame length, or 0 if the buffer is too small. */
#define kBcmIeTagIbssParams       6
uint32_t BcmMgmtBuildIbssBeacon(uint8_t *out, uint32_t outCap, uint8_t subtype,
                                const uint8_t *da, const uint8_t *self,
                                const uint8_t *bssid, uint16_t seq,
                                uint16_t intervalTu, int privacy,
                                const uint8_t *ssid, uint8_t ssidLen,
                                const uint8_t *rates, uint8_t rateCount,
                                uint8_t channel);

/* Build an authentication request (Open System, transaction sequence 1).
 * Returns the frame length, or 0 on failure. */
/* Access point: the beacon (with a TIM; DTIM every beacon, nothing buffered)
 * or a probe response to `da`. ESS, short preamble, Privacy if `privacy`. */
#define kBcmIeTagTim              5
#define kBcmIeTagErp              42
uint32_t BcmMgmtBuildApBeacon(uint8_t *out, uint32_t outCap, uint8_t subtype,
                              const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                              uint16_t intervalTu, int privacy,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount,
                              uint8_t channel);

/* Access point: an authentication reply, with the challenge text in
 * message 2 of shared key authentication (challenge NULL otherwise). */
uint32_t BcmMgmtBuildAuthReply(uint8_t *out, uint32_t outCap,
                               const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                               uint16_t algorithm, uint16_t transactionSeq,
                               uint16_t status, const uint8_t *challenge,
                               uint8_t challengeLen);

/* Access point: (re)association response. `subtype` AssocResp or ReassocResp. */
uint32_t BcmMgmtBuildAssocResp(uint8_t *out, uint32_t outCap, uint8_t subtype,
                               const uint8_t *da, const uint8_t *bssid, uint16_t seq,
                               uint16_t capability, uint16_t status, uint16_t aid,
                               const uint8_t *rates, uint8_t rateCount);

uint32_t BcmMgmtBuildAuth(uint8_t *out, uint32_t outCap,
                          const uint8_t *srcAddr, const uint8_t *bssid,
                          uint16_t seq, uint16_t algorithm,
                          uint16_t transactionSeq);

/* Shared key authentication, message 3: the challenge text back, to be
 * WEP-encrypted by the caller (24-byte header). */
uint32_t BcmMgmtBuildAuthChallenge(uint8_t *out, uint32_t outCap,
                                   const uint8_t *srcAddr, const uint8_t *bssid,
                                   uint16_t seq, const uint8_t *challenge,
                                   uint8_t challengeLen);

/* What to offer an access point. RSN where it can be had, WPA where only
 * that is offered; CCMP pairwise if offered, else TKIP; the AP's group
 * cipher, which may be CCMP, TKIP or WEP. `ie` is the RSN or WPA element
 * for the association request (and message 2), tag and length included. */
typedef enum BcmSecKind {
	kBcmSecKindOpen = 0,
	kBcmSecKindWep,
	kBcmSecKindPsk,          /* WPA2- or WPA-Personal */
	kBcmSecKind8021x,        /* WPA2- or WPA-Enterprise */
	kBcmSecKindUnsupported   /* WPA3 only, PMF required, unknown ciphers */
} BcmSecKind;

typedef struct BcmSecChoice {
	BcmSecKind kind;
	uint8_t    wpa1;          /* the vendor WPA element, not RSN */
	uint8_t    pairwise;      /* kBcmCipherCcmp or kBcmCipherTkip */
	uint8_t    group;         /* kBcmCipher*: Ccmp, Tkip, Wep40, Wep104 */
	uint8_t    ie[40];
	uint8_t    ieLen;
} BcmSecChoice;

BcmSecKind BcmMgmtChooseSecurity(const BcmBssInfo *bss, BcmSecChoice *out);

/* Build an association request. `rsnIe` is the complete RSN IE to include
 * (tag + length + body), or NULL for open/WEP. `rsnIeLen` is the total
 * length including tag and length bytes.
 * Returns the frame length, or 0 on failure. */
uint32_t BcmMgmtBuildAssocReq(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, const uint8_t *bssid,
                              uint16_t seq,
                              uint16_t capability, uint16_t listenInterval,
                              const uint8_t *ssid, uint8_t ssidLen,
                              const uint8_t *rates, uint8_t rateCount,
                              const uint8_t *rsnIe, uint8_t rsnIeLen);

/* Build a deauthentication frame. `reason` is one of the 802.11 reason codes
 * (e.g. 3 = "station is leaving"). Returns the frame length, or 0 on failure. */
uint32_t BcmMgmtBuildDeauth(uint8_t *out, uint32_t outCap,
                            const uint8_t *srcAddr, const uint8_t *bssid,
                            uint16_t seq, uint16_t reason);

/* Build a disassociation frame. Same reason codes as deauth. */
uint32_t BcmMgmtBuildDisassoc(uint8_t *out, uint32_t outCap,
                              const uint8_t *srcAddr, const uint8_t *bssid,
                              uint16_t seq, uint16_t reason);

/* ----------------------------------------------------- BSS scan list -- */

#define kBcmMaxBssEntries  32

typedef struct BcmBssList {
	BcmBssInfo entries[kBcmMaxBssEntries];
	uint8_t    count;
} BcmBssList;

/* Clear the list. */
void BcmBssListClear(BcmBssList *list);

/* Add or update an entry. If a matching BSSID already exists, it is replaced.
 * Otherwise appended. Returns 1 if stored, 0 if the list is full and this
 * BSSID is new. */
int BcmBssListUpdate(BcmBssList *list, const BcmBssInfo *bss);

/* Find an entry by BSSID. Returns NULL if not found. */
const BcmBssInfo *BcmBssListFind(const BcmBssList *list,
                                 const uint8_t *bssid);

/* How many entries are stored. */
uint8_t BcmBssListCount(const BcmBssList *list);

/* ------------------------------------------------ human-readable names -- */

const char *BcmMgmtSubtypeName(uint8_t subtype);
const char *BcmMgmtCipherName(uint32_t suite);
const char *BcmMgmtAkmName(uint32_t suite);
const char *BcmMgmtStatusName(uint16_t status);

/* Check whether the TIM bitmap in a beacon indicates buffered unicast
 * frames for the given AID (1-2007). Returns 1 if the AP has frames
 * queued for us. `timBitmap` is the raw partial virtual bitmap from the
 * TIM IE, `bitmapLen` its length, `bitmapOffset` the Bitmap Control
 * field's upper 7 bits (N1 byte offset). */
int BcmTimHasUnicast(const uint8_t *timBitmap, uint8_t bitmapLen,
                     uint8_t bitmapOffset, uint16_t aid);

#endif /* OS9LIVES_MGMT_H */
