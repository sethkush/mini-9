/* Host tests for the SHA-1 based pseudorandom nonce generator. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/sha1.c"
#include "../src/bcm/nonce.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static int allZero(const uint8_t *buf, uint32_t len) {
	uint32_t i;
	for (i = 0; i < len; i++)
		if (buf[i] != 0) return 0;
	return 1;
}

static void testInit(void) {
	NonceCtx ctx;
	uint8_t seed[] = { 0x01, 0x02, 0x03, 0x04 };

	printf("\n-- init --\n");

	NonceInit(&ctx, seed, sizeof(seed));
	ok("seeded flag set", ctx.seeded == 1);
	ok("counter starts at zero", ctx.counter == 0);
	ok("state is not all zero", !allZero(ctx.state, kNonceStateLen));
}

static void testDeterministic(void) {
	NonceCtx ctx1, ctx2;
	uint8_t seed[] = { 0xDE, 0xAD, 0xBE, 0xEF };
	uint8_t out1[32], out2[32];

	printf("\n-- deterministic: same seed → same output --\n");

	NonceInit(&ctx1, seed, sizeof(seed));
	NonceInit(&ctx2, seed, sizeof(seed));
	NonceGenerate(&ctx1, out1, sizeof(out1));
	NonceGenerate(&ctx2, out2, sizeof(out2));

	ok("same seed produces same output", memcmp(out1, out2, 32) == 0);
}

static void testDifferentSeeds(void) {
	NonceCtx ctx1, ctx2;
	uint8_t seed1[] = { 0x01 };
	uint8_t seed2[] = { 0x02 };
	uint8_t out1[32], out2[32];

	printf("\n-- different seeds → different output --\n");

	NonceInit(&ctx1, seed1, sizeof(seed1));
	NonceInit(&ctx2, seed2, sizeof(seed2));
	NonceGenerate(&ctx1, out1, sizeof(out1));
	NonceGenerate(&ctx2, out2, sizeof(out2));

	ok("different seeds produce different output", memcmp(out1, out2, 32) != 0);
}

static void testNonZero(void) {
	NonceCtx ctx;
	uint8_t seed[] = { 0x42, 0x43, 0x44 };
	uint8_t out[32];

	printf("\n-- output is non-zero --\n");

	NonceInit(&ctx, seed, sizeof(seed));
	NonceGenerate(&ctx, out, sizeof(out));

	ok("output is not all zeroes", !allZero(out, 32));
}

static void testSequentialDiffers(void) {
	NonceCtx ctx;
	uint8_t seed[] = { 0x10, 0x20, 0x30 };
	uint8_t out1[32], out2[32];

	printf("\n-- sequential generates differ --\n");

	NonceInit(&ctx, seed, sizeof(seed));
	NonceGenerate(&ctx, out1, sizeof(out1));
	NonceGenerate(&ctx, out2, sizeof(out2));

	ok("second generate differs from first", memcmp(out1, out2, 32) != 0);
}

static void testStir(void) {
	NonceCtx ctx1, ctx2;
	uint8_t seed[] = { 0xAA, 0xBB };
	uint8_t entropy[] = { 0xCC, 0xDD };
	uint8_t out1[32], out2[32];

	printf("\n-- stir changes output --\n");

	NonceInit(&ctx1, seed, sizeof(seed));
	NonceInit(&ctx2, seed, sizeof(seed));

	NonceStir(&ctx2, entropy, sizeof(entropy));

	NonceGenerate(&ctx1, out1, sizeof(out1));
	NonceGenerate(&ctx2, out2, sizeof(out2));

	ok("stirred output differs from unstirred", memcmp(out1, out2, 32) != 0);

	/* Stir sets seeded flag even if init had no seed. */
	{
		NonceCtx ctx3;
		NonceInit(&ctx3, NULL, 0);
		ok("unseeded before stir", ctx3.seeded == 0);
		NonceStir(&ctx3, entropy, sizeof(entropy));
		ok("seeded after stir", ctx3.seeded == 1);
	}
}

static void testLargeOutput(void) {
	NonceCtx ctx;
	uint8_t seed[] = { 0x55 };
	uint8_t out[100];

	printf("\n-- large output (> SHA1 digest) --\n");

	NonceInit(&ctx, seed, sizeof(seed));
	NonceGenerate(&ctx, out, sizeof(out));

	ok("100 bytes produced without crash", 1);
	ok("not all zeroes", !allZero(out, 100));
	eqU32("counter advanced", (unsigned long)ctx.counter, 5);
}

static void testSmallOutput(void) {
	NonceCtx ctx;
	uint8_t seed[] = { 0x77 };
	uint8_t out[1];

	printf("\n-- single byte output --\n");

	NonceInit(&ctx, seed, sizeof(seed));
	NonceGenerate(&ctx, out, 1);

	ok("single byte produced", 1);
}

static void testNullGuards(void) {
	NonceCtx ctx;
	uint8_t buf[16];

	printf("\n-- NULL guards --\n");

	NonceInit(NULL, buf, 4);
	ok("init NULL ctx", 1);

	NonceInit(&ctx, NULL, 0);
	ok("init NULL seed", ctx.seeded == 0);

	NonceGenerate(NULL, buf, 16);
	ok("generate NULL ctx", 1);

	NonceInit(&ctx, buf, 4);
	NonceGenerate(&ctx, NULL, 16);
	ok("generate NULL out", 1);

	NonceGenerate(&ctx, buf, 0);
	ok("generate zero len", 1);

	NonceStir(NULL, buf, 4);
	ok("stir NULL ctx", 1);

	NonceStir(&ctx, NULL, 0);
	ok("stir NULL entropy", 1);
}

int main(void) {
	printf("SHA-1 nonce generator tests\n");

	testInit();
	testDeterministic();
	testDifferentSeeds();
	testNonZero();
	testSequentialDiffers();
	testStir();
	testLargeOutput();
	testSmallOutput();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
