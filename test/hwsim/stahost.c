/* os9lives -- the driver's station code against a real access point, on Linux
 *
 * test/hwsim/run.sh makes two virtual radios with mac80211_hwsim, runs a real
 * hostapd on one, and this on a monitor interface of the other. Every frame
 * the station sends is injected as raw 802.11, and every frame on the channel
 * comes back through BcmStaOnMgmt / BcmStaRxData exactly as interrupt.c hands
 * them over on the Mac. So the security code meets hostapd itself -- WEP,
 * TKIP, WPA, WPA2, mixed modes -- rather than a simulation written by the
 * same hands as the code under test.
 *
 * After the link comes up: ARP for the AP's address, then pings, which proves
 * unicast both ways; the AP pings its broadcast address meanwhile (run.sh), so
 * broadcasts received prove the group key.
 *
 *   stahost -i MON -m STAMAC -s SSID [-p PASSPHRASE | -w WEPKEY [-S]]
 *           [-a 10.9.0.2] [-g 10.9.0.1] [-t SECONDS]
 *
 * Prints "RESULT link=1 replies=N broadcasts=N" and exits 0 only if the
 * link came up and at least one ping and one broadcast got through.
 *
 *   stahost -A -i MON -m APMAC -s SSID [-w WEPKEY] [-a 10.9.0.2] -t SECONDS
 *
 * is the Software Base Station instead: it answers ARP and pings for its
 * address for SECONDS, then prints "RESULT ap clients=N answered=N relayed=N".
 */

#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "../../src/bcm/station.h"
#include "../../src/bcm/sha1.h"

static int      gSock, gIfIndex;
static BcmStation sta;
static uint64_t gDeadline[kBcmStaTimerCount];
static int      gLink, gReplies, gBroadcasts, gVerbose = 1;
static uint8_t  gApMac[6]; static int gHaveApMac;
static uint32_t gMyIp, gApIp;
static uint64_t gStart;
static int      gApMode, gAnswered;
static volatile sig_atomic_t gStop;
static void onTerm(int sig) { (void)sig; gStop = 1; }

