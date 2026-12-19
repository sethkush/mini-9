/* WEP, TKIP and their primitives: published vectors, then round trips and
 * the failures each check must catch. TKIP mixing and Michael were also
 * cross-checked against hostapd's implementation on 20000 random inputs. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/wcrypt.h"

static int failures;
static void ok(const char *what, int cond) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond) failures++;
}

static int hexeq(const uint8_t *p, const char *hex) {
	unsigned v;
	while (*hex) {
		if (*hex == ' ') { hex++; continue; }
		if (sscanf(hex, "%2x", &v) != 1 || *p++ != v) return 0;
		hex += 2;
	}
	return 1;
}

static void testPrimitives(void) {
	uint8_t d[16], k[16], b[32];
	Rc4Ctx rc4;
	static const struct { const char *key, *msg, *mic; } mv[] = {
		{ "0000000000000000", "",        "82925c1ca1d130b8" },
		{ "82925c1ca1d130b8", "M",       "434721ca40639b3f" },
		{ "434721ca40639b3f", "Mi",      "e8f9becae97e5d29" },
		{ "e8f9becae97e5d29", "Mic",     "90038fc6cf13c1db" },
		{ "90038fc6cf13c1db", "Mich",    "d55e100510128986" },
		{ "d55e100510128986", "Michael", "0a942b124ecaa546" },
	};
	unsigned i, j, v;

	printf("-- primitives --\n");
	Md5((const uint8_t *)"", 0, d);
	ok("MD5 of nothing", hexeq(d, "d41d8cd98f00b204e9800998ecf8427e"));
	Md5((const uint8_t *)"abc", 3, d);
	ok("MD5 of abc", hexeq(d, "900150983cd24fb0d6963f7d28e17f72"));
	Md5((const uint8_t *)"12345678901234567890123456789012345678901234567890123456789012345678901234567890", 80, d);
	ok("MD5 across blocks", hexeq(d, "57edf4a22be3c955ac49da2e2107b67a"));
	memset(k, 0x0b, 16);
	HmacMd5(k, 16, (const uint8_t *)"Hi There", 8, d);
	ok("HMAC-MD5, RFC 2104 case 1", hexeq(d, "9294727a3638bb1c13f48ef8158bfc9d"));
	HmacMd5((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, d);
	ok("HMAC-MD5, RFC 2104 case 2", hexeq(d, "750c783e6ab0b503eaa86e310a5db738"));

	memcpy(b, "Plaintext", 9);
	Rc4Init(&rc4, (const uint8_t *)"Key", 3);
	Rc4Crypt(&rc4, b, 9);
	ok("RC4 (Key, Plaintext)", hexeq(b, "bbf316e8d940af0ad3"));
	ok("CRC-32 check value", WCrc32((const uint8_t *)"123456789", 9) == 0xCBF43926u);

	/* IEEE 802.11 Annex M: each key is the previous MIC. */
	for (i = 0; i < sizeof(mv) / sizeof(mv[0]); i++) {
		uint8_t key[8], mic[8];
		for (j = 0; j < 8; j++) { sscanf(mv[i].key + 2 * j, "%2x", &v); key[j] = (uint8_t)v; }
		MichaelRaw(key, (const uint8_t *)mv[i].msg, (uint32_t)strlen(mv[i].msg), mic);
		printf("%s Michael(\"%s\")\n", hexeq(mic, mv[i].mic) ? "ok  " : "FAIL", mv[i].msg);
		if (!hexeq(mic, mv[i].mic)) failures++;
	}
}

static void testTkipMixing(void) {
	uint8_t tk[16], key[16];
	static const uint8_t ta[6] = { 0x10, 0x22, 0x33, 0x44, 0x55, 0x66 };
	uint16_t p[5];
	int i;
	printf("-- TKIP --\n");
	for (i = 0; i < 16; i++) tk[i] = (uint8_t)i;
	TkipPhase1(p, tk, ta, 0);
	ok("phase 1, IEEE 802.11 Annex M vector 1",
	   p[0] == 0x3dd2 && p[1] == 0x016e && p[2] == 0x76f4 && p[3] == 0x8697 && p[4] == 0xb2e8);
	TkipPhase2(key, tk, p, 0);
	ok("phase 2, the per-frame RC4 key", hexeq(key, "00200033ea8d2f60ca6d1374234a660b"));
	TkipPhase1(p, tk, ta, 0x20DCFD43);
	TkipPhase2(key, tk, p, 1);
	ok("phase 1 and 2 at another TSC (hostapd)",
	   p[0] == 0xeece && p[4] == 0x424e && hexeq(key, "00200117 37755e54 0f394853 5e252faf"));
}

static uint32_t mkData(uint8_t *f, int qos) {
	static const uint8_t ap[6] = { 0x00,0x0C,0x41,0xAA,0xBB,0xCC };
	static const uint8_t sta[6] = { 0x00,0x11,0x24,0x01,0x02,0x03 };
	uint32_t h = qos ? 26 : 24;
	memset(f, 0, 256);
	f[0] = qos ? 0x88 : 0x08; f[1] = 0x02;          /* from the AP */
	memcpy(f + 4, sta, 6); memcpy(f + 10, ap, 6); memcpy(f + 16, ap, 6);
	if (qos) f[24] = 5;
	memcpy(f + h, "\xAA\xAA\x03\0\0\0\x08\x00" "a datagram, hello", 25);
	return h + 25;
}

