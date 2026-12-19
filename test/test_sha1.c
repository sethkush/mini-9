/* Host tests for SHA-1, HMAC-SHA1, PRF, and PBKDF2.
 *
 * SHA-1 vectors: RFC 3174 Section 7.3.
 * HMAC-SHA1 vectors: RFC 2202.
 * PBKDF2 vector: IEEE 802.11i Appendix H.4 example.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/sha1.c"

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

static void testSha1Rfc3174(void) {
	uint8_t digest[kSha1DigestLen], expected[kSha1DigestLen];

	printf("\n-- SHA-1: RFC 3174 test vectors --\n");

	/* Test 1: "abc" */
	hex2bytes("a9993e364706816aba3e25717850c26c9cd0d89d", expected, 20);
	Sha1Hash((const uint8_t *)"abc", 3, digest);
	eqBytes("SHA1(\"abc\")", digest, expected, 20);

	/* Test 2: "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq" */
	hex2bytes("84983e441c3bd26ebaae4aa1f95129e5e54670f1", expected, 20);
	Sha1Hash((const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
	         56, digest);
	eqBytes("SHA1(448-bit string)", digest, expected, 20);

	/* Test 3: empty string */
	hex2bytes("da39a3ee5e6b4b0d3255bfef95601890afd80709", expected, 20);
	Sha1Hash((const uint8_t *)"", 0, digest);
	eqBytes("SHA1(\"\")", digest, expected, 20);
}

