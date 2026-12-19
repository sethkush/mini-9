/* The station against a simulated access point.
 *
 * Every frame crosses as bytes: what the station "transmits" is parsed here from
 * raw offsets, and what it receives takes the route interrupt.c gives a real
 * frame. The AP refuses what real ones refuse, and it only hears a station tuned
 * to its channel. Its PTK comes from Prf() and the nonces it saw on the air, never
 * from the station's own state.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../src/bcm/station.h"
#include "../src/bcm/frame.h"
#include "../src/bcm/sha1.h"
#include "../src/bcm/wcrypt.h"

static int failures;

static void ok(const char *what, int cond) {
	printf("%s %s\n", cond ? "ok  " : "FAIL", what);
	if (!cond) failures++;
}

/* ---------------------------------------------------------------- world --- */

static const uint8_t kSta[6] = { 0x00,0x11,0x24,0x01,0x02,0x03 };
static const uint8_t kAp[6]  = { 0x00,0x0C,0x41,0xAA,0xBB,0xCC };
static const uint8_t kHost[6]= { 0x00,0x0C,0x41,0x99,0x99,0x99 };
static const uint8_t kGtk1[17] = "group-key-number";
static const uint8_t kGtk2[17] = "GROUP-KEY-SECOND";
static const uint8_t kAnonce1[33] = "anonce-one-anonce-one-anonce-on";
static const uint8_t kAnonce2[33] = "anonce-two-anonce-two-anonce-tw";
#define AP_CH 6

enum { ASSOC_NONE, ASSOC_AUTHED, ASSOC_DONE };

static struct {
	uint8_t  pmk[32];
	int      open;
	int      assoc;
	uint8_t  ptk[48];
	const uint8_t *anonce;
	uint8_t  snonce[32];
	uint8_t  assocIe[64]; uint32_t assocIeLen;
	uint64_t counter, txPn, gtkPn;
	int      keyed;
	int      dropMsg2, dropMsg4, dropAuth, dropAssoc;
	int      msg2, msg4, grp2, badMic, deauths, auths, assocs;
	int      micReports, micReportPairwise, lastDeauthReason;
	int      msg4Clear;
	int      absent;        /* out of range: probes go unanswered */
	int      unframed;      /* frames that were not valid 802.11 at all */
	uint8_t  data[2048]; uint32_t dataLen; int dataClear;
} ap;

static BcmStation sta;
static uint8_t  radioCh, filter[6];
static uint32_t timers[kBcmStaTimerCount];
static int      linkUp, linkChanges;
static uint8_t  stack[2048]; static uint32_t stackLen; static int stackFrames;
static int      eapolSeen;

/* The station's answers are queued: a real AP never replies from inside the
 * station's own transmit call. */
static uint8_t  air[32][2048]; static uint32_t airLen[32]; static int airN;

static void toSta(const uint8_t *f, uint32_t n) {
	uint8_t work[2048], eth[2048];
	const uint8_t *plain; uint32_t plainLen, ethLen;

	if (!(f[4] & 1) && memcmp(f + 4, kSta, 6) != 0) return;
	if ((f[0] & 0x0C) == 0) { BcmStaOnMgmt(&sta, f, n, 77); return; }
	if (memcmp(filter, f + 10, 6) != 0) return;       /* the card's filter */
	if (!BcmStaRxData(&sta, f, n, work, sizeof(work), &plain, &plainLen)) return;
	if (BcmWlanToEther(&sta.ether, plain, plainLen, eth, sizeof(eth), &ethLen)
	    != kBcmEtherOk) return;
	if (eth[12] == 0x88 && eth[13] == 0x8E) {
		eapolSeen++;
		BcmStaOnEapol(&sta, eth, ethLen);
	} else {
		memcpy(stack, eth, ethLen); stackLen = ethLen; stackFrames++;
	}
}

/* -------------------------------------------------------- access point --- */

static void hdr(uint8_t *f, uint16_t fc, const uint8_t *to, const uint8_t *a3) {
	memset(f, 0, 24);
	BcmPutLe16(f, fc);
	memcpy(f + 4, to, 6); memcpy(f + 10, kAp, 6); memcpy(f + 16, a3, 6);
}

static const uint8_t *beaconRsn; static uint32_t beaconRsnLen;
static const uint8_t kRsnPlain[] = { 48,20, 1,0, 0,0x0F,0xAC,4, 1,0, 0,0x0F,0xAC,4,
                                     1,0, 0,0x0F,0xAC,2, 0,0 };

static uint32_t mkBeacon(uint8_t *f, const uint8_t *to, uint16_t fc) {
	static const uint8_t ies[] = {
		0,7,'H','o','m','e','N','e','t',
		1,8, 0x82,0x84,0x8B,0x96, 0x0C,0x12,0x18,0x24,
		3,1, AP_CH,
		50,4, 0x30,0x48,0x60,0x6C };
	uint32_t n = 24;
	hdr(f, fc, to, kAp);
	memset(f + n, 0, 8); n += 8;
	BcmPutLe16(f + n, 100); n += 2;
	BcmPutLe16(f + n, ap.open ? 0x0421 : 0x0431); n += 2;
	memcpy(f + n, ies, sizeof(ies)); n += sizeof(ies);
	if (!ap.open) { memcpy(f + n, beaconRsn, beaconRsnLen); n += beaconRsnLen; }
	return n;
}

static void apBeacon(void) {
	static const uint8_t bc[6] = { 255,255,255,255,255,255 };
	uint8_t f[256];
	uint32_t n = mkBeacon(f, bc, 0x0080);
	if (radioCh == AP_CH) toSta(f, n);
}

/* Data from the AP's side of the network. encrypt: 0 no, 1 pairwise, 2 group. */
static uint32_t mkData(uint8_t *f, const uint8_t *to, uint16_t type,
                       const uint8_t *p, uint32_t pn, int encrypt) {
	uint32_t n = 24;
	AesCtx aes;
	hdr(f, (uint16_t)(0x0208 | (encrypt ? 0x4000 : 0)), to,
	    type == 0x888E ? kAp : kHost);
	f[n++]=0xAA; f[n++]=0xAA; f[n++]=3; f[n++]=0; f[n++]=0; f[n++]=0;
	f[n++]=(uint8_t)(type >> 8); f[n++]=(uint8_t)type;
	memcpy(f + n, p, pn); n += pn;
	if (encrypt) {
		AesSetKey(&aes, encrypt == 2 ? kGtk1 : ap.ptk + 32);
		n = 24 + CcmpEncrypt(&aes, f, 24, f + 24, 2000, n - 24,
		                     encrypt == 2 ? ++ap.gtkPn : ++ap.txPn,
		                     encrypt == 2 ? 1 : 0);
	}
	return n;
}

