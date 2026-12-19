/* Host tests for the EAPOL 4-way handshake.
 *
 * The tests script the full handshake by constructing EAPOL-Key messages
 * as the AP would send them and feeding them to the state machine, then
 * verifying the state transitions, the output frames, and the derived keys.
 *
 * The PTK derivation is tested against its components: we compute the PTK
 * separately using the same inputs and verify it matches what the state
 * machine derived.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/aes.c"
#include "../src/bcm/aeskeywrap.c"
#include "../src/bcm/eapol.c"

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

/* AES Key Wrap (RFC 3394 Section 2.2.1) — encrypt side, for building test
 * messages. Not used in the driver; the driver only unwraps. */
static uint32_t testAesKeyWrap(const AesCtx *kek,
                               const uint8_t *plain, uint32_t plainLen,
                               uint8_t *out) {
	static const uint8_t iv[8] = {0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6};
	uint8_t a[8], b[16];
	uint32_t n = plainLen / 8;
	int j, i;
	uint32_t t;

	if (plainLen < 8 || (plainLen & 7) != 0) return 0;

	memcpy(a, iv, 8);
	memcpy(out + 8, plain, plainLen);

	for (j = 0; j <= 5; j++) {
		for (i = 1; i <= (int)n; i++) {
			uint8_t *ri = out + 8 + ((uint32_t)(i - 1)) * 8;

			memcpy(b, a, 8);
			memcpy(b + 8, ri, 8);
			AesEncrypt(kek, b);

			t = (uint32_t)(n * (uint32_t)j + (uint32_t)i);
			memcpy(a, b, 8);
			a[7] ^= (uint8_t)(t & 0xFF);
			a[6] ^= (uint8_t)((t >> 8) & 0xFF);
			a[5] ^= (uint8_t)((t >> 16) & 0xFF);
			a[4] ^= (uint8_t)((t >> 24) & 0xFF);

			memcpy(ri, b + 8, 8);
		}
	}
	memcpy(out, a, 8);
	return 8 + plainLen;
}

/* --------------------------------------------------------- fixtures -- */

static const uint8_t kSelfAddr[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t kApAddr[6]   = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };

static const uint8_t kPmk[32] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10,
	0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18,
	0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20
};

static const uint8_t kAnonce[32] = {
	0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
	0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
	0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7,
	0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF
};

static const uint8_t kSnonce[32] = {
	0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
	0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF,
	0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7,
	0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF
};

static const uint8_t kReplayCounter[8] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01
};

/* Build a fake EAPOL-Key message 1 (AP → station).
 * Key info: Ack + Pairwise + descriptor version 2 (AES-CCMP).
 * Contains ANonce, no MIC. */
static uint32_t buildMsg1(uint8_t *out, uint32_t outCap) {
	uint32_t bodyLen = kEapolKeyHdrLen;
	uint32_t totalLen = kEapolHdrLen + bodyLen;
	uint8_t *body;

	if (totalLen > outCap) return 0;
	memset(out, 0, totalLen);

	out[0] = 0x02;               /* EAPOL version 2 */
	out[1] = kEapolTypeKey;
	putBe16(out + 2, (uint16_t)bodyLen);

	body = out + kEapolHdrLen;
	body[kKeyDescType] = kEapolKeyTypeRsn;

	/* Key info: Ack + Pairwise + AES-CCMP descriptor version. */
	putBe16(body + kKeyInfo,
	        kEapolKeyInfoAck | kEapolKeyInfoPairwise | kEapolDescVersionAesCcmp);
	putBe16(body + kKeyLen, 16);
	memcpy(body + kKeyReplayCounter, kReplayCounter, 8);
	memcpy(body + kKeyNonce, kAnonce, kEapolNonceLen);

	return totalLen;
}

/* Build a fake EAPOL-Key message 3 (AP → station).
 * Key info: Ack + MIC + Install + Secure + Pairwise + descriptor version 2.
 * Must have a valid MIC computed with the KCK. */
