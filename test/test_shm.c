/* Host tests for the SHM microcode info decoder. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/shm.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void testNormalRevision(void) {
	BcmUcodeInfo info;

	printf("\n-- normal revision --\n");

	BcmDecodeUcodeInfo(410, 2160, 0x5B1E, 0x8C04, &info);
	eqU32("revision", info.revision, 410);
	eqU32("patch", info.patch, 2160);
	ok("plausible", info.plausible);

	eqU32("year", info.year, 5);
	eqU32("month", info.month, 0xB);
	eqU32("day", info.day, 0x1E);
	eqU32("hour", info.hour, (0x8C04 >> 11) & 0x1F);
	eqU32("minute", info.minute, (0x8C04 >> 5) & 0x3F);
	eqU32("second", info.second, 0x8C04 & 0x1F);
}

static void testAllZero(void) {
	BcmUcodeInfo info;

	printf("\n-- all zeros (no microcode) --\n");

	BcmDecodeUcodeInfo(0, 0, 0, 0, &info);
	eqU32("revision is 0", info.revision, 0);
	ok("not plausible", !info.plausible);
}

static void testAllOnes(void) {
	BcmUcodeInfo info;

	printf("\n-- all ones (floating bus) --\n");

	BcmDecodeUcodeInfo(0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, &info);
	ok("not plausible", !info.plausible);
}

static void testNullOut(void) {
	printf("\n-- NULL guard --\n");

	BcmDecodeUcodeInfo(410, 0, 0, 0, NULL);
	ok("NULL doesn't crash", 1);
}

int main(void) {
	printf("SHM microcode info decoder tests\n");

	testNormalRevision();
	testAllZero();
	testAllOnes();
	testNullOut();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
