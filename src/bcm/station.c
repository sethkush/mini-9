/* os9lives -- the station; see station.h */

#include <stddef.h>
#include <string.h>

#include "station.h"
#include "frame.h"

/* 500 kbps units, CCK first: the builders mark the first four as basic. */
static const uint8_t kRates[12] = {
	kBcmRate1Mb,  kBcmRate2Mb,  kBcmRate5p5Mb, kBcmRate11Mb,
	kBcmRate6Mb,  kBcmRate9Mb,  kBcmRate12Mb,  kBcmRate18Mb,
	kBcmRate24Mb, kBcmRate36Mb, kBcmRate48Mb,  kBcmRate54Mb
};

static const uint8_t kZeroAddr[6];

#define LOG(sta, ...) \
	do { if ((sta)->ops.log) (sta)->ops.log((sta)->ops.ctx, __VA_ARGS__); } while (0)

static void timer(BcmStation *sta, BcmStaTimer t, uint32_t ms) {
	if (sta->ops.timer) sta->ops.timer(sta->ops.ctx, t, ms);
}

static void tune(BcmStation *sta, uint8_t channel) {
	sta->channel = channel;
	if (sta->ops.setChannel) sta->ops.setChannel(sta->ops.ctx, channel);
}

static void setBssid(BcmStation *sta, const uint8_t *bssid) {
	memcpy(sta->ether.bssid, bssid, 6);
	if (sta->ops.setBssid) sta->ops.setBssid(sta->ops.ctx, bssid);
}

static void setReady(BcmStation *sta, int ready) {
	if (ready) {
		sta->autoSsidLen = 0;                 /* auto-join done */
		sta->autoKeep = 0;
		if (!sta->ibss && !sta->ap && sta->mlme.target.ssidLen <= sizeof(sta->roamSsid)) {
			memcpy(sta->roamSsid, sta->mlme.target.ssid, sta->mlme.target.ssidLen);
			sta->roamSsidLen = sta->mlme.target.ssidLen;
			sta->roamSecKind = (uint8_t)sta->sec.kind;
		}
	}
	if (sta->ready == ready) return;
	sta->ready = ready;
	if (sta->ops.link) sta->ops.link(sta->ops.ctx, ready);
}

static int txRaw(BcmStation *sta, const uint8_t *frame, uint32_t len,
                 uint8_t rate, uint8_t fallback) {
	if (len == 0 || sta->ops.tx == NULL ||
	    !sta->ops.tx(sta->ops.ctx, frame, len, rate, fallback)) {
		sta->txFailed++;
		return 0;
	}
	return 1;
}

const char *BcmStaSsidText(const uint8_t *ssid, uint8_t len, char out[33]) {
	uint8_t i;
	if (len > 32) len = 32;
	for (i = 0; i < len; i++)
		out[i] = (ssid[i] >= 0x20 && ssid[i] < 0x7F) ? (char)ssid[i] : '?';
	out[len] = 0;
	return out;
}

/* The rate for management frames to the AP: 1 Mbps if it has it, else the
 * lowest rate it lists. A g-only AP (the mini's first, the home AP) lists no
 * 802.11b rates and ignored our 1 Mbps CCK frames: 1 ACK in 12, no probe
 * responses, association requests unanswered (2026-12-12). */
static uint8_t mgmtRate(const BcmStation *sta) {
	const BcmBssInfo *t = &sta->mlme.target;
	uint8_t i, low = 0;
	if (t->rateCount == 0) return kBcmRate1Mb;
	for (i = 0; i < t->rateCount; i++) {
		uint8_t r = (uint8_t)(t->rates[i] & 0x7F);
		if (r == kBcmRate1Mb) return kBcmRate1Mb;
		if (r != 0 && (low == 0 || r < low)) low = r;
	}
	return low ? low : kBcmRate1Mb;
}

/* ------------------------------------------------------------ transmit --- */

static int sendEther(BcmStation *sta, const uint8_t *eth, uint32_t len,
                     uint8_t rate, uint8_t fallback) {
	uint32_t wlanLen = 0;

	sta->ether.protect = BcmWpaHasKey(&sta->wpa);
	if (BcmEtherToWlan(&sta->ether, eth, len, sta->txFrame,
	                   (uint32_t)sizeof(sta->txFrame), &wlanLen) != kBcmEtherOk) {
		sta->txFailed++;
		return 0;
	}
	if (sta->ether.protect) {
		wlanLen = BcmWpaEncrypt(&sta->wpa, sta->txFrame, wlanLen,
		                        (uint32_t)sizeof(sta->txFrame), kBcmWlanHdrLen);
		if (wlanLen == 0) { sta->txFailed++; return 0; }
	}
	return txRaw(sta, sta->txFrame, wlanLen, rate, fallback);
}

int BcmStaSendEthernet(BcmStation *sta, const uint8_t *eth, uint32_t len) {
	if (sta == NULL || eth == NULL) return 0;

	/* Not merely "associated". On a WPA2 network the interval between
	 * association and the keys is exactly when DHCP likes to start, and
	 * anything sent then goes out in the clear. */
	if (!sta->ready) { sta->txNotReady++; return 0; }
	return sendEther(sta, eth, len, RateCtlGetRate(&sta->rateCtl),
	                 RateCtlGetFallbackRate(&sta->rateCtl));
}

/* EAPOL is an ordinary data frame. Handing the bare EAPOL bytes to the raw
 * transmit path makes the card read the EAPOL version as a frame control. */
static int sendEapol(BcmStation *sta) {
	uint8_t eth[kBcmEtherHdrLen + kEapolFrameBufSize];

	if (sta->eapol.frameLen == 0) return 0;
	memcpy(eth, sta->mlme.target.bssid, 6);
	memcpy(eth + 6, sta->ether.self, 6);
	BcmPutBe16(eth + 12, kEapolEtherType);
	memcpy(eth + kBcmEtherHdrLen, sta->eapol.frameBuf, sta->eapol.frameLen);
	return sendEther(sta, eth, kBcmEtherHdrLen + sta->eapol.frameLen,
	                 mgmtRate(sta), 0);
}

static int sendMlmeFrame(BcmStation *sta) {
	return txRaw(sta, sta->mlme.frameBuf, sta->mlme.frameLen, mgmtRate(sta), 0);
}

/* Shared key authentication's third message goes out under WEP. */
static int sendMlmeProtected(BcmStation *sta) {
	uint8_t f[kBcmMlmeFrameBufSize + 8];
	uint32_t n = sta->mlme.frameLen;
	memcpy(f, sta->mlme.frameBuf, n);
	n = BcmWpaEncrypt(&sta->wpa, f, n, sizeof(f), 24);
	return n ? txRaw(sta, f, n, mgmtRate(sta), 0) : 0;
}

static uint8_t wpaCipher(uint8_t suiteType) {
	switch (suiteType) {
	case kBcmCipherCcmp:   return kWpaCipherCcmp;
	case kBcmCipherTkip:   return kWpaCipherTkip;
	case kBcmCipherWep40:  return kWpaCipherWep40;
	case kBcmCipherWep104: return kWpaCipherWep104;
	default:               return kWpaCipherNone;
	}
}

static uint64_t rscFrom(const uint8_t rsc[8]) {
	uint64_t v = 0;
	int i;
	for (i = 5; i >= 0; i--) v = (v << 8) | rsc[i];     /* 48 bits, LE */
	return v;
}

static void sendDeauth(BcmStation *sta, uint16_t reason) {
	uint8_t f[26];
	uint32_t n = BcmMgmtBuildDeauth(f, sizeof(f), sta->ether.self,
	                                sta->mlme.target.bssid, sta->mlme.seq,
	                                reason);
	sta->mlme.seq = (uint16_t)((sta->mlme.seq + 1) & kBcmSeqNumberMax);
	if (n > 0) (void)txRaw(sta, f, n, mgmtRate(sta), 0);
}

/* --------------------------------------------------------- MLME actions --- */

static void leave(BcmStation *sta) {
	int t;
	for (t = 0; t < kBcmStaTimerCount; t++) timer(sta, (BcmStaTimer)t, 0);
	if (sta->bgPhase == 2) tune(sta, sta->bgHome);
	sta->bgPhase = 0;
	sta->txHold = 0;
	setReady(sta, 0);
	BeaconMonStop(&sta->beaconMon);
	sta->secure = 0;
	sta->useEapol = 0;
	memset(&sta->sec, 0, sizeof(sta->sec));
	BcmWpaClearKey(&sta->wpa);
	memset(&sta->eapol, 0, sizeof(sta->eapol));
	setBssid(sta, kZeroAddr);
	RateCtlInit(&sta->rateCtl, 1);
	if (sta->ibss) {
		sta->ibss = 0;
		sta->ether.adhoc = 0;
		if (sta->ops.beacon) sta->ops.beacon(sta->ops.ctx, NULL, 0, 0);
	}
}