static uint32_t buildMsg3(uint8_t *out, uint32_t outCap,
                          const uint8_t kck[kKckLen]) {
	uint32_t bodyLen = kEapolKeyHdrLen;
	uint32_t totalLen = kEapolHdrLen + bodyLen;
	uint8_t *body;
	uint8_t replayCounter2[8];
	uint8_t mic[kEapolMicLen];

	if (totalLen > outCap) return 0;
	memset(out, 0, totalLen);

	/* Increment replay counter for msg3. */
	memcpy(replayCounter2, kReplayCounter, 8);
	replayCounter2[7] = 0x02;

	out[0] = 0x02;
	out[1] = kEapolTypeKey;
	putBe16(out + 2, (uint16_t)bodyLen);

	body = out + kEapolHdrLen;
	body[kKeyDescType] = kEapolKeyTypeRsn;
	putBe16(body + kKeyInfo,
	        kEapolKeyInfoAck | kEapolKeyInfoMic | kEapolKeyInfoInstall |
	        kEapolKeyInfoSecure | kEapolKeyInfoPairwise |
	        kEapolDescVersionAesCcmp);
	putBe16(body + kKeyLen, 16);
	memcpy(body + kKeyReplayCounter, replayCounter2, 8);
	memcpy(body + kKeyNonce, kAnonce, kEapolNonceLen);

	/* Compute and insert the MIC. MIC is computed over the whole EAPOL frame
	 * with the MIC field zeroed. */
	computeKeyMic(2, kck, out, totalLen, mic);
	memcpy(body + kKeyMic, mic, kEapolMicLen);

	return totalLen;
}

/* Build a fake EAPOL-Key message 3 with an encrypted GTK KDE.
 * The GTK is wrapped with AES Key Wrap using the KEK. */
static uint32_t buildMsg3WithGtk(uint8_t *out, uint32_t outCap,
                                 const uint8_t kck[kKckLen],
                                 const uint8_t kek[kKekLen],
                                 const uint8_t *gtk, uint8_t gtkLen,
                                 uint8_t gtkIndex) {
	uint8_t kde[48];      /* GTK KDE: 2 header + 4 OUI/type + 2 info + gtkLen */
	uint32_t kdeLen;
	uint8_t padded[48];   /* KDE padded to multiple of 8 */
	uint32_t paddedLen;
	uint8_t wrapped[64];
	uint32_t wrappedLen;
	uint32_t bodyLen, totalLen;
	uint8_t *body;
	uint8_t replayCounter2[8];
	uint8_t mic[kEapolMicLen];
	AesCtx kekCtx;

	/* Build GTK KDE. */
	kdeLen = 8 + gtkLen;
	kde[0] = 0xDD;             /* vendor-specific */
	kde[1] = (uint8_t)(kdeLen - 2);  /* length of remaining */
	kde[2] = 0x00; kde[3] = 0x0F; kde[4] = 0xAC;  /* OUI */
	kde[5] = 0x01;             /* data type: GTK */
	kde[6] = gtkIndex & 0x03;  /* key ID in bits 0-1 */
	kde[7] = 0x00;             /* reserved */
	memcpy(kde + 8, gtk, gtkLen);

	/* Pad to multiple of 8 for AES Key Wrap. */
	paddedLen = kdeLen;
	if (paddedLen & 7) {
		uint32_t pad = 8 - (paddedLen & 7);
		memcpy(padded, kde, kdeLen);
		/* Padding uses 0xDD followed by zeros (802.11i-2004 8.5.2 Figure 8-33). */
		padded[paddedLen] = 0xDD;
		memset(padded + paddedLen + 1, 0, pad - 1);
		paddedLen += pad;
	} else {
		memcpy(padded, kde, kdeLen);
	}

	/* Wrap with KEK. */
	AesSetKey(&kekCtx, kek);
	wrappedLen = testAesKeyWrap(&kekCtx, padded, paddedLen, wrapped);
	if (wrappedLen == 0) return 0;

	bodyLen = kEapolKeyHdrLen + wrappedLen;
	totalLen = kEapolHdrLen + bodyLen;
	if (totalLen > outCap) return 0;
	memset(out, 0, totalLen);

	memcpy(replayCounter2, kReplayCounter, 8);
	replayCounter2[7] = 0x02;

	out[0] = 0x02;
	out[1] = kEapolTypeKey;
	putBe16(out + 2, (uint16_t)bodyLen);

	body = out + kEapolHdrLen;
	body[kKeyDescType] = kEapolKeyTypeRsn;
	putBe16(body + kKeyInfo,
	        kEapolKeyInfoAck | kEapolKeyInfoMic | kEapolKeyInfoInstall |
	        kEapolKeyInfoSecure | kEapolKeyInfoPairwise |
	        kEapolKeyInfoEncKeyData | kEapolDescVersionAesCcmp);
	putBe16(body + kKeyLen, 16);
	memcpy(body + kKeyReplayCounter, replayCounter2, 8);
	memcpy(body + kKeyNonce, kAnonce, kEapolNonceLen);
	putBe16(body + kKeyDataLen, (uint16_t)wrappedLen);
	memcpy(body + kKeyData, wrapped, wrappedLen);

	computeKeyMic(2, kck, out, totalLen, mic);
	memcpy(body + kKeyMic, mic, kEapolMicLen);

	return totalLen;
}