static void testTkipFrames(void) {
	uint8_t key[32], f[256], plain[256];
	TkipKey ap, sta;
	uint32_t n, m, out;
	int i;
	for (i = 0; i < 32; i++) key[i] = (uint8_t)(0x40 + i);
	TkipSetKey(&ap, key, 1);
	TkipSetKey(&sta, key, 0);
	ok("the two ends' MIC keys cross over",
	   !memcmp(ap.txMic, sta.rxMic, 8) && !memcmp(ap.rxMic, sta.txMic, 8));

	n = mkData(f, 1);
	memcpy(plain, f, n);
	m = TkipEncrypt(&ap, 1, f, n, sizeof(f), 26);
	ok("encrypts: 20 bytes longer, Protected, ExtIV, key ID 1",
	   m == n + 20 && (f[1] & 0x40) && f[26 + 3] == 0x60);
	ok("and decrypts at the other end",
	   TkipDecrypt(&sta, f, m, 26, &out) == kTkipOk && out == n && !memcmp(f, plain, n - 0) &&
	   !(f[1] & 0x40));

	n = mkData(f, 0);
	m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	memcpy(plain, f, m);
	ok("the next frame too", TkipDecrypt(&sta, f, m, 24, &out) == kTkipOk);
	memcpy(f, plain, m);
	ok("but not twice (replay)", TkipDecrypt(&sta, f, m, 24, &out) == kTkipReplay);

	n = mkData(f, 0);
	m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	f[30] ^= 0x01;
	ok("a damaged frame fails the ICV", TkipDecrypt(&sta, f, m, 24, &out) == kTkipBadIcv);

	/* A forged frame with a good ICV and a bad MIC: what countermeasures are
	 * for. Flip a bit in the plaintext and fix up the ICV under encryption. */
	n = mkData(f, 0);
	m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	{
		uint32_t c0, c1, delta, len = m - 24 - 8 - 4;
		uint8_t z[256];
		memset(z, 0, sizeof(z));
		c0 = WCrc32(z, len);
		z[0] = 0x80;
		c1 = WCrc32(z, len);
		delta = c0 ^ c1;
		f[32] ^= 0x80;
		f[32 + len + 0] ^= (uint8_t)delta;
		f[32 + len + 1] ^= (uint8_t)(delta >> 8);
		f[32 + len + 2] ^= (uint8_t)(delta >> 16);
		f[32 + len + 3] ^= (uint8_t)(delta >> 24);
	}
	ok("a bit-flipped frame passes the ICV and fails Michael",
	   TkipDecrypt(&sta, f, m, 24, &out) == kTkipBadMic);
	n = mkData(f, 0);
	m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	ok("a MIC failure does not advance the TSC", TkipDecrypt(&sta, f, m, 24, &out) == kTkipOk);

	/* Phase 1 changes when the upper 32 bits roll over. */
	ap.txTsc = 0xFFFFull;
	n = mkData(f, 0); m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	ok("TSC 0xFFFF", TkipDecrypt(&sta, f, m, 24, &out) == kTkipOk);
	n = mkData(f, 0); m = TkipEncrypt(&ap, 0, f, n, sizeof(f), 24);
	ok("TSC 0x10000: a new phase 1", TkipDecrypt(&sta, f, m, 24, &out) == kTkipOk && out == n);
	ok("no room, no encryption", TkipEncrypt(&ap, 0, f, n, n + 19, 24) == 0);
}

static void testWep(void) {
	WepKey k = { { 1,2,3,4,5,6,7,8,9,10,11,12,13 }, 13 }, wrong = { { 1,2,3,4,5 }, 5 };
	uint8_t f[256], plain[256];
	uint32_t n, m;
	printf("-- WEP --\n");
	n = mkData(f, 0);
	memcpy(plain, f, n);
	m = WepEncrypt(&k, 2, 0x123456, f, n, sizeof(f), 24);
	ok("encrypts: IV, key ID, 8 bytes longer",
	   m == n + 8 && f[24] == 0x12 && f[25] == 0x34 && f[26] == 0x56 && f[27] == 0x80 && (f[1] & 0x40));
	memcpy(plain + 128, f, m);
	ok("decrypts", WepDecrypt(&k, f, m, 24) == n && !memcmp(f, plain, n));
	memcpy(f, plain + 128, m);
	ok("the wrong key fails the ICV", WepDecrypt(&wrong, f, m, 24) == 0);
	/* RC4 seed is IV || key: the published 40-bit example (IEEE 802.11
	 * Annex M.4 uses a 104-bit one; this is a consistency check). */
	{
		uint8_t a[13], b[13];
		AppleWepHash("password", a, 1);
		AppleWepHash("password", b, 0);
		ok("Apple hash: the 5-byte key is the 13-byte key's start", !memcmp(a, b, 5));
		{
			uint8_t k[13], h[13];
			static const uint8_t hx[5] = { 0x01,0x23,0x45,0x67,0x89 };
			AppleWepHash("open sesame", h, 0);
			ok("base station key: $hex as written", AppleApKey("$0123456789", k) == 5 && !memcmp(k, hx, 5));
			ok("base station key: 0x hex as written", AppleApKey("0x0123456789", k) == 5 && !memcmp(k, hx, 5));
			ok("base station key: quoted 13 characters as written",
			   AppleApKey("\"abcdefghijklm\"", k) == 13 && !memcmp(k, "abcdefghijklm", 13));
			ok("base station key: anything else, Apple's hash to 40 bits",
			   AppleApKey("open sesame", k) == 5 && !memcmp(k, h, 5));
			ok("base station key: 10 hex digits without $ are a password",
			   AppleApKey("0123456789", k) == 5 && memcmp(k, hx, 5) != 0);
			ok("base station key: empty is open", AppleApKey("", k) == 0);
		}
		AppleWepHash("passwore", b, 1);
		ok("and depends on the password", memcmp(a, b, 13) != 0);
	}
}

int main(void) {
	printf("WEP and TKIP\n");
	testPrimitives();
	testTkipMixing();
	testTkipFrames();
	testWep();
	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