/* ----------------------------------------------------------------- IBSS --- */

#define kIbssIntervalTu 100

/* Into `bss`, whether we started it or found it: no authentication, no
 * association, no keys (open only). The card sends our beacon. */
static void ibssUp(BcmStation *sta, const BcmBssInfo *bss, int wep) {
	char text[33];
	uint32_t n;

	/* WEP, as Apple's computer-to-computer networks had: the station's keys
	 * (BcmStaSetWep), every data frame protected both ways. */
	sta->secure = wep && sta->haveWep;
	if (sta->secure) BcmWpaSetWep(&sta->wpa, sta->wepKeys, sta->wepTx);
	sta->ibss = 1;
	sta->ether.adhoc = 1;
	tune(sta, bss->channel);
	setBssid(sta, bss->bssid);
	BcmMlmeStartIbss(&sta->mlme, bss);
	n = BcmMgmtBuildIbssBeacon(sta->beaconFrame, sizeof(sta->beaconFrame),
	                           kBcmMgmtSubtypeBeacon, NULL, sta->ether.self,
	                           bss->bssid, 0, kIbssIntervalTu, sta->secure, bss->ssid,
	                           bss->ssidLen, kRates, (uint8_t)sizeof(kRates),
	                           bss->channel);
	if (n > 0 && sta->ops.beacon)
		sta->ops.beacon(sta->ops.ctx, sta->beaconFrame, n, kIbssIntervalTu);
	RateCtlInit(&sta->rateCtl, bss->rateCount
	            ? RateCtlMaskFromRates(bss->rates, bss->rateCount)
	            : RateCtlMaskFromRates(kRates, (uint8_t)sizeof(kRates)));
	LOG(sta, "sta: computer-to-computer \"%s\" ch %u%s, %02x:%02x:%02x:%02x:%02x:%02x\n",
	    BcmStaSsidText(bss->ssid, bss->ssidLen, text), (unsigned)bss->channel,
	    sta->secure ? " WEP" : "",
	    bss->bssid[0], bss->bssid[1], bss->bssid[2],
	    bss->bssid[3], bss->bssid[4], bss->bssid[5]);
	setReady(sta, 1);
}

/* Someone looking for networks: answer for ours, as an IBSS member must. */
static void ibssProbeResponse(BcmStation *sta, const uint8_t *req, uint32_t len) {
	const BcmBssInfo *t = &sta->mlme.target;
	uint8_t f[128];
	uint32_t pos = 24, n;
	int match = 0, sawSsid = 0;

	while (pos + 2 <= len && pos + 2 + req[pos + 1] <= len) {
		if (req[pos] == kBcmIeTagSsid) {
			sawSsid = 1;
			match = req[pos + 1] == 0 ||
			        (req[pos + 1] == t->ssidLen && memcmp(req + pos + 2, t->ssid, t->ssidLen) == 0);
			break;
		}
		pos += 2u + req[pos + 1];
	}
	if (!sawSsid || !match) return;
	n = BcmMgmtBuildIbssBeacon(f, sizeof(f), kBcmMgmtSubtypeProbeResp, req + 10,
	                           sta->ether.self, t->bssid, sta->mlme.seq,
	                           kIbssIntervalTu, sta->secure, t->ssid, t->ssidLen, kRates,
	                           (uint8_t)sizeof(kRates), t->channel);
	sta->mlme.seq = (uint16_t)((sta->mlme.seq + 1) & kBcmSeqNumberMax);
	if (n > 0) (void)txRaw(sta, f, n, kBcmRate1Mb, 0);
}

int BcmStaStartIbss(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                    uint8_t channel, int wep) {
	BcmBssInfo b;
	uint32_t e1, e2;
	int i;

	if (sta != NULL) sta->roamSsidLen = 0;

	if (sta == NULL || ssid == NULL || ssidLen == 0 || ssidLen > kBcmSsidMaxLen ||
	    channel < 1 || channel > 14 || BcmMlmeGetState(&sta->mlme) != kBcmMlmeIdle ||
	    sta->ap)
		return 0;
	memset(&b, 0, sizeof(b));
	/* A BSSID of our own: random, locally administered, not group. */
	e1 = sta->ops.entropy ? sta->ops.entropy(sta->ops.ctx) : 0x5EED1234UL;
	e2 = sta->ops.entropy ? sta->ops.entropy(sta->ops.ctx) * 2654435761UL : 0x9E3779B9UL;
	for (i = 0; i < 6; i++)
		b.bssid[i] = (uint8_t)(sta->ether.self[i] ^ (i < 4 ? e1 >> (8 * i) : e2 >> (8 * (i - 4))));
	b.bssid[0] = (uint8_t)((b.bssid[0] & 0xFC) | 0x02);
	memcpy(b.srcAddr, sta->ether.self, 6);
	b.subtype = kBcmMgmtSubtypeBeacon;
	b.beaconInterval = kIbssIntervalTu;
	if (wep && !sta->haveWep) return 0;
	b.capabilityInfo = (uint16_t)(kBcmCapIbss | kBcmCapShortPreamble | (wep ? kBcmCapPrivacy : 0));
	b.privacy = wep ? 1 : 0;
	b.ibss = 1;
	b.shortPreamble = 1;
	memcpy(b.ssid, ssid, ssidLen);
	b.ssidLen = ssidLen;
	b.channel = channel;
	memcpy(b.rates, kRates, sizeof(kRates));
	b.rateCount = (uint8_t)sizeof(kRates);
	ibssUp(sta, &b, wep);
	return 1;
}

/* ---------------------------------------------------------- access point --- */

/* Apple's Software Base Station, done in software: OpenFWWF sends no beacons
 * and answers no probes, so the driver does both, as for an IBSS. The card is
 * a member of its own BSS: what our TCP/IP sends goes out FromDS, what the
 * clients send to us comes up the stack, and what they send each other is
 * relayed. */

#define kApIntervalTu 100

static BcmApClient *apFind(BcmStation *sta, const uint8_t *mac) {
	int i;
	for (i = 0; i < kBcmApMaxClients; i++)
		if (sta->apClients[i].state && memcmp(sta->apClients[i].mac, mac, 6) == 0)
			return &sta->apClients[i];
	return NULL;
}

static BcmApClient *apAdd(BcmStation *sta, const uint8_t *mac) {
	BcmApClient *c = apFind(sta, mac);
	int i;
	if (c) return c;
	for (i = 0; i < kBcmApMaxClients; i++)
		if (!sta->apClients[i].state) {
			c = &sta->apClients[i];
			memset(c, 0, sizeof(*c));
			memcpy(c->mac, mac, 6);
			c->state = 1;
			return c;
		}
	return NULL;
}

static uint16_t apSeq(BcmStation *sta) {
	uint16_t s = sta->mlme.seq;
	sta->mlme.seq = (uint16_t)((s + 1) & kBcmSeqNumberMax);
	return s;
}

static void apDeauth(BcmStation *sta, const uint8_t *mac, uint16_t reason) {
	uint8_t f[32];
	uint32_t n = BcmMgmtBuildDeauth(f, sizeof(f), sta->ether.self, mac, apSeq(sta), reason);
	/* BcmMgmtBuildDeauth addresses the AP; from the AP, swap addr1 and 2/3. */
	if (n) {
		memcpy(f + 4, mac, 6);
		memcpy(f + 10, sta->ether.self, 6);
		memcpy(f + 16, sta->ether.self, 6);
		(void)txRaw(sta, f, n, kBcmRate1Mb, 0);
	}
}

static int apCount(const BcmStation *sta) {
	int i, n = 0;
	for (i = 0; i < kBcmApMaxClients; i++) if (sta->apClients[i].state == 2) n++;
	return n;
}

int BcmStaApClientCount(const BcmStation *sta) { return sta && sta->ap ? apCount(sta) : 0; }

static void apMac(char out[18], const uint8_t *m) {
	static const char hx[] = "0123456789abcdef";
	int i;
	for (i = 0; i < 6; i++) {
		out[3 * i] = hx[m[i] >> 4]; out[3 * i + 1] = hx[m[i] & 15];
		out[3 * i + 2] = i < 5 ? ':' : 0;
	}
}

/* The SSID element of a probe or association request: 1 if it names us
 * (or, for a probe, any network). */