static void wrap(const uint8_t *kek, const uint8_t *in, uint32_t n, uint8_t *out) {
	AesCtx k; uint8_t a[8], b[16]; uint32_t i, j, t = 0;
	AesSetKey(&k, kek);
	memset(a, 0xA6, 8); memcpy(out + 8, in, n);
	for (j = 0; j < 6; j++) for (i = 0; i < n / 8; i++) {
		memcpy(b, a, 8); memcpy(b + 8, out + 8 + 8*i, 8);
		AesEncrypt(&k, b); t++;
		memcpy(a, b, 8); a[7] ^= (uint8_t)t;
		memcpy(out + 8 + 8*i, b + 8, 8);
	}
	memcpy(out, a, 8);
}

static void apKeyFrame(uint16_t info, const uint8_t *gtk, uint8_t gtkId,
                       int encrypt) {
	uint8_t e[512], kd[96], mic[20], f[2048];
	uint32_t kn = 0, n = 99; int i;
	memset(e, 0, sizeof(e));
	ap.counter++;
	e[0] = 2; e[1] = 3; e[4] = 2;
	e[5] = (uint8_t)(info >> 8); e[6] = (uint8_t)info; e[8] = 16;
	for (i = 0; i < 8; i++) e[9 + i] = (uint8_t)(ap.counter >> (56 - 8*i));
	if (info & 8) memcpy(e + 17, ap.anonce, 32);
	if (gtk) {
		if (info & 8) { memcpy(kd, beaconRsn, beaconRsnLen); kn = beaconRsnLen; }
		kd[kn++]=0xDD; kd[kn++]=22; kd[kn++]=0; kd[kn++]=0x0F; kd[kn++]=0xAC;
		kd[kn++]=1; kd[kn++]=gtkId; kd[kn++]=0;
		memcpy(kd + kn, gtk, 16); kn += 16;
		if (kn % 8) { kd[kn++] = 0xDD; while (kn % 8) kd[kn++] = 0; }
		wrap(ap.ptk + 16, kd, kn, e + 99);
		n += kn + 8; e[98] = (uint8_t)(kn + 8);
	}
	e[2] = (uint8_t)((n - 4) >> 8); e[3] = (uint8_t)(n - 4);
	if (info & 0x100) { HmacSha1(ap.ptk, 16, e, n, mic); memcpy(e + 81, mic, 16); }
	n = mkData(f, kSta, 0x888E, e, n, encrypt);
	toSta(f, n);
}
#define apMsg1(enc) apKeyFrame(0x008A, NULL, 0, enc)
#define apMsg3(enc) apKeyFrame(0x13CA, kGtk1, 1, enc)

static void apDerive(uint8_t out[48]) {
	uint8_t d[76]; int aa = memcmp(kAp, kSta, 6) < 0;
	int an = memcmp(ap.anonce, ap.snonce, 32) < 0;
	memcpy(d, aa ? kAp : kSta, 6); memcpy(d + 6, aa ? kSta : kAp, 6);
	memcpy(d + 12, an ? ap.anonce : ap.snonce, 32);
	memcpy(d + 44, an ? ap.snonce : ap.anonce, 32);
	Prf(ap.pmk, 32, "Pairwise key expansion", d, 76, out, 48);
}

static int micOk(const uint8_t *kck, const uint8_t *e, uint32_t n) {
	uint8_t c[512], m[20];
	memcpy(c, e, n); memset(c + 81, 0, 16);
	HmacSha1(kck, 16, c, n, m);
	return memcmp(m, e + 81, 16) == 0;
}

static void apEapol(const uint8_t *e, uint32_t n, int clear) {
	uint16_t info = BcmGetBe16(e + 5);
	if (info & 0x0400) {                       /* Error: a MIC failure report */
		if (micOk(ap.ptk, e, n) && (info & 0x0900) == 0x0900) {
			ap.micReports++;
			ap.micReportPairwise = (info & 8) != 0;
		} else ap.badMic++;
		return;
	}
	if (!(info & 8)) {
		if (micOk(ap.ptk, e, n)) ap.grp2++; else ap.badMic++;
		return;
	}
	if (info & 0x200) {                        /* message 4 */
		if (ap.dropMsg4) { ap.dropMsg4--; return; }
		if (!micOk(ap.ptk, e, n)) { ap.badMic++; return; }
		ap.msg4++; ap.msg4Clear = clear; ap.keyed = 1;
		return;
	}
	if (ap.dropMsg2) { ap.dropMsg2--; return; }
	{
		uint8_t ptk[48];
		memcpy(ap.snonce, e + 17, 32);
		apDerive(ptk);
		if (!micOk(ptk, e, n)) { ap.badMic++; return; }
		/* hostapd: the IE must be the one from the association request. */
		if (BcmGetBe16(e + 97) != ap.assocIeLen ||
		    memcmp(e + 99, ap.assocIe, ap.assocIeLen) != 0) return;
		ap.msg2++;
		/* A rekey's new key takes over only when message 4 comes; message 3 is
		 * MICed with the new one, so this stand-in just tracks that. */
		memcpy(ap.ptk, ptk, 48);
	}
}

static void apHear(const uint8_t *f, uint32_t n) {
	uint16_t fc = BcmGetLe16(f);
	uint8_t r[256];

	if (n < 24 || (fc & 3) || (fc & 0x0C) == 4 || (fc & 0x0C) == 0x0C ||
	    memcmp(f + 10, kSta, 6) != 0) { ap.unframed++; return; }

	switch (fc & 0xFC) {
	case 0x40: if (!ap.absent) toSta(r, mkBeacon(r, kSta, 0x0050)); return;
	case 0xB0:
		if (memcmp(f + 4, kAp, 6)) return;
		ap.auths++;
		if (ap.dropAuth) { ap.dropAuth--; return; }
		hdr(r, 0x00B0, kSta, kAp);
		memset(r + 24, 0, 6); r[26] = 2;
		ap.assoc = ASSOC_AUTHED;
		toSta(r, 30); return;
	case 0x00: {
		uint32_t p = 28; int rates = 0, status = 0;
		ap.assocs++;
		if (ap.dropAssoc) { ap.dropAssoc--; return; }
		if (ap.assoc != ASSOC_AUTHED) return;
		ap.assocIeLen = 0;
		while (p + 2 <= n) {
			if (f[p] == 1) rates = f[p + 1];
			if (f[p] == 48) { ap.assocIeLen = f[p+1] + 2u; memcpy(ap.assocIe, f + p, ap.assocIeLen); }
			p += 2u + f[p + 1];
		}
		if (p != n || rates == 0) status = 18;          /* basic rates */
		if (!ap.open && (ap.assocIeLen != 22 || memcmp(ap.assocIe, kRsnPlain, 22)))
			status = 40;                                /* invalid IE */
		hdr(r, 0x0010, kSta, kAp);
		BcmPutLe16(r + 24, 0x0431); BcmPutLe16(r + 26, (uint16_t)status);
		BcmPutLe16(r + 28, 0xC001); r[30] = 1; r[31] = 1; r[32] = 0x82;
		if (!status) ap.assoc = ASSOC_DONE;
		toSta(r, 33); return; }
	case 0xC0: ap.deauths++; ap.lastDeauthReason = f[24] | f[25] << 8;
		ap.assoc = ASSOC_NONE; return;
	case 0x08: {
		uint8_t d[2048]; uint32_t body; uint64_t pn; AesCtx aes; int clear = 1;
		if (memcmp(f + 4, kAp, 6) || !(fc & 0x100)) { ap.unframed++; return; }
		memcpy(d, f, n); body = n - 24;
		if (fc & 0x4000) {
			clear = 0;
			AesSetKey(&aes, ap.ptk + 32);
			body = CcmpDecrypt(&aes, d, 24, d + 24, body, &pn);
			if (!body) { ap.badMic++; return; }
		}
		if (d[24] != 0xAA || d[25] != 0xAA) { ap.unframed++; return; }
		if (d[30] == 0x88 && d[31] == 0x8E) { apEapol(d + 32, body - 8, clear); return; }
		memcpy(ap.data, d + 30, body - 6); ap.dataLen = body - 6; ap.dataClear = clear;
		return; }
	default: ap.unframed++;
	}
}

