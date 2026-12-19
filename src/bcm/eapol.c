/* os9lives -- EAPOL 4-way handshake; see eapol.h
 *
 * The EAPOL-Key frame layout (after the 4-byte EAPOL header):
 *   [0]     descriptor type (2 for RSN)
 *   [1-2]   key info (BE)
 *   [3-4]   key length (BE)
 *   [5-12]  replay counter (BE, 8 bytes)
 *   [13-44] key nonce (32 bytes)
 *   [45-60] key IV (16 bytes, zero for RSN)
 *   [61-68] key RSC (8 bytes)
 *   [69-76] reserved (8 bytes)
 *   [77-92] key MIC (16 bytes)
 *   [93-94] key data length (BE)
 *   [95..]  key data
 *
 * Sources: IEEE 802.11i-2004 Section 8.5.2, IEEE 802.1X-2004 Section 7.6.
 */

#include <stddef.h>
#include <string.h>

#include "eapol.h"
#include "aeskeywrap.h"
#include "sha1.h"
#include "wcrypt.h"

/* Offsets within the EAPOL-Key body (after the 4-byte EAPOL header). */
#define kKeyDescType      0
#define kKeyInfo          1
#define kKeyLen           3
#define kKeyReplayCounter 5
#define kKeyNonce         13
#define kKeyIv            45
#define kKeyRsc           61
#define kKeyReserved      69
#define kKeyMic           77
#define kKeyDataLen       93
#define kKeyData          95

/* --------------------------------------------------- helpers -- */

static uint16_t getBe16(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void putBe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xFF);
}

/* Compare two 8-byte big-endian replay counters.
 * Returns 1 if `incoming` > `stored`, 0 otherwise.
 * IEEE 802.11i §8.5.3.3: the station must verify that each EAPOL-Key
 * message's replay counter is strictly greater than the previous one. */
static int replayCounterGreater(const uint8_t incoming[8],
                                const uint8_t stored[8]) {
	int i;
	for (i = 0; i < 8; i++) {
		if (incoming[i] > stored[i]) return 1;
		if (incoming[i] < stored[i]) return 0;
	}
	return 0;
}

/* -------------------------------------------- PTK derivation -- */

/* Derive the PTK from PMK + addresses + nonces.
 * IEEE 802.11i Section 8.5.1.1. */
static void derivePtk(const uint8_t pmk[kPmkLen],
                      const uint8_t aa[6], const uint8_t sa[6],
                      const uint8_t anonce[kEapolNonceLen],
                      const uint8_t snonce[kEapolNonceLen],
                      uint8_t ptk[kPtkLen], uint32_t ptkLen) {
	uint8_t data[76];  /* min(AA,SA) 6 + max(AA,SA) 6 + min(nonce) 32 + max(nonce) 32 */

	/* Concatenate addresses in sorted order. */
	if (memcmp(aa, sa, 6) < 0) {
		memcpy(data, aa, 6);
		memcpy(data + 6, sa, 6);
	} else {
		memcpy(data, sa, 6);
		memcpy(data + 6, aa, 6);
	}

	/* Concatenate nonces in sorted order. */
	if (memcmp(anonce, snonce, kEapolNonceLen) < 0) {
		memcpy(data + 12, anonce, kEapolNonceLen);
		memcpy(data + 12 + kEapolNonceLen, snonce, kEapolNonceLen);
	} else {
		memcpy(data + 12, snonce, kEapolNonceLen);
		memcpy(data + 12 + kEapolNonceLen, anonce, kEapolNonceLen);
	}

	memset(ptk, 0, kPtkLen);
	Prf(pmk, kPmkLen, "Pairwise key expansion", data, 76, ptk, ptkLen);
}

/* ---------------------------------------- EAPOL-Key MIC (HMAC-MD5 or HMAC-SHA1) -- */

/* Descriptor version 2: HMAC-SHA1 truncated to 16 bytes; version 1:
 * HMAC-MD5. Computed with the MIC field zeroed. */
