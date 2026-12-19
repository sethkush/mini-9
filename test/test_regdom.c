/* Host tests for the regulatory domain channel mask module. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/regdom.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void testUsChannels(void) {
	uint16_t mask;

	printf("\n-- US regulatory domain --\n");

	mask = RegdomChannelMask("US");
	eqU32("US mask is FCC", mask, kRegdomMaskFcc);
	eqU32("11 channels", RegdomChannelCount(mask), 11);
	ok("channel 1 allowed", RegdomChannelAllowed(mask, 1));
	ok("channel 11 allowed", RegdomChannelAllowed(mask, 11));
	ok("channel 12 not allowed", !RegdomChannelAllowed(mask, 12));
	ok("channel 13 not allowed", !RegdomChannelAllowed(mask, 13));
	ok("channel 14 not allowed", !RegdomChannelAllowed(mask, 14));
}

static void testEuChannels(void) {
	uint16_t mask;

	printf("\n-- EU regulatory domain --\n");

	mask = RegdomChannelMask("DE");
	eqU32("DE mask is ETSI", mask, kRegdomMaskEtsi);
	eqU32("13 channels", RegdomChannelCount(mask), 13);
	ok("channel 1 allowed", RegdomChannelAllowed(mask, 1));
	ok("channel 13 allowed", RegdomChannelAllowed(mask, 13));
	ok("channel 14 not allowed", !RegdomChannelAllowed(mask, 14));

	eqU32("GB is ETSI", RegdomChannelMask("GB"), kRegdomMaskEtsi);
	eqU32("FR is ETSI", RegdomChannelMask("FR"), kRegdomMaskEtsi);
	eqU32("AU is ETSI", RegdomChannelMask("AU"), kRegdomMaskEtsi);
}

static void testJpChannels(void) {
	uint16_t mask;

	printf("\n-- Japan regulatory domain --\n");

	mask = RegdomChannelMask("JP");
	eqU32("JP mask is MKK", mask, kRegdomMaskMkk);
	eqU32("14 channels", RegdomChannelCount(mask), 14);
	ok("channel 14 allowed", RegdomChannelAllowed(mask, 14));
}

static void testUnknown(void) {
	printf("\n-- unknown country codes --\n");

	eqU32("XX is channels 1-11", RegdomChannelMask("XX"), kRegdomMaskFcc);
	eqU32("empty is channels 1-11", RegdomChannelMask("\0\0"), kRegdomMaskFcc);
	eqU32("NULL is channels 1-11", RegdomChannelMask(NULL), kRegdomMaskFcc);
}

static void testBoundary(void) {
	printf("\n-- boundary checks --\n");

	ok("channel 0 not allowed", !RegdomChannelAllowed(kRegdomMaskAll, 0));
	ok("channel 15 not allowed", !RegdomChannelAllowed(kRegdomMaskAll, 15));
	ok("channel -1 not allowed", !RegdomChannelAllowed(kRegdomMaskAll, -1));
	eqU32("empty mask count", RegdomChannelCount(0), 0);
	eqU32("full mask count", RegdomChannelCount(kRegdomMaskAll), 14);
}

int main(void) {
	printf("Regulatory domain channel mask tests\n");

	testUsChannels();
	testEuChannels();
	testJpChannels();
	testUnknown();
	testBoundary();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
