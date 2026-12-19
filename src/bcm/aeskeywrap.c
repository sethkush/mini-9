/* os9lives -- AES Key Unwrap (RFC 3394); see aeskeywrap.h
 *
 * The algorithm is a sequence of AES decryptions that peel off the wrapping
 * layer and verify integrity via a fixed IV (0xA6A6A6A6A6A6A6A6).
 *
 * Operates on 64-bit (8-byte) blocks called "semiblocks" in the RFC.
 * For an input of (n+1) semiblocks, the output is n semiblocks.
 *
 * Reference: RFC 3394, Section 2.2.2 (Key Unwrap).
 */

#include <string.h>

#include "aeskeywrap.h"

static const uint8_t kDefaultIv[8] = {
	0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6, 0xA6
};

uint32_t AesKeyUnwrap(const AesCtx *kek,
                      const uint8_t *wrapped, uint32_t wrappedLen,
                      uint8_t *out) {
	uint8_t a[8];         /* integrity check value (IV register) */
	uint8_t b[16];        /* AES block buffer */
	uint32_t n;           /* number of 64-bit output blocks */
	int j, i;
	uint32_t t;

	if (kek == NULL || wrapped == NULL || out == NULL) return 0;
	if (wrappedLen < 16 || (wrappedLen & 7) != 0) return 0;

	n = (wrappedLen / 8) - 1;

	/* Initialize: A = C[0], R[1..n] = C[1..n]. */
	memcpy(a, wrapped, 8);
	memcpy(out, wrapped + 8, n * 8);

	/* Unwrap: for j = 5 to 0, for i = n to 1. */
	for (j = 5; j >= 0; j--) {
		for (i = (int)n; i >= 1; i--) {
			uint8_t *ri = out + ((uint32_t)(i - 1)) * 8;

			t = (uint32_t)(n * (uint32_t)j + (uint32_t)i);

			/* A ^= t (big-endian XOR into the last bytes of A). */
			a[7] ^= (uint8_t)(t & 0xFF);
			a[6] ^= (uint8_t)((t >> 8) & 0xFF);
			a[5] ^= (uint8_t)((t >> 16) & 0xFF);
			a[4] ^= (uint8_t)((t >> 24) & 0xFF);

			/* B = AES-1(K, (A ^ t) || R[i]) */
			memcpy(b, a, 8);
			memcpy(b + 8, ri, 8);
			AesDecrypt(kek, b);

			/* A = MSB(64, B), R[i] = LSB(64, B) */
			memcpy(a, b, 8);
			memcpy(ri, b + 8, 8);
		}
	}

	/* Verify the IV. */
	if (memcmp(a, kDefaultIv, 8) != 0) return 0;

	return n * 8;
}