static void computeKeyMic(int version, const uint8_t kck[kKckLen],
                          const uint8_t *eapolFrame, uint32_t eapolLen,
                          uint8_t mic[kEapolMicLen]) {
	uint8_t hmac[kSha1DigestLen];
	if (version == kEapolDescVersionRc4Md5) {
		HmacMd5(kck, kKckLen, eapolFrame, eapolLen, mic);
		return;
	}
	HmacSha1(kck, kKckLen, eapolFrame, eapolLen, hmac);
	memcpy(mic, hmac, kEapolMicLen);
}

/* Verify the MIC in an EAPOL-Key frame.
 * Makes a copy, zeros the MIC field, computes, compares. */
static int verifyKeyMic(int version, const uint8_t kck[kKckLen],
                        const uint8_t *eapolFrame, uint32_t eapolLen) {
	uint8_t copy[512];
	uint8_t computed[kEapolMicLen];
	const uint8_t *origMic;
	uint8_t diff;
	int i;

	if (eapolLen > sizeof(copy)) return 0;
	if (eapolLen < kEapolHdrLen + kKeyMic + kEapolMicLen) return 0;

	memcpy(copy, eapolFrame, eapolLen);
	origMic = eapolFrame + kEapolHdrLen + kKeyMic;

	/* Zero the MIC field in the copy. */
	memset(copy + kEapolHdrLen + kKeyMic, 0, kEapolMicLen);

	computeKeyMic(version, kck, copy, eapolLen, computed);

	diff = 0;
	for (i = 0; i < kEapolMicLen; i++)
		diff |= origMic[i] ^ computed[i];
	return diff == 0;
}

/* ---------------------------------------- building EAPOL-Key messages -- */

/* Build a minimal EAPOL-Key frame (msg2 or msg4). Returns total frame length. */
static uint32_t buildEapolKey(const EapolCtx *ctx, uint8_t *out, uint32_t outCap,
                              uint16_t keyInfo,
                              const uint8_t replayCounter[8],
                              const uint8_t nonce[kEapolNonceLen],
                              const uint8_t kck[kKckLen],
                              uint16_t keyDataLen,
                              const uint8_t *keyData) {
	uint32_t bodyLen, totalLen;
	uint8_t *body;

	bodyLen = kEapolKeyHdrLen + keyDataLen;
	totalLen = kEapolHdrLen + bodyLen;
	if (totalLen > outCap) return 0;

	memset(out, 0, totalLen);

	/* EAPOL header. */
	out[0] = 0x02;              /* version 2 */
	out[1] = kEapolTypeKey;     /* type: key */
	putBe16(out + 2, (uint16_t)bodyLen);

	body = out + kEapolHdrLen;
	body[kKeyDescType] = ctx->descType;
	keyInfo = (uint16_t)((keyInfo & ~kEapolKeyInfoDescVersion) | ctx->descVersion);
	putBe16(body + kKeyInfo, keyInfo);
	/* Key length stays zero: only the AP's messages carry one under RSN. */
	memcpy(body + kKeyReplayCounter, replayCounter, 8);

	if (nonce != NULL)
		memcpy(body + kKeyNonce, nonce, kEapolNonceLen);

	putBe16(body + kKeyDataLen, keyDataLen);
	if (keyData != NULL && keyDataLen > 0)
		memcpy(body + kKeyData, keyData, keyDataLen);

	/* Compute and fill the MIC. */
	if (kck != NULL) {
		uint8_t mic[kEapolMicLen];
		computeKeyMic(ctx->descVersion, kck, out, totalLen, mic);
		memcpy(body + kKeyMic, mic, kEapolMicLen);
	}

	return totalLen;
}

/* -------------------------------------------- GTK extraction -- */

/* Parse KDEs (Key Data Encapsulations) from the decrypted key data.
 * Look for the GTK KDE: type 0xDD, OUI 00:0F:AC, data type 1.
 *
 * KDE format (IEEE 802.11i-2004 Section 8.5.2):
 *   [0]     type (0xDD for vendor-specific)
 *   [1]     length (of remaining bytes)
 *   [2-4]   OUI (00:0F:AC for IEEE 802.11)
 *   [5]     data type (1 = GTK)
 *   [6]     key info (bits 0-1 = key ID)
 *   [7]     reserved
 *   [8..]   GTK
 */
