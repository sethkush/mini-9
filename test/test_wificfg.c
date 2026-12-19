/* Host tests for the WifiCfg configuration persistence module. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/wificfg.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void testInit(void) {
	WifiCfg cfg;
	static const uint8_t ssid[] = "MyNetwork";
	static const uint8_t pmk[32] = {
		0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
		0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,0x10,
		0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,
		0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F,0x20
	};

	printf("\n-- init --\n");

	WifiCfgInit(&cfg, ssid, 9, pmk, 1);
	eqU32("magic", cfg.magic, kWifiCfgMagic);
	eqU32("version", cfg.version, kWifiCfgVersion);
	eqU32("ssidLen", cfg.ssidLen, 9);
	ok("ssid matches", memcmp(cfg.ssid, ssid, 9) == 0);
	ok("pmk matches", memcmp(cfg.pmk, pmk, 32) == 0);
	eqU32("autoConnect", cfg.autoConnect, 1);
	ok("valid", WifiCfgValid(&cfg));
}

static void testInitClamps(void) {
	WifiCfg cfg;
	uint8_t longSsid[64];

	printf("\n-- init clamps SSID length --\n");

	memset(longSsid, 'A', sizeof(longSsid));
	WifiCfgInit(&cfg, longSsid, 64, NULL, 0);
	eqU32("ssidLen clamped", cfg.ssidLen, kWifiCfgSsidMax);
	ok("valid", WifiCfgValid(&cfg));
}

static void testInitNulls(void) {
	WifiCfg cfg;

	printf("\n-- init with NULLs --\n");

	WifiCfgInit(&cfg, NULL, 0, NULL, 0);
	eqU32("ssidLen is 0", cfg.ssidLen, 0);
	eqU32("autoConnect is 0", cfg.autoConnect, 0);
	ok("valid", WifiCfgValid(&cfg));

	WifiCfgInit(NULL, NULL, 0, NULL, 0);
	ok("NULL cfg doesn't crash", 1);
}

static void testValid(void) {
	WifiCfg cfg;

	printf("\n-- validation --\n");

	ok("NULL is invalid", !WifiCfgValid(NULL));

	WifiCfgInit(&cfg, NULL, 0, NULL, 0);
	ok("freshly inited is valid", WifiCfgValid(&cfg));

	cfg.magic = 0;
	ok("bad magic is invalid", !WifiCfgValid(&cfg));

	WifiCfgInit(&cfg, NULL, 0, NULL, 0);
	cfg.version = 99;
	ok("bad version is invalid", !WifiCfgValid(&cfg));

	WifiCfgInit(&cfg, NULL, 0, NULL, 0);
	cfg.ssidLen = kWifiCfgSsidMax + 1;
	ok("oversized ssidLen is invalid", !WifiCfgValid(&cfg));
}

static void testRoundTrip(void) {
	WifiCfg orig, loaded;
	static const uint8_t ssid[] = "TestSSID";
	static const uint8_t pmk[32] = {
		0xDE,0xAD,0xBE,0xEF,0xCA,0xFE,0xBA,0xBE,
		0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
		0xFE,0xDC,0xBA,0x98,0x76,0x54,0x32,0x10,
		0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77
	};

	printf("\n-- binary round trip --\n");

	WifiCfgInit(&orig, ssid, 8, pmk, 1);
	memcpy(&loaded, &orig, sizeof(WifiCfg));

	ok("round-trip is valid", WifiCfgValid(&loaded));
	eqU32("magic survives", loaded.magic, kWifiCfgMagic);
	eqU32("ssidLen survives", loaded.ssidLen, 8);
	ok("ssid survives", memcmp(loaded.ssid, ssid, 8) == 0);
	ok("pmk survives", memcmp(loaded.pmk, pmk, 32) == 0);
	eqU32("autoConnect survives", loaded.autoConnect, 1);
}

static void testStructSize(void) {
	printf("\n-- struct size --\n");

	ok("WifiCfg fits in 76 bytes", sizeof(WifiCfg) <= 76);
	eqU32("autoConnect at offset 70", (unsigned long)__builtin_offsetof(WifiCfg, autoConnect), 70);
}

int main(void) {
	printf("WifiCfg configuration persistence tests\n");

	testInit();
	testInitClamps();
	testInitNulls();
	testValid();
	testRoundTrip();
	testStructSize();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