/* ============================================================ tests == */

static void testInitialState(void) {
	EapolCtx ctx;

	printf("\n-- initial state --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	eqU32("starts idle", EapolGetState(&ctx), kEapolIdle);
	ok("state name", strcmp(EapolStateName(kEapolIdle), "idle") == 0);
	ok("has PMK", ctx.havePmk == 1);

	EapolStart(&ctx);
	eqU32("after start: wait-msg1", EapolGetState(&ctx), kEapolWaitMsg1);
}

static void testFullHandshake(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], msg3[256];
	uint32_t msg1Len, msg3Len;
	uint8_t expectedPtk[kPtkLen];

	printf("\n-- full 4-way handshake --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	/* Compute expected PTK independently. */
	derivePtk(kPmk, kApAddr, kSelfAddr, kAnonce, kSnonce, expectedPtk, 48);

	/* --- Message 1 --- */
	msg1Len = buildMsg1(msg1, sizeof(msg1));
	ok("msg1 built", msg1Len > 0);

	r = EapolOnFrame(&ctx, msg1, msg1Len);
	eqU32("msg1 → SendMsg2", r.action, kEapolActSendMsg2);
	eqU32("state is wait-msg3", EapolGetState(&ctx), kEapolWaitMsg3);
	ok("msg2 frame built", ctx.frameLen > 0);
	ok("PTK derived", ctx.havePtk == 1);

	/* Verify the PTK matches our independent computation. */
	eqBytes("PTK matches independent derivation", ctx.ptk, expectedPtk, kPtkLen);

	/* Verify msg2 contains our SNonce. */
	{
		const uint8_t *msg2Body = ctx.frameBuf + kEapolHdrLen;
		eqBytes("msg2 contains our SNonce",
		        msg2Body + kKeyNonce, kSnonce, kEapolNonceLen);
	}

	/* Verify msg2 has a MIC (not all zeros). */
	{
		const uint8_t *msg2Mic = ctx.frameBuf + kEapolHdrLen + kKeyMic;
		uint8_t zeros[kEapolMicLen];
		memset(zeros, 0, sizeof(zeros));
		ok("msg2 has non-zero MIC",
		   memcmp(msg2Mic, zeros, kEapolMicLen) != 0);
	}

	/* --- Message 3 --- */
	msg3Len = buildMsg3(msg3, sizeof(msg3), EapolKck(&ctx));
	ok("msg3 built", msg3Len > 0);

	r = EapolOnFrame(&ctx, msg3, msg3Len);
	eqU32("msg3 → KeysReady", r.action, kEapolActKeysReady);
	eqU32("state is done", EapolGetState(&ctx), kEapolDone);
	ok("msg4 frame built", ctx.frameLen > 0);

	/* The TK is the last 16 bytes of the PTK. */
	eqBytes("TK is PTK[32:47]", EapolTk(&ctx),
	        expectedPtk + kKckLen + kKekLen, kTkLen);
}

static void testMsg3MicFailure(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], msg3[256];
	uint32_t msg1Len, msg3Len;

	printf("\n-- msg3 MIC failure --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, msg1Len);

	/* Build msg3 with correct MIC, then tamper. */
	msg3Len = buildMsg3(msg3, sizeof(msg3), EapolKck(&ctx));
	msg3[kEapolHdrLen + kKeyMic] ^= 0x01;

	r = EapolOnFrame(&ctx, msg3, msg3Len);
	eqU32("tampered msg3 → silently discarded", r.action, kEapolActNone);
	eqU32("state still wait-msg3", EapolGetState(&ctx), kEapolWaitMsg3);
}

static void setCounter(uint8_t *f, uint32_t len, uint8_t v, const uint8_t *kck) {
	uint8_t mic[kEapolMicLen];
	memset(f + kEapolHdrLen + kKeyReplayCounter, v == 0xFF ? 0xFF : 0, 8);
	f[kEapolHdrLen + kKeyReplayCounter + 7] = v;
	if (kck == NULL) return;
	memset(f + kEapolHdrLen + kKeyMic, 0, kEapolMicLen);
	computeKeyMic(2, kck, f, len, mic);
	memcpy(f + kEapolHdrLen + kKeyMic, mic, kEapolMicLen);
}

static void testMsg3Repeat(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], msg3[256], ptk[kPtkLen];
	uint32_t n1, n3;

	printf("\n-- msg3 replayed and msg3 repeated --\n");
	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);
	n1 = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, n1);
	n3 = buildMsg3(msg3, sizeof(msg3), EapolKck(&ctx));
	r = EapolOnFrame(&ctx, msg3, n3);
	eqU32("accepted once", r.action, kEapolActKeysReady);
	memcpy(ptk, ctx.ptk, kPtkLen);

	r = EapolOnFrame(&ctx, msg3, n3);
	eqU32("the same frame again is a replay", r.action, kEapolActNone);

	setCounter(msg3, n3, 3, ptk);
	r = EapolOnFrame(&ctx, msg3, n3);
	eqU32("with a new counter our msg4 was lost: resend, do NOT reinstall",
	      r.action, kEapolActSendMsg4);
	eqBytes("PTK untouched", ctx.ptk, ptk, kPtkLen);
}

