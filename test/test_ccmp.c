/* Host tests for CCMP (802.11i AES-CCM).
 *
 * Tests verify:
 *   1. Encrypt-decrypt round-trip recovers the plaintext
 *   2. The CCMP header has the right PN and ExtIV format
 *   3. The MIC is appended and verified correctly
 *   4. A tampered ciphertext fails MIC verification
 *   5. A tampered MIC fails verification
 *   6. A tampered MAC header fails verification (AAD integrity)
 *   7. The PN is extracted correctly
 *   8. Frames too short to contain CCMP overhead are refused
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/ccmp.c"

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
	printf("FAIL %s:\n  got ", what);
	{ size_t i; for (i = 0; i < n; i++) printf("%02x", ((const uint8_t *)got)[i]); }
	printf("\n  want ");
	{ size_t i; for (i = 0; i < n; i++) printf("%02x", ((const uint8_t *)want)[i]); }
	printf("\n");
	failures++;
}

/* --------------------------------------------------------- fixtures -- */

/* A minimal 24-byte 802.11 data frame header for testing. */
static void buildTestHeader(uint8_t hdr[24]) {
	memset(hdr, 0, 24);
	/* FC: data, to-DS. LE: 0x0108 → 08 01. */
	hdr[0] = 0x08;
	hdr[1] = 0x41;   /* Protected + ToDS */
	/* Addr1 = BSSID */
	hdr[4] = 0xAA; hdr[5] = 0xBB; hdr[6] = 0xCC;
	hdr[7] = 0xDD; hdr[8] = 0xEE; hdr[9] = 0xFF;
	/* Addr2 = SA (transmitter) — used in the nonce */
	hdr[10] = 0x00; hdr[11] = 0x11; hdr[12] = 0x22;
	hdr[13] = 0x33; hdr[14] = 0x44; hdr[15] = 0x55;
	/* Addr3 = DA */
	hdr[16] = 0x66; hdr[17] = 0x77; hdr[18] = 0x88;
	hdr[19] = 0x99; hdr[20] = 0xAA; hdr[21] = 0xBB;
	/* Seq ctrl */
	hdr[22] = 0x10; hdr[23] = 0x00;
}

static const uint8_t kKey[16] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10
};

/* ============================================================ tests == */

