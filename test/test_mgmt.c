/* Host tests for 802.11 management frame parsing.
 *
 * Every frame below is built by hand from the IEEE 802.11-2007 spec, NOT from
 * the constants in mgmt.h or ether.h. A test that agrees with the code by
 * construction is a test that passes when both are wrong in the same way.
 *
 * The beacon frame layout, field by field:
 *
 *   MAC header (24 bytes):
 *     0  frame control (2, LE)    2  duration (2, LE)
 *     4  addr1 / DA (6)          10  addr2 / SA (6)
 *    16  addr3 / BSSID (6)       22  sequence control (2, LE)
 *
 *   Body:
 *    24  timestamp (8, LE)
 *    32  beacon interval (2, LE)
 *    34  capability info (2, LE)
 *    36  information elements (tag, length, data)...
 *
 * Frame control for a beacon:
 *   version=0, type=0 (management), subtype=8 (beacon)
 *   bits: 0000 1000 0000 0000 = 0x0080 (LE on wire: 80 00)
 *
 * Frame control for a probe response:
 *   version=0, type=0 (management), subtype=5
 *   bits: 0000 0101 0000 0000 = 0x0050 (LE on wire: 50 00)
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/mgmt.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void eqHex(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (0x%lx)\n", what, got);
	else { printf("FAIL %s: got 0x%lx want 0x%lx\n", what, got, want); failures++; }
}

static void eqBytes(const char *what, const void *got, const void *want,
                    size_t n) {
	if (memcmp(got, want, n) == 0) { printf("ok   %s\n", what); return; }
	printf("FAIL %s: got", what);
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)got)[i]); }
	printf(" want");
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)want)[i]); }
	printf("\n");
	failures++;
}

/* --------------------------------------------------------- fixtures -- */

static const uint8_t kBssid[6] = { 0x00, 0x1A, 0x2B, 0x3C, 0x4D, 0x5E };

/* Build a minimal beacon frame with just the fixed fields and SSID IE.
 * Returns the total frame length. */
static uint32_t buildBeacon(uint8_t *buf, uint32_t cap,
                            const char *ssid, uint8_t channel) {
	uint32_t pos = 0;
	uint8_t ssidLen = (uint8_t)(ssid ? strlen(ssid) : 0);

	if (cap < 64) return 0;
	memset(buf, 0, cap);

	/* Frame control: beacon = subtype 8, type 0 (mgmt), version 0.
	 * FC word = 0x0080, little-endian on wire. */
	buf[pos++] = 0x80;
	buf[pos++] = 0x00;

	/* Duration. */
	buf[pos++] = 0x00;
	buf[pos++] = 0x00;

	/* Addr1 = DA = broadcast. */
	memcpy(buf + pos, kBroadcast, 6);
	pos += 6;

	/* Addr2 = SA = BSSID. */
	memcpy(buf + pos, kBssid, 6);
	pos += 6;

	/* Addr3 = BSSID. */
	memcpy(buf + pos, kBssid, 6);
	pos += 6;

	/* Sequence control. */
	buf[pos++] = 0x10;
	buf[pos++] = 0x00;

	/* --- body: fixed fields --- */

	/* Timestamp: 0x0102030405060708 LE. */
	buf[pos++] = 0x08; buf[pos++] = 0x07; buf[pos++] = 0x06; buf[pos++] = 0x05;
	buf[pos++] = 0x04; buf[pos++] = 0x03; buf[pos++] = 0x02; buf[pos++] = 0x01;

	/* Beacon interval: 100 TU = 0x0064 LE. */
	buf[pos++] = 0x64;
	buf[pos++] = 0x00;

	/* Capability: ESS + privacy + short preamble + short slot time
	 * = 0x0001 | 0x0010 | 0x0020 | 0x0400 = 0x0431 LE. */
	buf[pos++] = 0x31;
	buf[pos++] = 0x04;

	/* --- IEs --- */

	/* SSID (tag 0). */
	buf[pos++] = 0;
	buf[pos++] = ssidLen;
	if (ssid) { memcpy(buf + pos, ssid, ssidLen); pos += ssidLen; }

	/* DS Parameter Set (tag 3). */
	buf[pos++] = 3;
	buf[pos++] = 1;
	buf[pos++] = channel;

	/* Supported Rates (tag 1): 1, 2, 5.5, 11, 6, 9, 12, 18 Mbit/s.
	 * In 500 kbps units: 2, 4, 11, 22, 12, 18, 24, 36.
	 * BSS-basic bit (0x80) set on 1, 2, 5.5, 11. */
	buf[pos++] = 1;
	buf[pos++] = 8;
	buf[pos++] = 0x82;   /* 1 Mbit/s, basic */
	buf[pos++] = 0x84;   /* 2 Mbit/s, basic */
	buf[pos++] = 0x8B;   /* 5.5 Mbit/s, basic */
	buf[pos++] = 0x96;   /* 11 Mbit/s, basic */
	buf[pos++] = 0x0C;   /* 6 Mbit/s */
	buf[pos++] = 0x12;   /* 9 Mbit/s */
	buf[pos++] = 0x18;   /* 12 Mbit/s */
	buf[pos++] = 0x24;   /* 18 Mbit/s */

	/* Extended Supported Rates (tag 50): 24, 36, 48, 54. */
	buf[pos++] = 50;
	buf[pos++] = 4;
	buf[pos++] = 0x30;   /* 24 Mbit/s */
	buf[pos++] = 0x48;   /* 36 Mbit/s */
	buf[pos++] = 0x60;   /* 48 Mbit/s */
	buf[pos++] = 0x6C;   /* 54 Mbit/s */

	return pos;
}

