/* Host tests for the firmware container parser — malformed input handling. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/firmware.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

/* Build a minimal valid container with one microcode section. */
static void putBe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFF);
}
static void putBe32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFF);
}

/* Header: 16 bytes. Section entry: 12 bytes. */
static uint32_t buildMinimal(uint8_t *buf, uint32_t cap) {
	uint32_t headerTotal = 16 + 12;
	uint32_t payloadOff = headerTotal;
	uint32_t payloadLen = 8;
	uint32_t total = payloadOff + payloadLen;

	if (total > cap) return 0;
	memset(buf, 0, total);

	putBe32(buf + 0, kBcmFwMagic);
	putBe16(buf + 4, kBcmFwVersion);
	putBe16(buf + 6, 0);
	putBe16(buf + 8, 410);
	putBe16(buf + 10, 1);

	putBe16(buf + 16, kBcmFwSectionUcode);
	putBe16(buf + 18, 0);
	putBe32(buf + 20, payloadLen);
	putBe32(buf + 24, payloadOff);

	buf[payloadOff] = 0xDE; buf[payloadOff+1] = 0xAD;
	buf[payloadOff+2] = 0xBE; buf[payloadOff+3] = 0xEF;
	buf[payloadOff+4] = 0xCA; buf[payloadOff+5] = 0xFE;
	buf[payloadOff+6] = 0xBA; buf[payloadOff+7] = 0xBE;

	return total;
}

static void testValidMinimal(void) {
	uint8_t buf[128];
	BcmFirmware fw;
	uint32_t len, w = 0;

	printf("\n-- valid minimal container --\n");

	len = buildMinimal(buf, sizeof(buf));
	eqU32("parse ok", BcmFwParse(&fw, buf, len), kBcmFwOk);
	ok("valid", fw.valid);
	eqU32("section count", fw.sectionCount, 1);
	eqU32("claimed rev", fw.claimedUcodeRev, 410);
	ok("ucode found", BcmFwFind(&fw, kBcmFwSectionUcode) != NULL);
	ok("PCM not found", BcmFwFind(&fw, kBcmFwSectionPcm) == NULL);
	ok("word 0 reads", BcmFwWord(BcmFwFind(&fw, kBcmFwSectionUcode), 0, &w));
	eqU32("word 0 value", w, 0xDEADBEEFUL);
	eqU32("word count", BcmFwWordCount(BcmFwFind(&fw, kBcmFwSectionUcode)), 2);
}

static void testNullBlob(void) {
	BcmFirmware fw;

	printf("\n-- NULL and empty inputs --\n");

	eqU32("NULL fw", BcmFwParse(NULL, NULL, 0), kBcmFwNoBlob);
	eqU32("NULL blob", BcmFwParse(&fw, NULL, 0), kBcmFwNoBlob);
	eqU32("zero length", BcmFwParse(&fw, (const uint8_t *)"x", 0), kBcmFwNoBlob);
}

static void testTruncatedHeader(void) {
	uint8_t buf[128];
	BcmFirmware fw;
	uint32_t len;

	printf("\n-- truncated header --\n");

	len = buildMinimal(buf, sizeof(buf));

	eqU32("15 bytes", BcmFwParse(&fw, buf, 15), kBcmFwTooSmall);
	eqU32("10 bytes", BcmFwParse(&fw, buf, 10), kBcmFwTooSmall);
	eqU32("4 bytes", BcmFwParse(&fw, buf, 4), kBcmFwTooSmall);

	eqU32("header only, no section table", BcmFwParse(&fw, buf, 16), kBcmFwTooSmall);
	(void)len;
}

static void testBadMagic(void) {
	uint8_t buf[128];
	BcmFirmware fw;

	printf("\n-- bad magic --\n");

	buildMinimal(buf, sizeof(buf));
	buf[0] = 0x00;
	eqU32("corrupted magic", BcmFwParse(&fw, buf, 36), kBcmFwBadMagic);
}

static void testBadVersion(void) {
	uint8_t buf[128];
	BcmFirmware fw;

	printf("\n-- bad version --\n");

	buildMinimal(buf, sizeof(buf));
	putBe16(buf + 4, 99);
	eqU32("version 99", BcmFwParse(&fw, buf, 36), kBcmFwBadVersion);
}

static void testTooManySections(void) {
	uint8_t buf[256];
	BcmFirmware fw;

	printf("\n-- too many sections --\n");

	buildMinimal(buf, sizeof(buf));
	putBe16(buf + 10, kBcmFwMaxSections + 1);
	eqU32("9 sections", BcmFwParse(&fw, buf, 36), kBcmFwTooManySections);
}