static int apSsidMatch(const BcmStation *sta, const uint8_t *ies, uint32_t n, int wildcardOk) {
	uint32_t p = 0;
	while (p + 2 <= n && p + 2u + ies[p + 1] <= n) {
		if (ies[p] == kBcmIeTagSsid)
			return (wildcardOk && ies[p + 1] == 0) ||
			       (ies[p + 1] == sta->apSsidLen && memcmp(ies + p + 2, sta->apSsid, sta->apSsidLen) == 0);
		p += 2u + ies[p + 1];
	}
	return 0;
}

static void apMgmt(BcmStation *sta, const uint8_t *frame, uint32_t len) {
	uint8_t f[300], work[300];
	const uint8_t *sa = frame + 10;
	BcmApClient *c;
	uint32_t n;
	char m[18];
	uint8_t sub = BcmMgmtSubtype(frame);

	if (sub == kBcmMgmtSubtypeProbeReq) {
		if (!apSsidMatch(sta, frame + 24, len - 24, 1)) return;
		n = BcmMgmtBuildApBeacon(f, sizeof(f), kBcmMgmtSubtypeProbeResp, sa, sta->ether.self,
		                         apSeq(sta), kApIntervalTu, sta->secure, sta->apSsid,
		                         sta->apSsidLen, kRates, (uint8_t)sizeof(kRates), sta->apChannel);
		if (n) (void)txRaw(sta, f, n, kBcmRate1Mb, 0);
		return;
	}
	/* Everything else is addressed to us, in our BSS. */
	if (memcmp(frame + 4, sta->ether.self, 6) != 0 ||
	    memcmp(frame + 16, sta->ether.self, 6) != 0) return;
	apMac(m, sa);
	c = apFind(sta, sa);
	if (c) c->idle = 0;

	switch (sub) {
	case kBcmMgmtSubtypeAuth: {
		BcmAuthInfo a;
		uint16_t status = kBcmStatusSuccess, seq = 2;
		const uint8_t *chal = NULL;
		const uint8_t *body = frame;
		uint32_t blen = len;
		if (BcmGetLe16(frame) & kBcmFcProtected) {
			/* Shared key, message 3: the challenge under the client's key. */
			if (len > sizeof(work)) return;
			memcpy(work, frame, len);
			blen = BcmWpaDecrypt(&sta->wpa, work, len, 24);
			if (blen == 0) {
				if (c) c->challengeOut = 0;
				LOG(sta, "ap: %s: wrong WEP key\n", m);
				n = BcmMgmtBuildAuthReply(f, sizeof(f), sa, sta->ether.self, apSeq(sta),
				                          kBcmAuthAlgoShared, 4, kBcmStatusChallengeFailure,
				                          NULL, 0);
				if (n) (void)txRaw(sta, f, n, kBcmRate1Mb, 0);
				return;
			}
			body = work;
		}
		memset(&a, 0, sizeof(a));
		if (!BcmMgmtParseAuth(body, blen, &a)) return;
		if (a.algorithm == kBcmAuthAlgoOpen && a.transactionSeq == 1) {
			c = apAdd(sta, sa);
			if (!c) status = kBcmStatusApFull;
			else { c->state = 1; c->challengeOut = 0; }
		} else if (a.algorithm == kBcmAuthAlgoShared && a.transactionSeq == 1) {
			if (!sta->secure) status = kBcmStatusAlgoUnsupported;
			else if ((c = apAdd(sta, sa)) == NULL) status = kBcmStatusApFull;
			else {
				uint32_t e = sta->ops.entropy ? sta->ops.entropy(sta->ops.ctx) : 0;
				NonceStir(&sta->nonce, (const uint8_t *)&e, sizeof(e));
				NonceGenerate(&sta->nonce, c->challenge, sizeof(c->challenge));
				c->state = 1;
				c->challengeOut = 1;
				chal = c->challenge;
			}
		} else if (a.algorithm == kBcmAuthAlgoShared && a.transactionSeq == 3) {
			seq = 4;
			if (!c || !c->challengeOut || body == frame || a.challengeLen != sizeof(c->challenge) ||
			    memcmp(a.challenge, c->challenge, sizeof(c->challenge)) != 0) {
				status = kBcmStatusChallengeFailure;
				LOG(sta, "ap: %s: wrong answer to the challenge\n", m);
			}
			if (c) c->challengeOut = 0;
		} else {
			status = kBcmStatusAlgoUnsupported;
			seq = (uint16_t)(a.transactionSeq + 1);
		}
		n = BcmMgmtBuildAuthReply(f, sizeof(f), sa, sta->ether.self, apSeq(sta), a.algorithm,
		                          seq, status, chal, chal ? (uint8_t)sizeof(c->challenge) : 0);
		if (n) (void)txRaw(sta, f, n, kBcmRate1Mb, 0);
		return;
	}

	case kBcmMgmtSubtypeAssocReq:
	case kBcmMgmtSubtypeReassocReq: {
		uint32_t ies = 24 + 4 + (sub == kBcmMgmtSubtypeReassocReq ? 6 : 0);
		uint16_t status = kBcmStatusSuccess, aid = 0;
		if (!c || c->challengeOut) { apDeauth(sta, sa, 6); return; }   /* not authenticated */
		if (len < ies || !apSsidMatch(sta, frame + ies, len - ies, 0))
			status = kBcmStatusUnspecifiedFailure;
		else {
			if (c->state != 2) LOG(sta, "ap: %s joined\n", m);
			c->state = 2;
			aid = (uint16_t)(c - sta->apClients + 1);
		}
		n = BcmMgmtBuildAssocResp(f, sizeof(f),
		                          sub == kBcmMgmtSubtypeAssocReq ? kBcmMgmtSubtypeAssocResp
		                                                         : kBcmMgmtSubtypeReassocResp,
		                          sa, sta->ether.self, apSeq(sta),
		                          (uint16_t)(kBcmCapEss | kBcmCapShortPreamble |
		                                     (sta->secure ? kBcmCapPrivacy : 0)),
		                          status, aid, kRates, (uint8_t)sizeof(kRates));
		if (n) (void)txRaw(sta, f, n, kBcmRate1Mb, 0);
		return;
	}

	case kBcmMgmtSubtypeDisassoc:
		if (c && c->state == 2) { c->state = 1; LOG(sta, "ap: %s left\n", m); }
		return;

	case kBcmMgmtSubtypeDeauth:
		if (c) { if (c->state == 2) LOG(sta, "ap: %s left\n", m); memset(c, 0, sizeof(*c)); }
		return;

	default:
		return;
	}
}

/* A data frame from a client: to us, to another client, or to everyone. */
/* 802.11 duplicate detection (9.3.2.11): a unicast frame sent again because
 * our ACK was not heard arrives with the Retry bit set and the same sequence
 * control as the copy already taken. Delivering it would hand the stack every
 * such packet twice (seen with the Linux test AP: duplicate ping replies). Group
 * frames are never retried, so they are not cached. Returns 1 to drop. */
static int isDuplicate(uint16_t fc, uint16_t seqCtl, const uint8_t *ta,
                       uint8_t *lastTa, uint16_t *lastSeq, uint8_t *valid) {
	int dup = (fc & kBcmFcRetry) && *valid && *lastSeq == seqCtl &&
	          (lastTa == NULL || memcmp(lastTa, ta, 6) == 0);
	*lastSeq = seqCtl;
	if (lastTa) memcpy(lastTa, ta, 6);
	*valid = 1;
	return dup;
}