/* Append an RSN IE (WPA2-PSK with CCMP) at `pos`. Returns new pos. */
static uint32_t appendRsnIe(uint8_t *buf, uint32_t pos) {
	uint32_t start;

	buf[pos++] = 48;     /* RSN tag */
	start = pos;
	buf[pos++] = 0;      /* length placeholder */

	/* Version 1, LE. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* Group cipher: 00:0F:AC CCMP (type 4). */
	buf[pos++] = 0x00; buf[pos++] = 0x0F; buf[pos++] = 0xAC; buf[pos++] = 0x04;

	/* Pairwise count 1, LE. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* Pairwise cipher: 00:0F:AC CCMP. */
	buf[pos++] = 0x00; buf[pos++] = 0x0F; buf[pos++] = 0xAC; buf[pos++] = 0x04;

	/* AKM count 1, LE. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* AKM: 00:0F:AC PSK (type 2). */
	buf[pos++] = 0x00; buf[pos++] = 0x0F; buf[pos++] = 0xAC; buf[pos++] = 0x02;

	/* RSN capabilities: 0x000C (MFPC + MFPR, arbitrary but nonzero). */
	buf[pos++] = 0x0C;
	buf[pos++] = 0x00;

	buf[start] = (uint8_t)(pos - start - 1);

	return pos;
}

/* Append a WPA IE (WPA-PSK with TKIP) at `pos`. Returns new pos. */
static uint32_t appendWpaIe(uint8_t *buf, uint32_t pos) {
	uint32_t start;

	buf[pos++] = 221;    /* Vendor-specific tag */
	start = pos;
	buf[pos++] = 0;      /* length placeholder */

	/* WPA OUI + type: 00:50:F2:01 */
	buf[pos++] = 0x00; buf[pos++] = 0x50; buf[pos++] = 0xF2; buf[pos++] = 0x01;

	/* Version 1, LE. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* Group cipher: 00:50:F2 TKIP (type 2). */
	buf[pos++] = 0x00; buf[pos++] = 0x50; buf[pos++] = 0xF2; buf[pos++] = 0x02;

	/* Pairwise count 1. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* Pairwise cipher: 00:50:F2 TKIP. */
	buf[pos++] = 0x00; buf[pos++] = 0x50; buf[pos++] = 0xF2; buf[pos++] = 0x02;

	/* AKM count 1. */
	buf[pos++] = 0x01;
	buf[pos++] = 0x00;

	/* AKM: 00:50:F2 PSK (type 2). */
	buf[pos++] = 0x00; buf[pos++] = 0x50; buf[pos++] = 0xF2; buf[pos++] = 0x02;

	buf[start] = (uint8_t)(pos - start - 1);

	return pos;
}

/* ============================================================ tests == */

static void testBeaconFixedFields(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- beacon fixed fields --\n");

	len = buildBeacon(f, sizeof(f), "TestNet", 6);
	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));

	eqU32("subtype is beacon (8)", bss.subtype, 8);
	eqBytes("BSSID extracted", bss.bssid, kBssid, 6);
	eqBytes("source address extracted", bss.srcAddr, kBssid, 6);

	/* Timestamp was written LE as 0x0102030405060708 — the raw bytes should
	 * be 08 07 06 05 04 03 02 01 in the struct (stored raw, not decoded). */
	eqBytes("timestamp stored raw",
	        bss.timestamp, "\x08\x07\x06\x05\x04\x03\x02\x01", 8);

	eqU32("beacon interval is 100 TU", bss.beaconInterval, 100);
	eqHex("capability info is 0x0431", bss.capabilityInfo, 0x0431);

	ok("ESS is set", bss.ess == 1);
	ok("IBSS is not set", bss.ibss == 0);
	ok("privacy is set", bss.privacy == 1);
	ok("short preamble is set", bss.shortPreamble == 1);
	ok("short slot time is set", bss.shortSlotTime == 1);
}

static void testSsid(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- SSID extraction --\n");

	/* Normal SSID. */
	len = buildBeacon(f, sizeof(f), "MyNetwork", 1);
	BcmMgmtParseBss(f, len, &bss);
	eqU32("SSID length is 9", bss.ssidLen, 9);
	ok("SSID content matches", memcmp(bss.ssid, "MyNetwork", 9) == 0);
	ok("not hidden", bss.ssidHidden == 0);

	/* Empty SSID (hidden network, method 1). */
	len = buildBeacon(f, sizeof(f), "", 1);
	BcmMgmtParseBss(f, len, &bss);
	eqU32("empty SSID length is 0", bss.ssidLen, 0);
	ok("empty SSID is hidden", bss.ssidHidden == 1);

	/* Zero-padded SSID (hidden network, method 2): build manually. */
	len = buildBeacon(f, sizeof(f), "x", 1);
	BcmMgmtParseBss(f, len, &bss);
	/* Now patch the SSID IE to be 5 zero bytes. The SSID IE starts at
	 * offset 36 (after fixed fields). */
	{
		uint32_t len2;
		uint8_t g[256];
		uint32_t pos;

		memset(g, 0, sizeof(g));
		memcpy(g, f, 36);   /* header + fixed fields */
		pos = 36;

		g[pos++] = 0;       /* SSID tag */
		g[pos++] = 5;       /* 5 zero bytes */
		g[pos++] = 0; g[pos++] = 0; g[pos++] = 0; g[pos++] = 0; g[pos++] = 0;

		/* DS params. */
		g[pos++] = 3;
		g[pos++] = 1;
		g[pos++] = 1;

		len2 = pos;
		BcmMgmtParseBss(g, len2, &bss);
		eqU32("all-zero SSID length is 5", bss.ssidLen, 5);
		ok("all-zero SSID is hidden", bss.ssidHidden == 1);
	}
}

