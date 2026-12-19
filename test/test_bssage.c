/* Host tests for BSS entry aging. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/ether.c"
#include "../src/bcm/mgmt.c"
#include "../src/bcm/bssage.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

/* Create a minimal BSS entry with a given BSSID byte (last octet). */
static BcmBssInfo makeBss(uint8_t id) {
	BcmBssInfo bss;
	memset(&bss, 0, sizeof(bss));
	bss.bssid[0] = 0x02;
	bss.bssid[5] = id;
	bss.ssidLen = 1;
	bss.ssid[0] = 'A' + id;
	bss.channel = (uint8_t)(1 + id);
	return bss;
}

static void testInit(void) {
	BssAgeCtx ctx;

	printf("\n-- init --\n");

	BssAgeInit(&ctx);
	eqU32("timestamp 0 is zero", ctx.timestamps[0], 0);
	eqU32("timestamp 31 is zero", ctx.timestamps[31], 0);
}

static void testFreshSurvive(void) {
	BcmBssList list;
	BssAgeCtx age;
	BcmBssInfo bss;
	uint8_t removed;

	printf("\n-- fresh entries survive --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	bss = makeBss(0);
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 0, 100);

	bss = makeBss(1);
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 1, 100);

	eqU32("2 entries before expire", list.count, 2);

	removed = BssAgeExpire(&age, &list, 105, 10);
	eqU32("none removed (age 5, max 10)", removed, 0);
	eqU32("still 2 entries", list.count, 2);
}

static void testOldRemoved(void) {
	BcmBssList list;
	BssAgeCtx age;
	BcmBssInfo bss;
	uint8_t removed;

	printf("\n-- old entries are removed --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	bss = makeBss(0);
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 0, 10);

	bss = makeBss(1);
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 1, 10);

	removed = BssAgeExpire(&age, &list, 100, 50);
	eqU32("both removed (age 90, max 50)", removed, 2);
	eqU32("list empty", list.count, 0);
}

static void testMixedAges(void) {
	BcmBssList list;
	BssAgeCtx age;
	BcmBssInfo bss;
	uint8_t removed;

	printf("\n-- mixed ages --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	bss = makeBss(0);  /* old */
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 0, 10);

	bss = makeBss(1);  /* fresh */
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 1, 90);

	bss = makeBss(2);  /* old */
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 2, 20);

	eqU32("3 entries before", list.count, 3);

	removed = BssAgeExpire(&age, &list, 100, 50);
	eqU32("2 old entries removed", removed, 2);
	eqU32("1 entry remains", list.count, 1);

	/* The surviving entry should be bss #1 (BSSID ending in 1). */
	ok("survivor is bss 1", list.entries[0].bssid[5] == 1);
	ok("survivor SSID preserved", list.entries[0].ssid[0] == 'B');
}

static void testOrderPreserved(void) {
	BcmBssList list;
	BssAgeCtx age;
	BcmBssInfo bss;
	int i;

	printf("\n-- removal preserves order --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	for (i = 0; i < 5; i++) {
		bss = makeBss((uint8_t)i);
		BcmBssListUpdate(&list, &bss);
		/* 0 and 2 are old, 1, 3, 4 are fresh. */
		BssAgeTouch(&age, (uint8_t)i, (i == 0 || i == 2) ? 10 : 90);
	}

	BssAgeExpire(&age, &list, 100, 50);

	eqU32("3 survive", list.count, 3);
	ok("first survivor is 1", list.entries[0].bssid[5] == 1);
	ok("second survivor is 3", list.entries[1].bssid[5] == 3);
	ok("third survivor is 4", list.entries[2].bssid[5] == 4);
}

static void testEmptyList(void) {
	BcmBssList list;
	BssAgeCtx age;
	uint8_t removed;

	printf("\n-- empty list --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	removed = BssAgeExpire(&age, &list, 100, 10);
	eqU32("zero removed from empty list", removed, 0);
	eqU32("still empty", list.count, 0);
}

static void testTouchOutOfRange(void) {
	BssAgeCtx age;

	printf("\n-- touch out of range --\n");

	BssAgeInit(&age);
	BssAgeTouch(&age, 32, 100);  /* out of range */
	ok("out-of-range touch doesn't crash", 1);
	eqU32("timestamp 31 unchanged", age.timestamps[31], 0);
}

static void testNullGuards(void) {
	BcmBssList list;
	BssAgeCtx age;

	printf("\n-- NULL guards --\n");

	BssAgeInit(NULL);
	ok("init NULL", 1);

	BssAgeTouch(NULL, 0, 100);
	ok("touch NULL ctx", 1);

	BssAgeInit(&age);
	BcmBssListClear(&list);

	eqU32("expire NULL ctx returns 0", BssAgeExpire(NULL, &list, 100, 10), 0);
	eqU32("expire NULL list returns 0", BssAgeExpire(&age, NULL, 100, 10), 0);
}

static void testTimestampCompaction(void) {
	BcmBssList list;
	BssAgeCtx age;
	BcmBssInfo bss;

	printf("\n-- timestamps compacted alongside entries --\n");

	BcmBssListClear(&list);
	BssAgeInit(&age);

	bss = makeBss(0);  /* old */
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 0, 10);

	bss = makeBss(1);  /* fresh */
	BcmBssListUpdate(&list, &bss);
	BssAgeTouch(&age, 1, 90);

	BssAgeExpire(&age, &list, 100, 50);

	eqU32("1 remains", list.count, 1);
	eqU32("surviving timestamp is 90", age.timestamps[0], 90);
}

/* A hidden network: its beacon has no name, a probe response to a
 * directed probe has it. The name, once learned, survives the beacons. */
static void testHiddenNameKept(void) {
	BcmBssList list;
	BcmBssInfo bss;
	printf("\n-- a hidden network keeps the name a probe response gave --\n");
	BcmBssListClear(&list);
	bss = makeBss(0);
	memcpy(bss.ssid, "secret", 6); bss.ssidLen = 6;
	BcmBssListUpdate(&list, &bss);
	bss.ssidLen = 0; memset(bss.ssid, 0, sizeof(bss.ssid)); bss.channel = 9;
	BcmBssListUpdate(&list, &bss);
	eqU32("name length kept after an empty-SSID beacon", list.entries[0].ssidLen, 6);
	eqU32("name kept", memcmp(list.entries[0].ssid, "secret", 6) == 0, 1);
	eqU32("the rest updated", list.entries[0].channel, 9);
	bss.ssidLen = 6;                      /* six zero bytes: also hidden */
	BcmBssListUpdate(&list, &bss);
	eqU32("kept after a zeroed-SSID beacon", memcmp(list.entries[0].ssid, "secret", 6) == 0, 1);
	memcpy(bss.ssid, "other!", 6);
	BcmBssListUpdate(&list, &bss);
	eqU32("a real new name replaces it", memcmp(list.entries[0].ssid, "other!", 6) == 0, 1);
}

int main(void) {
	printf("BSS entry aging tests\n");
	testHiddenNameKept();

	testInit();
	testFreshSurvive();
	testOldRemoved();
	testMixedAges();
	testOrderPreserved();
	testEmptyList();
	testTouchOutOfRange();
	testNullGuards();
	testTimestampCompaction();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