static int apRxData(BcmStation *sta, const uint8_t *frame, uint32_t len, uint32_t hdr,
                    uint8_t *work, uint32_t workCap,
                    const uint8_t **out, uint32_t *outLen) {
	uint16_t fc = BcmGetLe16(frame);
	BcmApClient *c, *to = NULL;
	uint8_t da[6], sa[6];
	uint32_t n;
	int group, deliver;

	if ((fc & (kBcmFcToDs | kBcmFcFromDs)) != kBcmFcToDs ||
	    memcmp(frame + 4, sta->ether.self, 6) != 0) { sta->rxForeign++; return 0; }
	c = apFind(sta, frame + 10);
	if (!c || c->state != 2) {
		/* Class 3 from a stranger: tell it, so it joins again. */
		sta->apClass3++;
		apDeauth(sta, frame + 10, 7);
		return 0;
	}
	c->idle = 0;
	if (((fc >> kBcmFcSubtypeShift) & 0x4) != 0) return 0;    /* null: keepalive only */
	if (isDuplicate(fc, BcmGetLe16(frame + 22), frame + 10, NULL, &c->lastSeqCtl, &c->haveSeq)) {
		sta->rxDuplicate++;
		return 0;
	}
	if (work == NULL || len > workCap) { sta->rxDecryptFailed++; return 0; }

	memcpy(work, frame, len);
	n = len;
	if (fc & kBcmFcProtected) {
		if (!sta->secure) { sta->rxDecryptFailed++; return 0; }
		n = BcmWpaDecrypt(&sta->wpa, work, len, hdr);
		if (n == 0) { sta->rxDecryptFailed++; return 0; }
		sta->rxDecryptOk++;
	} else if (sta->secure) {
		sta->rxCleartext++;
		return 0;
	}
	memcpy(da, work + 16, 6);
	memcpy(sa, work + 10, 6);
	group = (da[0] & 1) != 0;
	if (!group && memcmp(da, sta->ether.self, 6) != 0) to = apFind(sta, da);
	deliver = group || memcmp(da, sta->ether.self, 6) == 0;

	/* Relay: FromDS, addr1 = DA, addr2 = us, addr3 = SA. QoS control, if any,
	 * dropped: our beacons offer no QoS, so clients send none anyway. */
	if (group || (to && to->state == 2)) {
		uint8_t *r = sta->txFrame;
		uint32_t rn = 24 + (n - hdr);
		if (rn <= sizeof(sta->txFrame) - 16) {
			memcpy(r, work, 24);
			memcpy(r + 24, work + hdr, n - hdr);
			BcmPutLe16(r, (uint16_t)(kBcmFcTypeData | kBcmFcFromDs));
			memcpy(r + 4, da, 6);
			memcpy(r + 10, sta->ether.self, 6);
			memcpy(r + 16, sa, 6);
			BcmPutLe16(r + 22, (uint16_t)((sta->ether.seq & kBcmSeqNumberMax) << kBcmSeqNumberShift));
			sta->ether.seq = (uint16_t)((sta->ether.seq + 1) & kBcmSeqNumberMax);
			if (sta->secure) rn = BcmWpaEncrypt(&sta->wpa, r, rn, sizeof(sta->txFrame), 24);
			if (rn && txRaw(sta, r, rn, RateCtlGetRate(&sta->rateCtl),
			                RateCtlGetFallbackRate(&sta->rateCtl)))
				sta->apRelayed++;
		}
	}
	if (!deliver) return 0;

	/* Up the stack in no-DS form: addr1 = DA, addr2 = SA, which is how
	 * BcmWlanToEther reads a frame without distribution system bits. */
	BcmPutLe16(work, (uint16_t)(BcmGetLe16(work) & ~(kBcmFcToDs | kBcmFcFromDs | kBcmFcProtected)));
	memcpy(work + 4, da, 6);
	memcpy(work + 10, sa, 6);
	memcpy(work + 16, sta->ether.self, 6);
	*out = work;
	*outLen = n;
	sta->rxAdmitted++;
	return 1;
}

static void apTick(BcmStation *sta) {
	int i;
	char m[18];
	if (!sta->ap) return;
	for (i = 0; i < kBcmApMaxClients; i++) {
		BcmApClient *c = &sta->apClients[i];
		if (!c->state) continue;
		if (++c->idle > kBcmApIdleSec) {
			apMac(m, c->mac);
			LOG(sta, "ap: %s silent for %u s, dropped\n", m, (unsigned)kBcmApIdleSec);
			apDeauth(sta, c->mac, 4);             /* inactivity */
			memset(c, 0, sizeof(*c));
		}
	}
	timer(sta, kBcmStaTimerAp, kBcmApTickMs);
}

int BcmStaStartAp(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                  uint8_t channel, const WepKey *wep) {
	WepKey keys[4];
	char text[33];
	uint32_t n;

	if (sta != NULL) sta->autoSsidLen = 0, sta->roamSsidLen = 0;
	if (sta == NULL || ssid == NULL || ssidLen == 0 || ssidLen > kBcmSsidMaxLen ||
	    channel < 1 || channel > 14 || sta->ap || sta->ibss ||
	    BcmMlmeGetState(&sta->mlme) != kBcmMlmeIdle) return 0;
	if (wep && wep->len != 5 && wep->len != 13) return 0;
	memset(sta->apClients, 0, sizeof(sta->apClients));
	memcpy(sta->apSsid, ssid, ssidLen);
	sta->apSsidLen = ssidLen;
	sta->apChannel = channel;
	sta->ap = 1;
	sta->ether.ap = 1;
	memcpy(sta->ether.bssid, sta->ether.self, 6);
	BcmWpaClearKey(&sta->wpa);
	sta->secure = wep != NULL;
	if (wep) {
		memset(keys, 0, sizeof(keys));
		keys[0] = *wep;
		BcmWpaSetWep(&sta->wpa, keys, 0);
		memset(keys, 0, sizeof(keys));
	}
	tune(sta, channel);
	setBssid(sta, sta->ether.self);
	n = BcmMgmtBuildApBeacon(sta->beaconFrame, sizeof(sta->beaconFrame), kBcmMgmtSubtypeBeacon,
	                         NULL, sta->ether.self, 0, kApIntervalTu, sta->secure, ssid, ssidLen,
	                         kRates, (uint8_t)sizeof(kRates), channel);
	if (n > 0 && sta->ops.beacon) sta->ops.beacon(sta->ops.ctx, sta->beaconFrame, n, kApIntervalTu);
	RateCtlInit(&sta->rateCtl, RateCtlMaskFromRates(kRates, (uint8_t)sizeof(kRates)));
	timer(sta, kBcmStaTimerAp, kBcmApTickMs);
	LOG(sta, "ap: base station \"%s\" on channel %u, %s\n", BcmStaSsidText(ssid, ssidLen, text),
	    (unsigned)channel, wep ? (wep->len == 5 ? "WEP-40" : "WEP-104") : "open");
	setReady(sta, 1);
	return 1;
}

void BcmStaStopAp(BcmStation *sta) {
	int i;
	if (sta == NULL || !sta->ap) return;
	for (i = 0; i < kBcmApMaxClients; i++)
		if (sta->apClients[i].state) apDeauth(sta, sta->apClients[i].mac, 3);  /* leaving */
	memset(sta->apClients, 0, sizeof(sta->apClients));
	timer(sta, kBcmStaTimerAp, 0);
	setReady(sta, 0);
	sta->ap = 0;
	sta->ether.ap = 0;
	sta->secure = 0;
	BcmWpaClearKey(&sta->wpa);
	setBssid(sta, kZeroAddr);
	if (sta->ops.beacon) sta->ops.beacon(sta->ops.ctx, NULL, 0, 0);
	LOG(sta, "ap: base station off\n");
}

static void startEapol(BcmStation *sta) {
	uint8_t snonce[kEapolNonceLen];
	uint32_t e = sta->ops.entropy ? sta->ops.entropy(sta->ops.ctx) : 0;

	NonceStir(&sta->nonce, (const uint8_t *)&e, sizeof(e));
	NonceGenerate(&sta->nonce, snonce, sizeof(snonce));
	EapolInit(&sta->eapol, sta->ether.self, sta->mlme.target.bssid,
	          sta->pmk, snonce);
	EapolConfigure(&sta->eapol, sta->sec.wpa1, sta->sec.pairwise == kBcmCipherTkip);
	/* Byte for byte what the association request carried. The AP compares. */
	EapolSetRsnIe(&sta->eapol, sta->sec.ie, sta->sec.ieLen);
	EapolStart(&sta->eapol);
	timer(sta, kBcmStaTimerEapol, kBcmStaEapolMs);
}

static void autoScanDone(BcmStation *sta);
static void autoRetry(BcmStation *sta);

static const uint8_t kAllChannels[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };

/* Auto-join for the network we were on, until it is back. */
static void lookAgain(BcmStation *sta) {
	memcpy(sta->autoSsid, sta->roamSsid, sta->roamSsidLen);
	sta->autoSsidLen = sta->roamSsidLen;
	memcpy(sta->autoChannels, kAllChannels, sizeof(kAllChannels));
	sta->autoChanCount = sizeof(kAllChannels);
	sta->autoTries = 20;
	sta->autoKeep = 1;
}