static void testForgedMsg1(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], forged[256], msg3[256], kck[kKckLen];
	uint32_t n1, n3;

	printf("\n-- a forged msg1 cannot break the handshake --\n");
	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);
	n1 = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, n1);
	memcpy(kck, EapolKck(&ctx), kKckLen);

	memcpy(forged, msg1, n1);
	memset(forged + kEapolHdrLen + kKeyNonce, 0x66, kEapolNonceLen);
	setCounter(forged, n1, 0xFF, NULL);
	EapolOnFrame(&ctx, forged, n1);

	n3 = buildMsg3(msg3, sizeof(msg3), kck);
	r = EapolOnFrame(&ctx, msg3, n3);
	eqU32("the real msg3 still completes it", r.action, kEapolActKeysReady);
	eqBytes("with the real KCK", EapolKck(&ctx), kck, kKckLen);
}

static void testMsg1RepeatAndRsnIe(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256];
	uint32_t n1;
	static const uint8_t ie[4] = { 48, 2, 1, 0 };

	printf("\n-- msg1 repeated; msg2 carries the RSN IE --\n");
	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolSetRsnIe(&ctx, ie, sizeof(ie));
	EapolStart(&ctx);
	n1 = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, n1);
	eqU32("key data length", getBe16(ctx.frameBuf + kEapolHdrLen + kKeyDataLen),
	      sizeof(ie));
	eqBytes("key data is the IE", ctx.frameBuf + kEapolHdrLen + kKeyData, ie,
	        sizeof(ie));
	setCounter(msg1, n1, 2, NULL);
	r = EapolOnFrame(&ctx, msg1, n1);
	eqU32("answered again", r.action, kEapolActSendMsg2);
	eqU32("echoing the new counter",
	      ctx.frameBuf[kEapolHdrLen + kKeyReplayCounter + 7], 2);
}