static uint64_t nowMs(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* ------------------------------------------------------------- hooks --- */

static int opTx(void *c, const uint8_t *f, uint32_t n, uint8_t rate, uint8_t fb) {
	uint8_t b[2600];
	struct sockaddr_ll a;
	(void)c; (void)fb;
	/* Radiotap: version 0, length 9, present = rate. */
	memset(b, 0, 9);
	b[2] = 9; b[4] = 0x04;
	b[8] = rate;
	memcpy(b + 9, f, n);
	memset(&a, 0, sizeof(a));
	a.sll_family = AF_PACKET;
	a.sll_ifindex = gIfIndex;
	return sendto(gSock, b, 9 + n, 0, (struct sockaddr *)&a, sizeof(a)) == (ssize_t)(9 + n);
}
static void opCh(void *c, uint8_t ch) { (void)c; (void)ch; }       /* run.sh fixes it */
static void opBssid(void *c, const uint8_t *b) { (void)c; (void)b; }
static void opTimer(void *c, BcmStaTimer t, uint32_t ms) {
	(void)c; gDeadline[t] = ms ? nowMs() + ms : 0;
}
static void opLink(void *c, int up) {
	(void)c; gLink = up;
	printf("[%5lu ms] link %s\n", (unsigned long)(nowMs() - gStart), up ? "UP" : "down");
}
static uint32_t opEntropy(void *c) { (void)c; return (uint32_t)random(); }
static void opLog(void *c, const char *fmt, ...) {
	va_list ap;
	(void)c;
	if (!gVerbose) return;
	printf("[%5lu ms] ", (unsigned long)(nowMs() - gStart));
	va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
}

/* --------------------------------------------------------- the stack --- */

static uint16_t ipSum(const uint8_t *p, int n) {
	uint32_t s = 0;
	int i;
	for (i = 0; i + 1 < n; i += 2) s += (uint32_t)(p[i] << 8 | p[i + 1]);
	if (n & 1) s += (uint32_t)p[n - 1] << 8;
	while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
	return (uint16_t)~s;
}

static void sendArp(void) {
	uint8_t e[42];
	memset(e, 0xFF, 6); memcpy(e + 6, sta.ether.self, 6); e[12] = 0x08; e[13] = 0x06;
	e[14] = 0; e[15] = 1; e[16] = 8; e[17] = 0; e[18] = 6; e[19] = 4; e[20] = 0; e[21] = 1;
	memcpy(e + 22, sta.ether.self, 6); memcpy(e + 28, &gMyIp, 4);
	memset(e + 32, 0, 6); memcpy(e + 38, &gApIp, 4);
	BcmStaSendEthernet(&sta, e, sizeof(e));
}

static void sendPing(uint16_t seq) {
	uint8_t e[14 + 20 + 8 + 32];
	uint8_t *ip = e + 14, *ic = ip + 20;
	memcpy(e, gApMac, 6); memcpy(e + 6, sta.ether.self, 6); e[12] = 0x08; e[13] = 0x00;
	memset(ip, 0, 20);
	ip[0] = 0x45; ip[2] = 0; ip[3] = 60; ip[8] = 64; ip[9] = 1;
	memcpy(ip + 12, &gMyIp, 4); memcpy(ip + 16, &gApIp, 4);
	ip[10] = 0; ip[11] = 0;
	{ uint16_t s = ipSum(ip, 20); ip[10] = (uint8_t)(s >> 8); ip[11] = (uint8_t)s; }
	memset(ic, 0, 40);
	ic[0] = 8; ic[4] = 0x0B; ic[5] = 0x09; ic[6] = (uint8_t)(seq >> 8); ic[7] = (uint8_t)seq;
	memcpy(ic + 8, "os9lives-os9lives-os9lives-os9li", 32);
	{ uint16_t s = ipSum(ic, 40); ic[2] = (uint8_t)(s >> 8); ic[3] = (uint8_t)s; }
	BcmStaSendEthernet(&sta, e, sizeof(e));
}

/* Base station: be a host that answers ARP and ping for gMyIp. */
static void apAnswer(const uint8_t *eth, uint32_t n) {
	uint8_t r[1600];
	if (gVerbose) printf("[%5lu ms] up the stack: type %02x%02x, %lu bytes\n",
	                     (unsigned long)(nowMs() - gStart), eth[12], eth[13], (unsigned long)n);
	if (n >= 42 && eth[12] == 0x08 && eth[13] == 0x06 && eth[21] == 1 &&
	    memcmp(eth + 38, &gMyIp, 4) == 0) {
		memcpy(r, eth + 6, 6); memcpy(r + 6, sta.ether.self, 6); r[12] = 8; r[13] = 6;
		memcpy(r + 14, eth + 14, 6); r[20] = 0; r[21] = 2;
		memcpy(r + 22, sta.ether.self, 6); memcpy(r + 28, &gMyIp, 4);
		memcpy(r + 32, eth + 22, 10);
		BcmStaSendEthernet(&sta, r, 42);
		return;
	}
	if (n >= 14 + 28 && n <= sizeof(r) && eth[12] == 8 && eth[13] == 0 && eth[23] == 1 &&
	    memcmp(eth + 30, &gMyIp, 4) == 0) {
		uint32_t ihl = (eth[14] & 15) * 4u;
		uint8_t *ic = r + 14 + ihl;
		if (eth[14 + ihl] != 8) return;
		memcpy(r, eth, n);
		memcpy(r, eth + 6, 6); memcpy(r + 6, sta.ether.self, 6);
		memcpy(r + 26, eth + 30, 4); memcpy(r + 30, eth + 26, 4);
		r[24] = r[25] = 0;
		{ uint16_t c = ipSum(r + 14, (int)ihl); r[24] = (uint8_t)(c >> 8); r[25] = (uint8_t)c; }
		ic[0] = 0; ic[2] = ic[3] = 0;
		{ uint16_t c = ipSum(ic, (int)(n - 14 - ihl)); ic[2] = (uint8_t)(c >> 8); ic[3] = (uint8_t)c; }
		if (BcmStaSendEthernet(&sta, r, n)) gAnswered++;
	}
}

static void fromAir(const uint8_t *eth, uint32_t n) {
	if (gApMode) { apAnswer(eth, n); return; }
	if (n >= 14 + 28 && eth[12] == 0x08 && eth[13] == 0x06 && eth[21] == 2 &&
	    memcmp(eth + 28, &gApIp, 4) == 0) {
		memcpy(gApMac, eth + 22, 6);
		if (!gHaveApMac) printf("[%5lu ms] ARP reply: the AP's address is known\n",
		                        (unsigned long)(nowMs() - gStart));
		gHaveApMac = 1;
	}
	if (n >= 14 + 20 + 8 && eth[12] == 0x08 && eth[13] == 0x00 && eth[14 + 9] == 1) {
		const uint8_t *ic = eth + 14 + (eth[14] & 15) * 4;
		if (ic[0] == 0 && ic[4] == 0x0B && ic[5] == 0x09) gReplies++;
	}
	if (eth[0] & 1) gBroadcasts++;
}

/* ----------------------------------------------------------- receive --- */

/* Radiotap: find the flags (FCS at the end?) and the signal. */
static int radiotap(const uint8_t *b, uint32_t n, uint32_t *hdrLen, int *fcs, int8_t *dbm) {
	uint32_t len, pos, present, bit;
	const uint8_t *pp;
	static const uint8_t size[] = { 8, 1, 1, 4, 2, 1, 1 }, align[] = { 8, 1, 1, 2, 2, 1, 1 };
	if (n < 8 || b[0] != 0) return 0;
	len = (uint32_t)(b[2] | b[3] << 8);
	if (len > n) return 0;
	pp = b + 4;
	present = (uint32_t)(pp[0] | pp[1] << 8 | pp[2] << 16 | (uint32_t)pp[3] << 24);
	pos = 8;
	while (pp[3] & 0x80) { pp += 4; pos += 4; }          /* extended bitmaps */
	*fcs = 0; *dbm = 0;
	for (bit = 0; bit < 7; bit++) {
		if (!(present & (1u << bit))) continue;
		pos = (pos + align[bit] - 1) & ~(uint32_t)(align[bit] - 1);
		if (pos + size[bit] > len) break;
		if (bit == 1) *fcs = (b[pos] & 0x10) != 0;
		if (bit == 5) *dbm = (int8_t)b[pos];
		pos += size[bit];
	}
	*hdrLen = len;
	return 1;
}

static void receive(void) {
	uint8_t b[4096], work[2600], eth[2600];
	ssize_t r = recv(gSock, b, sizeof(b), MSG_DONTWAIT);
	uint32_t h, n, plainLen, ethLen;
	const uint8_t *f, *plain;
	int fcs;
	int8_t dbm;
	if (r <= 0 || !radiotap(b, (uint32_t)r, &h, &fcs, &dbm)) return;
	f = b + h; n = (uint32_t)r - h;
	if (fcs) n -= 4;
	if (n < 24) return;
	if (memcmp(f + 10, sta.ether.self, 6) == 0) return;    /* our own, echoed */
	if ((f[0] & 0x0C) == 0x00) {                           /* management */
		if ((f[4] & 1) || memcmp(f + 4, sta.ether.self, 6) == 0)
			BcmStaOnMgmt(&sta, f, n, (uint8_t)dbm);
		return;
	}
	if ((f[0] & 0x0C) != 0x08) return;                     /* data only */
	if (!(f[4] & 1) && memcmp(f + 4, sta.ether.self, 6) != 0) return;
	if (!BcmStaRxData(&sta, f, n, work, sizeof(work), &plain, &plainLen)) return;
	if ((plain[0] & 0x70) == 0x40) return;                 /* null data */
	if (BcmWlanToEther(&sta.ether, plain, plainLen, eth, sizeof(eth), &ethLen) != kBcmEtherOk)
		return;
	if (eth[12] == 0x88 && eth[13] == 0x8E) BcmStaOnEapol(&sta, eth, ethLen);
	else fromAir(eth, ethLen);
}

/* ---------------------------------------------------------------- main --- */

static int parseMac(const char *s, uint8_t m[6]) {
	unsigned v[6];
	int i;
	if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return 0;
	for (i = 0; i < 6; i++) m[i] = (uint8_t)v[i];
	return 1;
}

static int parseWep(const char *s, WepKey *k) {
	size_t n = strlen(s), i;
	unsigned v;
	memset(k, 0, sizeof(*k));
	if (n == 5 || n == 13) { memcpy(k->key, s, n); k->len = (uint8_t)n; return 1; }
	if (n == 10 || n == 26) {
		for (i = 0; i < n / 2; i++) { if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0; k->key[i] = (uint8_t)v; }
		k->len = (uint8_t)(n / 2);
		return 1;
	}
	return 0;
}

int main(int argc, char **argv) {
	static const uint8_t channels[13] = { 1,2,3,4,5,6,7,8,9,10,11,12,13 };
	const char *ifname = NULL, *ssid = NULL, *pass = NULL, *wep = NULL;
	BcmStaOps ops = { NULL, opTx, opCh, opBssid, opTimer, opLink, opEntropy, opLog, NULL };
	uint8_t mac[6] = { 0x02,0x00,0x00,0x00,0x01,0x00 };
	int seconds = 20, shared = 0, i, joined = 0, scanned = 0;
	uint64_t lastArp = 0, lastPing = 0;
	uint16_t pingSeq = 0;
	struct sockaddr_ll a;

	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGTERM, onTerm);
	gMyIp = inet_addr("10.9.0.2"); gApIp = inet_addr("10.9.0.1");
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-i") && i + 1 < argc) ifname = argv[++i];
		else if (!strcmp(argv[i], "-m") && i + 1 < argc) parseMac(argv[++i], mac);
		else if (!strcmp(argv[i], "-s") && i + 1 < argc) ssid = argv[++i];
		else if (!strcmp(argv[i], "-p") && i + 1 < argc) pass = argv[++i];
		else if (!strcmp(argv[i], "-w") && i + 1 < argc) wep = argv[++i];
		else if (!strcmp(argv[i], "-S")) shared = 1;
		else if (!strcmp(argv[i], "-a") && i + 1 < argc) gMyIp = inet_addr(argv[++i]);
		else if (!strcmp(argv[i], "-g") && i + 1 < argc) gApIp = inet_addr(argv[++i]);
		else if (!strcmp(argv[i], "-t") && i + 1 < argc) seconds = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-q")) gVerbose = 0;
		else if (!strcmp(argv[i], "-A")) gApMode = 1;
		else { fprintf(stderr, "bad argument %s\n", argv[i]); return 2; }
	}
	if (!ifname || !ssid) { fprintf(stderr, "need -i and -s\n"); return 2; }

	gIfIndex = (int)if_nametoindex(ifname);
	gSock = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (gIfIndex == 0 || gSock < 0) { perror("monitor interface"); return 1; }
	memset(&a, 0, sizeof(a));
	a.sll_family = AF_PACKET; a.sll_protocol = htons(ETH_P_ALL); a.sll_ifindex = gIfIndex;
	if (bind(gSock, (struct sockaddr *)&a, sizeof(a)) != 0) { perror("bind"); return 1; }
	srandom((unsigned)time(NULL) ^ (unsigned)getpid());
	gStart = nowMs();

	BcmStaInit(&sta, &ops, mac);
	if (pass) {
		uint8_t pmk[32];
		Pbkdf2Sha1((const uint8_t *)pass, (uint32_t)strlen(pass), (const uint8_t *)ssid,
		           (uint32_t)strlen(ssid), 4096, pmk, 32);
		BcmStaSetPmk(&sta, pmk);
	}
	if (wep) {
		WepKey k[4];
		memset(k, 0, sizeof(k));
		if (!parseWep(wep, &k[0])) { fprintf(stderr, "bad WEP key\n"); return 2; }
		BcmStaSetWep(&sta, k, 0, shared);
	}

	if (gApMode) {
		WepKey k;
		memset(&k, 0, sizeof(k));
		if (wep && !parseWep(wep, &k)) { fprintf(stderr, "bad WEP key\n"); return 2; }
		if (!BcmStaStartAp(&sta, (const uint8_t *)ssid, (uint8_t)strlen(ssid), 1, wep ? &k : NULL)) {
			printf("could not start the base station\n");
			return 1;
		}
		while (!gStop && nowMs() - gStart < (uint64_t)seconds * 1000u) {
			struct pollfd p = { gSock, POLLIN, 0 };
			uint64_t now = nowMs(), next = now + 20;
			int t;
			for (t = 0; t < kBcmStaTimerCount; t++)
				if (gDeadline[t] && gDeadline[t] < next) next = gDeadline[t];
			(void)poll(&p, 1, next > now ? (int)(next - now) : 0);
			if (p.revents & POLLIN) for (i = 0; i < 64; i++) receive();
			now = nowMs();
			for (t = 0; t < kBcmStaTimerCount; t++)
				if (gDeadline[t] && gDeadline[t] <= now) { gDeadline[t] = 0; BcmStaOnTimer(&sta, (BcmStaTimer)t); }
			if (now - lastPing >= 102) {                 /* the beacon, every 100 TU */
				uint8_t *b = sta.beaconFrame;
				uint32_t bl = BcmMgmtBuildApBeacon(b, sizeof(sta.beaconFrame), kBcmMgmtSubtypeBeacon,
				                                   NULL, sta.ether.self, 0, 100, sta.secure,
				                                   sta.apSsid, sta.apSsidLen,
				                                   (const uint8_t *)"\x02\x04\x0b\x16\x0c\x12\x18\x24\x30\x48\x60\x6c",
				                                   12, 1);
				uint64_t us = (now - gStart) * 1000u;
				int j;
				for (j = 0; j < 8; j++) b[24 + j] = (uint8_t)(us >> (8 * j));
				opTx(NULL, b, bl, 2, 0);
				lastPing = now;
			}
		}
		printf("RESULT ap clients=%d answered=%d relayed=%lu decryptFailed=%lu class3=%lu\n",
		       BcmStaApClientCount(&sta), gAnswered, (unsigned long)sta.apRelayed,
		       (unsigned long)sta.rxDecryptFailed, (unsigned long)sta.apClass3);
		BcmStaStopAp(&sta);
		return 0;
	}

	while (nowMs() - gStart < (uint64_t)seconds * 1000u) {
		struct pollfd p = { gSock, POLLIN, 0 };
		uint64_t now = nowMs(), next = now + 50;
		int t;
		for (t = 0; t < kBcmStaTimerCount; t++)
			if (gDeadline[t] && gDeadline[t] < next) next = gDeadline[t];
		(void)poll(&p, 1, next > now ? (int)(next - now) : 0);
		if (p.revents & POLLIN) for (i = 0; i < 64; i++) receive();
		now = nowMs();
		for (t = 0; t < kBcmStaTimerCount; t++)
			if (gDeadline[t] && gDeadline[t] <= now) { gDeadline[t] = 0; BcmStaOnTimer(&sta, (BcmStaTimer)t); }

		if (!scanned) { BcmStaScan(&sta, channels, 13, (const uint8_t *)ssid, (uint8_t)strlen(ssid)); scanned = 1; }
		if (!joined && BcmMlmeGetState(&sta.mlme) == kBcmMlmeIdle) {
			const BcmBssInfo *best = NULL;
			uint32_t k;
			for (k = 0; k < BcmBssListCount(&sta.mlme.bssList); k++) {
				const BcmBssInfo *b = &sta.mlme.bssList.entries[k];
				if (b->ssidLen == strlen(ssid) && !memcmp(b->ssid, ssid, b->ssidLen)) best = b;
			}
			if (best) {
				BcmStaJoinResult jr = BcmStaJoin(&sta, best->bssid);
				printf("[%5lu ms] join: %d\n", (unsigned long)(now - gStart), (int)jr);
				if (jr != kBcmStaJoinStarted) break;
				joined = 1;
			} else if (now - gStart > 3000) { printf("network not found\n"); break; }
			else { BcmStaScan(&sta, channels, 13, (const uint8_t *)ssid, (uint8_t)strlen(ssid)); }
		}
		if (joined && BcmMlmeGetState(&sta.mlme) == kBcmMlmeIdle && !gLink) {
			printf("[%5lu ms] the join failed\n", (unsigned long)(now - gStart));
			break;
		}
		if (gLink && !gHaveApMac && now - lastArp > 500) { sendArp(); lastArp = now; }
		if (gLink && gHaveApMac && now - lastPing > 300) { sendPing(++pingSeq); lastPing = now; }
		if (gReplies >= 5 && gBroadcasts >= 2) break;
	}
	printf("RESULT link=%d replies=%d broadcasts=%d decryptFailed=%lu michael=%lu cleartext=%lu\n",
	       gLink, gReplies, gBroadcasts, (unsigned long)sta.rxDecryptFailed,
	       (unsigned long)sta.rxMichael, (unsigned long)sta.rxCleartext);
	return (gLink && gReplies > 0 && gBroadcasts > 0) ? 0 : 1;
}
