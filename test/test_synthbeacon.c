/* Host tests for the synthetic beacon builder.
 *
 * Build a beacon, then parse it with BcmMgmtParseBss, and verify every
 * field matches what was requested. This is the cross-check between the
 * builder and the parser — if either has a bug, the other catches it.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/ether.c"
#include "../src/bcm/mgmt.c"
#include "../src/common/synthbeacon.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void eqBytes(const char *what, const void *got, const void *want,
                    size_t n) {
	if (memcmp(got, want, n) == 0) { printf("ok   %s\n", what); return; }
	printf("FAIL %s\n", what);
	failures++;
}

static const uint8_t kBssid[6] = { 0x02, 0x53, 0x59, 0x4E, 0x42, 0x43 };

static void testBeaconParseable(void) {
	uint8_t frame[128];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- synthetic beacon is parseable --\n");

	len = SynthBuildBeacon(frame, sizeof(frame), kBssid,
	                       (const uint8_t *)"TestNet", 7, 6);
	ok("beacon built", len > 0);
	ok("parses as a beacon", BcmMgmtParseBss(frame, len, &bss));

	eqU32("subtype is beacon (8)", bss.subtype, 8);
	eqBytes("BSSID matches", bss.bssid, kBssid, 6);
	eqU32("SSID length", bss.ssidLen, 7);
	ok("SSID is TestNet", memcmp(bss.ssid, "TestNet", 7) == 0);
	eqU32("channel is 6", bss.channel, 6);
	eqU32("beacon interval is 100 TU", bss.beaconInterval, 100);
	ok("ESS is set", bss.ess == 1);
	ok("short preamble is set", bss.shortPreamble == 1);
	ok("has rates", bss.rateCount >= 2);
	ok("not truncated", bss.iesTruncated == 0);
}

static void testDifferentChannels(void) {
	uint8_t frame[128];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- different channels --\n");

	len = SynthBuildBeacon(frame, sizeof(frame), kBssid,
	                       (const uint8_t *)"Ch1", 3, 1);
	BcmMgmtParseBss(frame, len, &bss);
	eqU32("channel 1", bss.channel, 1);

	len = SynthBuildBeacon(frame, sizeof(frame), kBssid,
	                       (const uint8_t *)"Ch11", 4, 11);
	BcmMgmtParseBss(frame, len, &bss);
	eqU32("channel 11", bss.channel, 11);
}

static void testEmptySsid(void) {
	uint8_t frame[128];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- empty SSID (hidden network) --\n");

	len = SynthBuildBeacon(frame, sizeof(frame), kBssid, NULL, 0, 6);
	ok("built", len > 0);
	ok("parses", BcmMgmtParseBss(frame, len, &bss));
	eqU32("SSID length is 0", bss.ssidLen, 0);
	ok("marked hidden", bss.ssidHidden == 1);
}

static void testIsManagementFrame(void) {
	uint8_t frame[128];

	printf("\n-- frame type check --\n");

	(void)SynthBuildBeacon(frame, sizeof(frame), kBssid,
	                       (const uint8_t *)"X", 1, 1);
	ok("is management", BcmMgmtIsManagement(frame));
	eqU32("subtype is 8", BcmMgmtSubtype(frame), 8);

	/* The bottom half routes management frames by checking kBcmFcTypeMask.
	 * Verify the beacon has the right bits. */
	{
		uint16_t fc = BcmGetLe16(frame);
		ok("type field is management",
		   (fc & kBcmFcTypeMask) == kBcmFcTypeMgmt);
	}
}

static void testRefusals(void) {
	uint8_t frame[128];

	printf("\n-- refusals --\n");

	ok("NULL out refused", SynthBuildBeacon(NULL, 128, kBssid, NULL, 0, 1) == 0);
	ok("NULL bssid refused", SynthBuildBeacon(frame, 128, NULL, NULL, 0, 1) == 0);
	ok("too-small buffer refused",
	   SynthBuildBeacon(frame, 10, kBssid, NULL, 0, 1) == 0);
}

int main(void) {
	printf("Synthetic beacon builder tests\n");

	testBeaconParseable();
	testDifferentChannels();
	testEmptySsid();
	testIsManagementFrame();
	testRefusals();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