static void testRoundTrip(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data[128];
	uint8_t plain[32];
	uint32_t encLen, decLen;
	uint64_t pnOut;

	printf("\n-- CCMP encrypt-decrypt round-trip --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);

	/* Plaintext: 20 bytes of pattern. */
	{ int i; for (i = 0; i < 20; i++) plain[i] = (uint8_t)(0xA0 + i); }
	memcpy(data, plain, 20);

	encLen = CcmpEncrypt(&ctx, hdr, 24, data, sizeof(data), 20,
	                     0x000102030405ULL, 0);
	eqU32("encrypted length is 20 + 8 + 8 = 36", encLen, 36);
	ok("ciphertext differs from plaintext",
	   memcmp(data + kCcmpHeaderLen, plain, 20) != 0);

	/* Decrypt. */
	decLen = CcmpDecrypt(&ctx, hdr, 24, data, encLen, &pnOut);
	eqU32("decrypted length is 20", decLen, 20);
	eqBytes("plaintext recovered", data, plain, 20);
	ok("PN extracted correctly",
	   pnOut == 0x000102030405ULL);
}

static void testCcmpHeader(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data[128];
	uint32_t encLen;

	printf("\n-- CCMP header format --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);
	memset(data, 0x42, 10);

	encLen = CcmpEncrypt(&ctx, hdr, 24, data, sizeof(data), 10,
	                     0x0A0B0C0D0E0FULL, 2);
	ok("encrypted", encLen > 0);

	/* CCMP header: PN0, PN1, reserved, KeyID|ExtIV, PN2-PN5.
	 * PN = 0x0A0B0C0D0E0F:
	 *   PN0 = 0x0F, PN1 = 0x0E, PN2 = 0x0D, PN3 = 0x0C, PN4 = 0x0B, PN5 = 0x0A */
	eqU32("PN0 (LSB)", data[0], 0x0F);
	eqU32("PN1", data[1], 0x0E);
	eqU32("reserved is 0", data[2], 0x00);
	/* KeyID in bits 6-7, ExtIV in bit 5. KeyId=2 → 0x80 | 0x20 = 0xA0. */
	eqU32("KeyID|ExtIV", data[3], 0xA0);
	eqU32("PN2", data[4], 0x0D);
	eqU32("PN3", data[5], 0x0C);
	eqU32("PN4", data[6], 0x0B);
	eqU32("PN5 (MSB)", data[7], 0x0A);
}

static void testMicFailure(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data[128];
	uint32_t encLen, decLen;

	printf("\n-- MIC verification --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);
	memset(data, 0x55, 16);

	encLen = CcmpEncrypt(&ctx, hdr, 24, data, sizeof(data), 16,
	                     1, 0);

	/* Tamper with the ciphertext. */
	{
		uint8_t tampered[128];
		memcpy(tampered, data, encLen);
		tampered[kCcmpHeaderLen + 5] ^= 0x01;
		decLen = CcmpDecrypt(&ctx, hdr, 24, tampered, encLen, NULL);
		eqU32("tampered ciphertext → decrypt fails", decLen, 0);
	}

	/* Tamper with the MIC. */
	{
		uint8_t tampered[128];
		memcpy(tampered, data, encLen);
		tampered[encLen - 1] ^= 0x01;
		decLen = CcmpDecrypt(&ctx, hdr, 24, tampered, encLen, NULL);
		eqU32("tampered MIC → decrypt fails", decLen, 0);
	}

	/* Tamper with the MAC header (AAD integrity). Must copy data because
	 * CcmpDecrypt modifies it in place (CTR decryption) even when the MIC
	 * fails — the caller's buffer is destroyed. */
	{
		uint8_t tampered_hdr[24];
		uint8_t tampered_data[128];
		memcpy(tampered_hdr, hdr, 24);
		memcpy(tampered_data, data, encLen);
		tampered_hdr[4] ^= 0x01;   /* change addr1 */
		decLen = CcmpDecrypt(&ctx, tampered_hdr, 24, tampered_data, encLen, NULL);
		eqU32("tampered MAC header → decrypt fails", decLen, 0);
	}

	/* Untampered should still work (verify our test data is good). */
	{
		uint8_t good[128];
		memcpy(good, data, encLen);
		decLen = CcmpDecrypt(&ctx, hdr, 24, good, encLen, NULL);
		eqU32("untampered → decrypt succeeds", decLen, 16);
	}
}

static void testDifferentPNs(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data1[128], data2[128];
	uint32_t enc1, enc2;

	printf("\n-- different PNs produce different ciphertext --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);
	memset(data1, 0x77, 8);
	memcpy(data2, data1, 8);

	enc1 = CcmpEncrypt(&ctx, hdr, 24, data1, sizeof(data1), 8, 1, 0);
	enc2 = CcmpEncrypt(&ctx, hdr, 24, data2, sizeof(data2), 8, 2, 0);

	ok("same plaintext, different PN → different ciphertext",
	   memcmp(data1 + kCcmpHeaderLen, data2 + kCcmpHeaderLen, 8) != 0);
	(void)enc1; (void)enc2;
}

static void testRefusals(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data[128];

	printf("\n-- refusals --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);

	ok("NULL ctx refused (encrypt)",
	   CcmpEncrypt(NULL, hdr, 24, data, 128, 10, 1, 0) == 0);
	ok("NULL hdr refused (encrypt)",
	   CcmpEncrypt(&ctx, NULL, 24, data, 128, 10, 1, 0) == 0);
	ok("short header refused (encrypt)",
	   CcmpEncrypt(&ctx, hdr, 23, data, 128, 10, 1, 0) == 0);
	ok("buffer too small refused",
	   CcmpEncrypt(&ctx, hdr, 24, data, 10, 10, 1, 0) == 0);

	ok("NULL ctx refused (decrypt)",
	   CcmpDecrypt(NULL, hdr, 24, data, 32, NULL) == 0);
	ok("too-short data refused (decrypt)",
	   CcmpDecrypt(&ctx, hdr, 24, data, 15, NULL) == 0);
}

static void testEmptyPayload(void) {
	AesCtx ctx;
	uint8_t hdr[24];
	uint8_t data[32];
	uint32_t encLen, decLen;

	printf("\n-- zero-length payload --\n");

	AesSetKey(&ctx, kKey);
	buildTestHeader(hdr);

	encLen = CcmpEncrypt(&ctx, hdr, 24, data, sizeof(data), 0, 1, 0);
	eqU32("encrypted length is 0 + 8 + 8 = 16", encLen, 16);

	decLen = CcmpDecrypt(&ctx, hdr, 24, data, encLen, NULL);
	eqU32("decrypted length is 0", decLen, 0);
}

int main(void) {
	printf("CCMP (AES-CCM for 802.11) tests\n");

	testRoundTrip();
	testCcmpHeader();
	testMicFailure();
	testDifferentPNs();
	testRefusals();
	testEmptyPayload();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