static void testPadding(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], msg3[256];
	uint32_t n1, n3;

	printf("\n-- trailing padding is not part of the MIC --\n");
	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);
	n1 = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, n1);
	n3 = buildMsg3(msg3, sizeof(msg3), EapolKck(&ctx));
	memset(msg3 + n3, 0xEE, 12);
	r = EapolOnFrame(&ctx, msg3, n3 + 12);
	eqU32("accepted", r.action, kEapolActKeysReady);
}

static void testDescriptorVersionRejection(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256];
	uint32_t msg1Len;

	printf("\n-- descriptor version rejection --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	/* Change descriptor version from 2 (AES-CCMP) to 1 (TKIP). */
	{
		uint16_t ki = getBe16(msg1 + kEapolHdrLen + kKeyInfo);
		ki = (ki & ~kEapolKeyInfoDescVersion) | 1;
		putBe16(msg1 + kEapolHdrLen + kKeyInfo, ki);
	}

	r = EapolOnFrame(&ctx, msg1, msg1Len);
	eqU32("TKIP descriptor version → discarded", r.action, kEapolActNone);
	eqU32("state unchanged", EapolGetState(&ctx), kEapolWaitMsg1);
}

static void testWrongState(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256];
	uint32_t msg1Len;

	printf("\n-- events in wrong state --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	/* Don't call EapolStart — still idle. */

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	r = EapolOnFrame(&ctx, msg1, msg1Len);
	eqU32("msg1 while idle → None", r.action, kEapolActNone);
	eqU32("still idle", EapolGetState(&ctx), kEapolIdle);
}