static void testChannel(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- channel from DS Parameter Set --\n");

	len = buildBeacon(f, sizeof(f), "ch11", 11);
	BcmMgmtParseBss(f, len, &bss);
	eqU32("channel is 11", bss.channel, 11);

	len = buildBeacon(f, sizeof(f), "ch1", 1);
	BcmMgmtParseBss(f, len, &bss);
	eqU32("channel is 1", bss.channel, 1);
}

static void testRates(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- supported rates --\n");

	len = buildBeacon(f, sizeof(f), "rates", 6);
	BcmMgmtParseBss(f, len, &bss);

	/* 8 from Supported Rates + 4 from Extended Supported Rates. */
	eqU32("rate count is 12", bss.rateCount, 12);

	/* BSS-basic bit must be stripped. The fixture has 0x82 for 1 Mbit/s;
	 * the parsed rate must be 2 (500 kbps units). */
	eqU32("rate 0 is 1 Mbit/s (2 units)", bss.rates[0], 2);
	eqU32("rate 1 is 2 Mbit/s (4 units)", bss.rates[1], 4);
	eqU32("rate 2 is 5.5 Mbit/s (11 units)", bss.rates[2], 11);
	eqU32("rate 3 is 11 Mbit/s (22 units)", bss.rates[3], 22);
	eqU32("rate 4 is 6 Mbit/s (12 units)", bss.rates[4], 12);
	eqU32("rate 5 is 9 Mbit/s (18 units)", bss.rates[5], 18);
	eqU32("rate 6 is 12 Mbit/s (24 units)", bss.rates[6], 24);
	eqU32("rate 7 is 18 Mbit/s (36 units)", bss.rates[7], 36);
	eqU32("rate 8 is 24 Mbit/s (48 units)", bss.rates[8], 48);
	eqU32("rate 9 is 36 Mbit/s (72 units)", bss.rates[9], 72);
	eqU32("rate 10 is 48 Mbit/s (96 units)", bss.rates[10], 96);
	eqU32("rate 11 is 54 Mbit/s (108 units)", bss.rates[11], 108);
}

static void testRsnIe(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- RSN IE (WPA2) --\n");

	len = buildBeacon(f, sizeof(f), "secure", 6);
	len = appendRsnIe(f, len);
	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));

	ok("RSN is present", bss.rsn.present == 1);
	eqU32("RSN version is 1", bss.rsn.version, 1);

	/* Group cipher: 00:0F:AC:04 = CCMP. As a big-endian uint32: 0x000FAC04. */
	eqHex("RSN group cipher is CCMP", bss.rsn.groupCipher, 0x000FAC04UL);

	eqU32("RSN pairwise count is 1", bss.rsn.pairwiseCount, 1);
	eqHex("RSN pairwise cipher is CCMP", bss.rsn.pairwiseCipher, 0x000FAC04UL);

	eqU32("RSN AKM count is 1", bss.rsn.akmCount, 1);
	eqHex("RSN AKM is PSK", bss.rsn.akmSuite, 0x000FAC02UL);

	eqHex("RSN capabilities is 0x000C", bss.rsn.capabilities, 0x000CUL);

	ok("WPA is not present", bss.wpa.present == 0);

	/* Name lookups. */
	ok("cipher name is CCMP",
	   strcmp(BcmMgmtCipherName(0x000FAC04UL), "CCMP") == 0);
	ok("AKM name is PSK",
	   strcmp(BcmMgmtAkmName(0x000FAC02UL), "PSK") == 0);
}

static void testWpaIe(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- WPA IE --\n");

	len = buildBeacon(f, sizeof(f), "oldwpa", 6);
	len = appendWpaIe(f, len);
	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));

	ok("WPA is present", bss.wpa.present == 1);
	eqU32("WPA version is 1", bss.wpa.version, 1);
	eqHex("WPA group cipher is TKIP", bss.wpa.groupCipher, 0x0050F202UL);
	eqU32("WPA pairwise count is 1", bss.wpa.pairwiseCount, 1);
	eqHex("WPA pairwise cipher is TKIP", bss.wpa.pairwiseCipher, 0x0050F202UL);
	eqU32("WPA AKM count is 1", bss.wpa.akmCount, 1);
	eqHex("WPA AKM is PSK", bss.wpa.akmSuite, 0x0050F202UL);

	ok("RSN is not present", bss.rsn.present == 0);

	ok("cipher name is TKIP",
	   strcmp(BcmMgmtCipherName(0x0050F202UL), "TKIP") == 0);
}