static void act(BcmStation *sta, BcmMlmeResult r) {
	char text[33];
	const BcmBssInfo *t = &sta->mlme.target;

	switch (r.action) {
	case kBcmMlmeActNone:
		break;

	case kBcmMlmeActSendProbe:
		tune(sta, r.channel);          /* before the probe, not after */
		(void)sendMlmeFrame(sta);
		timer(sta, kBcmStaTimerDwell, kBcmStaDwellMs);
		break;

	case kBcmMlmeActScanDone:
		timer(sta, kBcmStaTimerDwell, 0);
		LOG(sta, "sta: scan complete, %u networks\n",
		    (unsigned)BcmBssListCount(&sta->mlme.bssList));
		autoScanDone(sta);
		break;

	case kBcmMlmeActSendAuth:
		LOG(sta, "sta: auth to %02x:%02x:%02x:%02x:%02x:%02x ch %u\n",
		    t->bssid[0], t->bssid[1], t->bssid[2],
		    t->bssid[3], t->bssid[4], t->bssid[5], (unsigned)t->channel);
		if (r.protect) (void)sendMlmeProtected(sta);
		else           (void)sendMlmeFrame(sta);
		timer(sta, kBcmStaTimerJoin, kBcmStaJoinMs);
		break;

	case kBcmMlmeActSendAssoc: {
		uint32_t i, n = sta->mlme.frameLen;
		LOG(sta, "sta: assoc request, %lu bytes\n", (unsigned long)n);
		/* The whole frame, for checking against a capture: the AP ignoring
		 * it is the likeliest reason for no reply. */
		for (i = 0; i < n; i += 16) {
			char h[3 * 16 + 1];
			uint32_t j, k = 0;
			for (j = i; j < n && j < i + 16; j++) {
				static const char x[] = "0123456789abcdef";
				h[k++] = x[sta->mlme.frameBuf[j] >> 4];
				h[k++] = x[sta->mlme.frameBuf[j] & 15];
				h[k++] = ' ';
			}
			h[k] = 0;
			LOG(sta, "sta:   %03lx: %s\n", (unsigned long)i, h);
		}
		(void)sendMlmeFrame(sta);
		timer(sta, kBcmStaTimerJoin, kBcmStaJoinMs);
		break;
	}

	case kBcmMlmeActJoined:
		timer(sta, kBcmStaTimerJoin, 0);
		RateCtlInit(&sta->rateCtl,
		            RateCtlMaskFromRates(t->rates, t->rateCount));
		BeaconMonReset(&sta->beaconMon);
		timer(sta, kBcmStaTimerBeacon, kBcmStaBeaconMs);
		LOG(sta, "sta: associated with \"%s\" ch %u aid %u\n",
		    BcmStaSsidText(t->ssid, t->ssidLen, text),
		    (unsigned)t->channel, (unsigned)sta->mlme.aid);
		if (sta->useEapol) startEapol(sta);
		else               setReady(sta, 1);          /* open, or WEP */
		break;

	case kBcmMlmeActJoinFailed:
		LOG(sta, "sta: join failed, status %u (%s)\n", (unsigned)r.reason,
		    BcmMgmtStatusName(r.reason));
		sta->lastFailStatus = r.reason;
		leave(sta);
		autoRetry(sta);                /* after leave, which stops the timers */
		break;

	case kBcmMlmeActDisconnected:
		LOG(sta, "sta: disconnected, reason %u\n", (unsigned)r.reason);
		sta->lastDropReason = r.reason;
		leave(sta);
		/* Reconnecting, and the AP refused our key (the 4-way handshake
		 * timed out, or the key was found wrong): it is no longer the
		 * network we knew. Trying again would only fail the same way. */
		if (sta->autoKeep && (r.reason == 15 || r.reason == 14 || r.reason == 2)) {
			LOG(sta, "sta: \"%s\" refused our key -- not reconnecting\n",
			    BcmStaSsidText(sta->roamSsid, sta->roamSsidLen, text));
			sta->autoSsidLen = 0;
			sta->autoKeep = 0;
			sta->roamSsidLen = 0;
		}
		if (r.reason != 0 && sta->roamSsidLen != 0 && sta->autoSsidLen == 0) {
			LOG(sta, "sta: link lost -- looking for \"%s\" again\n",
			    BcmStaSsidText(sta->roamSsid, sta->roamSsidLen, text));
			lookAgain(sta);
			sta->reconnects++;
		}
		autoRetry(sta);
		break;
	}
}

/* ------------------------------------------------------------ auto-join --- */

static void autoScan(BcmStation *sta) {
	if (sta->autoSsidLen == 0) return;
	sta->autoTries--;
	if (!BcmStaScan(sta, sta->autoChannels, sta->autoChanCount,
	                sta->autoSsid, sta->autoSsidLen))
		autoRetry(sta);                /* busy: someone else's scan or join */
}

static void autoRetry(BcmStation *sta) {
	char text[33];
	if (sta->autoSsidLen == 0) return;
	if (sta->autoTries == 0 && sta->autoKeep) {      /* a minute: slow down */
		sta->autoTries = 1;
		timer(sta, kBcmStaTimerAuto, 10 * kBcmStaAutoPauseMs);
		return;
	}
	if (sta->autoTries == 0) {
		LOG(sta, "sta: auto-join: giving up on \"%s\"\n",
		    BcmStaSsidText(sta->autoSsid, sta->autoSsidLen, text));
		sta->autoSsidLen = 0;
		return;
	}
	timer(sta, kBcmStaTimerAuto, kBcmStaAutoPauseMs);
}

static void autoScanDone(BcmStation *sta) {
	const BcmBssInfo *best = NULL;
	char text[33];
	uint8_t i;

	if (sta->autoSsidLen == 0) return;
	for (i = 0; i < sta->mlme.bssList.count && i < kBcmMaxBssEntries; i++) {
		const BcmBssInfo *b = &sta->mlme.bssList.entries[i];
		BcmSecChoice c;
		if (b->ssidLen != sta->autoSsidLen || b->ibss ||
		    memcmp(b->ssid, sta->autoSsid, b->ssidLen) != 0)
			continue;
		/* Reconnecting: the same name with other security is another
		 * network (an AP reconfigured, or someone else's). */
		if (sta->autoKeep && BcmMgmtChooseSecurity(b, &c) != (BcmSecKind)sta->roamSecKind)
			continue;
		if (best == NULL || b->jssi > best->jssi) best = b;
	}
	BcmStaSsidText(sta->autoSsid, sta->autoSsidLen, text);
	if (best == NULL) {
		LOG(sta, "sta: auto-join: \"%s\" not found\n", text);
		autoRetry(sta);
		return;
	}
	LOG(sta, "sta: auto-join: \"%s\" on channel %u\n", text, (unsigned)best->channel);
	switch (BcmStaJoin(sta, best->bssid)) {
	case kBcmStaJoinStarted:
		break;
	case kBcmStaJoinNoPmk:
	case kBcmStaJoinUnsupported:
		LOG(sta, "sta: auto-join: cannot join \"%s\" (no key, or its security)\n", text);
		sta->autoSsidLen = 0;
		break;
	default:                           /* busy, or TKIP blocked for now */
		autoRetry(sta);
		break;
	}
}

int BcmStaAutoJoin(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                   const uint8_t *channels, uint8_t count, uint8_t tries) {
	if (sta == NULL || sta->ap || ssid == NULL || ssidLen == 0 ||
	    ssidLen > sizeof(sta->autoSsid) || channels == NULL || count == 0 || tries == 0)
		return 0;
	if (count > sizeof(sta->autoChannels)) count = sizeof(sta->autoChannels);
	memcpy(sta->autoSsid, ssid, ssidLen);
	sta->autoSsidLen = ssidLen;
	sta->autoKeep = 0;
	memcpy(sta->autoChannels, channels, count);
	sta->autoChanCount = count;
	sta->autoTries = tries;
	autoScan(sta);
	return 1;
}

static void actEapol(BcmStation *sta, EapolResult r) {
	char text[33];

	switch (r.action) {
	case kEapolActNone:
		break;

	case kEapolActSendMsg2:
	case kEapolActSendMsg4:
		(void)sendEapol(sta);
		break;

	case kEapolActKeysReady:
		/* Message 4 first. The AP installs its key when message 4 arrives, so
		 * one encrypted with the key it acknowledges cannot be read. On a
		 * rekey the old key is still in place here and encrypts it, which is
		 * also what the AP expects. */
		(void)sendEapol(sta);
		BcmWpaInstallPairwise(&sta->wpa, wpaCipher(sta->sec.pairwise), EapolTk(&sta->eapol),
		                      sta->sec.pairwise == kBcmCipherTkip ? 32 : 16);
		if (sta->eapol.haveGtk)
			BcmWpaInstallGroup(&sta->wpa, wpaCipher(sta->sec.group), EapolGtk(&sta->eapol),
			                   EapolGtkLen(&sta->eapol), EapolGtkIndex(&sta->eapol),
			                   rscFrom(sta->eapol.gtkRsc));
		else if (!sta->sec.wpa1)    /* WPA sends it next, in a handshake of its own */
			LOG(sta, "sta: no group key -- broadcast will not work\n");
		timer(sta, kBcmStaTimerEapol, 0);
		LOG(sta, "sta: keys installed, \"%s\" is up\n",
		    BcmStaSsidText(sta->mlme.target.ssid, sta->mlme.target.ssidLen,
		                   text));
		setReady(sta, 1);
		break;

	case kEapolActGtkRekey:
		(void)sendEapol(sta);
		BcmWpaInstallGroup(&sta->wpa, wpaCipher(sta->sec.group), EapolGtk(&sta->eapol),
		                   EapolGtkLen(&sta->eapol), EapolGtkIndex(&sta->eapol),
		                   rscFrom(sta->eapol.gtkRsc));
		LOG(sta, "sta: group key renewed\n");
		break;

	case kEapolActSendReport:
		(void)sendEapol(sta);
		break;

	case kEapolActFailed:
		/* A runt or malformed frame. Not a verdict on the handshake: anyone
		 * can send one. The timer decides. */
		break;
	}
}