static int extractGtk(EapolCtx *ctx, const uint8_t *keyData, uint32_t keyDataLen) {
	uint32_t pos = 0;

	while (pos + 2 <= keyDataLen) {
		uint8_t type = keyData[pos];
		uint8_t len  = keyData[pos + 1];
		uint32_t kdeEnd = pos + 2 + (uint32_t)len;

		if (kdeEnd > keyDataLen) break;

		if (type == 0xDD && len >= 6) {
			/* Check OUI 00:0F:AC and data type 1 (GTK). */
			if (keyData[pos + 2] == 0x00 &&
			    keyData[pos + 3] == 0x0F &&
			    keyData[pos + 4] == 0xAC &&
			    keyData[pos + 5] == 0x01) {
				uint8_t gtkLen = len - 6;  /* subtract OUI(3) + type(1) + info(1) + rsvd(1) */
				if (gtkLen > kGtkMaxLen) gtkLen = kGtkMaxLen;
				if (gtkLen < 16) break;  /* GTK must be at least 128 bits */

				ctx->gtkIndex = keyData[pos + 6] & 0x03;
				ctx->gtkLen = gtkLen;
				memcpy(ctx->gtk, keyData + pos + 8, gtkLen);
				ctx->haveGtk = 1;
				return 1;
			}
		}

		pos = kdeEnd;
	}
	return 0;
}

/* Key data in the clear: AES key unwrap with the KEK (version 2), or RC4
 * keyed by the frame's key IV and the KEK, the first 256 bytes of keystream
 * thrown away (version 1). Returns the length, 0 if it does not unwrap. */
static uint32_t unwrapKeyData(const EapolCtx *ctx, const uint8_t *body,
                              const uint8_t *keyData, uint32_t keyDataLen,
                              uint8_t out[256]) {
	if (ctx->descVersion == kEapolDescVersionRc4Md5) {
		uint8_t k[32];
		Rc4Ctx rc4;
		if (keyDataLen == 0 || keyDataLen > 256) return 0;
		memcpy(k, body + kKeyIv, 16);
		memcpy(k + 16, EapolKek(ctx), 16);
		memcpy(out, keyData, keyDataLen);
		Rc4Init(&rc4, k, 32);
		Rc4Skip(&rc4, 256);
		Rc4Crypt(&rc4, out, keyDataLen);
		return keyDataLen;
	} else {
		AesCtx kekCtx;
		if (keyDataLen < 16 || keyDataLen > 256 + 8 || (keyDataLen & 7) != 0) return 0;
		AesSetKey(&kekCtx, EapolKek(ctx));
		return AesKeyUnwrap(&kekCtx, keyData, keyDataLen, out);
	}
}

/* RSN: message 3's and the group message's key data, KDEs, the GTK among them. */
static int decryptKeyData(EapolCtx *ctx, const uint8_t *body,
                          const uint8_t *keyData, uint32_t keyDataLen) {
	uint8_t plain[256 + 8];
	uint32_t n = unwrapKeyData(ctx, body, keyData, keyDataLen, plain);
	return n ? extractGtk(ctx, plain, n) : 0;
}

/* ============================================= public interface == */

void EapolInit(EapolCtx *ctx, const uint8_t selfAddr[6],
               const uint8_t apAddr[6], const uint8_t pmk[kPmkLen],
               const uint8_t snonce[kEapolNonceLen]) {
	if (ctx == NULL) return;

	memset(ctx, 0, sizeof(*ctx));
	if (selfAddr != NULL) memcpy(ctx->selfAddr, selfAddr, 6);
	if (apAddr != NULL) memcpy(ctx->apAddr, apAddr, 6);
	if (pmk != NULL) { memcpy(ctx->pmk, pmk, kPmkLen); ctx->havePmk = 1; }
	if (snonce != NULL) memcpy(ctx->snonce, snonce, kEapolNonceLen);
	EapolConfigure(ctx, 0, 0);
}