/* -------------------------------------------------------------- hooks --- */

static int opTx(void *c, const uint8_t *f, uint32_t n, uint8_t r, uint8_t fb) {
	(void)c; (void)r; (void)fb;
	if (radioCh == AP_CH && airN < 32) {
		memcpy(air[airN], f, n); airLen[airN++] = n;
	}
	return 1;
}
static void opCh(void *c, uint8_t ch) { (void)c; radioCh = ch; }
static void opBssid(void *c, const uint8_t *b) { (void)c; memcpy(filter, b, 6); }
static void opTimer(void *c, BcmStaTimer t, uint32_t ms) { (void)c; timers[t] = ms; }
static void opLink(void *c, int up) { (void)c; linkUp = up; linkChanges++; }
static uint32_t opEntropy(void *c) { static uint32_t x; (void)c; return ++x; }

/* log.c handles only %s %c %d %u %x %X %p %% with a zero-padded width. */
static void opLog(void *c, const char *fmt, ...) {
	const char *p;
	(void)c;
	for (p = fmt; *p; p++) if (*p == '%') {
		p++;
		while (*p >= '0' && *p <= '9') p++;
		if (*p == 'l') p++;
		if (!strchr("scduxXp%", *p)) { printf("FAIL log format: %s", fmt); failures++; }
	}
}

static void pump(void) {
	int i;
	for (i = 0; i < airN; i++) apHear(air[i], airLen[i]);
	airN = 0;
}
static void run(void) { while (airN) pump(); }
static void fire(BcmStaTimer t) { timers[t] = 0; BcmStaOnTimer(&sta, t); run(); }

static void reset(void) {
	static const BcmStaOps ops = { NULL, opTx, opCh, opBssid, opTimer, opLink,
	                               opEntropy, opLog };
	memset(&ap, 0, sizeof(ap)); memset(timers, 0, sizeof(timers));
	memset(filter, 0, 6);
	airN = 0; radioCh = 0; linkUp = 0; linkChanges = 0; stackFrames = 0; eapolSeen = 0;
	beaconRsn = kRsnPlain; beaconRsnLen = sizeof(kRsnPlain);
	ap.anonce = kAnonce1;
	Pbkdf2Sha1((const uint8_t *)"correct horse", 13, (const uint8_t *)"HomeNet", 7,
	           4096, ap.pmk, 32);
	BcmStaInit(&sta, &ops, kSta);
	BcmStaSetPmk(&sta, ap.pmk);
}

static void scan(void) {
	static const uint8_t ch[11] = { 1,2,3,4,5,6,7,8,9,10,11 };
	BcmStaScan(&sta, ch, 11, NULL, 0);
	run();
	while (timers[kBcmStaTimerDwell]) fire(kBcmStaTimerDwell);
}

static void joinFully(void) {
	scan();
	BcmStaJoin(&sta, kAp); run();
	apMsg1(0); run(); apMsg3(0); run();
}

static int sendUp(void) {
	uint8_t eth[64];
	memset(eth, 0xFF, 6); memcpy(eth + 6, kSta, 6); eth[12] = 8; eth[13] = 0;
	memcpy(eth + 14, "DHCPDISCOVER", 12);
	if (!BcmStaSendEthernet(&sta, eth, 26)) return 0;
	run();
	return ap.dataLen >= 14 && memcmp(ap.data + 2, "DHCPDISCOVER", 12) == 0;
}

/* -------------------------------------------------------------- tests --- */

static void testCcmpStandardVector(void) {
	/* IEEE 802.11i-2004 annex H.6.4. The round trips below use one CCMP on both
	 * ends and would not notice it being wrong the same way twice. */
	static const uint8_t tk[16] = { 0xc9,0x7c,0x1f,0x67,0xce,0x37,0x11,0x85,
		0x51,0x4a,0x8a,0x19,0xf2,0xbd,0xd5,0x2f };
	uint8_t f[80] = { 0x08,0x48,0xc3,0x2c,0x0f,0xd2,0xe1,0x28,0xa5,0x7c,0x50,0x30,
		0xf1,0x84,0x44,0x08,0xab,0xae,0xa5,0xb8,0xfc,0xba,0x80,0x33,
		0xf8,0xba,0x1a,0x55,0xd0,0x2f,0x85,0xae,0x96,0x7b,0xb6,0x2f,0xb6,0xcd,
		0xa8,0xeb,0x7e,0x78,0xa0,0x50 };
	static const uint8_t want[36] = { 0x0c,0xe7,0x00,0x20,0x76,0x97,0x03,0xb5,
		0xf3,0xd0,0xa2,0xfe,0x9a,0x3d,0xbf,0x23,0x42,0xa6,0x43,0xe4,0x32,0x46,
		0xe8,0x0c,0x3c,0x04,0xd0,0x19,0x78,0x45,0xce,0x0b,0x16,0xf9,0x76,0x23 };
	AesCtx a; uint32_t n;
	printf("\n-- CCMP against the standard's own example --\n");
	AesSetKey(&a, tk);
	n = CcmpEncrypt(&a, f, 24, f + 24, 56, 20, 0xB5039776E70CULL, 0);
	ok("ciphertext and MIC match", n == 36 && memcmp(f + 24, want, 36) == 0);
}