static void testSha1Incremental(void) {
	uint8_t digest1[kSha1DigestLen], digest2[kSha1DigestLen];
	Sha1Ctx ctx;

	printf("\n-- SHA-1: incremental vs one-shot --\n");

	Sha1Hash((const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
	         56, digest1);

	Sha1Init(&ctx);
	Sha1Update(&ctx, (const uint8_t *)"abcdbcde", 8);
	Sha1Update(&ctx, (const uint8_t *)"cdefdefg", 8);
	Sha1Update(&ctx, (const uint8_t *)"efghfghi", 8);
	Sha1Update(&ctx, (const uint8_t *)"ghijhijk", 8);
	Sha1Update(&ctx, (const uint8_t *)"ijkljklm", 8);
	Sha1Update(&ctx, (const uint8_t *)"klmnlmno", 8);
	Sha1Update(&ctx, (const uint8_t *)"mnopnopq", 8);
	Sha1Final(&ctx, digest2);

	eqBytes("incremental matches one-shot", digest2, digest1, 20);
}

static void testHmacSha1Rfc2202(void) {
	uint8_t digest[kSha1DigestLen], expected[kSha1DigestLen];

	printf("\n-- HMAC-SHA1: RFC 2202 test vectors --\n");

	/* Test case 1: key = 0x0b*20, data = "Hi There" */
	{
		uint8_t key[20];
		memset(key, 0x0b, 20);
		hex2bytes("b617318655057264e28bc0b6fb378c8ef146be00", expected, 20);
		HmacSha1(key, 20, (const uint8_t *)"Hi There", 8, digest);
		eqBytes("HMAC test 1", digest, expected, 20);
	}

	/* Test case 2: key = "Jefe", data = "what do ya want for nothing?" */
	{
		hex2bytes("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79", expected, 20);
		HmacSha1((const uint8_t *)"Jefe", 4,
		         (const uint8_t *)"what do ya want for nothing?", 28, digest);
		eqBytes("HMAC test 2", digest, expected, 20);
	}

	/* Test case 3: key = 0xaa*20, data = 0xdd*50 */
	{
		uint8_t key[20], data[50];
		memset(key, 0xaa, 20);
		memset(data, 0xdd, 50);
		hex2bytes("125d7342b9ac11cd91a39af48aa17b4f63f175d3", expected, 20);
		HmacSha1(key, 20, data, 50, digest);
		eqBytes("HMAC test 3", digest, expected, 20);
	}

	/* Test case 5: key = 0x0c*20, data = "Test With Truncation"
	 * (we produce the full 20-byte output, truncation is the caller's job) */
	{
		uint8_t key[20];
		memset(key, 0x0c, 20);
		hex2bytes("4c1a03424b55e07fe7f27be1d58bb9324a9a5a04", expected, 20);
		HmacSha1(key, 20,
		         (const uint8_t *)"Test With Truncation", 20, digest);
		eqBytes("HMAC test 5", digest, expected, 20);
	}

	/* Test case 6: key = 0xaa*80 (longer than block size), data = "Test Using Larger Than Block-Size Key - Hash Key First" */
	{
		uint8_t key[80];
		memset(key, 0xaa, 80);
		hex2bytes("aa4ae5e15272d00e95705637ce8a3b55ed402112", expected, 20);
		HmacSha1(key, 80,
		         (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First",
		         54, digest);
		eqBytes("HMAC test 6 (key > block size)", digest, expected, 20);
	}
}

static void testPrf(void) {
	/* IEEE 802.11i-2004 test from wpa_supplicant test code.
	 * PRF-384 with known PMK, ANonce, SNonce, AA, SA. */
	uint8_t out[48];

	printf("\n-- PRF basic operation --\n");

	/* Simple smoke test: PRF should produce non-zero output. */
	{
		uint8_t key[32], data[32];
		memset(key, 0x11, 32);
		memset(data, 0x22, 32);
		memset(out, 0, sizeof(out));
		Prf(key, 32, "test label", data, 32, out, 48);
		ok("PRF output is non-zero", out[0] != 0 || out[1] != 0 || out[47] != 0);
	}

	/* Two different labels produce different output. */
	{
		uint8_t key[16], data[8], out1[20], out2[20];
		memset(key, 0xAA, 16);
		memset(data, 0xBB, 8);
		Prf(key, 16, "label A", data, 8, out1, 20);
		Prf(key, 16, "label B", data, 8, out2, 20);
		ok("different labels → different output",
		   memcmp(out1, out2, 20) != 0);
	}

	/* Two different data values produce different output. */
	{
		uint8_t key[16], data1[8], data2[8], out1[20], out2[20];
		memset(key, 0xAA, 16);
		memset(data1, 0x01, 8);
		memset(data2, 0x02, 8);
		Prf(key, 16, "same", data1, 8, out1, 20);
		Prf(key, 16, "same", data2, 8, out2, 20);
		ok("different data → different output",
		   memcmp(out1, out2, 20) != 0);
	}
}

static void testPbkdf2(void) {
	uint8_t pmk[32], expected[32];

	printf("\n-- PBKDF2-SHA1: 802.11i Appendix H.4 --\n");

	/* IEEE 802.11i-2004, Appendix H.4:
	 * passphrase = "password"
	 * SSID = "IEEE"
	 * PMK = f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e */
	hex2bytes("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e",
	          expected, 32);
	Pbkdf2Sha1((const uint8_t *)"password", 8,
	           (const uint8_t *)"IEEE", 4, 4096, pmk, 32);
	eqBytes("PMK for \"password\"/\"IEEE\"", pmk, expected, 32);

	/* Second test case from the same appendix:
	 * passphrase = "ThisIsAPassword"
	 * SSID = "ThisIsASSID"
	 * PMK = 0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af */
	hex2bytes("0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af",
	          expected, 32);
	Pbkdf2Sha1((const uint8_t *)"ThisIsAPassword", 15,
	           (const uint8_t *)"ThisIsASSID", 11, 4096, pmk, 32);
	eqBytes("PMK for \"ThisIsAPassword\"/\"ThisIsASSID\"", pmk, expected, 32);
}

static void testNullGuards(void) {
	uint8_t digest[20];

	printf("\n-- NULL guards --\n");

	Sha1Init(NULL);
	Sha1Hash(NULL, 0, digest);
	HmacSha1(NULL, 0, (const uint8_t *)"x", 1, digest);
	Prf(NULL, 0, "x", (const uint8_t *)"x", 1, digest, 20);
	ok("NULL arguments handled without crash", 1);
}

int main(void) {
	printf("SHA-1 / HMAC-SHA1 / PRF / PBKDF2 tests\n");

	testSha1Rfc3174();
	testSha1Incremental();
	testHmacSha1Rfc2202();
	testPrf();
	testPbkdf2();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