/* ------------------------------------------------------------- requests --- */

void BcmStaInit(BcmStation *sta, const BcmStaOps *ops, const uint8_t self[6]) {
	if (sta == NULL) return;
	memset(sta, 0, sizeof(*sta));
	if (ops != NULL) sta->ops = *ops;
	if (self != NULL) memcpy(sta->ether.self, self, 6);
	BcmMlmeInit(&sta->mlme, sta->ether.self, kRates, (uint8_t)sizeof(kRates),
	            kBcmCapEss | kBcmCapShortPreamble);
	RateCtlInit(&sta->rateCtl, 1);
	NonceInit(&sta->nonce, sta->ether.self, 6);
	BeaconMonInit(&sta->beaconMon, kBcmStaBeaconMiss);
	BssAgeInit(&sta->bssAge);
}

void BcmStaSetWep(BcmStation *sta, const WepKey *keys, uint8_t txIndex, int shared) {
	int i;
	if (sta == NULL) return;
	memset(sta->wepKeys, 0, sizeof(sta->wepKeys));
	sta->haveWep = 0;
	if (keys != NULL)
		for (i = 0; i < 4; i++)
			if (keys[i].len == 5 || keys[i].len == 13) { sta->wepKeys[i] = keys[i]; sta->haveWep = 1; }
	sta->wepTx = (uint8_t)(txIndex & 3);
	sta->wepShared = shared ? 1 : 0;
	if (sta->haveWep && sta->wepKeys[sta->wepTx].len == 0) sta->haveWep = 0;
}

void BcmStaSetPmk(BcmStation *sta, const uint8_t *pmk) {
	if (sta == NULL) return;
	memset(sta->pmk, 0, sizeof(sta->pmk));
	sta->havePmk = (pmk != NULL);
	if (pmk != NULL) memcpy(sta->pmk, pmk, sizeof(sta->pmk));
}

int BcmStaScan(BcmStation *sta, const uint8_t *channels, uint8_t count,
               const uint8_t *ssid, uint8_t ssidLen) {
	BcmMlmeResult r;
	if (sta == NULL || sta->ap) return 0;
	r = BcmMlmeScanStart(&sta->mlme, channels, count, ssid, ssidLen);
	if (r.action != kBcmMlmeActSendProbe) return 0;
	BssAgeInit(&sta->bssAge);
	act(sta, r);
	return 1;
}

/* ------------------------------------------------ scanning while joined -- */

enum { kBgDoze = 1, kBgAway = 2, kBgHome = 3 };
#define kBgDwellMs 40     /* on each other channel */
#define kBgRestMs  150    /* home between channels: traffic keeps moving */

/* A null data frame to the AP, power management bit set or clear: "buffer
 * for me" before leaving the channel, "send it now" on coming back. */
static void sendNull(BcmStation *sta, int pm) {
	uint8_t f[24];
	memset(f, 0, sizeof(f));
	f[0] = 0x48;                                  /* data, null function */
	f[1] = (uint8_t)(0x01 | (pm ? 0x10 : 0));     /* ToDS, PM */
	memcpy(f + 4, sta->mlme.target.bssid, 6);
	memcpy(f + 10, sta->ether.self, 6);
	memcpy(f + 16, sta->mlme.target.bssid, 6);
	(void)txRaw(sta, f, sizeof(f), mgmtRate(sta), 0);
}

int BcmStaBgScan(BcmStation *sta, const uint8_t *channels, uint8_t count) {
	uint8_t i;
	if (sta == NULL || channels == NULL || sta->ap || sta->ibss || !sta->ready ||
	    sta->bgPhase != 0 || BcmMlmeGetState(&sta->mlme) != kBcmMlmeAssociated)
		return 0;
	sta->bgHome = sta->channel;
	sta->bgCount = 0;
	for (i = 0; i < count && sta->bgCount < sizeof(sta->bgChannels); i++)
		if (channels[i] != sta->bgHome && channels[i] != 0)
			sta->bgChannels[sta->bgCount++] = channels[i];
	if (sta->bgCount == 0) return 0;
	sta->bgIdx = 0;
	sta->bgScans++;
	sta->bgPhase = kBgHome;              /* the first step leaves at once */
	timer(sta, kBcmStaTimerBgScan, 1);
	return 1;
}

static int signalDbm(uint8_t jssi) { return jssi ? (int)jssi - 256 : -128; }

/* Another AP with our network's name, clearly stronger than ours (which is
 * weak) and heard since the last roam scan began: move to it. */
static void roamCheck(BcmStation *sta) {
	const BcmBssList *l = &sta->mlme.bssList;
	const BcmBssInfo *cur, *best = NULL;
	uint8_t i, bssid[6];
	char text[33];

	if (!sta->ready || sta->ibss || sta->ap || sta->roamSsidLen == 0) return;
	cur = BcmBssListFind(l, sta->mlme.target.bssid);
	if (cur == NULL || signalDbm(cur->jssi) >= kBcmStaRoamWeakDbm) return;
	for (i = 0; i < l->count && i < kBcmMaxBssEntries; i++) {
		const BcmBssInfo *b = &l->entries[i];
		if (b == cur || b->ibss || b->ssidLen != sta->roamSsidLen ||
		    memcmp(b->ssid, sta->roamSsid, b->ssidLen) != 0 ||
		    sta->bssAge.timestamps[i] <= sta->roamMark ||
		    signalDbm(b->jssi) < signalDbm(cur->jssi) + kBcmStaRoamMarginDb)
			continue;
		if (best == NULL || b->jssi > best->jssi) best = b;
	}
	if (best == NULL) return;
	LOG(sta, "sta: roaming: \"%s\" at %d dBm on channel %u, ours is %d dBm\n",
	    BcmStaSsidText(sta->roamSsid, sta->roamSsidLen, text), signalDbm(best->jssi),
	    (unsigned)best->channel, signalDbm(cur->jssi));
	memcpy(bssid, best->bssid, 6);
	sta->roams++;
	sendDeauth(sta, 3);                  /* leaving */
	act(sta, BcmMlmeDisconnect(&sta->mlme, 0));
	lookAgain(sta);                      /* if this join fails, any AP of ours */
	if (BcmStaJoin(sta, bssid) != kBcmStaJoinStarted) autoRetry(sta);
}

/* Every beacon tick while joined: now and then, if our AP is weak, look
 * around for a better one of the same network. */
static void roamTick(BcmStation *sta) {
	const BcmBssInfo *cur;
	if (++sta->roamTicks < kBcmStaRoamCheckMs / kBcmStaBeaconMs) return;
	sta->roamTicks = 0;
	if (!sta->ready || sta->ibss || sta->bgPhase != 0 || sta->roamSsidLen == 0) return;
	cur = BcmBssListFind(&sta->mlme.bssList, sta->mlme.target.bssid);
	if (cur == NULL || signalDbm(cur->jssi) >= kBcmStaRoamWeakDbm) return;
	roamCheck(sta);         /* heard since the last look: our channel, mostly */
	if (!sta->ready) return;                 /* moved */
	sta->roamMark = sta->scanTick;
	(void)BcmStaBgScan(sta, kAllChannels, sizeof(kAllChannels));
}