static void testSectionOutOfRange(void) {
	uint8_t buf[128];
	BcmFirmware fw;

	printf("\n-- section out of range --\n");

	buildMinimal(buf, sizeof(buf));
	putBe32(buf + 24, 200);
	eqU32("offset past blob", BcmFwParse(&fw, buf, 36), kBcmFwSectionOutOfRange);

	buildMinimal(buf, sizeof(buf));
	putBe32(buf + 20, 100);
	eqU32("length past blob", BcmFwParse(&fw, buf, 36), kBcmFwSectionOutOfRange);
}

static void testSectionOverlapsHeader(void) {
	uint8_t buf[128];
	BcmFirmware fw;

	printf("\n-- section overlaps header --\n");

	buildMinimal(buf, sizeof(buf));
	putBe32(buf + 24, 8);
	eqU32("offset inside header", BcmFwParse(&fw, buf, 36),
	      kBcmFwSectionOverlapsHeader);
}

static void testSectionNotWords(void) {
	uint8_t buf[128];
	BcmFirmware fw;
	uint32_t total;

	printf("\n-- section not word-aligned --\n");

	total = buildMinimal(buf, sizeof(buf));
	putBe32(buf + 20, 5);
	eqU32("5-byte ucode", BcmFwParse(&fw, buf, total), kBcmFwSectionNotWords);
}

static void testEmptySection(void) {
	uint8_t buf[128];
	BcmFirmware fw;

	printf("\n-- empty section --\n");

	buildMinimal(buf, sizeof(buf));
	putBe32(buf + 20, 0);
	eqU32("zero-length section", BcmFwParse(&fw, buf, 36), kBcmFwEmptySection);
}

static void testNoUcode(void) {
	uint8_t buf[128];
	BcmFirmware fw;
	uint32_t total;

	printf("\n-- no microcode section --\n");

	total = buildMinimal(buf, sizeof(buf));
	putBe16(buf + 16, kBcmFwSectionPcm);
	eqU32("PCM only", BcmFwParse(&fw, buf, total), kBcmFwNoUcode);
}

static void testFindAndWord(void) {
	BcmFirmware fw;
	uint32_t w = 0;

	printf("\n-- find and word NULL guards --\n");

	ok("find NULL fw", BcmFwFind(NULL, kBcmFwSectionUcode) == NULL);
	ok("word NULL section", !BcmFwWord(NULL, 0, &w));
	ok("word NULL out", !BcmFwWord(NULL, 0, NULL));
	eqU32("wordCount NULL", BcmFwWordCount(NULL), 0);

	memset(&fw, 0, sizeof(fw));
	ok("find in empty fw", BcmFwFind(&fw, kBcmFwSectionUcode) == NULL);
}

static void testResultNames(void) {
	printf("\n-- result names --\n");

	ok("ok", strcmp(BcmFwResultName(kBcmFwOk), "ok") == 0);
	ok("bad magic", strcmp(BcmFwResultName(kBcmFwBadMagic),
	   "bad magic -- not a firmware blob") == 0);
	ok("section names", strcmp(BcmFwSectionName(kBcmFwSectionUcode),
	   "microcode") == 0);
	ok("unknown section", strcmp(BcmFwSectionName(99), "unknown") == 0);
}

static void testWordOutOfBounds(void) {
	uint8_t buf[128];
	BcmFirmware fw;
	uint32_t w = 0;
	const BcmFwSection *s;

	printf("\n-- word out of bounds --\n");

	buildMinimal(buf, sizeof(buf));
	BcmFwParse(&fw, buf, 36);
	s = BcmFwFind(&fw, kBcmFwSectionUcode);

	ok("word 0 ok", BcmFwWord(s, 0, &w));
	ok("word 1 ok", BcmFwWord(s, 1, &w));
	ok("word 2 out of bounds", !BcmFwWord(s, 2, &w));
	ok("word 1000 out of bounds", !BcmFwWord(s, 1000, &w));
}

int main(void) {
	printf("Firmware container parser tests\n");

	testValidMinimal();
	testNullBlob();
	testTruncatedHeader();
	testBadMagic();
	testBadVersion();
	testTooManySections();
	testSectionOutOfRange();
	testSectionOverlapsHeader();
	testSectionNotWords();
	testEmptySection();
	testNoUcode();
	testFindAndWord();
	testResultNames();
	testWordOutOfBounds();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