static void testMsg2MicVerifiable(void) {
	EapolCtx ctx;
	uint8_t msg1[256];
	uint32_t msg1Len;

	printf("\n-- msg2 MIC is verifiable --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, msg1Len);

	/* The msg2 we built should pass MIC verification with our KCK. */
	ok("msg2 MIC verifies",
	   verifyKeyMic(2, EapolKck(&ctx), ctx.frameBuf, ctx.frameLen));

	/* Tamper with msg2 and verify it fails. */
	{
		uint8_t tampered[256];
		memcpy(tampered, ctx.frameBuf, ctx.frameLen);
		tampered[kEapolHdrLen + kKeyNonce + 5] ^= 0x01;
		ok("tampered msg2 MIC fails",
		   !verifyKeyMic(2, EapolKck(&ctx), tampered, ctx.frameLen));
	}
}

static void testPtkDerivationSymmetry(void) {
	uint8_t ptk1[kPtkLen], ptk2[kPtkLen];

	printf("\n-- PTK derivation: address/nonce order doesn't matter --\n");

	/* The PRF sorts inputs, so swapping AA/SA or ANonce/SNonce must
	 * produce the same PTK. */
	derivePtk(kPmk, kApAddr, kSelfAddr, kAnonce, kSnonce, ptk1, 48);
	derivePtk(kPmk, kSelfAddr, kApAddr, kAnonce, kSnonce, ptk2, 48);
	eqBytes("swapped addresses → same PTK", ptk1, ptk2, kPtkLen);

	derivePtk(kPmk, kApAddr, kSelfAddr, kSnonce, kAnonce, ptk2, 48);
	eqBytes("swapped nonces → same PTK", ptk1, ptk2, kPtkLen);
}

static void testTooShortFrame(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t frame[10] = {0};

	printf("\n-- too-short frame --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	r = EapolOnFrame(&ctx, frame, sizeof(frame));
	eqU32("short frame → Failed", r.action, kEapolActFailed);
	eqU32("reason is bad message", r.reason, kEapolReasonBadMsg);
}

static void testStateNames(void) {
	printf("\n-- state names --\n");

	ok("idle", strcmp(EapolStateName(kEapolIdle), "idle") == 0);
	ok("wait-msg1", strcmp(EapolStateName(kEapolWaitMsg1), "wait-msg1") == 0);
	ok("wait-msg3", strcmp(EapolStateName(kEapolWaitMsg3), "wait-msg3") == 0);
	ok("done", strcmp(EapolStateName(kEapolDone), "done") == 0);
	ok("failed", strcmp(EapolStateName(kEapolFailed), "failed") == 0);
}

static void testGtkExtraction(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256], msg3[512];
	uint32_t msg1Len, msg3Len;

	static const uint8_t kGtk[16] = {
		0xF0, 0xE1, 0xD2, 0xC3, 0xB4, 0xA5, 0x96, 0x87,
		0x78, 0x69, 0x5A, 0x4B, 0x3C, 0x2D, 0x1E, 0x0F
	};

	printf("\n-- GTK extraction from msg3 --\n");

	EapolInit(&ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(&ctx);

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(&ctx, msg1, msg1Len);

	msg3Len = buildMsg3WithGtk(msg3, sizeof(msg3),
	                           EapolKck(&ctx), EapolKek(&ctx),
	                           kGtk, 16, 2);
	ok("msg3 with GTK built", msg3Len > 0);

	r = EapolOnFrame(&ctx, msg3, msg3Len);
	eqU32("msg3 → KeysReady", r.action, kEapolActKeysReady);
	ok("GTK extracted", ctx.haveGtk == 1);
	eqU32("GTK length", ctx.gtkLen, 16);
	eqU32("GTK index", ctx.gtkIndex, 2);
	eqBytes("GTK matches", ctx.gtk, kGtk, 16);
}

/* Build a group key handshake message 1 (AP → station).
 * Key info: Ack + MIC + Secure + EncKeyData + descriptor version 2.
 * Pairwise bit is NOT set. Contains the new GTK wrapped with KEK. */
static uint32_t buildGroupMsg1(uint8_t *out, uint32_t outCap,
                               const uint8_t kck[kKckLen],
                               const uint8_t kek[kKekLen],
                               const uint8_t replayCounter[8],
                               const uint8_t *gtk, uint8_t gtkLen,
                               uint8_t gtkIndex) {
	uint8_t kde[48];
	uint32_t kdeLen;
	uint8_t padded[48];
	uint32_t paddedLen;
	uint8_t wrapped[64];
	uint32_t wrappedLen;
	uint32_t bodyLen, totalLen;
	uint8_t *body;
	uint8_t mic[kEapolMicLen];
	AesCtx kekCtx;

	kdeLen = 8 + gtkLen;
	kde[0] = 0xDD;
	kde[1] = (uint8_t)(kdeLen - 2);
	kde[2] = 0x00; kde[3] = 0x0F; kde[4] = 0xAC;
	kde[5] = 0x01;
	kde[6] = gtkIndex & 0x03;
	kde[7] = 0x00;
	memcpy(kde + 8, gtk, gtkLen);

	paddedLen = kdeLen;
	if (paddedLen & 7) {
		uint32_t pad = 8 - (paddedLen & 7);
		memcpy(padded, kde, kdeLen);
		padded[paddedLen] = 0xDD;
		memset(padded + paddedLen + 1, 0, pad - 1);
		paddedLen += pad;
	} else {
		memcpy(padded, kde, kdeLen);
	}

	AesSetKey(&kekCtx, kek);
	wrappedLen = testAesKeyWrap(&kekCtx, padded, paddedLen, wrapped);
	if (wrappedLen == 0) return 0;

	bodyLen = kEapolKeyHdrLen + wrappedLen;
	totalLen = kEapolHdrLen + bodyLen;
	if (totalLen > outCap) return 0;
	memset(out, 0, totalLen);

	out[0] = 0x02;
	out[1] = kEapolTypeKey;
	putBe16(out + 2, (uint16_t)bodyLen);

	body = out + kEapolHdrLen;
	body[kKeyDescType] = kEapolKeyTypeRsn;
	putBe16(body + kKeyInfo,
	        kEapolKeyInfoAck | kEapolKeyInfoMic |
	        kEapolKeyInfoSecure | kEapolKeyInfoEncKeyData |
	        kEapolDescVersionAesCcmp);
	putBe16(body + kKeyLen, 16);
	memcpy(body + kKeyReplayCounter, replayCounter, 8);
	putBe16(body + kKeyDataLen, (uint16_t)wrappedLen);
	memcpy(body + kKeyData, wrapped, wrappedLen);

	computeKeyMic(2, kck, out, totalLen, mic);
	memcpy(body + kKeyMic, mic, kEapolMicLen);

	return totalLen;
}

/* Run the full 4-way handshake to get to kEapolDone state. */
static void runFullHandshake(EapolCtx *ctx) {
	uint8_t msg1[256], msg3[512];
	uint32_t msg1Len, msg3Len;
	static const uint8_t kGtk[16] = {
		0xF0, 0xE1, 0xD2, 0xC3, 0xB4, 0xA5, 0x96, 0x87,
		0x78, 0x69, 0x5A, 0x4B, 0x3C, 0x2D, 0x1E, 0x0F
	};

	EapolInit(ctx, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(ctx);

	msg1Len = buildMsg1(msg1, sizeof(msg1));
	EapolOnFrame(ctx, msg1, msg1Len);

	msg3Len = buildMsg3WithGtk(msg3, sizeof(msg3),
	                           EapolKck(ctx), EapolKek(ctx),
	                           kGtk, 16, 1);
	EapolOnFrame(ctx, msg3, msg3Len);
}

static void testGroupRekey(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t grpMsg1[512];
	uint32_t grpMsg1Len;
	uint8_t replayCtr[8];

	static const uint8_t kNewGtk[16] = {
		0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
		0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x00
	};

	printf("\n-- group key rekey --\n");

	runFullHandshake(&ctx);
	eqU32("state is done", EapolGetState(&ctx), kEapolDone);

	memset(replayCtr, 0, 8);
	replayCtr[7] = 0x03;

	grpMsg1Len = buildGroupMsg1(grpMsg1, sizeof(grpMsg1),
	                            EapolKck(&ctx), EapolKek(&ctx),
	                            replayCtr, kNewGtk, 16, 2);
	ok("group msg1 built", grpMsg1Len > 0);

	r = EapolOnFrame(&ctx, grpMsg1, grpMsg1Len);
	eqU32("group msg1 → GtkRekey", r.action, kEapolActGtkRekey);
	eqU32("still in done state", EapolGetState(&ctx), kEapolDone);
	ok("new GTK extracted", ctx.haveGtk == 1);
	eqU32("new GTK index", ctx.gtkIndex, 2);
	eqBytes("new GTK matches", ctx.gtk, kNewGtk, 16);
	ok("group msg2 built", ctx.frameLen > 0);
	ok("group msg2 MIC verifies",
	   verifyKeyMic(2, EapolKck(&ctx), ctx.frameBuf, ctx.frameLen));
}

static void testGroupRekeyBadMic(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t grpMsg1[512];
	uint32_t grpMsg1Len;
	uint8_t replayCtr[8];

	static const uint8_t kNewGtk[16] = {
		0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80,
		0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0, 0x00
	};

	printf("\n-- group rekey with bad MIC --\n");

	runFullHandshake(&ctx);

	memset(replayCtr, 0, 8);
	replayCtr[7] = 0x03;

	grpMsg1Len = buildGroupMsg1(grpMsg1, sizeof(grpMsg1),
	                            EapolKck(&ctx), EapolKek(&ctx),
	                            replayCtr, kNewGtk, 16, 2);
	grpMsg1[kEapolHdrLen + kKeyMic] ^= 0x01;

	r = EapolOnFrame(&ctx, grpMsg1, grpMsg1Len);
	eqU32("tampered group msg1 → silently discarded", r.action, kEapolActNone);
}

static void testPtkRekey(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256];
	uint32_t msg1Len;

	printf("\n-- PTK rekey --\n");

	runFullHandshake(&ctx);
	eqU32("state is done", EapolGetState(&ctx), kEapolDone);

	/* Build msg1 with a replay counter higher than msg3's (0x02).
	 * PTK rekey msg1 must pass the replay counter check. */
	msg1Len = buildMsg1(msg1, sizeof(msg1));
	msg1[kEapolHdrLen + kKeyReplayCounter + 7] = 0x05;

	{
		uint8_t live[kPtkLen], next[kEapolNonceLen];
		memcpy(live, ctx.ptk, kPtkLen);
		memset(next, 0x77, sizeof(next));
		EapolSetNextSnonce(&ctx, next);
		r = EapolOnFrame(&ctx, msg1, msg1Len);
		eqU32("msg1 while done → SendMsg2", r.action, kEapolActSendMsg2);
		eqU32("still done: the old key works until msg3",
		      EapolGetState(&ctx), kEapolDone);
		eqBytes("live PTK untouched", ctx.ptk, live, kPtkLen);
		eqBytes("a fresh SNonce was used",
		        ctx.frameBuf + kEapolHdrLen + kKeyNonce, next, kEapolNonceLen);
	}
}

static void testPtkRekeyReplayRejection(void) {
	EapolCtx ctx;
	EapolResult r;
	uint8_t msg1[256];
	uint32_t msg1Len;

	printf("\n-- PTK rekey replay rejection --\n");

	runFullHandshake(&ctx);

	/* msg1 with counter ≤ msg3's (0x02) should be silently discarded.
	 * This prevents an attacker from spoofing msg1 to poison our counter. */
	msg1Len = buildMsg1(msg1, sizeof(msg1));
	r = EapolOnFrame(&ctx, msg1, msg1Len);
	eqU32("stale msg1 → discarded", r.action, kEapolActNone);
	eqU32("state still done", EapolGetState(&ctx), kEapolDone);
}

static void testNullGuards(void) {
	EapolResult r;
	uint8_t frame[256];

	printf("\n-- NULL guards --\n");

	EapolInit(NULL, kSelfAddr, kApAddr, kPmk, kSnonce);
	EapolStart(NULL);
	r = EapolOnFrame(NULL, frame, 100);
	eqU32("NULL ctx → Failed", r.action, kEapolActFailed);
	ok("NULL handled without crash", 1);
}

int main(void) {
	printf("EAPOL 4-way handshake tests\n");

	testInitialState();
	testFullHandshake();
	testMsg3MicFailure();
	testMsg3Repeat();
	testForgedMsg1();
	testMsg1RepeatAndRsnIe();
	testPadding();
	testDescriptorVersionRejection();
	testWrongState();
	testMsg2MicVerifiable();
	testPtkDerivationSymmetry();
	testTooShortFrame();
	testStateNames();
	testGtkExtraction();
	testGroupRekey();
	testGroupRekeyBadMic();
	testPtkRekey();
	testPtkRekeyReplayRejection();
	testNullGuards();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