static void bgStep(BcmStation *sta) {
	uint8_t probe[128];
	uint32_t n;
	switch (sta->bgPhase) {
	case kBgHome:                        /* rested: tell the AP, then drain */
		sta->txHold = 1;
		sendNull(sta, 1);
		sta->bgWait = 0;
		sta->bgPhase = kBgDoze;
		timer(sta, kBcmStaTimerBgScan, 3);
		break;
	case kBgDoze:                        /* nothing of ours left to send here */
		if (sta->ops.txPending && sta->ops.txPending(sta->ops.ctx) && sta->bgWait++ < 10) {
			timer(sta, kBcmStaTimerBgScan, 2);
			break;
		}
		sta->bgPhase = kBgAway;
		tune(sta, sta->bgChannels[sta->bgIdx]);
		n = BcmMgmtBuildProbeReq(probe, sizeof(probe), sta->ether.self, 0, NULL, 0,
		                         sta->mlme.rates, sta->mlme.rateCount);
		/* Twice: 1 Mbit/s for 802.11b, 6 for g-only access points, which
		 * ignore CCK (the home AP did). */
		if (n) { (void)txRaw(sta, probe, n, kBcmRate1Mb, 0); (void)txRaw(sta, probe, n, kBcmRate6Mb, 0); }
		timer(sta, kBcmStaTimerBgScan, kBgDwellMs);
		break;
	case kBgAway:                        /* back home, and collect what waited */
		tune(sta, sta->bgHome);
		sta->txHold = 0;
		sendNull(sta, 0);
		if (++sta->bgIdx >= sta->bgCount) {
			sta->bgPhase = 0;
			sta->bgDone++;
			LOG(sta, "sta: background scan done, %u networks\n",
			    (unsigned)BcmBssListCount(&sta->mlme.bssList));
			roamCheck(sta);
			break;
		}
		sta->bgPhase = kBgHome;
		timer(sta, kBcmStaTimerBgScan, kBgRestMs);
		break;
	default:
		sta->bgPhase = 0;
		sta->txHold = 0;
		break;
	}
}

void BcmStaYield(BcmStation *sta) {
	if (sta == NULL || sta->autoSsidLen == 0) return;
	if (BcmMlmeGetState(&sta->mlme) == kBcmMlmeScanning)
		act(sta, BcmMlmeDisconnect(&sta->mlme, 0));   /* auto-join retries later */
}

void BcmStaPreempt(BcmStation *sta) {
	BcmMlmeState s;
	if (sta == NULL || sta->autoSsidLen == 0) return;
	sta->autoSsidLen = 0;
	sta->autoKeep = 0;
	s = BcmMlmeGetState(&sta->mlme);
	if (!sta->ready && s != kBcmMlmeIdle)              /* includes a key handshake */
		act(sta, BcmMlmeDisconnect(&sta->mlme, 0));
}

void BcmStaScanAbort(BcmStation *sta) {
	if (sta == NULL) return;
	sta->autoSsidLen = 0;
	if (BcmMlmeGetState(&sta->mlme) != kBcmMlmeScanning) return;
	act(sta, BcmMlmeDisconnect(&sta->mlme, 0));
}

BcmStaJoinResult BcmStaJoin(BcmStation *sta, const uint8_t bssid[6]) {
	const BcmBssInfo *bss;
	BcmSecClass sec;
	BcmMlmeResult r;

	if (sta == NULL || sta->ap || BcmMlmeGetState(&sta->mlme) != kBcmMlmeIdle)
		return kBcmStaJoinBusy;
	bss = BcmBssListFind(&sta->mlme.bssList, bssid);
	if (bss == NULL) return kBcmStaJoinNotFound;
	if (bss->ssidLen != sta->roamSsidLen || memcmp(bss->ssid, sta->roamSsid, bss->ssidLen) != 0)
		sta->roamSsidLen = 0;          /* another network: not the one to go back to */

	if (bss->ibss) {                    /* computer to computer: open or WEP */
		if (bss->channel == 0) return kBcmStaJoinUnsupported;
		if (bss->privacy && !sta->haveWep) return kBcmStaJoinNoPmk;
		ibssUp(sta, bss, bss->privacy);
		return kBcmStaJoinStarted;
	}

	switch (BcmMgmtChooseSecurity(bss, &sta->sec)) {
	case kBcmSecKindOpen:
		break;
	case kBcmSecKindWep:
		if (!sta->haveWep) return kBcmStaJoinNoPmk;
		break;
	case kBcmSecKindPsk:
		if (!sta->havePmk) return kBcmStaJoinNoPmk;
		if (sta->tkipBlocked &&
		    (sta->sec.pairwise == kBcmCipherTkip || sta->sec.group == kBcmCipherTkip)) {
			LOG(sta, "sta: TKIP countermeasures: no TKIP joins for a minute\n");
			return kBcmStaJoinBlocked;
		}
		break;
	default:
		sec = BcmMgmtSecurityClass(bss);
		LOG(sta, "sta: cannot join, security is %s\n", BcmSecClassName(sec));
		return kBcmStaJoinUnsupported;
	}

	/* Both before the first frame: the filter decides whether the AP's reply
	 * is received at all, and the channel whether it was ever heard. */
	sta->secure = sta->sec.kind != kBcmSecKindOpen;
	sta->useEapol = sta->sec.kind == kBcmSecKindPsk;
	BcmWpaClearKey(&sta->wpa);
	if (sta->sec.kind == kBcmSecKindWep)       /* before shared key auth needs it */
		BcmWpaSetWep(&sta->wpa, sta->wepKeys, sta->wepTx);
	sta->rxDecryptOk = 0;
	sta->rxDecryptFailed = 0;
	sta->lastFailStatus = 0;
	sta->lastDropReason = 0;
	BcmMlmeSetSecurity(&sta->mlme,
	                   sta->sec.kind == kBcmSecKindWep && sta->wepShared
	                   ? kBcmAuthAlgoShared : kBcmAuthAlgoOpen,
	                   sta->sec.ieLen ? sta->sec.ie : NULL, sta->sec.ieLen);
	tune(sta, bss->channel);
	setBssid(sta, bssid);

	r = BcmMlmeJoin(&sta->mlme, bssid);
	act(sta, r);
	return kBcmStaJoinStarted;
}

void BcmStaDisconnect(BcmStation *sta) {
	if (sta == NULL) return;
	sta->autoSsidLen = 0;
	sta->roamSsidLen = 0;
	if (BcmMlmeGetState(&sta->mlme) == kBcmMlmeAssociated && !sta->ibss) sendDeauth(sta, 3);
	act(sta, BcmMlmeDisconnect(&sta->mlme, 0));
}

/* --------------------------------------------------------------- events --- */

void BcmStaOnMgmt(BcmStation *sta, const uint8_t *frame, uint32_t len,
                  uint8_t jssi) {
	BcmMlmeState state;

	if (sta == NULL || frame == NULL || len < 24) return;
	if (!BcmMgmtIsManagement(frame)) return;
	if (sta->ap) { apMgmt(sta, frame, len); return; }
	state = BcmMlmeGetState(&sta->mlme);

	switch (BcmMgmtSubtype(frame)) {
	case kBcmMgmtSubtypeBeacon:
	case kBcmMgmtSubtypeProbeResp: {
		BcmBssInfo bss;
		const BcmBssInfo *found;

		if (!BcmMgmtParseBss(frame, len, &bss)) return;
		bss.jssi = jssi;
		if (bss.channel == 0) bss.channel = sta->channel;

		if (state == kBcmMlmeAssociated &&
		    memcmp(bss.bssid, sta->mlme.target.bssid, 6) == 0)
			BeaconMonBeaconReceivedWithRssi(&sta->beaconMon, jssi);

		act(sta, BcmMlmeOnBeacon(&sta->mlme, &bss));
		/* Joined, the list is kept current from every beacon heard -- the
		 * home channel all the time, the others during a background scan
		 * -- so the AirPort menu is not a picture of the last idle scan. */
		if (state == kBcmMlmeAssociated && !sta->ibss)
			(void)BcmBssListUpdate(&sta->mlme.bssList, &bss);
		found = BcmBssListFind(&sta->mlme.bssList, bss.bssid);
		if (found != NULL)
			BssAgeTouch(&sta->bssAge,
			            (uint8_t)(found - sta->mlme.bssList.entries),
			            ++sta->scanTick);
		return;
	}
	case kBcmMgmtSubtypeProbeReq:
		if (sta->ibss && state == kBcmMlmeAssociated) ibssProbeResponse(sta, frame, len);
		return;
	default:
		break;
	}
	if (sta->ibss) return;          /* no AP to authenticate or deauthenticate us */

	/* Everything below changes the connection, so it has to be from the AP we
	 * are dealing with and addressed to us. */
	if (state != kBcmMlmeAuthenticating && state != kBcmMlmeAssociating &&
	    state != kBcmMlmeAssociated) return;
	if (memcmp(frame + 10, sta->mlme.target.bssid, 6) != 0) return;
	if (memcmp(frame + 4, sta->ether.self, 6) != 0 && !(frame[4] & 1)) return;

	switch (BcmMgmtSubtype(frame)) {
	case kBcmMgmtSubtypeAuth: {
		BcmAuthInfo a;
		if (BcmMgmtParseAuth(frame, len, &a)) {
			LOG(sta, "sta: auth reply: seq %u status %u\n",
			    (unsigned)a.transactionSeq, (unsigned)a.statusCode);
			act(sta, BcmMlmeOnAuthResp(&sta->mlme, &a));
		} else LOG(sta, "sta: auth reply did not parse (%lu bytes)\n", (unsigned long)len);
		break;
	}
	case kBcmMgmtSubtypeAssocResp:
	case kBcmMgmtSubtypeReassocResp: {
		BcmAssocRespInfo a;
		if (BcmMgmtParseAssocResp(frame, len, &a)) {
			LOG(sta, "sta: assoc reply: status %u aid %u\n",
			    (unsigned)a.statusCode, (unsigned)a.aid);
			act(sta, BcmMlmeOnAssocResp(&sta->mlme, &a));
		} else LOG(sta, "sta: assoc reply did not parse (%lu bytes)\n", (unsigned long)len);
		break;
	}
	case kBcmMgmtSubtypeDeauth:
	case kBcmMgmtSubtypeDisassoc:
		LOG(sta, "sta: %s from the AP, reason %u\n",
		    BcmMgmtSubtype(frame) == kBcmMgmtSubtypeDeauth ? "deauth" : "disassoc",
		    len >= 26 ? (unsigned)BcmGetLe16(frame + 24) : 0u);
		/* One is enough: an AP normally sends exactly one, and then ignores
		 * us. It can be forged, and without 802.11w there is no telling; a
		 * count threshold only made real ones look like a dead network. */
		act(sta, BcmMlmeDisconnect(&sta->mlme,
		         len >= 26 ? BcmGetLe16(frame + 24) : 0));
		break;
	default:
		break;
	}
}