static void testBothSecurityIes(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- both RSN and WPA (mixed mode) --\n");

	len = buildBeacon(f, sizeof(f), "mixed", 6);
	len = appendRsnIe(f, len);
	len = appendWpaIe(f, len);
	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));

	ok("RSN is present", bss.rsn.present == 1);
	ok("WPA is present", bss.wpa.present == 1);
	eqHex("RSN uses CCMP", bss.rsn.pairwiseCipher, 0x000FAC04UL);
	eqHex("WPA uses TKIP", bss.wpa.pairwiseCipher, 0x0050F202UL);
}

static void testProbeResponse(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- probe response --\n");

	/* Build a beacon, then patch the frame control to make it a probe response.
	 * Subtype 5 = 0x0050 LE on wire: 50 00. */
	len = buildBeacon(f, sizeof(f), "probed", 9);
	f[0] = 0x50;
	f[1] = 0x00;

	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));
	eqU32("subtype is probe-resp (5)", bss.subtype, 5);
	eqU32("SSID length is 6", bss.ssidLen, 6);
	ok("SSID is probed", memcmp(bss.ssid, "probed", 6) == 0);
	eqU32("channel is 9", bss.channel, 9);
}

static void testTypeChecking(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- type and subtype checking --\n");

	/* BcmMgmtIsManagement against known frame control values. */
	{
		/* Beacon: type 0, subtype 8. FC = 0x0080 LE. */
		uint8_t fc_beacon[2] = { 0x80, 0x00 };
		ok("beacon is management", BcmMgmtIsManagement(fc_beacon));
		eqU32("beacon subtype is 8", BcmMgmtSubtype(fc_beacon), 8);
	}
	{
		/* Data: type 2, subtype 0. FC = 0x0008 LE: 08 00. */
		uint8_t fc_data[2] = { 0x08, 0x00 };
		ok("data frame is not management", !BcmMgmtIsManagement(fc_data));
	}
	{
		/* Control: type 1, subtype 13 (ACK). FC = 0x00D4 LE: D4 00. */
		uint8_t fc_ack[2] = { 0xD4, 0x00 };
		ok("ACK is not management", !BcmMgmtIsManagement(fc_ack));
	}
	{
		/* Auth: type 0, subtype 11. FC = 0x00B0 LE: B0 00. */
		uint8_t fc_auth[2] = { 0xB0, 0x00 };
		ok("auth is management", BcmMgmtIsManagement(fc_auth));
		eqU32("auth subtype is 11", BcmMgmtSubtype(fc_auth), 11);
	}

	/* BcmMgmtParseBss should refuse non-beacon/probe-response. */
	len = buildBeacon(f, sizeof(f), "test", 1);
	/* Patch to auth (subtype 11): B0 00. */
	f[0] = 0xB0;
	f[1] = 0x00;
	ok("auth refused by BcmMgmtParseBss", !BcmMgmtParseBss(f, len, &bss));

	/* Too-short frame. */
	len = buildBeacon(f, sizeof(f), "test", 1);
	ok("35-byte frame refused", !BcmMgmtParseBss(f, 35, &bss));
	ok("36-byte frame accepted (header + fixed, no IEs)",
	   BcmMgmtParseBss(f, 36, &bss));

	ok("NULL frame refused", !BcmMgmtParseBss(NULL, 100, &bss));
	ok("NULL output refused", !BcmMgmtParseBss(f, len, NULL));
}

static void testTruncatedIe(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- truncated IE --\n");

	/* Build a beacon with a valid SSID, then append a malformed IE whose
	 * declared length overruns the frame. The SSID should still parse, and
	 * iesTruncated should be set. */
	len = buildBeacon(f, sizeof(f), "trunc", 6);

	/* Append an IE with tag 42, length 100, but only 2 bytes of data. */
	f[len++] = 42;
	f[len++] = 100;   /* claims 100 bytes follow */
	f[len++] = 0xAA;
	f[len++] = 0xBB;
	/* Stop here — only 2 bytes, not 100. */

	ok("parse succeeds despite truncation", BcmMgmtParseBss(f, len, &bss));
	ok("iesTruncated is set", bss.iesTruncated == 1);
	eqU32("SSID still parsed", bss.ssidLen, 5);
	ok("SSID content intact", memcmp(bss.ssid, "trunc", 5) == 0);
	eqU32("channel still parsed", bss.channel, 6);
}

static void testOpenNetwork(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- open network (no security IEs) --\n");

	/* Build beacon, then patch capability to remove privacy bit.
	 * Old cap was 0x0431; remove 0x0010 = 0x0421. LE: 21 04. */
	len = buildBeacon(f, sizeof(f), "open", 1);
	f[34] = 0x21;
	f[35] = 0x04;

	BcmMgmtParseBss(f, len, &bss);
	ok("privacy is not set", bss.privacy == 0);
	ok("RSN is not present", bss.rsn.present == 0);
	ok("WPA is not present", bss.wpa.present == 0);
}

static void testVendorIeNotWpa(void) {
	uint8_t f[256];
	uint32_t len;
	BcmBssInfo bss;

	printf("\n-- vendor-specific IE that is NOT WPA --\n");

	len = buildBeacon(f, sizeof(f), "vendor", 6);

	/* Append a vendor IE with a different OUI (e.g. Broadcom 00:10:18). */
	f[len++] = 221;     /* vendor tag */
	f[len++] = 6;       /* length */
	f[len++] = 0x00; f[len++] = 0x10; f[len++] = 0x18;  /* Broadcom OUI */
	f[len++] = 0x02;    /* type 2 */
	f[len++] = 0x01;    /* data */
	f[len++] = 0x00;    /* data */

	ok("parse succeeds", BcmMgmtParseBss(f, len, &bss));
	ok("WPA is not present (different OUI)", bss.wpa.present == 0);
}

