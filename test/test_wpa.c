/* Host tests for WPA2 frame encryption/decryption.
 *
 * The golden test: build an Ethernet frame, convert to 802.11, encrypt with
 * CCMP, decrypt, convert back to Ethernet, and verify the original payload
 * survived the round trip. This exercises the full path that real frames
 * will take: BcmEtherToWlan → BcmWpaEncrypt → (radio) → BcmWpaDecrypt →
 * BcmWlanToEther.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/wpa.c"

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
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)got)[i]); }
	printf("\n  want");
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)want)[i]); }
	printf("\n");
	failures++;
}

/* --------------------------------------------------------- fixtures -- */

static const uint8_t kSelf[6]  = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t kBssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
static const uint8_t kPeer[6]  = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };
static const uint8_t kTk[16]   = {
	0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
	0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x01
};

static void initCtx(BcmEtherCtx *c) {
	memset(c, 0, sizeof(*c));
	memcpy(c->self, kSelf, 6);
	memcpy(c->bssid, kBssid, 6);
	c->protect = 1;
}

/* Build an Ethernet frame: dst, src, type, then n bytes of pattern. */
static uint32_t buildEth(uint8_t *buf, uint32_t n) {
	uint32_t i;
	memcpy(buf, kPeer, 6);          /* dst */
	memcpy(buf + 6, kSelf, 6);      /* src */
	buf[12] = 0x08; buf[13] = 0x00; /* IPv4 */
	for (i = 0; i < n; i++) buf[14 + i] = (uint8_t)(0x40 + i);
	return 14 + n;
}

/* ============================================================ tests == */

static void testKeyLifecycle(void) {
	BcmWpaCtx wpa;

	printf("\n-- key lifecycle --\n");

	memset(&wpa, 0, sizeof(wpa));
	ok("no key initially", !BcmWpaHasKey(&wpa));

	BcmWpaInstallKey(&wpa, kTk);
	ok("key installed", BcmWpaHasKey(&wpa));

	BcmWpaClearKey(&wpa);
	ok("key cleared", !BcmWpaHasKey(&wpa));
}