void EapolConfigure(EapolCtx *ctx, int wpa1, int pairwiseTkip) {
	if (ctx == NULL) return;
	ctx->descType = wpa1 ? kEapolKeyTypeWpa : kEapolKeyTypeRsn;
	ctx->descVersion = pairwiseTkip ? kEapolDescVersionRc4Md5 : kEapolDescVersionAesCcmp;
	ctx->ptkLen = pairwiseTkip ? 64 : 48;
}

void EapolStart(EapolCtx *ctx) {
	if (ctx == NULL) return;
	ctx->state = kEapolWaitMsg1;
}

void EapolSetRsnIe(EapolCtx *ctx, const uint8_t *ie, uint8_t len) {
	if (ctx == NULL || ie == NULL || len > sizeof(ctx->rsnIe)) return;
	memcpy(ctx->rsnIe, ie, len);
	ctx->rsnIeLen = len;
}

void EapolSetNextSnonce(EapolCtx *ctx, const uint8_t snonce[kEapolNonceLen]) {
	if (ctx == NULL || snonce == NULL) return;
	memcpy(ctx->nextSnonce, snonce, kEapolNonceLen);
	ctx->haveNextSnonce = 1;
}

/* Pull the GTK out of a frame whose MIC has already verified. RSN carries
 * it in a KDE and says so with EncKeyData; WPA's group message carries the
 * bare key, always wrapped, its ID in the key info and its length in the
 * key length field. */
static void takeGtk(EapolCtx *ctx, const uint8_t *body, uint32_t bodyLen,
                    uint16_t keyInfo) {
	uint16_t kdLen = getBe16(body + kKeyDataLen);

	if (kdLen == 0 || (uint32_t)kKeyData + kdLen > bodyLen) return;
	memcpy(ctx->gtkRsc, body + kKeyRsc, 8);
	if (ctx->descType == kEapolKeyTypeWpa) {
		uint8_t plain[256 + 8];
		uint32_t n = unwrapKeyData(ctx, body, body + kKeyData, kdLen, plain);
		uint16_t keyLen = getBe16(body + kKeyLen);
		if (n == 0 || keyLen < 5 || keyLen > kGtkMaxLen || keyLen > n) return;
		memcpy(ctx->gtk, plain, keyLen);
		ctx->gtkLen = (uint8_t)keyLen;
		ctx->gtkIndex = (uint8_t)((keyInfo & kEapolKeyInfoKeyIndex) >> 4);
		ctx->haveGtk = 1;
		return;
	}
	if (!(keyInfo & kEapolKeyInfoEncKeyData)) return;
	(void)decryptKeyData(ctx, body, body + kKeyData, kdLen);
}

/* Message 1: ANonce, no MIC, so anyone can send it. Answer it and commit to
 * nothing that a forgery could spoil. Answered every time, because an AP that
 * missed our message 2 repeats message 1 and waits. */
static EapolResult onMsg1(EapolCtx *ctx, const uint8_t *body) {
	EapolResult r;
	uint8_t ptk[kPtkLen];
	const uint8_t *snonce = ctx->snonce;

	memset(&r, 0, sizeof(r));

	if (ctx->haveReplay &&
	    !replayCounterGreater(body + kKeyReplayCounter, ctx->replayCounter))
		return r;

	if (ctx->state == kEapolDone && ctx->haveNextSnonce)
		snonce = ctx->nextSnonce;

	derivePtk(ctx->pmk, ctx->apAddr, ctx->selfAddr,
	          body + kKeyNonce, snonce, ptk, ctx->ptkLen);

	if (ctx->state != kEapolDone) {
		memcpy(ctx->anonce, body + kKeyNonce, kEapolNonceLen);
		memcpy(ctx->ptk, ptk, kPtkLen);
		ctx->havePtk = 1;
		ctx->state = kEapolWaitMsg3;
	}

	ctx->frameLen = buildEapolKey(ctx, ctx->frameBuf, sizeof(ctx->frameBuf),
	                              kEapolKeyInfoPairwise | kEapolKeyInfoMic,
	                              body + kKeyReplayCounter, snonce, ptk,
	                              ctx->rsnIeLen, ctx->rsnIe);
	r.action = kEapolActSendMsg2;
	return r;
}