static void testSubtypeNames(void) {
	printf("\n-- subtype names --\n");

	ok("beacon name", strcmp(BcmMgmtSubtypeName(8), "beacon") == 0);
	ok("probe-resp name", strcmp(BcmMgmtSubtypeName(5), "probe-resp") == 0);
	ok("auth name", strcmp(BcmMgmtSubtypeName(11), "auth") == 0);
	ok("deauth name", strcmp(BcmMgmtSubtypeName(12), "deauth") == 0);
	ok("unknown name", strcmp(BcmMgmtSubtypeName(15), "unknown") == 0);
}

static void testCipherAndAkmNames(void) {
	printf("\n-- cipher and AKM names --\n");

	ok("RSN CCMP", strcmp(BcmMgmtCipherName(0x000FAC04UL), "CCMP") == 0);
	ok("RSN TKIP", strcmp(BcmMgmtCipherName(0x000FAC02UL), "TKIP") == 0);
	ok("RSN WEP-40", strcmp(BcmMgmtCipherName(0x000FAC01UL), "WEP-40") == 0);
	ok("RSN WEP-104", strcmp(BcmMgmtCipherName(0x000FAC05UL), "WEP-104") == 0);
	ok("WPA TKIP", strcmp(BcmMgmtCipherName(0x0050F202UL), "TKIP") == 0);
	ok("WPA CCMP", strcmp(BcmMgmtCipherName(0x0050F204UL), "CCMP") == 0);
	ok("unknown OUI", strcmp(BcmMgmtCipherName(0x00101804UL), "vendor") == 0);

	ok("RSN PSK", strcmp(BcmMgmtAkmName(0x000FAC02UL), "PSK") == 0);
	ok("RSN 802.1X", strcmp(BcmMgmtAkmName(0x000FAC01UL), "802.1X") == 0);
	ok("WPA PSK", strcmp(BcmMgmtAkmName(0x0050F202UL), "PSK") == 0);
}

/* =========================================== frame builder tests == */

static const uint8_t kSelf[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };

/* Standard 802.11b/g rates in 500 kbps units. */
static const uint8_t kAllRates[] = {
	2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108
};

static void testBuildProbeReq(void) {
	uint8_t f[256];
	uint32_t len;

	printf("\n-- probe request builder --\n");

	/* Directed probe for "TestNet". */
	len = BcmMgmtBuildProbeReq(f, sizeof(f), kSelf, 42,
	                           (const uint8_t *)"TestNet", 7,
	                           kAllRates, 12);
	ok("probe request built", len > 0);

	/* Frame control: subtype 4, type 0. FC = 0x0040 LE: 40 00. */
	eqHex("FC byte 0 is 0x40", f[0], 0x40);
	eqHex("FC byte 1 is 0x00", f[1], 0x00);

	/* Addr1 = broadcast. */
	eqBytes("addr1 is broadcast", f + 4,
	        "\xFF\xFF\xFF\xFF\xFF\xFF", 6);
	/* Addr2 = our MAC. */
	eqBytes("addr2 is our MAC", f + 10, kSelf, 6);
	/* Addr3 = broadcast. */
	eqBytes("addr3 is broadcast", f + 16,
	        "\xFF\xFF\xFF\xFF\xFF\xFF", 6);

	/* Sequence control: seq 42 in bits 4-15. LE. */
	{
		uint16_t seqCtl = (uint16_t)(f[22] | ((uint16_t)f[23] << 8));
		eqHex("sequence number is 42", seqCtl >> 4, 42);
	}

	/* SSID IE at offset 24: tag 0, length 7, "TestNet". */
	eqU32("SSID tag is 0", f[24], 0);
	eqU32("SSID length is 7", f[25], 7);
	ok("SSID is TestNet", memcmp(f + 26, "TestNet", 7) == 0);

	/* Rates IE follows at 33: tag 1, length 8 (first 8 rates). */
	eqU32("rates tag is 1", f[33], 1);
	eqU32("rates length is 8", f[34], 8);
	eqU32("first rate is 2 (1 Mbit/s)", f[35], 2);

	/* Extended rates IE follows: tag 50, length 4. */
	{
		uint32_t extPos = 35 + 8;
		eqU32("ext rates tag is 50", f[extPos], 50);
		eqU32("ext rates length is 4", f[extPos + 1], 4);
		eqU32("first ext rate is 48 (24 Mbit/s)", f[extPos + 2], 48);
	}

	/* Wildcard probe (NULL SSID). */
	len = BcmMgmtBuildProbeReq(f, sizeof(f), kSelf, 0,
	                           NULL, 0, kAllRates, 4);
	ok("wildcard probe built", len > 0);
	eqU32("wildcard SSID tag is 0", f[24], 0);
	eqU32("wildcard SSID length is 0", f[25], 0);

	/* Buffer too small. */
	ok("too-small buffer refused",
	   BcmMgmtBuildProbeReq(f, 10, kSelf, 0, NULL, 0, kAllRates, 4) == 0);
}

