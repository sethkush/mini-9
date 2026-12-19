/* os9lives -- frame encryption and its keys; see wpa.h */

#include <stddef.h>
#include <string.h>

#include "wpa.h"
#include "ether.h"   /* BcmGetLe16, BcmPutLe16, kBcmFcProtected */

static void fill(BcmWpaCtx *ctx, BcmKeySlot *s, uint8_t cipher,
                 const uint8_t *key, uint8_t len) {
	memset(s, 0, sizeof(*s));
	s->cipher = cipher;
	memcpy(s->raw, key, len);
	s->rawLen = len;
	switch (cipher) {
	case kWpaCipherCcmp:
		AesSetKey(&s->aes, key);
		break;
	case kWpaCipherTkip:
		TkipSetKey(&s->tkip, key, ctx->authenticator);
		break;
	case kWpaCipherWep40:
	case kWpaCipherWep104:
		memcpy(s->wep.key, key, len);
		s->wep.len = len;
		break;
	default:
		break;
	}
}

static int keyLenOk(uint8_t cipher, uint8_t len) {
	switch (cipher) {
	case kWpaCipherCcmp:   return len >= 16;
	case kWpaCipherTkip:   return len >= 32;
	case kWpaCipherWep40:  return len == 5;
	case kWpaCipherWep104: return len == 13;
	default:               return 0;
	}
}

static uint8_t usedLen(uint8_t cipher, uint8_t len) {
	return cipher == kWpaCipherCcmp ? 16 : cipher == kWpaCipherTkip ? 32 : len;
}

static int same(const BcmKeySlot *s, uint8_t cipher, const uint8_t *key, uint8_t len) {
	return s->cipher == cipher && s->rawLen == len && memcmp(s->raw, key, len) == 0;
}

void BcmWpaInstallPairwise(BcmWpaCtx *ctx, uint8_t cipher, const uint8_t *key, uint8_t len) {
	if (ctx == NULL || key == NULL || !keyLenOk(cipher, len)) return;
	len = usedLen(cipher, len);
	/* KRACK defence: the same key again keeps its counters. Resetting the
	 * transmit counter would reuse nonces under one key. */
	if (same(&ctx->pair, cipher, key, len)) return;
	fill(ctx, &ctx->pair, cipher, key, len);
	ctx->txPn = ctx->rxPnLast = 0;
}

void BcmWpaInstallGroup(BcmWpaCtx *ctx, uint8_t cipher, const uint8_t *key, uint8_t len,
                        uint8_t keyIndex, uint64_t rsc) {
	BcmKeySlot *s;
	if (ctx == NULL || key == NULL || keyIndex > 3 || !keyLenOk(cipher, len)) return;
	len = usedLen(cipher, len);
	s = &ctx->group[keyIndex];
	ctx->gtkIndex = keyIndex;
	if (same(s, cipher, key, len)) return;
	fill(ctx, s, cipher, key, len);
	s->rxPn = rsc;
	if (cipher == kWpaCipherTkip && rsc) { s->tkip.rxTsc = rsc; s->tkip.rxAny = 0; }
	ctx->gtkRxPnLast = rsc;
}

void BcmWpaSetWep(BcmWpaCtx *ctx, const WepKey keys[4], uint8_t txIndex) {
	int i;
	if (ctx == NULL || keys == NULL) return;
	for (i = 0; i < 4; i++) {
		if (keys[i].len == 5 || keys[i].len == 13)
			fill(ctx, &ctx->group[i], keys[i].len == 5 ? kWpaCipherWep40 : kWpaCipherWep104,
			     keys[i].key, keys[i].len);
		else
			memset(&ctx->group[i], 0, sizeof(ctx->group[i]));
	}
	ctx->wepTx = (uint8_t)(txIndex & 3);
}

void BcmWpaInstallKey(BcmWpaCtx *ctx, const uint8_t tk[16]) {
	BcmWpaInstallPairwise(ctx, kWpaCipherCcmp, tk, 16);
}

void BcmWpaInstallGtk(BcmWpaCtx *ctx, const uint8_t *gtk, uint8_t gtkLen,
                      uint8_t keyIndex) {
	BcmWpaInstallGroup(ctx, kWpaCipherCcmp, gtk, gtkLen, keyIndex, 0);
}

void BcmWpaClearKey(BcmWpaCtx *ctx) {
	int auth;
	if (ctx == NULL) return;
	auth = ctx->authenticator;
	memset(ctx, 0, sizeof(*ctx));
	ctx->authenticator = auth;
}

static int isWep(uint8_t c) { return c == kWpaCipherWep40 || c == kWpaCipherWep104; }

int BcmWpaHasKey(const BcmWpaCtx *ctx) {
	if (ctx == NULL) return 0;
	return ctx->pair.cipher != kWpaCipherNone || isWep(ctx->group[ctx->wepTx].cipher);
}

int BcmWpaHasGtk(const BcmWpaCtx *ctx) {
	int i;
	if (ctx == NULL) return 0;
	for (i = 0; i < 4; i++) if (ctx->group[i].cipher != kWpaCipherNone) return 1;
	return 0;
}