/* Message 3. The PTK is derived again from the ANonce in THIS frame rather than
 * trusted from message 1, so a forged message 1 in between changes nothing. */
static EapolResult onMsg3(EapolCtx *ctx, const uint8_t *frame, uint32_t frameLen,
                          const uint8_t *body, uint32_t bodyLen,
                          uint16_t keyInfo) {
	EapolResult r;
	uint8_t ptk[kPtkLen];
	int again, i, usedNext = 0, good = 0;

	memset(&r, 0, sizeof(r));
	if (ctx->haveReplay &&
	    !replayCounterGreater(body + kKeyReplayCounter, ctx->replayCounter))
		return r;

	for (i = 0; i < 2 && !good; i++) {
		if (i == 1 && !(ctx->state == kEapolDone && ctx->haveNextSnonce)) break;
		derivePtk(ctx->pmk, ctx->apAddr, ctx->selfAddr, body + kKeyNonce,
		          i == 0 ? ctx->snonce : ctx->nextSnonce, ptk, ctx->ptkLen);
		good = verifyKeyMic(ctx->descVersion, ptk, frame, frameLen);
		usedNext = i;
	}
	if (!good) return r;

	again = (ctx->state == kEapolDone && memcmp(ptk, ctx->ptk, kPtkLen) == 0);

	memcpy(ctx->replayCounter, body + kKeyReplayCounter, 8);
	ctx->haveReplay = 1;

	/* Secure as message 3 had it: set under RSN, clear under WPA, whose
	 * group key comes afterwards in a handshake of its own. */
	ctx->frameLen = buildEapolKey(ctx, ctx->frameBuf, sizeof(ctx->frameBuf),
	                              kEapolKeyInfoPairwise | kEapolKeyInfoMic |
	                              (keyInfo & kEapolKeyInfoSecure),
	                              ctx->replayCounter, NULL, ptk, 0, NULL);

	if (again) {
		/* Our message 4 was lost. Repeat it, and install NOTHING: reinstalling
		 * a key that is in use resets its counters, which is KRACK. */
		r.action = kEapolActSendMsg4;
		return r;
	}

	memcpy(ctx->ptk, ptk, kPtkLen);
	memcpy(ctx->anonce, body + kKeyNonce, kEapolNonceLen);
	ctx->havePtk = 1;
	if (usedNext) {
		memcpy(ctx->snonce, ctx->nextSnonce, kEapolNonceLen);
		ctx->haveNextSnonce = 0;
	}
	ctx->haveGtk = 0;
	if (ctx->descType == kEapolKeyTypeRsn) takeGtk(ctx, body, bodyLen, keyInfo);
	ctx->state = kEapolDone;
	r.action = kEapolActKeysReady;
	return r;
}

/* Group key handshake: the AP replaces the broadcast key, typically hourly. */
static EapolResult onGroupMsg1(EapolCtx *ctx, const uint8_t *frame,
                               uint32_t frameLen, const uint8_t *body,
                               uint32_t bodyLen, uint16_t keyInfo) {
	EapolResult r;

	memset(&r, 0, sizeof(r));
	if (ctx->state != kEapolDone) return r;
	if (ctx->haveReplay &&
	    !replayCounterGreater(body + kKeyReplayCounter, ctx->replayCounter))
		return r;
	if (!verifyKeyMic(ctx->descVersion, EapolKck(ctx), frame, frameLen)) return r;

	memcpy(ctx->replayCounter, body + kKeyReplayCounter, 8);
	ctx->haveReplay = 1;

	ctx->haveGtk = 0;
	takeGtk(ctx, body, bodyLen, keyInfo);
	if (!ctx->haveGtk) return r;

	ctx->frameLen = buildEapolKey(ctx, ctx->frameBuf, sizeof(ctx->frameBuf),
	                              kEapolKeyInfoMic | kEapolKeyInfoSecure |
	                              (ctx->descType == kEapolKeyTypeWpa
	                               ? (keyInfo & kEapolKeyInfoKeyIndex) : 0),
	                              ctx->replayCounter, NULL, EapolKck(ctx),
	                              0, NULL);
	r.action = kEapolActGtkRekey;
	return r;
}