static void testWpa2(void) {
	uint8_t f[2048], saved[2048]; uint32_t n, sn;
	static const uint8_t bc[6] = { 255,255,255,255,255,255 };

	printf("\n-- WPA2: scan, join, handshake, data both ways --\n");
	reset();
	scan();
	ok("the AP on channel 6 was found", BcmBssListCount(&sta.mlme.bssList) == 1);
	ok("classified as WPA2-PSK",
	   BcmMgmtSecurityClass(&sta.mlme.bssList.entries[0]) == kBcmSecWpa2Psk);
	ok("signal strength recorded", sta.mlme.bssList.entries[0].jssi == 77);
	ok("the scan ended on channel 11", radioCh == 11);

	ok("join starts", BcmStaJoin(&sta, kAp) == kBcmStaJoinStarted);
	ok("retuned before transmitting", radioCh == AP_CH && airN == 1);
	run();
	ok("the AP accepted the association", ap.assoc == ASSOC_DONE);
	ok("link still down: no keys yet", !linkUp);
	ok("the stack may not send yet", !sendUp());

	apMsg1(0); run();
	ok("message 2 accepted", ap.msg2 == 1);
	apMsg3(0); run();
	ok("message 4 accepted", ap.msg4 == 1);
	ok("message 4 was in the clear", ap.msg4Clear);
	ok("link up", linkUp && linkChanges == 1);
	ok("nothing sent was malformed", ap.unframed == 0 && ap.badMic == 0);

	ok("station -> AP", sendUp());
	ok("encrypted", !ap.dataClear);

	n = mkData(f, kSta, 0x0800, (const uint8_t *)"DHCPOFFER", 9, 1);
	memcpy(saved, f, n); sn = n;
	toSta(f, n);
	ok("AP -> station", stackFrames == 1 && memcmp(stack + 14, "DHCPOFFER", 9) == 0);
	toSta(saved, sn);
	ok("the same frame replayed is dropped", stackFrames == 1);

	n = mkData(f, bc, 0x0806, (const uint8_t *)"ARP", 3, 2);
	toSta(f, n);
	ok("broadcast under the group key", stackFrames == 2 && stack[0] == 0xFF);

	n = mkData(f, kSta, 0x0800, (const uint8_t *)"INJECTED", 8, 0);
	toSta(f, n);
	ok("cleartext data is dropped", stackFrames == 2 && sta.rxCleartext == 1);
	n = mkData(f, bc, 0x888E, (const uint8_t *)"x", 1, 0);
	toSta(f, n);
	ok("broadcast cleartext EAPOL too", sta.rxCleartext == 2);
	n = mkData(f, kSta, 0x0800, (const uint8_t *)"TAMPERED", 8, 1);
	f[40] ^= 1; toSta(f, n);
	ok("a tampered frame is dropped", stackFrames == 2 && sta.rxDecryptFailed >= 1);

	/* Group rekey arrives encrypted and must be answered encrypted. */
	apKeyFrame(0x1382, kGtk2, 2, 1); run();
	ok("group rekey acknowledged", ap.grp2 == 1 && ap.badMic == 0);
	ok("new group key in use", memcmp(sta.wpa.group[sta.wpa.gtkIndex].raw, kGtk2, 16) == 0);
	ok("pairwise traffic carries on", sendUp());
}

static void testLoss(void) {
	printf("\n-- every handshake frame lost once --\n");
	reset();
	scan();
	ap.dropAuth = 1; ap.dropAssoc = 1; ap.dropMsg2 = 1; ap.dropMsg4 = 1;
	BcmStaJoin(&sta, kAp); run();
	ok("a retry is armed", timers[kBcmStaTimerJoin] != 0);
	fire(kBcmStaTimerJoin); ok("auth repeated", ap.auths == 2);
	fire(kBcmStaTimerJoin); ok("assoc repeated", ap.assocs == 2 && ap.assoc == ASSOC_DONE);
	apMsg1(0); run(); apMsg1(0); run();
	ok("message 1 repeated, message 2 repeated", ap.msg2 == 1);
	apMsg3(0); run();
	ok("message 4 lost", ap.msg4 == 0);
	{
		uint64_t pn; (void)sendUp(); pn = sta.wpa.txPn;
		ap.badMic = 0;
		apMsg3(0); run();
		ok("message 3 repeated in the clear, message 4 repeated", ap.msg4 == 1);
		ok("the packet counter did not restart", sta.wpa.txPn >= pn);
	}
	ok("data flows", sendUp());
}

static void testRekey(void) {
	uint8_t old[16];
	printf("\n-- pairwise rekey --\n");
	reset(); joinFully();
	ok("up", linkUp);
	memcpy(old, sta.wpa.pair.raw, 16);

	/* Message 1 and its answer travel under the old key. This stand-in AP keeps
	 * one PTK, so it hears message 2, checks it, and switches. */
	ap.anonce = kAnonce2;
	apMsg1(1); run();
	ok("message 2 accepted", ap.msg2 == 2);
	ok("the link never dropped", linkUp && linkChanges == 1);
	ok("the old key is still in use", memcmp(sta.wpa.pair.raw, old, 16) == 0);
	apMsg3(0);
	ok("new key installed after message 3", memcmp(sta.wpa.pair.raw, ap.ptk + 32, 16) == 0);
	airN = 0;     /* message 4 is under the old key, which the stand-in dropped */
	ap.txPn = 0;
	ok("data flows under the new key", sendUp());
}

static void testWrongPassphrase(void) {
	uint8_t bad[32];
	printf("\n-- wrong passphrase --\n");
	reset();
	memset(bad, 9, 32);
	BcmStaSetPmk(&sta, bad);
	scan(); BcmStaJoin(&sta, kAp); run();
	apMsg1(0); run();
	ok("the AP rejects message 2", ap.msg2 == 0 && ap.badMic == 1);
	fire(kBcmStaTimerEapol);
	ok("gave up and said goodbye", ap.deauths == 1);
	ok("idle again, link never came up",
	   BcmMlmeGetState(&sta.mlme) == kBcmMlmeIdle && linkChanges == 0);
	BcmStaSetPmk(&sta, ap.pmk);
	ap.deauths = 0;
	BcmStaJoin(&sta, kAp); run(); apMsg1(0); run(); apMsg3(0); run();
	ok("the right one then works", linkUp && sendUp());
}

static void testGoodbyes(void) {
	uint8_t f[32];
	printf("\n-- deauth, disconnect, silence --\n");
	reset(); joinFully();
	hdr(f, 0x00C0, kSta, kAp); f[24] = 7; f[25] = 0;
	memcpy(f + 10, kHost, 6);
	toSta(f, 26);
	ok("a deauth from somebody else is ignored", linkUp);
	memcpy(f + 10, kAp, 6);
	toSta(f, 26);
	ok("one from our AP is enough", !linkUp);
	ok("keys gone, filter cleared", !BcmWpaHasKey(&sta.wpa) && filter[1] == 0);
	ok("no data afterwards", !sendUp());

	reset(); joinFully();
	BcmStaDisconnect(&sta); run();
	ok("disconnect tells the AP", ap.deauths == 1 && !linkUp);

	reset(); joinFully();
	{
		int i;
		for (i = 0; i < 100; i++) { apBeacon(); fire(kBcmStaTimerBeacon); }
		ok("beacons keep it up", linkUp);
		for (i = 0; i < 100 && timers[kBcmStaTimerBeacon]; i++) fire(kBcmStaTimerBeacon);
		ok("silence takes it down after 3 seconds",
		   !linkUp && i >= kBcmStaBeaconMiss - 1 && i <= kBcmStaBeaconMiss + 1);
	}
}