static void testBuildAuth(void) {
	uint8_t f[256];
	uint32_t len;

	printf("\n-- auth request builder --\n");

	len = BcmMgmtBuildAuth(f, sizeof(f), kSelf, kBssid, 7,
	                       0 /* open */, 1 /* txn seq 1 */);
	ok("auth frame built", len > 0);

	/* Frame control: subtype 11 (auth). FC = 0x00B0 LE: B0 00. */
	eqHex("FC byte 0 is 0xB0", f[0], 0xB0);
	eqHex("FC byte 1 is 0x00", f[1], 0x00);

	/* Addresses. */
	eqBytes("addr1 is BSSID", f + 4, kBssid, 6);
	eqBytes("addr2 is our MAC", f + 10, kSelf, 6);
	eqBytes("addr3 is BSSID", f + 16, kBssid, 6);

	/* Body: algorithm=0 (LE), txn_seq=1 (LE), status=0 (LE). */
	eqBytes("algorithm is 0 (open)", f + 24, "\x00\x00", 2);
	eqBytes("txn seq is 1", f + 26, "\x01\x00", 2);
	eqBytes("status is 0 (success)", f + 28, "\x00\x00", 2);

	eqU32("frame length is 30", len, 30);
}

static void testBuildAssocReq(void) {
	uint8_t f[256];
	uint32_t len;

	printf("\n-- assoc request builder --\n");

	/* Build an RSN IE to include. */
	uint8_t rsnIe[22];
	uint32_t rsnLen = 0;
	rsnIe[rsnLen++] = 48;   /* tag */
	rsnIe[rsnLen++] = 20;   /* length */
	rsnIe[rsnLen++] = 0x01; rsnIe[rsnLen++] = 0x00;   /* version 1 */
	/* group cipher: CCMP */
	rsnIe[rsnLen++] = 0x00; rsnIe[rsnLen++] = 0x0F;
	rsnIe[rsnLen++] = 0xAC; rsnIe[rsnLen++] = 0x04;
	/* pairwise count 1 */
	rsnIe[rsnLen++] = 0x01; rsnIe[rsnLen++] = 0x00;
	/* pairwise: CCMP */
	rsnIe[rsnLen++] = 0x00; rsnIe[rsnLen++] = 0x0F;
	rsnIe[rsnLen++] = 0xAC; rsnIe[rsnLen++] = 0x04;
	/* AKM count 1 */
	rsnIe[rsnLen++] = 0x01; rsnIe[rsnLen++] = 0x00;
	/* AKM: PSK */
	rsnIe[rsnLen++] = 0x00; rsnIe[rsnLen++] = 0x0F;
	rsnIe[rsnLen++] = 0xAC; rsnIe[rsnLen++] = 0x02;
	/* capabilities */
	rsnIe[rsnLen++] = 0x00; rsnIe[rsnLen++] = 0x00;

	len = BcmMgmtBuildAssocReq(f, sizeof(f), kSelf, kBssid, 10,
	                           0x0431 /* cap */, 3 /* listen interval */,
	                           (const uint8_t *)"Secure", 6,
	                           kAllRates, 12,
	                           rsnIe, (uint8_t)rsnLen);
	ok("assoc request built", len > 0);

	/* Frame control: subtype 0. FC = 0x0000 LE: 00 00. */
	eqHex("FC byte 0 is 0x00", f[0], 0x00);
	eqHex("FC byte 1 is 0x00", f[1], 0x00);

	/* Addresses. */
	eqBytes("addr1 is BSSID", f + 4, kBssid, 6);
	eqBytes("addr2 is our MAC", f + 10, kSelf, 6);
	eqBytes("addr3 is BSSID", f + 16, kBssid, 6);

	/* Capability at offset 24 LE. */
	eqBytes("capability is 0x0431", f + 24, "\x31\x04", 2);
	/* Listen interval at offset 26 LE. */
	eqBytes("listen interval is 3", f + 26, "\x03\x00", 2);

	/* SSID IE at offset 28. */
	eqU32("SSID tag", f[28], 0);
	eqU32("SSID length", f[29], 6);
	ok("SSID content", memcmp(f + 30, "Secure", 6) == 0);

	/* Rates IE follows at 36. */
	eqU32("rates tag", f[36], 1);
	eqU32("rates length", f[37], 8);

	/* Extended rates after that at 46. */
	eqU32("ext rates tag", f[46], 50);
	eqU32("ext rates length", f[47], 4);

	/* RSN IE after that at 52. */
	eqU32("RSN tag in output", f[52], 48);
	eqU32("RSN length in output", f[53], 20);

	/* Without RSN IE. */
	len = BcmMgmtBuildAssocReq(f, sizeof(f), kSelf, kBssid, 10,
	                           0x0421, 3,
	                           (const uint8_t *)"Open", 4,
	                           kAllRates, 8, NULL, 0);
	ok("open assoc request built", len > 0);
	eqU32("open assoc has no RSN", len, 24 + 4 + 2 + 4 + 2 + 8);
}

/* ========================================== response parser tests == */

