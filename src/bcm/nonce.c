/* os9lives -- SHA-1 based pseudorandom nonce generator; see nonce.h */

#include <stddef.h>
#include <string.h>

#include "nonce.h"
#include "sha1.h"

void NonceInit(NonceCtx *ctx, const uint8_t *seed, uint32_t seedLen) {
	if (ctx == NULL) return;

	memset(ctx, 0, sizeof(*ctx));

	if (seed != NULL && seedLen > 0) {
		Sha1Hash(seed, seedLen, ctx->state);
		ctx->seeded = 1;
	}
}

void NonceGenerate(NonceCtx *ctx, uint8_t *out, uint32_t len) {
	if (ctx == NULL || out == NULL || len == 0) return;

	while (len > 0) {
		uint8_t block[kNonceStateLen + 4];
		uint8_t digest[kSha1DigestLen];
		uint32_t take = len < kSha1DigestLen ? len : kSha1DigestLen;

		/* Hash state || counter to produce output. */
		memcpy(block, ctx->state, kNonceStateLen);
		block[kNonceStateLen + 0] = (uint8_t)(ctx->counter >> 24);
		block[kNonceStateLen + 1] = (uint8_t)(ctx->counter >> 16);
		block[kNonceStateLen + 2] = (uint8_t)(ctx->counter >> 8);
		block[kNonceStateLen + 3] = (uint8_t)(ctx->counter);

		Sha1Hash(block, sizeof(block), digest);
		memcpy(out, digest, take);
		out += take;
		len -= take;

		/* Advance state: state = SHA1(state || counter + 1). */
		ctx->counter++;
		block[kNonceStateLen + 0] = (uint8_t)(ctx->counter >> 24);
		block[kNonceStateLen + 1] = (uint8_t)(ctx->counter >> 16);
		block[kNonceStateLen + 2] = (uint8_t)(ctx->counter >> 8);
		block[kNonceStateLen + 3] = (uint8_t)(ctx->counter);
		Sha1Hash(block, sizeof(block), ctx->state);
	}
}

void NonceStir(NonceCtx *ctx, const uint8_t *entropy, uint32_t len) {
	Sha1Ctx sha;

	if (ctx == NULL || entropy == NULL || len == 0) return;

	Sha1Init(&sha);
	Sha1Update(&sha, ctx->state, kNonceStateLen);
	Sha1Update(&sha, entropy, len);
	Sha1Final(&sha, ctx->state);
	ctx->seeded = 1;
}