static void testOpen(void) {
	uint8_t f[256]; uint32_t n;
	printf("\n-- open network --\n");
	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL);
	scan();
	ok("join", BcmStaJoin(&sta, kAp) == kBcmStaJoinStarted); run();
	ok("up on association", linkUp);
	ok("cleartext out", sendUp() && ap.dataClear);
	n = mkData(f, kSta, 0x0800, (const uint8_t *)"PLAIN", 5, 0);
	toSta(f, n);
	ok("cleartext in", stackFrames == 1);

	/* Duplicate detection: a retransmission (Retry bit, same sequence
	 * control) of a frame already taken is dropped; a new sequence number
	 * with Retry set, or the same number without it, is not. */
	n = mkData(f, kSta, 0x0800, (const uint8_t *)"SEQ-5", 5, 0);
	f[22] = 0x50; f[23] = 0x00;                      /* sequence 5 */
	toSta(f, n);
	ok("sequence 5 in", stackFrames == 2);
	f[1] |= 0x08;                                    /* Retry */
	toSta(f, n);
	ok("its retransmission dropped", stackFrames == 2 && sta.rxDuplicate == 1);
	f[22] = 0x60;                                    /* sequence 6, Retry */
	toSta(f, n);
	ok("a new sequence number with Retry taken", stackFrames == 3);
	f[1] &= (uint8_t)~0x08;
	toSta(f, n);
	ok("same number without Retry taken (no false drop)", stackFrames == 4 && sta.rxDuplicate == 1);
}

/* A broadcast under a TKIP group key whose Michael MIC is wrong: what an
 * attacker who has guessed a keystream can send. One is reported; a second
 * inside a minute takes the station off the network, and off TKIP, for a
 * minute (IEEE 802.11 8.3.2.4). */
static void forgedTkip(TkipKey *k) {
	static const uint8_t bc[6] = { 255,255,255,255,255,255 };
	uint8_t f[256]; uint32_t n = 24;
	hdr(f, 0x4208, bc, kHost);
	f[n++]=0xAA; f[n++]=0xAA; f[n++]=3; f[n++]=0; f[n++]=0; f[n++]=0; f[n++]=8; f[n++]=0;
	memcpy(f + n, "forged-forged-forged", 20); n += 20;
	n = TkipEncrypt(k, 2, f, n, sizeof(f), 24);
	toSta(f, n);
	run();
}

static void testMichael(void) {
	static const uint8_t gtk[32] = "tkip-group-key-tkip-group-key-tk";
	static const uint8_t tkipBeacon[] = { 48,20, 1,0, 0,0x0F,0xAC,2, 1,0, 0,0x0F,0xAC,4,
		1,0, 0,0x0F,0xAC,2, 0,0 };
	TkipKey good, bad;
	printf("\n-- TKIP countermeasures --\n");
	reset(); joinFully();
	BcmWpaInstallGroup(&sta.wpa, kWpaCipherTkip, gtk, 32, 2, 0);
	TkipSetKey(&good, gtk, 1);
	bad = good; bad.txMic[0] ^= 1;
	stackFrames = 0;
	forgedTkip(&good);
	ok("a good TKIP broadcast is delivered", stackFrames == 1 && sta.rxMichael == 0);
	bad.txTsc = good.txTsc;
	forgedTkip(&bad);
	ok("a forged one is not", stackFrames == 1);
	ok("it counts as a Michael failure", sta.rxMichael == 1);
	ok("and is reported to the AP, as a group failure",
	   ap.micReports == 1 && !ap.micReportPairwise);
	ok("the minute starts", timers[kBcmStaTimerMicFail] == kBcmStaMicFailMs);
	ok("still on the network", linkUp && ap.deauths == 0);
	forgedTkip(&bad);
	ok("a second one inside the minute is reported too", ap.micReports == 2);
	ok("and we leave, reason 14", ap.deauths == 1 && ap.lastDeauthReason == 14 && !linkUp);
	ok("TKIP is blocked for a minute", sta.tkipBlocked &&
	   timers[kBcmStaTimerTkipBlock] == kBcmStaMicFailMs);
	beaconRsn = tkipBeacon; beaconRsnLen = sizeof(tkipBeacon);
	scan();
	ok("so a TKIP network is refused", BcmStaJoin(&sta, kAp) == kBcmStaJoinBlocked);
	fire(kBcmStaTimerTkipBlock);
	ok("and joinable again after it", BcmStaJoin(&sta, kAp) == kBcmStaJoinStarted);

	/* Two failures a minute and more apart are two separate incidents. */
	reset(); joinFully();
	BcmWpaInstallGroup(&sta.wpa, kWpaCipherTkip, gtk, 32, 2, 0);
	TkipSetKey(&bad, gtk, 1); bad.txMic[0] ^= 1;
	forgedTkip(&bad);
	fire(kBcmStaTimerMicFail);
	forgedTkip(&bad);
	ok("failures more than a minute apart: still on", linkUp && ap.deauths == 0 &&
	   ap.micReports == 2);
}

static void testRefusals(void) {
	static const uint8_t mixed[] = { 48,28, 1,0, 0,0x0F,0xAC,4,
		2,0, 0,0x0F,0xAC,2, 0,0x0F,0xAC,4,
		2,0, 0,0x0F,0xAC,8, 0,0x0F,0xAC,2, 0x80,0 };
	static const uint8_t ent[] = { 48,20, 1,0, 0,0x0F,0xAC,4, 1,0, 0,0x0F,0xAC,4,
		1,0, 0,0x0F,0xAC,1, 0,0 };
	static const uint8_t tkip[] = { 48,20, 1,0, 0,0x0F,0xAC,2, 1,0, 0,0x0F,0xAC,4,
		1,0, 0,0x0F,0xAC,2, 0,0 };
	static const uint8_t pmf[] = { 48,20, 1,0, 0,0x0F,0xAC,4, 1,0, 0,0x0F,0xAC,4,
		1,0, 0,0x0F,0xAC,2, 0xC0,0 };
	printf("\n-- what we can and cannot join --\n");
	reset(); beaconRsn = mixed; beaconRsnLen = sizeof(mixed); joinFully();
	ok("WPA2/WPA3 and TKIP/CCMP mixed mode joins", linkUp && sendUp());
	reset(); beaconRsn = ent; beaconRsnLen = sizeof(ent); scan();
	ok("Enterprise refused", BcmStaJoin(&sta, kAp) == kBcmStaJoinUnsupported);
	reset(); beaconRsn = tkip; beaconRsnLen = sizeof(tkip); scan();
	ok("TKIP broadcast now joinable", BcmStaJoin(&sta, kAp) == kBcmStaJoinStarted);
	reset(); beaconRsn = pmf; beaconRsnLen = sizeof(pmf); scan();
	ok("PMF-required refused", BcmStaJoin(&sta, kAp) == kBcmStaJoinUnsupported);
	reset(); BcmStaSetPmk(&sta, NULL); scan();
	ok("no passphrase refused", BcmStaJoin(&sta, kAp) == kBcmStaJoinNoPmk);
	ok("and nothing was transmitted", ap.auths == 0);
}