void BcmStaOnEapol(BcmStation *sta, const uint8_t *eth, uint32_t len) {
	if (sta == NULL || eth == NULL || len < kBcmEtherHdrLen) return;
	if (!sta->secure || BcmMlmeGetState(&sta->mlme) != kBcmMlmeAssociated)
		return;
	if (memcmp(eth, sta->ether.self, 6) != 0) return;

	/* A rekey needs a nonce we have not used; have one waiting. */
	if (EapolGetState(&sta->eapol) == kEapolDone &&
	    !sta->eapol.haveNextSnonce) {
		uint8_t n[kEapolNonceLen];
		NonceGenerate(&sta->nonce, n, sizeof(n));
		EapolSetNextSnonce(&sta->eapol, n);
	}
	actEapol(sta, EapolOnFrame(&sta->eapol, eth + kBcmEtherHdrLen,
	                           len - kBcmEtherHdrLen));
}

void BcmStaOnTimer(BcmStation *sta, BcmStaTimer t) {
	if (sta == NULL) return;

	switch (t) {
	case kBcmStaTimerDwell:
		act(sta, BcmMlmeOnScanTimeout(&sta->mlme));
		break;

	case kBcmStaTimerJoin:
		/* Each ignores the other's state. */
		if (BcmMlmeGetState(&sta->mlme) == kBcmMlmeAuthenticating)
			act(sta, BcmMlmeOnAuthTimeout(&sta->mlme));
		else
			act(sta, BcmMlmeOnAssocTimeout(&sta->mlme));
		break;

	case kBcmStaTimerEapol:
		if (!sta->secure || sta->ready ||
		    BcmMlmeGetState(&sta->mlme) != kBcmMlmeAssociated) break;
		LOG(sta, "sta: handshake timed out in %s%s\n",
		    EapolStateName(EapolGetState(&sta->eapol)),
		    EapolGetState(&sta->eapol) == kEapolWaitMsg3
		        ? " -- wrong passphrase?" : "");
		sendDeauth(sta, 15);           /* 4-way handshake timeout */
		act(sta, BcmMlmeDisconnect(&sta->mlme, 15));
		break;

	case kBcmStaTimerBeacon:
		if (BcmMlmeGetState(&sta->mlme) != kBcmMlmeAssociated) break;
		if (!BeaconMonTick(&sta->beaconMon)) {
			LOG(sta, "sta: the access point has gone quiet\n");
			act(sta, BcmMlmeDisconnect(&sta->mlme, 4));
			break;
		}
		timer(sta, kBcmStaTimerBeacon, kBcmStaBeaconMs);
		roamTick(sta);
		break;

	case kBcmStaTimerMicFail:
		sta->micFailRecent = 0;
		break;

	case kBcmStaTimerTkipBlock:
		sta->tkipBlocked = 0;
		LOG(sta, "sta: TKIP countermeasures over\n");
		break;

	case kBcmStaTimerAp:
		apTick(sta);
		break;

	case kBcmStaTimerAuto:
		autoScan(sta);
		break;

	case kBcmStaTimerBgScan:
		bgStep(sta);
		break;

	case kBcmStaTimerCount:
		break;
	}
}

/* A frame whose ICV was right and whose Michael MIC was wrong: forged, as
 * far as anyone can tell. Report it; a second within a minute means leave
 * and stay off TKIP for a minute (IEEE 802.11 8.3.2.4). */
static void michaelFailure(BcmStation *sta, int group) {
	sta->rxMichael++;
	LOG(sta, "sta: TKIP MIC failure (%s)\n", group ? "group" : "pairwise");
	actEapol(sta, EapolMicFailure(&sta->eapol, !group));
	if (!sta->micFailRecent) {
		sta->micFailRecent = 1;
		timer(sta, kBcmStaTimerMicFail, kBcmStaMicFailMs);
		return;
	}
	LOG(sta, "sta: second TKIP MIC failure within a minute: countermeasures\n");
	sta->tkipBlocked = 1;
	sendDeauth(sta, 14);                    /* MIC failure */
	act(sta, BcmMlmeDisconnect(&sta->mlme, 14));
	timer(sta, kBcmStaTimerTkipBlock, kBcmStaMicFailMs);
}

/* -------------------------------------------------------------- receive --- */

static int isEapol(const uint8_t *frame, uint32_t len, uint32_t hdr) {
	static const uint8_t snap[8] = { 0xAA,0xAA,0x03,0,0,0, 0x88,0x8E };
	return len >= hdr + 8 && memcmp(frame + hdr, snap, 8) == 0;
}

int BcmStaRxData(BcmStation *sta, const uint8_t *frame, uint32_t len,
                 uint8_t *work, uint32_t workCap,
                 const uint8_t **out, uint32_t *outLen) {
	uint32_t hdr = kBcmWlanHdrLen, n;
	uint16_t fc;
	int group;

	if (sta == NULL || frame == NULL || len < kBcmWlanHdrLen) return 0;
	fc = BcmGetLe16(frame);
	if ((fc & kBcmFcTypeMask) != kBcmFcTypeData) return 0;
	if ((fc >> kBcmFcSubtypeShift) & kBcmFcSubtypeQosData) hdr += kBcmQosCtlLen;
	if (sta->ap) return apRxData(sta, frame, len, hdr, work, workCap, out, outLen);

	if (BcmMlmeGetState(&sta->mlme) != kBcmMlmeAssociated) {
		sta->rxNotJoined++;
		return 0;
	}
	/* The BSSID is addr2 from an AP, addr3 in an IBSS (ether.c's table). */
	if (memcmp(frame + (sta->ibss ? 16 : 10), sta->ether.bssid, 6) != 0) {
		sta->rxForeign++;
		return 0;
	}

	group = (frame[4] & 0x01) != 0;
	if (!group && isDuplicate(fc, BcmGetLe16(frame + 22), frame + 10, sta->dupTa,
	                          &sta->dupSeqCtl, &sta->dupValid)) {
		sta->rxDuplicate++;
		return 0;
	}

	if (fc & kBcmFcProtected) {
		if (!sta->secure || work == NULL || len > workCap) {
			sta->rxDecryptFailed++;
			return 0;
		}
		memcpy(work, frame, len);
		n = BcmWpaDecrypt(&sta->wpa, work, len, hdr);
		if (n == 0) {
			sta->rxDecryptFailed++;
			if (sta->wpa.lastFail == kWpaFailMichael) michaelFailure(sta, group);
			return 0;
		}
		sta->rxDecryptOk++;
		*out = work;
		*outLen = n;
	} else {
		/* Judged on the bit the frame arrived with. Decryption clears it, so
		 * testing afterwards rejects exactly the frames that were good.
		 *
		 * EAPOL is the exception: the handshake starts before there is a key,
		 * and an AP that missed message 4 repeats message 3 in the clear. It
		 * carries its own MIC and reaches only the handshake code. */
		if (sta->secure && (group || !isEapol(frame, len, hdr))) {
			sta->rxCleartext++;
			return 0;
		}
		*out = frame;
		*outLen = len;
	}
	sta->rxAdmitted++;
	return 1;
}
