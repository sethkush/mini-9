/* os9lives -- DHCP DISCOVER / reply recognition; see dhcp.h */

#include <string.h>

#include "dhcp.h"

#define kEthHdr   14
#define kIpHdr    20
#define kUdpHdr   8
#define kBootp    236           /* fixed BOOTP part, before the magic cookie */
#define kOptStart (kEthHdr + kIpHdr + kUdpHdr + kBootp + 4)

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t get16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static uint16_t ipSum(const uint8_t *p, uint32_t n) {
	uint32_t s = 0, i;
	for (i = 0; i + 1 < n; i += 2) s += get16(p + i);
	if (n & 1) s += (uint32_t)p[n - 1] << 8;
	while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
	return (uint16_t)~s;
}

uint32_t BcmDhcpBuildDiscover(uint8_t *out, uint32_t cap, const uint8_t mac[6],
                              uint32_t xid) {
	uint8_t *ip, *udp, *b, *o;
	uint32_t udpLen, ipLen;

	if (out == NULL || mac == NULL || cap < kBcmDhcpDiscoverLen) return 0;
	memset(out, 0, kBcmDhcpDiscoverLen);

	memset(out, 0xFF, 6);                 /* broadcast */
	memcpy(out + 6, mac, 6);
	put16(out + 12, 0x0800);

	ip = out + kEthHdr;
	udp = ip + kIpHdr;
	b = udp + kUdpHdr;

	b[0] = 1;                             /* BOOTREQUEST */
	b[1] = 1;                             /* Ethernet */
	b[2] = 6;
	b[4] = (uint8_t)(xid >> 24); b[5] = (uint8_t)(xid >> 16);
	b[6] = (uint8_t)(xid >> 8);  b[7] = (uint8_t)xid;
	put16(b + 10, 0x8000);                /* please broadcast the reply */
	memcpy(b + 28, mac, 6);               /* chaddr */
	b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;

	o = out + kOptStart;
	*o++ = 53; *o++ = 1; *o++ = 1;        /* DISCOVER */
	*o++ = 61; *o++ = 7; *o++ = 1;        /* client id: hardware type + MAC */
	memcpy(o, mac, 6); o += 6;
	*o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 6;   /* mask, router, DNS */
	*o++ = 255;
	/* The rest stays zero: padding up to the minimum BOOTP size. */

	udpLen = kBcmDhcpDiscoverLen - kEthHdr - kIpHdr;
	ipLen  = kBcmDhcpDiscoverLen - kEthHdr;

	put16(udp + 0, 68);
	put16(udp + 2, 67);
	put16(udp + 4, (uint16_t)udpLen);
	/* UDP checksum 0: none, which IPv4 allows. */

	ip[0] = 0x45;
	put16(ip + 2, (uint16_t)ipLen);
	ip[8] = 64;                           /* TTL */
	ip[9] = 17;                           /* UDP */
	/* source 0.0.0.0 */
	memset(ip + 16, 0xFF, 4);             /* 255.255.255.255 */
	put16(ip + 10, ipSum(ip, kIpHdr));

	return kBcmDhcpDiscoverLen;
}

int BcmDhcpParseReply(const uint8_t *eth, uint32_t len, uint32_t xid,
                      BcmDhcpReply *out) {
	const uint8_t *ip, *udp, *b;
	uint32_t ihl, pos, end;

	if (eth == NULL || out == NULL || len < kEthHdr + kIpHdr) return 0;
	if (get16(eth + 12) != 0x0800) return 0;
	ip = eth + kEthHdr;
	if ((ip[0] >> 4) != 4 || ip[9] != 17) return 0;
	ihl = (uint32_t)(ip[0] & 15) * 4;
	if (ihl < kIpHdr || len < kEthHdr + ihl + kUdpHdr + kBootp + 4) return 0;
	udp = ip + ihl;
	if (get16(udp) != 67 || get16(udp + 2) != 68) return 0;
	b = udp + kUdpHdr;
	if (b[0] != 2) return 0;              /* BOOTREPLY */
	if (b[4] != (uint8_t)(xid >> 24) || b[5] != (uint8_t)(xid >> 16) ||
	    b[6] != (uint8_t)(xid >> 8)  || b[7] != (uint8_t)xid) return 0;
	if (b[236] != 99 || b[237] != 130 || b[238] != 83 || b[239] != 99) return 0;

	memset(out, 0, sizeof(*out));
	memcpy(out->yiaddr, b + 16, 4);
	memcpy(out->server, ip + 12, 4);
	memcpy(out->srcMac, eth + 6, 6);

	pos = (uint32_t)(b + kBootp + 4 - eth);
	end = len;
	while (pos < end) {
		uint8_t tag = eth[pos], n;
		if (tag == 255) break;
		if (tag == 0) { pos++; continue; }
		if (pos + 1 >= end) break;
		n = eth[pos + 1];
		if (pos + 2 + n > end) break;
		if (tag == 53 && n >= 1) out->type = eth[pos + 2];
		if (tag == 54 && n >= 4) memcpy(out->server, eth + pos + 2, 4);
		if (tag == 3  && n >= 4) memcpy(out->router, eth + pos + 2, 4);
		pos += 2u + n;
	}
	return out->type != 0;
}