/* Computer to computer: start an IBSS, answer a probe, carry data both ways
 * with IBSS addressing, and stop the beacon on the way out. */
static uint8_t  bcn[256]; static uint32_t bcnLen; static int bcnCalls; static uint16_t bcnTu;
static void opBeacon(void *c, const uint8_t *f, uint32_t n, uint16_t tu) {
	(void)c; bcnCalls++; bcnTu = tu; bcnLen = f ? n : 0;
	if (f && n <= sizeof(bcn)) memcpy(bcn, f, n);
}

static void testIbss(void) {
	static const BcmStaOps ops = { NULL, opTx, opCh, opBssid, opTimer, opLink,
	                               opEntropy, opLog, opBeacon };
	static const uint8_t peer[6] = { 0x00,0x0D,0x93,0x11,0x22,0x33 };
	BcmBssInfo b;
	uint8_t f[128], eth[64];
	const uint8_t *out; uint32_t outLen;
	BcmEtherResult er;
	uint8_t ebuf[2048]; uint32_t elen = 0;

	printf("ibss\n");
	reset();
	BcmStaInit(&sta, &ops, kSta);
	bcnCalls = 0;
	ok("starts from idle", BcmStaStartIbss(&sta, (const uint8_t *)"Mini", 4, AP_CH, 0));
	ok("tuned to its channel", radioCh == AP_CH);
	ok("link up at once", linkUp == 1 && sta.ready);
	ok("associated, for status", BcmMlmeGetState(&sta.mlme) == kBcmMlmeAssociated);
	ok("BSSID locally administered, not group",
	   (filter[0] & 0x03) == 0x02 && memcmp(filter, sta.ether.bssid, 6) == 0);
	ok("beacon handed to the card, 100 TU", bcnCalls == 1 && bcnLen > 24 && bcnTu == 100);
	ok("the beacon parses as our IBSS", BcmMgmtParseBss(bcn, bcnLen, &b) &&
	   b.ibss && !b.ess && !b.privacy && b.ssidLen == 4 && !memcmp(b.ssid, "Mini", 4) &&
	   b.channel == AP_CH && !memcmp(b.bssid, filter, 6) && b.rateCount == 12);
	ok("no second IBSS on top", !BcmStaStartIbss(&sta, (const uint8_t *)"X", 1, 1, 0));

	/* A broadcast probe request: a probe response straight back. */
	airN = 0;
	memset(f, 0, sizeof(f));
	f[0] = 0x40; memset(f + 4, 0xFF, 6); memcpy(f + 10, peer, 6); memset(f + 16, 0xFF, 6);
	f[24] = 0; f[25] = 0; f[26] = 1; f[27] = 1; f[28] = 0x82;
	BcmStaOnMgmt(&sta, f, 29, 0);
	ok("probe answered", airN == 1 && air[0][0] == 0x50 && !memcmp(air[0] + 4, peer, 6) &&
	   !memcmp(air[0] + 16, filter, 6));
	airN = 0;
	f[25] = 3; memcpy(f + 26, "Foo", 3);
	BcmStaOnMgmt(&sta, f, 29, 0);
	ok("probe for another SSID ignored", airN == 0);

	/* Out: no ToDS; DA, SA, BSSID. */
	memcpy(eth, peer, 6); memcpy(eth + 6, kSta, 6); eth[12] = 8; eth[13] = 0;
	memcpy(eth + 14, "HELLO-PEER!!", 12);
	airN = 0;
	ok("sends", BcmStaSendEthernet(&sta, eth, 26) && airN == 1);
	ok("IBSS addressing out", airN == 1 && (air[0][1] & 3) == 0 &&
	   !memcmp(air[0] + 4, peer, 6) && !memcmp(air[0] + 10, kSta, 6) &&
	   !memcmp(air[0] + 16, filter, 6) && !(air[0][1] & 0x40));

	/* In: from the peer, BSSID in addr3. */
	memset(f, 0, sizeof(f));
	f[0] = 0x08; memcpy(f + 4, kSta, 6); memcpy(f + 10, peer, 6); memcpy(f + 16, filter, 6);
	memcpy(f + 24, "\xAA\xAA\x03\x00\x00\x00\x08\x00HELLO-BACK", 18);
	ok("admitted", BcmStaRxData(&sta, f, 42, NULL, 0, &out, &outLen) == 1);
	er = BcmWlanToEther(&sta.ether, out, outLen, ebuf, sizeof(ebuf), &elen);
	ok("delivered as Ethernet from the peer", er == kBcmEtherOk &&
	   !memcmp(ebuf, kSta, 6) && !memcmp(ebuf + 6, peer, 6) && !memcmp(ebuf + 14, "HELLO-BACK", 10));
	memcpy(f + 16, kAp, 6);
	ok("another IBSS's frame refused", BcmStaRxData(&sta, f, 42, NULL, 0, &out, &outLen) == 0);

	/* A deauth from a peer means nothing in an IBSS. */
	memset(f, 0, 26); f[0] = 0xC0; memcpy(f + 4, kSta, 6); memcpy(f + 10, peer, 6);
	memcpy(f + 16, sta.ether.bssid, 6);
	BcmStaOnMgmt(&sta, f, 26, 0);
	ok("still up after a peer's deauth", sta.ready && sta.ibss);

	airN = 0;
	BcmStaDisconnect(&sta);
	ok("leaving stops the beacon", bcnCalls == 2 && bcnLen == 0);
	ok("and sends no deauth", airN == 0);
	ok("back to infrastructure", !sta.ibss && !sta.ether.adhoc && !sta.ready &&
	   BcmMlmeGetState(&sta.mlme) == kBcmMlmeIdle);

	/* WEP: refused without a key; with one, the beacon says Privacy, what
	 * goes out is protected, a peer's WEP frame decrypts, cleartext is
	 * refused. */
	{
		WepKey keys[4];
		uint8_t g[256], e2[64];
		uint32_t n;
		memset(keys, 0, sizeof(keys));
		BcmStaSetWep(&sta, NULL, 0, 0);
		ok("WEP IBSS refused without a key", !BcmStaStartIbss(&sta, (const uint8_t *)"Mini", 4, AP_CH, 1));
		memcpy(keys[0].key, "\x01\x02\x03\x04\x05", 5); keys[0].len = 5;
		BcmStaSetWep(&sta, keys, 0, 0);
		bcnCalls = 0; airN = 0;
		ok("WEP IBSS starts", BcmStaStartIbss(&sta, (const uint8_t *)"Mini", 4, AP_CH, 1));
		ok("its beacon says Privacy", bcnCalls == 1 && BcmMgmtParseBss(bcn, bcnLen, &b) && b.privacy && b.ibss);
		memcpy(e2, peer, 6); memcpy(e2 + 6, kSta, 6); e2[12] = 8; e2[13] = 0;
		memcpy(e2 + 14, "HELLO-PEER!!", 12);
		ok("sends protected", BcmStaSendEthernet(&sta, e2, 26) && airN == 1 && (air[0][1] & 0x40));
		ok("which the peer decrypts", airN == 1 &&
		   WepDecrypt(&keys[0], air[0], airLen[0], 24) == airLen[0] - 8 &&
		   !memcmp(air[0] + 24 + 8, "HELLO-PEER!!", 12));
		memset(g, 0, sizeof(g));
		g[0] = 0x08; memcpy(g + 4, kSta, 6); memcpy(g + 10, peer, 6); memcpy(g + 16, sta.ether.bssid, 6);
		memcpy(g + 24, "\xAA\xAA\x03\x00\x00\x00\x08\x00HELLO-BACK", 18);
		ok("cleartext from a peer refused", BcmStaRxData(&sta, g, 42, ebuf, sizeof(ebuf), &out, &outLen) == 0);
		g[1] = 0x40;
		n = WepEncrypt(&keys[0], 0, 0x123456, g, 42, sizeof(g), 24);
		ok("a peer's WEP frame admitted", n && BcmStaRxData(&sta, g, n, ebuf, sizeof(ebuf), &out, &outLen) == 1);
		er = BcmWlanToEther(&sta.ether, out, outLen, ebuf + 1024, 1024, &elen);
		ok("and delivered in the clear", er == kBcmEtherOk && !memcmp(ebuf + 1024 + 14, "HELLO-BACK", 10));
		BcmStaDisconnect(&sta);
		BcmStaSetWep(&sta, NULL, 0, 0);
	}
}