static void testParseAuth(void) {
	uint8_t f[64];
	BcmAuthInfo auth;

	printf("\n-- auth response parser --\n");

	memset(f, 0, sizeof(f));

	/* FC: auth = subtype 11. FC = 0x00B0 LE: B0 00. */
	f[0] = 0xB0;
	f[1] = 0x00;
	/* duration */
	f[2] = 0; f[3] = 0;
	/* addr1 = our MAC */
	memcpy(f + 4, kSelf, 6);
	/* addr2 = BSSID */
	memcpy(f + 10, kBssid, 6);
	/* addr3 = BSSID */
	memcpy(f + 16, kBssid, 6);
	/* seq ctrl */
	f[22] = 0; f[23] = 0;

	/* Body: algorithm=0, txn_seq=2, status=0. All LE. */
	f[24] = 0x00; f[25] = 0x00;   /* open */
	f[26] = 0x02; f[27] = 0x00;   /* txn seq 2 (response) */
	f[28] = 0x00; f[29] = 0x00;   /* success */

	ok("auth parse succeeds", BcmMgmtParseAuth(f, 30, &auth));
	eqBytes("BSSID extracted", auth.bssid, kBssid, 6);
	eqU32("algorithm is open (0)", auth.algorithm, 0);
	eqU32("txn seq is 2", auth.transactionSeq, 2);
	eqU32("status is success (0)", auth.statusCode, 0);

	/* Failure status. */
	f[28] = 0x0D; f[29] = 0x00;   /* algo unsupported = 13 */
	ok("auth with failure status parses",
	   BcmMgmtParseAuth(f, 30, &auth));
	eqU32("status is 13", auth.statusCode, 13);

	/* Too short. */
	ok("29-byte auth refused", !BcmMgmtParseAuth(f, 29, &auth));

	/* Wrong subtype (beacon). */
	f[0] = 0x80;
	ok("beacon refused by auth parser", !BcmMgmtParseAuth(f, 30, &auth));
}

static void testParseAssocResp(void) {
	uint8_t f[128];
	BcmAssocRespInfo resp;
	uint32_t pos;

	printf("\n-- assoc response parser --\n");

	memset(f, 0, sizeof(f));

	/* FC: assoc resp = subtype 1. FC = 0x0010 LE: 10 00. */
	f[0] = 0x10;
	f[1] = 0x00;
	f[2] = 0; f[3] = 0;
	memcpy(f + 4, kSelf, 6);
	memcpy(f + 10, kBssid, 6);
	memcpy(f + 16, kBssid, 6);
	f[22] = 0; f[23] = 0;

	pos = 24;
	/* Capability: 0x0431 LE. */
	f[pos++] = 0x31; f[pos++] = 0x04;
	/* Status: success. */
	f[pos++] = 0x00; f[pos++] = 0x00;
	/* AID: 1 with bits 14-15 set as per spec: 0xC001 LE. */
	f[pos++] = 0x01; f[pos++] = 0xC0;

	/* Rates IE: 4 rates. */
	f[pos++] = 1;
	f[pos++] = 4;
	f[pos++] = 0x82;   /* 1 Mbit/s, basic */
	f[pos++] = 0x84;   /* 2 Mbit/s, basic */
	f[pos++] = 0x0B;   /* 5.5 Mbit/s */
	f[pos++] = 0x16;   /* 11 Mbit/s */

	ok("assoc resp parse succeeds", BcmMgmtParseAssocResp(f, pos, &resp));
	eqBytes("BSSID extracted", resp.bssid, kBssid, 6);
	eqHex("capability is 0x0431", resp.capabilityInfo, 0x0431);
	eqU32("status is success", resp.statusCode, 0);
	eqU32("AID is 1 (bits 14-15 stripped)", resp.aid, 1);
	eqU32("rate count is 4", resp.rateCount, 4);
	eqU32("rate 0 is 2 (1 Mbit/s)", resp.rates[0], 2);
	eqU32("rate 1 is 4 (2 Mbit/s)", resp.rates[1], 4);

	/* Too short. */
	ok("29-byte assoc resp refused",
	   !BcmMgmtParseAssocResp(f, 29, &resp));

	/* Reassoc response (subtype 3). */
	f[0] = 0x30;
	f[1] = 0x00;
	ok("reassoc resp accepted",
	   BcmMgmtParseAssocResp(f, pos, &resp));
}

/* ================================================ BSS list tests == */

