/* os9lives -- tests for the core-dependent initial values parser
 *
 * This is the one part of the chip-side code that parses data from disk, so it
 * gets the treatment that implies: every truncation point, every boundary of
 * the offset check, and an explicit test that a bad blob produces ZERO writes.
 *
 * What these tests establish and what they do not: they establish that we
 * decode the format the way b43_write_initvals decodes it. They cannot
 * establish that the format is right -- no blob from a real card has been read
 * here. If a real initvals file ever fails to parse, suspect the format
 * transcription before suspecting this code.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/initvals.h"

static int gFails = 0;
static int gChecks = 0;

static void check(int cond, const char *what) {
	gChecks++;
	if (!cond) {
		gFails++;
		printf("  FAIL: %s\n", what);
	}
}

/* --------------------------------------------------------- bus mock --- */

#define kMaxWrites 64

typedef struct Write {
	uint32_t reg;
	uint32_t val;
	int      width;
} Write;

typedef struct Mock {
	Write   writes[kMaxWrites];
	uint32_t count;
} Mock;

static void mockWrite32(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t v) {
	Mock *m = (Mock *)ctx;
	(void)coreAddr;
	if (m->count < kMaxWrites) {
		m->writes[m->count].reg = reg;
		m->writes[m->count].val = v;
		m->writes[m->count].width = 32;
		m->count++;
	}
}

static void mockWrite16(void *ctx, uint32_t coreAddr, uint32_t reg, uint16_t v) {
	Mock *m = (Mock *)ctx;
	(void)coreAddr;
	if (m->count < kMaxWrites) {
		m->writes[m->count].reg = reg;
		m->writes[m->count].val = v;
		m->writes[m->count].width = 16;
		m->count++;
	}
}

