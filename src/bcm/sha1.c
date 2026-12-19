/* os9lives -- SHA-1, HMAC-SHA1, PRF, PBKDF2; see sha1.h
 *
 * SHA-1: RFC 3174. HMAC: RFC 2104. PRF: IEEE 802.11i-2004 Section 8.5.1.
 * PBKDF2: RFC 2898 / IEEE 802.11i Section H.4.
 */

#include <stddef.h>
#include <string.h>

#include "sha1.h"

/* ------------------------------------------------------------ SHA-1 -- */

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1Transform(uint32_t state[5], const uint8_t block[64]) {
	uint32_t w[80];
	uint32_t a, b, c, d, e, temp;
	int t;

	for (t = 0; t < 16; t++)
		w[t] = ((uint32_t)block[t * 4] << 24) |
		       ((uint32_t)block[t * 4 + 1] << 16) |
		       ((uint32_t)block[t * 4 + 2] << 8) |
		        (uint32_t)block[t * 4 + 3];

	for (t = 16; t < 80; t++)
		w[t] = ROL(w[t-3] ^ w[t-8] ^ w[t-14] ^ w[t-16], 1);

	a = state[0]; b = state[1]; c = state[2]; d = state[3]; e = state[4];

	for (t = 0; t < 20; t++) {
		temp = ROL(a, 5) + ((b & c) | ((~b) & d)) + e + w[t] + 0x5A827999UL;
		e = d; d = c; c = ROL(b, 30); b = a; a = temp;
	}
	for (t = 20; t < 40; t++) {
		temp = ROL(a, 5) + (b ^ c ^ d) + e + w[t] + 0x6ED9EBA1UL;
		e = d; d = c; c = ROL(b, 30); b = a; a = temp;
	}
	for (t = 40; t < 60; t++) {
		temp = ROL(a, 5) + ((b & c) | (b & d) | (c & d)) + e + w[t] + 0x8F1BBCDCUL;
		e = d; d = c; c = ROL(b, 30); b = a; a = temp;
	}
	for (t = 60; t < 80; t++) {
		temp = ROL(a, 5) + (b ^ c ^ d) + e + w[t] + 0xCA62C1D6UL;
		e = d; d = c; c = ROL(b, 30); b = a; a = temp;
	}

	state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

void Sha1Init(Sha1Ctx *ctx) {
	if (ctx == NULL) return;
	ctx->state[0] = 0x67452301UL;
	ctx->state[1] = 0xEFCDAB89UL;
	ctx->state[2] = 0x98BADCFEUL;
	ctx->state[3] = 0x10325476UL;
	ctx->state[4] = 0xC3D2E1F0UL;
	ctx->count = 0;
	memset(ctx->buffer, 0, kSha1BlockLen);
}

void Sha1Update(Sha1Ctx *ctx, const uint8_t *data, uint32_t len) {
	uint32_t i, idx, partLen;

	if (ctx == NULL || data == NULL || len == 0) return;

	idx = (uint32_t)(ctx->count & 0x3F);
	ctx->count += len;

	partLen = kSha1BlockLen - idx;

	if (len >= partLen) {
		memcpy(ctx->buffer + idx, data, partLen);
		sha1Transform(ctx->state, ctx->buffer);

		for (i = partLen; i + kSha1BlockLen - 1 < len; i += kSha1BlockLen)
			sha1Transform(ctx->state, data + i);

		idx = 0;
	} else {
		i = 0;
	}

	memcpy(ctx->buffer + idx, data + i, len - i);
}

void Sha1Final(Sha1Ctx *ctx, uint8_t digest[kSha1DigestLen]) {
	uint8_t pad[kSha1BlockLen];
	uint64_t bits;
	uint32_t idx, padLen;
	int i;

	if (ctx == NULL || digest == NULL) return;

	bits = ctx->count * 8;
	idx = (uint32_t)(ctx->count & 0x3F);
	padLen = (idx < 56) ? (56 - idx) : (120 - idx);

	memset(pad, 0, sizeof(pad));
	pad[0] = 0x80;
	Sha1Update(ctx, pad, padLen);

	/* Append bit count, big-endian. */
	{
		uint8_t lenBuf[8];
		lenBuf[0] = (uint8_t)(bits >> 56);
		lenBuf[1] = (uint8_t)(bits >> 48);
		lenBuf[2] = (uint8_t)(bits >> 40);
		lenBuf[3] = (uint8_t)(bits >> 32);
		lenBuf[4] = (uint8_t)(bits >> 24);
		lenBuf[5] = (uint8_t)(bits >> 16);
		lenBuf[6] = (uint8_t)(bits >> 8);
		lenBuf[7] = (uint8_t)(bits);
		Sha1Update(ctx, lenBuf, 8);
	}

	for (i = 0; i < 5; i++) {
		digest[i * 4]     = (uint8_t)(ctx->state[i] >> 24);
		digest[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
		digest[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
		digest[i * 4 + 3] = (uint8_t)(ctx->state[i]);
	}
}

void Sha1Hash(const uint8_t *data, uint32_t len,
              uint8_t digest[kSha1DigestLen]) {
	Sha1Ctx ctx;
	Sha1Init(&ctx);
	Sha1Update(&ctx, data, len);
	Sha1Final(&ctx, digest);
}

/* --------------------------------------------------------- HMAC-SHA1 -- */

void HmacSha1(const uint8_t *key, uint32_t keyLen,
              const uint8_t *data, uint32_t dataLen,
              uint8_t digest[kSha1DigestLen]) {
	Sha1Ctx ctx;
	uint8_t kpad[kSha1BlockLen];
	uint8_t tk[kSha1DigestLen];
	uint32_t i;

	if (key == NULL || data == NULL || digest == NULL) return;

	/* Keys longer than the block size are hashed first. */
	if (keyLen > kSha1BlockLen) {
		Sha1Hash(key, keyLen, tk);
		key = tk;
		keyLen = kSha1DigestLen;
	}

	/* Inner: SHA1(K XOR ipad || data) */
	memset(kpad, 0x36, kSha1BlockLen);
	for (i = 0; i < keyLen; i++) kpad[i] ^= key[i];

	Sha1Init(&ctx);
	Sha1Update(&ctx, kpad, kSha1BlockLen);
	Sha1Update(&ctx, data, dataLen);
	Sha1Final(&ctx, digest);

	/* Outer: SHA1(K XOR opad || inner) */
	memset(kpad, 0x5C, kSha1BlockLen);
	for (i = 0; i < keyLen; i++) kpad[i] ^= key[i];

	Sha1Init(&ctx);
	Sha1Update(&ctx, kpad, kSha1BlockLen);
	Sha1Update(&ctx, digest, kSha1DigestLen);
	Sha1Final(&ctx, digest);
}

/* -------------------------------------------------------- 802.11i PRF -- */

void Prf(const uint8_t *key, uint32_t keyLen,
         const char *label,
         const uint8_t *data, uint32_t dataLen,
         uint8_t *out, uint32_t outLen) {
	uint32_t labelLen, pos, i;
	uint8_t counter;
	uint8_t input[128];
	uint32_t inputLen;
	uint8_t hmacOut[kSha1DigestLen];

	if (key == NULL || label == NULL || data == NULL || out == NULL) return;

	/* The PRF input for each iteration is: label || 0x00 || data || counter */
	labelLen = 0;
	while (label[labelLen] != '\0') labelLen++;

	if (labelLen + 1 + dataLen + 1 > sizeof(input)) return;

	memcpy(input, label, labelLen);
	input[labelLen] = 0x00;
	memcpy(input + labelLen + 1, data, dataLen);
	inputLen = labelLen + 1 + dataLen + 1;

	pos = 0;
	counter = 0;
	while (pos < outLen) {
		uint32_t chunk;

		input[inputLen - 1] = counter;
		HmacSha1(key, keyLen, input, inputLen, hmacOut);

		chunk = outLen - pos;
		if (chunk > kSha1DigestLen) chunk = kSha1DigestLen;
		for (i = 0; i < chunk; i++) out[pos + i] = hmacOut[i];

		pos += chunk;
		counter++;
	}
}

/* ------------------------------------------------------- PBKDF2-SHA1 -- */

void Pbkdf2Sha1(const uint8_t *password, uint32_t passwordLen,
                const uint8_t *salt, uint32_t saltLen,
                uint32_t iterations,
                uint8_t *out, uint32_t outLen) {
	uint32_t blockNum, pos, i, j;
	uint8_t u[kSha1DigestLen], t[kSha1DigestLen];
	uint8_t saltBlock[128];

	if (password == NULL || salt == NULL || out == NULL) return;
	if (saltLen + 4 > sizeof(saltBlock)) return;

	memcpy(saltBlock, salt, saltLen);
	pos = 0;
	blockNum = 1;

	while (pos < outLen) {
		uint32_t chunk;

		/* U_1 = HMAC-SHA1(password, salt || INT(blockNum)) */
		saltBlock[saltLen]     = (uint8_t)(blockNum >> 24);
		saltBlock[saltLen + 1] = (uint8_t)(blockNum >> 16);
		saltBlock[saltLen + 2] = (uint8_t)(blockNum >> 8);
		saltBlock[saltLen + 3] = (uint8_t)(blockNum);

		HmacSha1(password, passwordLen, saltBlock, saltLen + 4, u);
		memcpy(t, u, kSha1DigestLen);

		/* U_2 .. U_c */
		for (i = 1; i < iterations; i++) {
			HmacSha1(password, passwordLen, u, kSha1DigestLen, u);
			for (j = 0; j < kSha1DigestLen; j++) t[j] ^= u[j];
		}

		chunk = outLen - pos;
		if (chunk > kSha1DigestLen) chunk = kSha1DigestLen;
		memcpy(out + pos, t, chunk);

		pos += chunk;
		blockNum++;
	}
}