static void testEncryptDecryptRoundTrip(void) {
	BcmWpaCtx wpa;
	uint8_t wlan[512];
	uint32_t wlanLen, encLen, decLen;
	BcmEtherCtx ectx;
	uint8_t payload[32];
	uint32_t payloadLen = 20;
	int i;

	printf("\n-- encrypt-decrypt round-trip on 802.11 frame --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk);
	initCtx(&ectx);

	/* Build a simple Ethernet frame and convert to 802.11. */
	{
		uint8_t eth[128];
		uint32_t ethLen = buildEth(eth, payloadLen);

		BcmEtherResult r = BcmEtherToWlan(&ectx, eth, ethLen,
		                                  wlan, sizeof(wlan), &wlanLen);
		ok("Ethernet → 802.11 succeeded", r == kBcmEtherOk);
	}

	/* Save the payload for later comparison. */
	for (i = 0; i < (int)payloadLen; i++)
		payload[i] = (uint8_t)(0x40 + i);

	/* The frame should have the Protected bit set (ectx.protect = 1). */
	ok("Protected bit is set",
	   (BcmGetLe16(wlan) & kBcmFcProtected) != 0);

	/* Encrypt. */
	encLen = BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("encrypt succeeded", encLen > 0);
	ok("encrypted frame is longer",
	   encLen == wlanLen + kCcmpHeaderLen + kCcmpMicLen);

	/* The Protected bit should still be set. */
	ok("Protected bit still set after encrypt",
	   (BcmGetLe16(wlan) & kBcmFcProtected) != 0);

	/* Decrypt. */
	decLen = BcmWpaDecrypt(&wpa, wlan, encLen, 24);
	ok("decrypt succeeded", decLen > 0);
	eqU32("decrypted length matches original", decLen, wlanLen);

	/* The Protected bit should be cleared after decrypt. */
	ok("Protected bit cleared after decrypt",
	   (BcmGetLe16(wlan) & kBcmFcProtected) == 0);
}

static void testFullPath(void) {
	BcmWpaCtx wpa;
	BcmEtherCtx ectx;
	uint8_t wlan[512], ethOut[128];
	uint32_t wlanLen, encLen, decLen, ethOutLen;
	uint32_t payloadLen = 30;
	BcmEtherResult r;

	printf("\n-- full path: build AP frame → encrypt → decrypt → Eth --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk);
	initCtx(&ectx);

	/* Build a frame that looks like what an AP would send (FromDS).
	 * This is what we'd receive: FC has FromDS, addr1=DA (us), addr2=BSSID,
	 * addr3=SA (peer). Then SNAP-encapsulated payload. */
	{
		uint16_t fc;
		uint32_t n = 0;
		int i;

		/* Frame control: data, FromDS, Protected. */
		fc = kBcmFcTypeData | kBcmFcFromDs | kBcmFcProtected;
		BcmPutLe16(wlan + n, fc); n += 2;
		/* Duration */
		BcmPutLe16(wlan + n, 0); n += 2;
		/* Addr1 = DA (us) */
		memcpy(wlan + n, kSelf, 6); n += 6;
		/* Addr2 = BSSID (transmitter) */
		memcpy(wlan + n, kBssid, 6); n += 6;
		/* Addr3 = SA (peer) */
		memcpy(wlan + n, kPeer, 6); n += 6;
		/* Seq ctrl */
		BcmPutLe16(wlan + n, 0); n += 2;

		/* LLC/SNAP + payload (this is what gets encrypted). */
		wlan[n++] = 0xAA; wlan[n++] = 0xAA; wlan[n++] = 0x03; /* LLC */
		wlan[n++] = 0x00; wlan[n++] = 0x00; wlan[n++] = 0x00; /* OUI */
		wlan[n++] = 0x08; wlan[n++] = 0x00; /* EtherType: IPv4 */
		for (i = 0; i < (int)payloadLen; i++)
			wlan[n++] = (uint8_t)(0x40 + i);

		wlanLen = n;
	}

	/* Encrypt the payload portion (everything after the 24-byte header). */
	encLen = BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("encrypted", encLen > 0);

	/* Decrypt. */
	decLen = BcmWpaDecrypt(&wpa, wlan, encLen, 24);
	ok("decrypted", decLen > 0);
	eqU32("decrypted length matches original", decLen, wlanLen);

	/* Protected bit should be cleared. */
	ok("Protected cleared after decrypt",
	   (BcmGetLe16(wlan) & kBcmFcProtected) == 0);

	/* Convert to Ethernet. */
	r = BcmWlanToEther(&ectx, wlan, decLen, ethOut, sizeof(ethOut), &ethOutLen);
	ok("802.11 → Eth succeeded", r == kBcmEtherOk);

	/* Verify the payload. The Ethernet frame has 14-byte header, then the
	 * payload (SNAP was stripped by WlanToEther, EtherType restored). */
	eqU32("Ethernet frame length", ethOutLen, 14 + payloadLen);
	{
		uint8_t expectedPayload[30];
		int i;
		for (i = 0; i < (int)payloadLen; i++)
			expectedPayload[i] = (uint8_t)(0x40 + i);
		eqBytes("payload intact after full round-trip",
		        ethOut + 14, expectedPayload, payloadLen);
	}
}

static void testReplayProtection(void) {
	BcmWpaCtx txWpa, rxWpa;
	uint8_t wlan[512], wlan2[512];
	uint32_t wlanLen, enc1, enc2, dec;
	BcmEtherCtx ectx;
	uint8_t eth[128];
	uint32_t ethLen;

	printf("\n-- replay protection --\n");

	memset(&txWpa, 0, sizeof(txWpa));
	memset(&rxWpa, 0, sizeof(rxWpa));
	BcmWpaInstallKey(&txWpa, kTk);
	BcmWpaInstallKey(&rxWpa, kTk);
	initCtx(&ectx);

	ethLen = buildEth(eth, 10);

	/* Encrypt two frames (PN 1, then PN 2). */
	BcmEtherToWlan(&ectx, eth, ethLen, wlan, sizeof(wlan), &wlanLen);
	enc1 = BcmWpaEncrypt(&txWpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("frame 1 encrypted", enc1 > 0);
	memcpy(wlan2, wlan, enc1);

	BcmEtherToWlan(&ectx, eth, ethLen, wlan, sizeof(wlan), &wlanLen);
	enc2 = BcmWpaEncrypt(&txWpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("frame 2 encrypted", enc2 > 0);

	/* Decrypt frame 2 first (PN 2). Should succeed. */
	dec = BcmWpaDecrypt(&rxWpa, wlan, enc2, 24);
	ok("frame 2 decrypts (PN 2)", dec > 0);

	/* Now try to decrypt frame 1 (PN 1). Should fail: PN 1 < rxPnLast (2). */
	dec = BcmWpaDecrypt(&rxWpa, wlan2, enc1, 24);
	eqU32("frame 1 rejected as replay (PN 1 < 2)", dec, 0);
}

static void testNoKeyRefusal(void) {
	BcmWpaCtx wpa;
	uint8_t frame[64];

	printf("\n-- no key → all operations refused --\n");

	memset(&wpa, 0, sizeof(wpa));
	memset(frame, 0, sizeof(frame));

	eqU32("encrypt without key → 0",
	      BcmWpaEncrypt(&wpa, frame, 40, sizeof(frame), 24), 0);
	eqU32("decrypt without key → 0",
	      BcmWpaDecrypt(&wpa, frame, 40, 24), 0);
}

static void testPnIncrement(void) {
	BcmWpaCtx wpa;
	BcmEtherCtx ectx;
	uint8_t wlan[512], eth[64];
	uint32_t wlanLen, enc;

	printf("\n-- PN increments per frame --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk);
	initCtx(&ectx);

	buildEth(eth, 8);

	BcmEtherToWlan(&ectx, eth, 22, wlan, sizeof(wlan), &wlanLen);
	enc = BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("first encrypt", enc > 0);
	eqU32("txPn after first encrypt", (unsigned long)wpa.txPn, 1);

	BcmEtherToWlan(&ectx, eth, 22, wlan, sizeof(wlan), &wlanLen);
	enc = BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("second encrypt", enc > 0);
	eqU32("txPn after second encrypt", (unsigned long)wpa.txPn, 2);

	BcmEtherToWlan(&ectx, eth, 22, wlan, sizeof(wlan), &wlanLen);
	enc = BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
	ok("third encrypt", enc > 0);
	eqU32("txPn after third encrypt", (unsigned long)wpa.txPn, 3);
}

static void testKeyReinstallGuard(void) {
	BcmWpaCtx wpa;
	BcmEtherCtx ectx;
	uint8_t wlan[512];
	uint32_t wlanLen, encLen;
	uint64_t pnAfterFirstInstall;

	printf("\n-- KRACK guard: reinstalling same key preserves PN --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk);
	initCtx(&ectx);

	/* Encrypt a few frames to advance the PN. */
	{
		int i;
		for (i = 0; i < 5; i++) {
			uint8_t eth[128];
			uint32_t ethLen = buildEth(eth, 20);
			BcmEtherToWlan(&ectx, eth, ethLen, wlan, sizeof(wlan), &wlanLen);
			BcmWpaEncrypt(&wpa, wlan, wlanLen, sizeof(wlan), 24);
		}
	}
	pnAfterFirstInstall = wpa.txPn;
	ok("PN advanced past 0", pnAfterFirstInstall > 0);

	/* Reinstall the same key — PN must NOT reset. */
	BcmWpaInstallKey(&wpa, kTk);
	eqU32("PN preserved after same-key reinstall",
	      (unsigned long)wpa.txPn, (unsigned long)pnAfterFirstInstall);

	/* Install a DIFFERENT key — PN should reset. */
	{
		static const uint8_t otherTk[16] = {
			0xFF,0xEE,0xDD,0xCC,0xBB,0xAA,0x99,0x88,
			0x77,0x66,0x55,0x44,0x33,0x22,0x11,0x00
		};
		BcmWpaInstallKey(&wpa, otherTk);
		eqU32("PN reset after different key", (unsigned long)wpa.txPn, 0);
	}
}

static void testMaxLengthFrame(void) {
	BcmWpaCtx wpa;
	static uint8_t frame[2400];
	uint32_t hdrLen = 24;
	uint32_t payloadLen = 2304;
	uint32_t frameLen = hdrLen + payloadLen;
	uint32_t encLen, decLen;
	uint8_t saved[16];
	int i;

	printf("\n-- max-length frame (2304 byte payload, CTR counter > 144) --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk);

	memset(frame, 0, sizeof(frame));
	/* Minimal 802.11 data header: ToDS, Protected. */
	frame[0] = 0x08; frame[1] = 0x41;
	/* addr1 (BSSID) */
	frame[4] = 0xAA; frame[5] = 0xBB; frame[6] = 0xCC;
	frame[7] = 0xDD; frame[8] = 0xEE; frame[9] = 0xFF;
	/* addr2 (SA) */
	frame[10] = 0x00; frame[11] = 0x11; frame[12] = 0x22;
	frame[13] = 0x33; frame[14] = 0x44; frame[15] = 0x55;
	/* addr3 (DA) */
	frame[16] = 0xFF; frame[17] = 0xFF; frame[18] = 0xFF;
	frame[19] = 0xFF; frame[20] = 0xFF; frame[21] = 0xFF;

	for (i = 0; i < (int)payloadLen; i++)
		frame[hdrLen + i] = (uint8_t)(i & 0xFF);

	memcpy(saved, frame + hdrLen + payloadLen - 16, 16);

	encLen = BcmWpaEncrypt(&wpa, frame, frameLen, sizeof(frame), hdrLen);
	ok("encrypt max frame succeeded", encLen > 0);
	eqU32("encrypted length", encLen, frameLen + kCcmpHeaderLen + kCcmpMicLen);

	decLen = BcmWpaDecrypt(&wpa, frame, encLen, hdrLen);
	ok("decrypt max frame succeeded", decLen > 0);
	eqU32("decrypted length", decLen, frameLen);

	ok("last 16 bytes survived round-trip",
	   memcmp(frame + hdrLen + payloadLen - 16, saved, 16) == 0);

	ok("first payload byte", frame[hdrLen] == 0x00);
	ok("byte 143 (CTR boundary)", frame[hdrLen + 143] == 143);
	ok("byte 144 (CTR rollover)", frame[hdrLen + 144] == 144);
	ok("last payload byte", frame[hdrLen + payloadLen - 1] ==
	   (uint8_t)((payloadLen - 1) & 0xFF));
}

static void testNullGuards(void) {
	BcmWpaCtx wpa;
	uint8_t frame[64];

	printf("\n-- NULL guards --\n");

	BcmWpaInstallKey(NULL, kTk);
	BcmWpaInstallKey(&wpa, NULL);
	ok("install with NULL args doesn't crash", 1);

	eqU32("encrypt NULL ctx", BcmWpaEncrypt(NULL, frame, 40, 64, 24), 0);
	eqU32("encrypt NULL frame", BcmWpaEncrypt(&wpa, NULL, 40, 64, 24), 0);
	eqU32("decrypt NULL ctx", BcmWpaDecrypt(NULL, frame, 40, 24), 0);
	eqU32("decrypt NULL frame", BcmWpaDecrypt(&wpa, NULL, 40, 24), 0);

	ok("BcmWpaHasKey(NULL) is 0", !BcmWpaHasKey(NULL));
}

static void testGtkDecrypt(void) {
	BcmWpaCtx wpa;
	static const uint8_t kGtk[16] = {
		0xF0, 0xE1, 0xD2, 0xC3, 0xB4, 0xA5, 0x96, 0x87,
		0x78, 0x69, 0x5A, 0x4B, 0x3C, 0x2D, 0x1E, 0x0F
	};
	static const uint8_t kTk2[16] = {
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
		0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10
	};
	uint8_t frame[128];
	uint32_t encLen, decLen;

	printf("\n-- GTK encrypt/decrypt --\n");

	memset(&wpa, 0, sizeof(wpa));
	BcmWpaInstallKey(&wpa, kTk2);
	BcmWpaInstallGtk(&wpa, kGtk, 16, 1);
	ok("GTK installed", BcmWpaHasGtk(&wpa));
	eqU32("GTK index", wpa.gtkIndex, 1);

	/* Build a group-addressed 802.11 data frame and encrypt with GTK.
	 * We'll use a separate WPA context to encrypt as if we were the AP. */
	{
		BcmWpaCtx apWpa;
		uint32_t hdrLen = 24;
		uint8_t payload[] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF,
		                     0x11, 0x22, 0x33, 0x44};

		memset(&apWpa, 0, sizeof(apWpa));
		BcmWpaInstallGtk(&apWpa, kGtk, 16, 1);  /* the AP's group key, ID 1 */

		memset(frame, 0, sizeof(frame));
		/* Frame control: data frame, Protected=0 (BcmWpaEncrypt will set it). */
		frame[0] = 0x08; frame[1] = 0x00; /* type=data, subtype=0 */
		/* Address 1 (receiver) = broadcast to trigger group decrypt path. */
		memset(frame + 4, 0xFF, 6);
		/* Address 2 (transmitter) = AP. */
		frame[10] = 0xAA; frame[11] = 0xBB; frame[12] = 0xCC;
		frame[13] = 0xDD; frame[14] = 0xEE; frame[15] = 0xFF;
		/* Payload. */
		memcpy(frame + hdrLen, payload, sizeof(payload));

		encLen = BcmWpaEncryptGroup(&apWpa, frame, hdrLen + sizeof(payload),
		                            sizeof(frame), hdrLen);
		ok("AP encrypt succeeded", encLen > 0);

		/* Now decrypt with our group key. */
		decLen = BcmWpaDecryptGroup(&wpa, frame, encLen, hdrLen);
		ok("group decrypt succeeded", decLen > 0);
		if (decLen > 0) {
			eqBytes("payload survives round trip",
			        frame + hdrLen, payload, sizeof(payload));
		}
	}

	/* Verify unicast decrypt with GTK fails (different key). */
	{
		BcmWpaCtx apWpa;
		uint32_t hdrLen = 24;
		uint8_t payload[] = {0x01, 0x02, 0x03, 0x04};

		memset(&apWpa, 0, sizeof(apWpa));
		BcmWpaInstallKey(&apWpa, kGtk);

		memset(frame, 0, sizeof(frame));
		frame[0] = 0x08; frame[1] = 0x00;
		frame[4] = 0x00; frame[5] = 0x11;  /* unicast receiver */
		memcpy(frame + hdrLen, payload, sizeof(payload));

		encLen = BcmWpaEncrypt(&apWpa, frame, hdrLen + sizeof(payload),
		                       sizeof(frame), hdrLen);

		/* Trying to decrypt with pairwise key (kTk2) should fail because
		 * it was encrypted with GTK. */
		decLen = BcmWpaDecrypt(&wpa, frame, encLen, hdrLen);
		eqU32("pairwise decrypt of GTK-encrypted fails", decLen, 0);
	}

	BcmWpaClearKey(&wpa);
	ok("after clear, no GTK", !BcmWpaHasGtk(&wpa));
}

int main(void) {
	printf("WPA2 frame encryption tests\n");

	testKeyLifecycle();
	testEncryptDecryptRoundTrip();
	testFullPath();
	testReplayProtection();
	testNoKeyRefusal();
	testPnIncrement();
	testGtkDecrypt();
	testKeyReinstallGuard();
	testMaxLengthFrame();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