static void testBssList(void) {
	BcmBssList list;
	BcmBssInfo bss;
	const BcmBssInfo *found;

	printf("\n-- BSS scan list --\n");

	BcmBssListClear(&list);
	eqU32("empty list has count 0", BcmBssListCount(&list), 0);

	/* Add one entry. */
	memset(&bss, 0, sizeof(bss));
	memcpy(bss.bssid, "\x00\x11\x22\x33\x44\x55", 6);
	memcpy(bss.ssid, "Net1", 4);
	bss.ssidLen = 4;
	bss.channel = 1;

	ok("first add succeeds", BcmBssListUpdate(&list, &bss));
	eqU32("count is 1", BcmBssListCount(&list), 1);

	/* Find it. */
	found = BcmBssListFind(&list, bss.bssid);
	ok("found by BSSID", found != NULL);
	eqU32("found channel matches", found->channel, 1);

	/* Update it (same BSSID, different channel). */
	bss.channel = 6;
	ok("update succeeds", BcmBssListUpdate(&list, &bss));
	eqU32("count still 1 after update", BcmBssListCount(&list), 1);
	found = BcmBssListFind(&list, bss.bssid);
	eqU32("channel updated to 6", found->channel, 6);

	/* Add a second entry. */
	memcpy(bss.bssid, "\xAA\xBB\xCC\xDD\xEE\xFF", 6);
	memcpy(bss.ssid, "Net2", 4);
	bss.channel = 11;
	ok("second add succeeds", BcmBssListUpdate(&list, &bss));
	eqU32("count is 2", BcmBssListCount(&list), 2);

	/* Not found. */
	found = BcmBssListFind(&list, (const uint8_t *)"\x01\x02\x03\x04\x05\x06");
	ok("unknown BSSID not found", found == NULL);

	/* Fill to capacity. */
	{
		uint8_t i;
		for (i = 2; i < kBcmMaxBssEntries; i++) {
			bss.bssid[0] = i;
			ok("fill succeeds", BcmBssListUpdate(&list, &bss));
		}
		eqU32("list is full", BcmBssListCount(&list), kBcmMaxBssEntries);

		/* One more with a new BSSID should fail. */
		bss.bssid[0] = 0xFF;
		ok("overflow refused", !BcmBssListUpdate(&list, &bss));
		eqU32("count unchanged after overflow",
		      BcmBssListCount(&list), kBcmMaxBssEntries);

		/* But updating an existing entry still works. */
		bss.bssid[0] = 2;
		bss.channel = 13;
		ok("update when full succeeds", BcmBssListUpdate(&list, &bss));
		found = BcmBssListFind(&list, bss.bssid);
		eqU32("updated channel is 13", found->channel, 13);
	}

	/* Clear. */
	BcmBssListClear(&list);
	eqU32("cleared list has count 0", BcmBssListCount(&list), 0);
}

/* ====================================== round-trip: build then parse == */

static void testRoundTrip(void) {
	uint8_t f[256];
	uint32_t len;
	BcmAuthInfo auth;

	printf("\n-- round-trip: build then parse --\n");

	/* Build a probe request, then verify BcmMgmtIsManagement says yes
	 * and BcmMgmtSubtype returns 4. */
	len = BcmMgmtBuildProbeReq(f, sizeof(f), kSelf, 0,
	                           (const uint8_t *)"RT", 2, kAllRates, 4);
	(void)len;
	ok("probe req is management", BcmMgmtIsManagement(f));
	eqU32("probe req subtype is 4", BcmMgmtSubtype(f), 4);

	/* Build an auth, parse it back. */
	len = BcmMgmtBuildAuth(f, sizeof(f), kSelf, kBssid, 99, 0, 1);
	ok("auth round-trip parses", BcmMgmtParseAuth(f, len, &auth));
	eqBytes("auth round-trip BSSID", auth.bssid, kBssid, 6);
	eqU32("auth round-trip algorithm", auth.algorithm, 0);
	eqU32("auth round-trip txn seq", auth.transactionSeq, 1);
	eqU32("auth round-trip status", auth.statusCode, 0);
}

static void testStatusNames(void) {
	printf("\n-- status code names --\n");

	ok("success", strcmp(BcmMgmtStatusName(0), "success") == 0);
	ok("unspecified", strcmp(BcmMgmtStatusName(1), "unspecified failure") == 0);
	ok("algo unsupported", strcmp(BcmMgmtStatusName(13), "algorithm unsupported") == 0);
	ok("AP full", strcmp(BcmMgmtStatusName(17), "AP full") == 0);
	ok("unknown", strcmp(BcmMgmtStatusName(999), "unknown") == 0);
}

static void testBuildDeauth(void) {
	uint8_t frame[64];
	uint32_t len;

	printf("\n-- deauth / disassoc builder --\n");

	len = BcmMgmtBuildDeauth(frame, sizeof(frame),
	                         kSelf, kBssid, 42, 3);
	ok("deauth built", len > 0);
	eqU32("deauth length", len, 26);
	ok("is management", BcmMgmtIsManagement(frame));
	eqU32("subtype is deauth (12)", BcmMgmtSubtype(frame), 12);
	eqBytes("DA is BSSID", frame + 4, kBssid, 6);
	eqBytes("SA is self", frame + 10, kSelf, 6);
	eqU32("reason code", BcmGetLe16(frame + 24), 3);

	len = BcmMgmtBuildDisassoc(frame, sizeof(frame),
	                           kSelf, kBssid, 43, 8);
	ok("disassoc built", len > 0);
	eqU32("subtype is disassoc (10)", BcmMgmtSubtype(frame), 10);
	eqU32("reason code", BcmGetLe16(frame + 24), 8);

	ok("NULL out refused", BcmMgmtBuildDeauth(NULL, 64, kSelf, kBssid, 0, 1) == 0);
	ok("too small refused", BcmMgmtBuildDeauth(frame, 10, kSelf, kBssid, 0, 1) == 0);
}

int main(void) {
	printf("802.11 management frame parser tests\n");

	testBeaconFixedFields();
	testSsid();
	testChannel();
	testRates();
	testRsnIe();
	testWpaIe();
	testBothSecurityIes();
	testProbeResponse();
	testTypeChecking();
	testTruncatedIe();
	testOpenNetwork();
	testVendorIeNotWpa();
	testSubtypeNames();
	testCipherAndAkmNames();
	testBuildProbeReq();
	testBuildAuth();
	testBuildAssocReq();
	testBuildDeauth();
	testParseAuth();
	testParseAssocResp();
	testBssList();
	testRoundTrip();
	testStatusNames();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