static uint32_t encryptWith(BcmWpaCtx *ctx, BcmKeySlot *s, uint8_t keyId, uint8_t *frame,
                            uint32_t len, uint32_t cap, uint32_t hdrLen) {
	uint32_t enc;
	uint16_t fc;
	switch (s->cipher) {
	case kWpaCipherCcmp:
		if (hdrLen + kCcmpHeaderLen + (len - hdrLen) + kCcmpMicLen > cap) return 0;
		/* The Protected bit is in the AAD, so it is set first; the PN moves
		 * before use, so no two frames share one. */
		fc = BcmGetLe16(frame);
		BcmPutLe16(frame, (uint16_t)(fc | kBcmFcProtected));
		s->txPn++;
		enc = CcmpEncrypt(&s->aes, frame, hdrLen, frame + hdrLen, cap - hdrLen,
		                  len - hdrLen, s->txPn, keyId);
		if (s == &ctx->pair) ctx->txPn = s->txPn;
		return enc ? hdrLen + enc : 0;
	case kWpaCipherTkip:
		return TkipEncrypt(&s->tkip, keyId, frame, len, cap, hdrLen);
	case kWpaCipherWep40:
	case kWpaCipherWep104:
		/* A counter, skipping the weak-IV class (B+3, 255, x) that FMS uses. */
		do ctx->wepIv = (ctx->wepIv + 1) & 0xFFFFFF;
		while ((ctx->wepIv >> 8 & 0xFF) == 0xFF && (ctx->wepIv >> 16) >= 3 &&
		       (ctx->wepIv >> 16) < 3 + 13);
		return WepEncrypt(&s->wep, keyId, ctx->wepIv, frame, len, cap, hdrLen);
	default:
		return 0;
	}
}

uint32_t BcmWpaEncrypt(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                       uint32_t frameCap, uint32_t hdrLen) {
	if (ctx == NULL || frame == NULL || hdrLen < 24 || frameLen < hdrLen) return 0;
	if (ctx->pair.cipher != kWpaCipherNone)
		return encryptWith(ctx, &ctx->pair, 0, frame, frameLen, frameCap, hdrLen);
	if (isWep(ctx->group[ctx->wepTx].cipher))
		return encryptWith(ctx, &ctx->group[ctx->wepTx], ctx->wepTx, frame, frameLen,
		                   frameCap, hdrLen);
	return 0;
}

uint32_t BcmWpaEncryptGroup(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                            uint32_t frameCap, uint32_t hdrLen) {
	uint8_t idx;
	if (ctx == NULL || frame == NULL || hdrLen < 24 || frameLen < hdrLen) return 0;
	idx = isWep(ctx->group[ctx->wepTx].cipher) && ctx->pair.cipher == kWpaCipherNone
	      ? ctx->wepTx : ctx->gtkIndex;
	return encryptWith(ctx, &ctx->group[idx], idx, frame, frameLen, frameCap, hdrLen);
}

static uint32_t decryptWith(BcmWpaCtx *ctx, BcmKeySlot *s, uint8_t *frame,
                            uint32_t len, uint32_t hdrLen) {
	uint32_t plain, out = 0;
	uint64_t pn;
	uint16_t fc;
	switch (s->cipher) {
	case kWpaCipherCcmp:
		if (len < hdrLen + kCcmpHeaderLen + kCcmpMicLen) { ctx->lastFail = kWpaFailIntegrity; return 0; }
		plain = CcmpDecrypt(&s->aes, frame, hdrLen, frame + hdrLen, len - hdrLen, &pn);
		if (plain == 0) { ctx->lastFail = kWpaFailIntegrity; return 0; }
		/* Strictly greater: equal is a replay, less a replay or a reorder,
		 * and CCM treats both alike. */
		if (pn <= s->rxPn) { ctx->lastFail = kWpaFailReplay; return 0; }
		s->rxPn = pn;
		if (s == &ctx->pair) ctx->rxPnLast = pn; else ctx->gtkRxPnLast = pn;
		fc = BcmGetLe16(frame);
		BcmPutLe16(frame, (uint16_t)(fc & ~kBcmFcProtected));
		return hdrLen + plain;
	case kWpaCipherTkip:
		switch (TkipDecrypt(&s->tkip, frame, len, hdrLen, &out)) {
		case kTkipOk:     return out;
		case kTkipReplay: ctx->lastFail = kWpaFailReplay; return 0;
		case kTkipBadMic: ctx->lastFail = kWpaFailMichael; ctx->michaelFailures++; return 0;
		default:          ctx->lastFail = kWpaFailIntegrity; return 0;
		}
	case kWpaCipherWep40:
	case kWpaCipherWep104:
		out = WepDecrypt(&s->wep, frame, len, hdrLen);
		if (out == 0) ctx->lastFail = kWpaFailIntegrity;
		return out;
	default:
		ctx->lastFail = kWpaFailNoKey;
		return 0;
	}
}

uint32_t BcmWpaDecrypt(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                       uint32_t hdrLen) {
	if (ctx == NULL || frame == NULL || hdrLen < 24 || frameLen < hdrLen + 4) return 0;
	ctx->lastFail = kWpaFailNone;
	/* Unicast under a pairwise key; everything else by its key ID. */
	if (!(frame[4] & 0x01) && ctx->pair.cipher != kWpaCipherNone)
		return decryptWith(ctx, &ctx->pair, frame, frameLen, hdrLen);
	return decryptWith(ctx, &ctx->group[frame[hdrLen + 3] >> 6], frame, frameLen, hdrLen);
}

uint32_t BcmWpaDecryptGroup(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                            uint32_t hdrLen) {
	if (ctx == NULL || frame == NULL || hdrLen < 24 || frameLen < hdrLen + 4) return 0;
	ctx->lastFail = kWpaFailNone;
	return decryptWith(ctx, &ctx->group[frame[hdrLen + 3] >> 6], frame, frameLen, hdrLen);
}