/* Auto-join: the scan -> pick -> join chain with no caller in between, which
 * is what lets the link come up while an application holds the Mac. */
static void dwell(void) { run(); while (timers[kBcmStaTimerDwell]) fire(kBcmStaTimerDwell); }

static void testAutoJoin(void) {
	static const uint8_t ch[11] = { 1,2,3,4,5,6,7,8,9,10,11 };
	printf("\n-- auto-join --\n");

	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL); ap.absent = 1;
	ok("starts", BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 3));
	dwell();
	ok("not there: another scan is armed", timers[kBcmStaTimerAuto] == kBcmStaAutoPauseMs);
	ok("and no join tried", ap.auths == 0 && !linkUp);
	ap.absent = 0;
	fire(kBcmStaTimerAuto); dwell();
	ok("there now: joined, with no one asking", linkUp && ap.assoc == ASSOC_DONE);
	ok("and done", sta.autoSsidLen == 0 && timers[kBcmStaTimerAuto] == 0);

	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL); ap.absent = 1;
	BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 2);
	dwell(); fire(kBcmStaTimerAuto); dwell();
	ok("gives up after its scans", sta.autoSsidLen == 0 && timers[kBcmStaTimerAuto] == 0);

	reset(); BcmStaSetPmk(&sta, NULL);                /* WPA2, and no key */
	BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 3);
	dwell();
	ok("no key: stops rather than retrying",
	   sta.autoSsidLen == 0 && timers[kBcmStaTimerAuto] == 0 && ap.auths == 0);

	reset();                                          /* WPA2 with the key */
	BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 3);
	dwell();
	apMsg1(0); run(); apMsg3(0); run();
	ok("WPA2: up after the handshake", linkUp && sta.autoSsidLen == 0);

	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL); ap.absent = 1;
	BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 3);
	dwell();
	BcmStaDisconnect(&sta);
	ok("disconnect cancels it", sta.autoSsidLen == 0 && timers[kBcmStaTimerAuto] == 0);

	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL); ap.dropAuth = 9;
	BcmStaAutoJoin(&sta, (const uint8_t *)"HomeNet", 7, ch, 11, 2);
	dwell();
	while (timers[kBcmStaTimerJoin]) fire(kBcmStaTimerJoin);
	ok("a failed join scans again", timers[kBcmStaTimerAuto] == kBcmStaAutoPauseMs);
	ap.dropAuth = 0;
	fire(kBcmStaTimerAuto); dwell();
	ok("and the second join works", linkUp);
}

/* Scanning while joined: away one channel at a time, the AP told before
 * each departure (null, PM set) and after each return (null, PM clear),
 * nothing of the data path sent while away, home and up at the end. */
static void testBgScan(void) {
	static const uint8_t ch[4] = { 1, AP_CH, 11, 0 };
	int i, k, pm1 = 0, pm0 = 0, away = 0, heldAway = 1, steps = 0;
	uint8_t awayCh[8];
	printf("\n-- scanning while joined --\n");
	reset(); ap.open = 1; BcmStaSetPmk(&sta, NULL);
	scan();
	ok("join", BcmStaJoin(&sta, kAp) == kBcmStaJoinStarted); run();
	ok("up", linkUp);
	ok("starts", BcmStaBgScan(&sta, ch, 4));
	ok("not a second one at once", !BcmStaBgScan(&sta, ch, 4));
	for (i = 0; i < 60 && sta.bgPhase && timers[kBcmStaTimerBgScan]; i++) {
		timers[kBcmStaTimerBgScan] = 0;
		BcmStaOnTimer(&sta, kBcmStaTimerBgScan);
		steps++;
		for (k = 0; k < airN; k++)
			if (air[k][0] == 0x48) { if (air[k][1] & 0x10) pm1++; else pm0++; }
		if (radioCh != AP_CH) { if (away < 8) awayCh[away] = radioCh; away++; if (!sta.txHold) heldAway = 0; }
		run();
	}
	ok("visited the two other channels, not the home one",
	   away == 2 && awayCh[0] == 1 && awayCh[1] == 11);
	ok("data path held while away", heldAway);
	ok("doze before each departure, awake after each return", pm1 == 2 && pm0 == 2);
	ok("finished, home, released", sta.bgPhase == 0 && radioCh == AP_CH && !sta.txHold);
	ok("still joined, data flows", linkUp && sendUp());

	/* Disconnected while away: home, released. */
	ok("starts again", BcmStaBgScan(&sta, ch, 4));
	for (i = 0; i < 10 && radioCh == AP_CH && timers[kBcmStaTimerBgScan]; i++) {
		timers[kBcmStaTimerBgScan] = 0;
		BcmStaOnTimer(&sta, kBcmStaTimerBgScan); run();
	}
	BcmStaDisconnect(&sta); run();
	ok("leaving mid-scan releases the data path", sta.bgPhase == 0 && !sta.txHold && radioCh == AP_CH);
}

