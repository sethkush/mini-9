/* Host tests for AES-128.
 *
 * Test vectors are from NIST SP 800-38A, Appendix F (ECB mode) and
 * FIPS 197, Appendix B. These are the normative test vectors — if our
 * implementation disagrees with them, ours is wrong.
 */

#include <stdio.h>
#include <string.h>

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

/* Parse a hex string into bytes. */
static void hex2bytes(const char *hex, uint8_t *out, size_t len) {
	size_t i;
	for (i = 0; i < len; i++) {
		unsigned hi, lo;
		sscanf(hex + 2 * i, "%1x", &hi);
		sscanf(hex + 2 * i + 1, "%1x", &lo);
		out[i] = (uint8_t)((hi << 4) | lo);
	}
}

/* ============================================================ tests == */

static void testFips197AppendixB(void) {
	/* FIPS 197, Appendix B: AES-128 example.
	 * Key:       2b7e151628aed2a6abf7158809cf4f3c
	 * Plaintext: 3243f6a8885a308d313198a2e0370734
	 * Ciphertext:3925841d02dc09fbdc118597196a0b32 */
	uint8_t key[16], block[16], expected[16];
	AesCtx ctx;

	printf("\n-- FIPS 197 Appendix B --\n");

	hex2bytes("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
	hex2bytes("3243f6a8885a308d313198a2e0370734", block, 16);
	hex2bytes("3925841d02dc09fbdc118597196a0b32", expected, 16);

	AesSetKey(&ctx, key);
	AesEncrypt(&ctx, block);
	eqBytes("FIPS 197 Appendix B encrypt", block, expected, 16);

	AesDecrypt(&ctx, block);
	hex2bytes("3243f6a8885a308d313198a2e0370734", expected, 16);
	eqBytes("FIPS 197 Appendix B decrypt recovers plaintext",
	        block, expected, 16);
}

static void testNistSp80038a(void) {
	/* NIST SP 800-38A, Appendix F.1.1 / F.1.2: ECB-AES128.
	 * Key: 2b7e151628aed2a6abf7158809cf4f3c
	 * Four plaintext/ciphertext pairs. */
	uint8_t key[16];
	AesCtx ctx;

	struct { const char *plain; const char *cipher; } vectors[] = {
		{ "6bc1bee22e409f96e93d7e117393172a",
		  "3ad77bb40d7a3660a89ecaf32466ef97" },
		{ "ae2d8a571e03ac9c9eb76fac45af8e51",
		  "f5d3d58503b9699de785895a96fdbaaf" },
		{ "30c81c46a35ce411e5fbc1191a0a52ef",
		  "43b1cd7f598ece23881b00e3ed030688" },
		{ "f69f2445df4f9b17ad2b417be66c3710",
		  "7b0c785e27e8ad3f8223207104725dd4" }
	};
	int i;

	printf("\n-- NIST SP 800-38A ECB-AES128 (4 vectors) --\n");

	hex2bytes("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
	AesSetKey(&ctx, key);

	for (i = 0; i < 4; i++) {
		uint8_t block[16], expected[16], plain[16];
		char label[64];

		hex2bytes(vectors[i].plain, block, 16);
		hex2bytes(vectors[i].plain, plain, 16);
		hex2bytes(vectors[i].cipher, expected, 16);

		AesEncrypt(&ctx, block);
		sprintf(label, "vector %d encrypt", i + 1);
		eqBytes(label, block, expected, 16);

		AesDecrypt(&ctx, block);
		sprintf(label, "vector %d decrypt", i + 1);
		eqBytes(label, block, plain, 16);
	}
}

static void testRoundTrip(void) {
	/* Round-trip with an arbitrary key and plaintext. This is the weakest
	 * test — it proves the two functions are inverses, not that either is
	 * correct — but it catches asymmetric edits. */
	uint8_t key[16], block[16], original[16];
	AesCtx ctx;
	int i;

	printf("\n-- round-trip with arbitrary data --\n");

	for (i = 0; i < 16; i++) {
		key[i] = (uint8_t)(0x10 + i);
		block[i] = (uint8_t)(0xA0 + i);
		original[i] = block[i];
	}

	AesSetKey(&ctx, key);
	AesEncrypt(&ctx, block);
	ok("encrypt changed the block", memcmp(block, original, 16) != 0);
	AesDecrypt(&ctx, block);
	eqBytes("decrypt recovers original", block, original, 16);
}

static void testKeyExpansion(void) {
	/* FIPS 197, Appendix A.1: key expansion for the all-zero key and the
	 * Appendix B key. Verify a few round key words. */
	uint8_t key[16];
	AesCtx ctx;

	printf("\n-- key expansion spot checks --\n");

	/* All-zero key: first round key word after the key itself.
	 * w[4] = w[0] ^ SubWord(RotWord(w[3])) ^ Rcon[0]
	 *      = 0 ^ SubWord(RotWord(0)) ^ 0x01000000
	 *      = SubWord(0) ^ 0x01000000
	 *      = 0x63636363 ^ 0x01000000
	 *      = 0x62636363 */
	memset(key, 0, 16);
	AesSetKey(&ctx, key);
	ok("w[4] for zero key is 0x62636363",
	   ctx.ek[4] == 0x62636363UL);

	/* The Appendix B key: w[4] should be w[0] ^ SubWord(RotWord(w[3])) ^ Rcon[0].
	 * w[0] = 0x2b7e1516
	 * w[3] = 0x09cf4f3c
	 * RotWord(w[3]) = 0xcf4f3c09
	 * SubWord(0xcf4f3c09) = 0x8a84eb01
	 * 0x2b7e1516 ^ 0x8a84eb01 ^ 0x01000000 = 0xa0fafe17 */
	hex2bytes("2b7e151628aed2a6abf7158809cf4f3c", key, 16);
	AesSetKey(&ctx, key);
	ok("w[4] for FIPS 197 key is 0xa0fafe17",
	   ctx.ek[4] == 0xa0fafe17UL);
}

static void testNullGuards(void) {
	AesCtx ctx;
	uint8_t block[16] = {0};
	uint8_t key[16] = {0};

	printf("\n-- NULL guards --\n");

	/* These should not crash. */
	AesSetKey(NULL, key);
	AesSetKey(&ctx, NULL);
	AesEncrypt(NULL, block);
	AesEncrypt(&ctx, NULL);
	AesDecrypt(NULL, block);
	AesDecrypt(&ctx, NULL);
	ok("NULL arguments handled without crash", 1);
}

int main(void) {
	printf("AES-128 block cipher tests\n");

	testFips197AppendixB();
	testNistSp80038a();
	testRoundTrip();
	testKeyExpansion();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