EapolResult EapolOnFrame(EapolCtx *ctx, const uint8_t *frame, uint32_t frameLen) {
	EapolResult r;
	const uint8_t *body;
	uint32_t bodyLen;
	uint16_t keyInfo;

	memset(&r, 0, sizeof(r));
	if (ctx == NULL || frame == NULL) { r.action = kEapolActFailed; return r; }
	if (frameLen < kEapolHdrLen + kEapolKeyHdrLen) {
		r.action = kEapolActFailed;
		r.reason = kEapolReasonBadMsg;
		return r;
	}
	if (frame[1] != kEapolTypeKey) return r;

	/* The MIC covers what the EAPOL header says is there, not whatever padding
	 * the frame picked up on the way. */
	bodyLen = getBe16(frame + 2);
	if (bodyLen < kEapolKeyHdrLen || kEapolHdrLen + bodyLen > frameLen) return r;
	frameLen = kEapolHdrLen + bodyLen;

	body = frame + kEapolHdrLen;
	if (body[kKeyDescType] != ctx->descType) return r;

	keyInfo = getBe16(body + kKeyInfo);
	if ((keyInfo & kEapolKeyInfoDescVersion) != ctx->descVersion)
		return r;
	if (!(keyInfo & kEapolKeyInfoAck)) return r;      /* not from an AP */
	if (ctx->state == kEapolIdle || ctx->state == kEapolFailed) return r;

	if (!(keyInfo & kEapolKeyInfoPairwise)) {
		if ((keyInfo & kEapolKeyInfoMic) && (keyInfo & kEapolKeyInfoSecure))
			return onGroupMsg1(ctx, frame, frameLen, body, bodyLen, keyInfo);
		return r;
	}
	if (!(keyInfo & kEapolKeyInfoMic)) return onMsg1(ctx, body);
	if (ctx->state == kEapolWaitMsg1) return r;       /* no SNonce sent yet */
	return onMsg3(ctx, frame, frameLen, body, bodyLen, keyInfo);
}

EapolResult EapolMicFailure(EapolCtx *ctx, int pairwise) {
	EapolResult r;
	int i;
	memset(&r, 0, sizeof(r));
	if (ctx == NULL || ctx->state != kEapolDone) return r;
	/* Our own counter: a request is from us, not an answer to the AP. */
	for (i = 7; i >= 0 && ++ctx->requestCounter[i] == 0; i--) {}
	ctx->frameLen = buildEapolKey(ctx, ctx->frameBuf, sizeof(ctx->frameBuf),
	                              kEapolKeyInfoMic | kEapolKeyInfoError |
	                              kEapolKeyInfoRequest |
	                              (pairwise ? kEapolKeyInfoPairwise : 0),
	                              ctx->requestCounter, NULL, EapolKck(ctx), 0, NULL);
	r.action = kEapolActSendReport;
	return r;
}

EapolState EapolGetState(const EapolCtx *ctx) {
	if (ctx == NULL) return kEapolIdle;
	return ctx->state;
}

const char *EapolStateName(EapolState state) {
	switch (state) {
	case kEapolIdle:      return "idle";
	case kEapolWaitMsg1:  return "wait-msg1";
	case kEapolWaitMsg3:  return "wait-msg3";
	case kEapolDone:      return "done";
	case kEapolFailed:    return "failed";
	default:              return "unknown";
	}
}