static uint32_t mockRead32(void *ctx, uint32_t a, uint32_t r) {
	(void)ctx; (void)a; (void)r; return 0;
}
static uint16_t mockRead16(void *ctx, uint32_t a, uint32_t r) {
	(void)ctx; (void)a; (void)r; return 0;
}
static void mockDelay(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static void mockInit(Mock *m, BcmBus *bus) {
	memset(m, 0, sizeof(*m));
	bus->ctx = m;
	bus->read32 = mockRead32;
	bus->write32 = mockWrite32;
	bus->read16 = mockRead16;
	bus->write16 = mockWrite16;
	bus->delayUs = mockDelay;
}

/* ----------------------------------------------------------- tests --- */

static void testWellFormed(void) {
	/* Two records: a 16-bit write of 0xBEEF to 0x0120, then a 32-bit write of
	 * 0xDEADBEEF to 0x0400. Hand-assembled, big-endian on the wire. */
	static const uint8_t blob[] = {
		0x01, 0x20,             /* offset 0x0120, 16-bit  */
		0xBE, 0xEF,
		0x84, 0x00,             /* offset 0x0400, 32-bit  */
		0xDE, 0xAD, 0xBE, 0xEF
	};
	BcmInitvalsStats st;
	Mock m;
	BcmBus bus;

	printf("initvals: a well-formed blob\n");

	check(BcmInitvalsValidate(blob, sizeof(blob), &st) == kBcmIvOk,
	      "validates");
	check(st.records == 2, "two records");
	check(st.writes16 == 1, "one 16-bit write");
	check(st.writes32 == 1, "one 32-bit write");
	check(st.bytesRead == sizeof(blob), "consumed the whole blob");

	mockInit(&m, &bus);
	check(BcmInitvalsApply(&bus, 0, blob, sizeof(blob), &st) == kBcmIvOk,
	      "applies");
	check(m.count == 2, "two writes reached the bus");
	check(m.writes[0].width == 16, "first is 16-bit");
	check(m.writes[0].reg == 0x0120, "first goes to 0x0120");
	check(m.writes[0].val == 0xBEEF, "first value is 0xBEEF");
	check(m.writes[1].width == 32, "second is 32-bit");
	check(m.writes[1].reg == 0x0400, "second goes to 0x0400");
	check(m.writes[1].val == 0xDEADBEEFUL, "second value is 0xDEADBEEF");
}

static void testTheTopBitIsSizeNotOffset(void) {
	/* 0x8400 must mean "32-bit, offset 0x0400", NOT offset 0x8400. Getting
	 * this backwards would send every 32-bit initial value to an address
	 * outside the core window -- which the offset check would catch, so the
	 * symptom would be "all my blobs are malformed" rather than bad writes.
	 * Still worth pinning, because the diagnosis is not obvious. */
	static const uint8_t blob[] = { 0x84, 0x00, 0x00, 0x00, 0x00, 0x01 };
	Mock m;
	BcmBus bus;
	BcmInitvalsStats st;

	printf("initvals: bit 15 selects width, it is not part of the offset\n");

	mockInit(&m, &bus);
	check(BcmInitvalsApply(&bus, 0, blob, sizeof(blob), &st) == kBcmIvOk,
	      "applies");
	check(m.count == 1, "one write");
	check(m.writes[0].reg == 0x0400, "offset masked to 0x0400");
	check(m.writes[0].width == 32, "and treated as 32-bit");
	check(m.writes[0].val == 1, "value 1");
}

static void testTruncation(void) {
	static const uint8_t headerOnly[] = { 0x01, 0x20 };
	static const uint8_t oddByte[]    = { 0x01, 0x20, 0xBE, 0xEF, 0x01 };
	static const uint8_t short32[]    = { 0x84, 0x00, 0xDE, 0xAD, 0xBE };
	BcmInitvalsStats st;

	printf("initvals: every truncation point is rejected\n");

	check(BcmInitvalsValidate(headerOnly, sizeof(headerOnly), &st)
	          == kBcmIvTruncated, "header with no value");
	check(BcmInitvalsValidate(oddByte, sizeof(oddByte), &st)
	          == kBcmIvTruncated, "trailing single byte");
	check(BcmInitvalsValidate(short32, sizeof(short32), &st)
	          == kBcmIvTruncated, "32-bit record one byte short");
}

static void testBadOffsetBoundary(void) {
	/* 0x0FFF is the last register in the window and must pass; 0x1000 is the
	 * first one outside and must not. An off-by-one here either rejects valid
	 * blobs or writes past the core. */
	static const uint8_t lastOk[]  = { 0x0F, 0xFF, 0x00, 0x01 };
	static const uint8_t firstBad[] = { 0x10, 0x00, 0x00, 0x01 };
	BcmInitvalsStats st;

	printf("initvals: the offset boundary is exactly 0x1000\n");

	check(BcmInitvalsValidate(lastOk, sizeof(lastOk), &st) == kBcmIvOk,
	      "0x0FFF is inside the window");
	check(BcmInitvalsValidate(firstBad, sizeof(firstBad), &st)
	          == kBcmIvBadOffset, "0x1000 is outside it");
	check(st.failOffset == 0x1000, "and the report names the offset");
}

static void testNoPartialApplication(void) {
	/* THE important test. A blob whose first record is fine and whose second
	 * is truncated must produce NO writes at all -- not one. A chip left with
	 * half a set of initial values is in a state nothing documents, and it
	 * would look exactly like a PHY that does not work. */
	static const uint8_t blob[] = {
		0x01, 0x20, 0xBE, 0xEF,   /* good  */
		0x02, 0x00, 0x11          /* truncated */
	};
	Mock m;
	BcmBus bus;
	BcmInitvalsStats st;

	printf("initvals: a bad blob writes nothing at all\n");

	mockInit(&m, &bus);
	check(BcmInitvalsApply(&bus, 0, blob, sizeof(blob), &st) == kBcmIvTruncated,
	      "rejected");
	check(m.count == 0, "and not one write reached the bus");
}

static void testEmptyAndNoBus(void) {
	Mock m;
	BcmBus bus;
	BcmInitvalsStats st;
	static const uint8_t blob[] = { 0x01, 0x20, 0xBE, 0xEF };

	printf("initvals: degenerate inputs\n");

	check(BcmInitvalsValidate(NULL, 0, &st) == kBcmIvTruncated,
	      "a NULL blob is not silently ok");
	check(BcmInitvalsValidate(blob, 0, &st) == kBcmIvOk,
	      "a zero-length blob is vacuously fine");

	mockInit(&m, &bus);
	bus.write32 = NULL;
	check(BcmInitvalsApply(&bus, 0, blob, sizeof(blob), &st) == kBcmIvNoBus,
	      "a bus that cannot write 32 bits is refused up front");
	check(m.count == 0, "with no writes");
}

int main(void) {
	printf("=== initvals ===\n");
	testWellFormed();
	testTheTopBitIsSizeNotOffset();
	testTruncation();
	testBadOffsetBoundary();
	testNoPartialApplication();
	testEmptyAndNoBus();

	printf("\n%d checks, %d failures\n", gChecks, gFails);
	return gFails == 0 ? 0 : 1;
}
