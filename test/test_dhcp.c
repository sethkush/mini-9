/* Host tests for the DHCP DISCOVER builder and reply recogniser. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/dhcp.c"

static int failures;
static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static const uint8_t kMac[6] = { 0x00, 0x11, 0x24, 0x01, 0x02, 0x03 };

/* A reply as a router would send it, built from the DISCOVER's own layout. */
static uint32_t makeReply(uint8_t *f, uint32_t xid, uint8_t type) {
	uint8_t *ip, *udp, *b, *o;
	uint32_t n = BcmDhcpBuildDiscover(f, 600, kMac, xid);
	ip = f + 14; udp = ip + 20; b = udp + 8;
	f[6] = 0xc4; f[7] = 0xe5; f[8] = 0x32; f[9] = 0x0b; f[10] = 0x33; f[11] = 0xdc;
	ip[12] = 192; ip[13] = 168; ip[14] = 1; ip[15] = 254;
	put16(udp, 67); put16(udp + 2, 68);
	b[0] = 2;
	b[16] = 192; b[17] = 168; b[18] = 1; b[19] = 77;
	o = f + kOptStart;
	memset(o, 0, n - kOptStart);
	*o++ = 53; *o++ = 1; *o++ = type;
	*o++ = 54; *o++ = 4; *o++ = 192; *o++ = 168; *o++ = 1; *o++ = 254;
	*o++ = 3;  *o++ = 4; *o++ = 192; *o++ = 168; *o++ = 1; *o++ = 254;
	*o++ = 255;
	return n;
}

int main(void) {
	uint8_t f[600];
	BcmDhcpReply r;
	uint32_t n = BcmDhcpBuildDiscover(f, sizeof(f), kMac, 0x12345678);

	ok("DISCOVER is 342 bytes", n == 342);
	ok("refuses a short buffer", BcmDhcpBuildDiscover(f, 100, kMac, 1) == 0);
	n = BcmDhcpBuildDiscover(f, sizeof(f), kMac, 0x12345678);
	ok("broadcast, from our MAC, IPv4",
	   f[0] == 0xFF && f[5] == 0xFF && memcmp(f + 6, kMac, 6) == 0 &&
	   f[12] == 0x08 && f[13] == 0x00);
	ok("IP header checksum verifies", ipSum(f + 14, 20) == 0);
	ok("IP length 328, UDP length 308",
	   get16(f + 16) == 328 && get16(f + 14 + 20 + 4) == 308);
	ok("UDP 68 -> 67", get16(f + 34) == 68 && get16(f + 36) == 67);
	ok("xid in place", f[46] == 0x12 && f[47] == 0x34 && f[48] == 0x56 && f[49] == 0x78);
	ok("chaddr is our MAC", memcmp(f + 42 + 28, kMac, 6) == 0);
	ok("magic cookie and DISCOVER option",
	   f[278] == 99 && f[281] == 99 && f[282] == 53 && f[284] == 1);
	ok("our own DISCOVER is not a reply", !BcmDhcpParseReply(f, n, 0x12345678, &r));

	n = makeReply(f, 0x12345678, 2);
	ok("an OFFER for our xid is recognised", BcmDhcpParseReply(f, n, 0x12345678, &r));
	ok("type OFFER", r.type == 2);
	ok("offered address", r.yiaddr[0] == 192 && r.yiaddr[3] == 77);
	ok("server and router from options", r.server[3] == 254 && r.router[3] == 254);
	ok("source MAC is the router's", r.srcMac[0] == 0xc4 && r.srcMac[5] == 0xdc);
	ok("another xid is ignored", !BcmDhcpParseReply(f, n, 0x12345679, &r));
	ok("truncated is ignored", !BcmDhcpParseReply(f, 100, 0x12345678, &r));
	f[12] = 0x08; f[13] = 0x06;
	ok("ARP is ignored", !BcmDhcpParseReply(f, n, 0x12345678, &r));

	if (failures) { printf("%d FAILED\n", failures); return 1; }
	printf("ALL PASSED\n");
	return 0;
}