/* The AP drops us (deauth, or silence): look for the network again and get
 * back on, without anyone asking. Our own disconnect stays disconnected. */
static void testReconnect(void) {
	uint8_t f[32];
	int i;
	printf("\n-- link lost: back on by itself --\n");
	reset(); joinFully();
	ok("remembers the network", sta.roamSsidLen == 7 && memcmp(sta.roamSsid, "HomeNet", 7) == 0);
	hdr(f, 0x00C0, kSta, kAp); f[24] = 7; f[25] = 0;
	toSta(f, 26);
	ok("deauthed: down", !linkUp);
	ok("a scan for it is scheduled", timers[kBcmStaTimerAuto] != 0 && sta.autoSsidLen == 7);
	fire(kBcmStaTimerAuto);
	for (i = 0; i < 40 && timers[kBcmStaTimerDwell]; i++) fire(kBcmStaTimerDwell);
	apMsg1(0); run(); apMsg3(0); run();
	ok("back on", linkUp && sta.reconnects == 1 && sta.autoSsidLen == 0);
	ok("data flows again", sendUp());

	for (i = 0; i < 100 && timers[kBcmStaTimerBeacon]; i++) fire(kBcmStaTimerBeacon);
	ok("silence: down, and looking", !linkUp && timers[kBcmStaTimerAuto] != 0);
	BcmStaDisconnect(&sta); run();
	ok("our own disconnect stops the search", sta.autoSsidLen == 0 && sta.roamSsidLen == 0);

	reset(); joinFully();
	BcmStaDisconnect(&sta); run();
	ok("disconnecting ourselves: no search", timers[kBcmStaTimerAuto] == 0 && sta.autoSsidLen == 0);
}

/* The network comes back under the same name with other security (an AP
 * reconfigured, or someone else's): not rejoined with the key we hold. And
 * an AP that refuses our key while we reconnect ends the search. A join the
 * user asks for is never refused because auto-join is busy. */
static void testReconnectSecurity(void) {
	uint8_t f[32];
	int i;
	printf("\n-- reconnect: only to the network we knew --\n");
	reset(); joinFully();
	ok("remembers WPA2", sta.roamSecKind == kBcmSecKindPsk);
	hdr(f, 0x00C0, kSta, kAp); f[24] = 7; f[25] = 0;
	toSta(f, 26);
	ap.assoc = ASSOC_NONE;                         /* the AP forgot us too */
	ap.open = 1;                                   /* back, but open now */
	fire(kBcmStaTimerAuto);
	for (i = 0; i < 40 && timers[kBcmStaTimerDwell]; i++) fire(kBcmStaTimerDwell);
	ok("open now: not joined, still looking", !linkUp && ap.assoc == ASSOC_NONE &&
	   sta.autoSsidLen == 7 && timers[kBcmStaTimerAuto] != 0);

	ap.open = 0;                                   /* WPA2 again, another key */
	fire(kBcmStaTimerAuto);
	for (i = 0; i < 40 && timers[kBcmStaTimerDwell]; i++) fire(kBcmStaTimerDwell);
	ok("WPA2 again: joining", ap.assoc == ASSOC_DONE);
	hdr(f, 0x00C0, kSta, kAp); f[24] = 15; f[25] = 0;   /* handshake timeout */
	toSta(f, 26);
	ok("key refused: the search ends", !linkUp && sta.autoSsidLen == 0 &&
	   sta.roamSsidLen == 0 && timers[kBcmStaTimerAuto] == 0);

	reset(); joinFully();
	hdr(f, 0x00C0, kSta, kAp); f[24] = 7; f[25] = 0;
	toSta(f, 26);
	fire(kBcmStaTimerAuto);                        /* auto-join scanning now */
	ok("auto-join is scanning", BcmMlmeGetState(&sta.mlme) == kBcmMlmeScanning);
	BcmStaYield(&sta);
	ok("a user's scan goes first", BcmMlmeGetState(&sta.mlme) == kBcmMlmeIdle && sta.autoSsidLen == 7);
	BcmStaPreempt(&sta);
	ok("a user's join ends auto-join", sta.autoSsidLen == 0 && sta.autoKeep == 0);
}

/* Our AP weak, another with the same name much stronger: move. Not when
 * ours is fine, not for one only a little stronger. */
static void testRoam(void) {
	static const uint8_t kAp2[6] = { 0x02, 0, 0, 0, 0, 0x22 };
	uint8_t f[256];
	uint32_t n;
	int i;
	printf("\n-- roaming to a stronger AP of the same network --\n");
	reset(); joinFully();                  /* toSta hands frames up at jssi 77: weak */
	n = mkBeacon(f, (const uint8_t *)"\xff\xff\xff\xff\xff\xff", 0x0080);
	memcpy(f + 10, kAp2, 6); memcpy(f + 16, kAp2, 6);
	BcmStaOnMgmt(&sta, f, n, 80);          /* a little stronger: no */
	for (i = 0; i < kBcmStaRoamCheckMs / kBcmStaBeaconMs; i++) { apBeacon(); fire(kBcmStaTimerBeacon); }
	ok("3 dB better is not worth it", linkUp && sta.roams == 0);
	while (timers[kBcmStaTimerBgScan]) { apBeacon(); fire(kBcmStaTimerBgScan); }
	BcmStaOnMgmt(&sta, f, n, 200);         /* -56 dBm against -179 */
	for (i = 0; i < kBcmStaRoamCheckMs / kBcmStaBeaconMs && sta.roams == 0; i++) {
		apBeacon(); fire(kBcmStaTimerBeacon);
	}
	ok("much stronger: moved", sta.roams == 1 && ap.deauths == 1 &&
	   memcmp(sta.mlme.target.bssid, kAp2, 6) == 0);
	ok("and still means to be on the network", sta.roamSsidLen == 7);
}

int main(void) {
	printf("station tests, against a simulated access point\n");
	testCcmpStandardVector();
	testWpa2();
	testLoss();
	testRekey();
	testWrongPassphrase();
	testGoodbyes();
	testOpen();
	testRefusals();
	testMichael();
	testIbss();
	testAutoJoin();
	testBgScan();
	testReconnect();
	testReconnectSecurity();
	testRoam();
	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
