/* Host tests for AES Key Unwrap (RFC 3394).
 *
 * Test vectors from RFC 3394, Section 4.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/aeskeywrap.c"
#include "../src/bcm/aes.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqBytes(const char *what, const void *got, const void *want,
                    size_t n) {
	if (memcmp(got, want, n) == 0) { printf("ok   %s\n", what); return; }
	printf("FAIL %s:\n  got ", what);
	{ size_t i; for (i = 0; i < n; i++) printf("%02x", ((const uint8_t *)got)[i]); }
	printf("\n  want ");
	{ size_t i; for (i = 0; i < n; i++) printf("%02x", ((const uint8_t *)want)[i]); }
	printf("\n");
	failures++;
}

/* RFC 3394 Section 4.1: 128-bit KEK, 128-bit key data. */
static void testRfc3394Vector1(void) {
	static const uint8_t kek[16] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F
	};
	static const uint8_t plaintext[16] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF
	};
	static const uint8_t wrapped[24] = {
		0x1F, 0xA6, 0x8B, 0x0A, 0x81, 0x12, 0xB4, 0x47,
		0xAE, 0xF3, 0x4B, 0xD8, 0xFB, 0x5A, 0x7B, 0x82,
		0x9D, 0x3E, 0x86, 0x23, 0x71, 0xD2, 0xCF, 0xE5
	};

	AesCtx ctx;
	uint8_t out[16];
	uint32_t len;

	printf("\n-- RFC 3394 vector 1: 128-bit KEK, 128-bit data --\n");

	AesSetKey(&ctx, kek);
	len = AesKeyUnwrap(&ctx, wrapped, sizeof(wrapped), out);
	ok("unwrap returns 16", len == 16);
	eqBytes("unwrapped matches plaintext", out, plaintext, 16);
}

/* Round-trip test: wrap then unwrap 24-byte data (3 semiblocks).
 * RFC 3394 only has multi-semiblock vectors for 192/256-bit KEKs,
 * so we verify the round trip instead. */
static void testRoundTrip24(void) {
	static const uint8_t kek[16] = {
		0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
		0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x01
	};
	static const uint8_t plain[24] = {
		0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x11, 0x22,
		0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0x00,
		0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6, 0x07, 0x18
	};
	/* Wrap using the same algorithm (RFC 3394 Section 2.2.1). */
	static const uint8_t iv[8] = {0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6};
	uint8_t wrapped[32], a[8], b[16];
	uint32_t n = 3, t;
	int j, i;
	AesCtx ctx;
	uint8_t out[24];
	uint32_t len;

	printf("\n-- round-trip: 128-bit KEK, 24-byte data --\n");

	AesSetKey(&ctx, kek);

	/* Wrap (RFC 3394 Section 2.2.1). */
	memcpy(a, iv, 8);
	memcpy(wrapped + 8, plain, 24);
	for (j = 0; j <= 5; j++) {
		for (i = 1; i <= (int)n; i++) {
			uint8_t *ri = wrapped + 8 + ((uint32_t)(i - 1)) * 8;
			memcpy(b, a, 8);
			memcpy(b + 8, ri, 8);
			AesEncrypt(&ctx, b);
			t = n * (uint32_t)j + (uint32_t)i;
			memcpy(a, b, 8);
			a[7] ^= (uint8_t)(t & 0xFF);
			a[6] ^= (uint8_t)((t >> 8) & 0xFF);
			a[5] ^= (uint8_t)((t >> 16) & 0xFF);
			a[4] ^= (uint8_t)((t >> 24) & 0xFF);
			memcpy(ri, b + 8, 8);
		}
	}
	memcpy(wrapped, a, 8);

	/* Unwrap and verify. */
	len = AesKeyUnwrap(&ctx, wrapped, 32, out);
	ok("unwrap returns 24", len == 24);
	eqBytes("round-trip matches plaintext", out, plain, 24);
}

static void testBadIv(void) {
	static const uint8_t kek[16] = {
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F
	};
	uint8_t wrapped[24] = {
		0x1F, 0xA6, 0x8B, 0x0A, 0x81, 0x12, 0xB4, 0x47,
		0xAE, 0xF3, 0x4B, 0xD8, 0xFB, 0x5A, 0x7B, 0x82,
		0x9D, 0x3E, 0x86, 0x23, 0x71, 0xD2, 0xCF, 0xE5
	};
	AesCtx ctx;
	uint8_t out[16];
	uint32_t len;

	printf("\n-- bad IV (tampered ciphertext) --\n");

	AesSetKey(&ctx, kek);
	wrapped[0] ^= 0x01;
	len = AesKeyUnwrap(&ctx, wrapped, sizeof(wrapped), out);
	ok("tampered unwrap returns 0", len == 0);
}

static void testTooShort(void) {
	AesCtx ctx;
	uint8_t kek[16] = {0};
	uint8_t wrapped[8] = {0};
	uint8_t out[8];

	printf("\n-- too short --\n");

	AesSetKey(&ctx, kek);
	ok("8 bytes rejected", AesKeyUnwrap(&ctx, wrapped, 8, out) == 0);
	ok("7 bytes rejected", AesKeyUnwrap(&ctx, wrapped, 7, out) == 0);
}

static void testNullGuards(void) {
	AesCtx ctx;
	uint8_t buf[24] = {0};

	printf("\n-- NULL guards --\n");

	ok("NULL kek", AesKeyUnwrap(NULL, buf, 24, buf) == 0);
	ok("NULL wrapped", AesKeyUnwrap(&ctx, NULL, 24, buf) == 0);
	ok("NULL out", AesKeyUnwrap(&ctx, buf, 24, NULL) == 0);
}

int main(void) {
	printf("AES Key Unwrap tests\n");

	testRfc3394Vector1();
	testRoundTrip24();
	testBadIv();
	testTooShort();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
