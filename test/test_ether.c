/* Host tests for the 802.11 <-> Ethernet translation.
 *
 * Three things are worth testing here and only three, because everything else
 * follows from them:
 *
 *   1. THE BYTE ORDERS, separately. Frame control and sequence control are
 *      little-endian; the Ethernet type inside SNAP is big-endian. A test that
 *      only round-trips through our own code would pass with both of them
 *      wrong, so the wire bytes are asserted literally against hand-computed
 *      values -- the only assertions here with any standing against the
 *      standard rather than against this implementation.
 *
 *   2. THE BRIDGE-TUNNEL EXCEPTION. AARP and IPX get OUI 00:00:F8; everything
 *      else, including AppleTalk DDP, gets 00:00:00. On a Mac this is the
 *      difference between AppleTalk working and AppleTalk being invisible.
 *
 *   3. THE ADDRESS MAPPING, in both directions and both modes. This is the
 *      part that produces structurally valid frames delivered to nobody, so it
 *      is checked field by field rather than by round-trip.
 *
 * The round-trip test is last and is deliberately the weakest claim: it proves
 * the two functions are inverses of each other, which would still hold if both
 * were wrong in the same way. It is here to catch asymmetric edits, not to
 * validate the format.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/ether.c"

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
	if (got == want) printf("ok   %s (%04lx)\n", what, got);
	else { printf("FAIL %s: got %04lx want %04lx\n", what, got, want); failures++; }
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

/* --------------------------------------------------------- fixtures --- */

static const uint8_t kSelf[6]  = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t kBssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
static const uint8_t kPeer[6]  = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x07 };

static void initCtx(BcmEtherCtx *c) {
	memset(c, 0, sizeof(*c));
	memcpy(c->self, kSelf, 6);
	memcpy(c->bssid, kBssid, 6);
}

/* Build an Ethernet frame: dst, src, type, then `n` bytes of 0x40 + i. */
static uint32_t buildEth(uint8_t *buf, const uint8_t *dst, const uint8_t *src,
                         uint16_t type, uint32_t n) {
	uint32_t i;
	memcpy(buf, dst, 6);
	memcpy(buf + 6, src, 6);
	buf[12] = (uint8_t)(type >> 8);
	buf[13] = (uint8_t)(type & 0xFF);
	for (i = 0; i < n; i++) buf[14 + i] = (uint8_t)(0x40 + i);
	return 14 + n;
}

/* ------------------------------------------------- byte order, literally --- */

static void testByteOrders(void) {
	uint8_t b[4];

	printf("\n-- byte order, asserted against hand-computed wire bytes --\n");

	/* 0x1234 little-endian is 34 12; big-endian is 12 34. If these two ever
	 * agree, one of the helpers is wrong. */
	BcmPutLe16(b, 0x1234);
	eqBytes("PutLe16(0x1234) writes 34 12", b, "\x34\x12", 2);
	BcmPutBe16(b, 0x1234);
	eqBytes("PutBe16(0x1234) writes 12 34", b, "\x12\x34", 2);

	eqHex("GetLe16(34 12)", BcmGetLe16((const uint8_t *)"\x34\x12"), 0x1234);
	eqHex("GetBe16(12 34)", BcmGetBe16((const uint8_t *)"\x12\x34"), 0x1234);
}

/* -------------------------------------------------- the transmit header --- */

static void testTxHeaderBytes(void) {
	BcmEtherCtx c;
	uint8_t eth[64], out[256];
	uint32_t ethLen, outLen;
	BcmEtherResult r;

	printf("\n-- transmit: the 802.11 header, byte by byte --\n");

	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kSelf, 0x0800, 4);   /* IPv4 */
	r = BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqU32("ToWlan accepts an IPv4 frame", r, kBcmEtherOk);

	/* 24 header + 8 SNAP + 4 payload. */
	eqU32("output length", outLen, 24 + 8 + 4);

	/* Frame control: type data (0x08) | ToDS (0x0100) = 0x0108, little-endian,
	 * so the wire bytes are 08 01. Hand-computed from 802.11 clause 7.1.3.1. */
	eqBytes("frame control on the wire is 08 01", out, "\x08\x01", 2);
	eqHex("frame control decodes to 0x0108", BcmGetLe16(out), 0x0108);

	/* Duration left to the microcode. */
	eqBytes("duration is zero", out + 2, "\x00\x00", 2);

	/* Row 3 of the mapping table: addr1 = BSSID, addr2 = self, addr3 = DA. */
	eqBytes("addr1 is the BSSID (the receiver)", out + 4, kBssid, 6);
	eqBytes("addr2 is our own address", out + 10, kSelf, 6);
	eqBytes("addr3 is the destination", out + 16, kPeer, 6);

	/* Sequence 0, fragment 0 -> 0x0000. Then the next frame is sequence 1,
	 * which is 1 << 4 = 0x0010, little-endian 10 00. */
	eqBytes("sequence control starts at zero", out + 22, "\x00\x00", 2);

	r = BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqU32("second frame accepted", r, kBcmEtherOk);
	eqBytes("sequence number 1 sits in the high 12 bits (10 00)",
	        out + 22, "\x10\x00", 2);
	eqU32("fragment number stays zero", BcmGetLe16(out + 22) & kBcmSeqFragMask, 0);

	/* SNAP: AA AA 03, OUI 00 00 00, then the type BIG-endian. */
	eqBytes("LLC/SNAP header with RFC 1042 OUI and a big-endian type",
	        out + 24, "\xAA\xAA\x03\x00\x00\x00\x08\x00", 8);

	eqBytes("payload follows unchanged", out + 32, "\x40\x41\x42\x43", 4);
}

static void testBridgeTunnel(void) {
	BcmEtherCtx c;
	uint8_t eth[64], out[256];
	uint32_t ethLen, outLen;

	printf("\n-- the 802.1H bridge tunnel: the AppleTalk trap --\n");

	ok("AARP needs the bridge tunnel",
	   BcmEtherNeedsBridgeTunnel(kBcmEtherTypeAarp));
	ok("IPX needs the bridge tunnel",
	   BcmEtherNeedsBridgeTunnel(kBcmEtherTypeIpx));
	/* The one that catches an over-eager "AppleTalk uses the tunnel" edit.
	 * AppleTalk DDP is 0x809B and uses RFC 1042; only AARP is special. */
	ok("AppleTalk DDP (0x809B) does NOT",
	   !BcmEtherNeedsBridgeTunnel(0x809B));
	ok("IPv4 does NOT", !BcmEtherNeedsBridgeTunnel(0x0800));
	ok("ARP does NOT", !BcmEtherNeedsBridgeTunnel(0x0806));

	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kSelf, kBcmEtherTypeAarp, 2);
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqBytes("an AARP frame carries OUI 00:00:F8", out + 24 + 3, "\x00\x00\xF8", 3);
	eqBytes("and still the real type after it", out + 24 + 6, "\x80\xF3", 2);

	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kSelf, 0x809B, 2);
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqBytes("a DDP frame carries OUI 00:00:00", out + 24 + 3, "\x00\x00\x00", 3);
}

static void testTxDetails(void) {
	BcmEtherCtx c;
	uint8_t eth[64], out[256];
	uint32_t ethLen, outLen;
	BcmEtherResult r;

	printf("\n-- transmit: the rest --\n");

	/* The source address in the caller's header is replaced. An AP validates
	 * addr2 against the station it associated and drops anything else. */
	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kPeer, 0x0800, 2);   /* wrong source */
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqBytes("a caller-supplied source address is overwritten with ours",
	        out + 10, kSelf, 6);

	/* Ad-hoc uses row 1: addr1 = DA, addr3 = BSSID, and no ToDS. */
	initCtx(&c);
	c.adhoc = 1;
	ethLen = buildEth(eth, kPeer, kSelf, 0x0800, 2);
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqU32("ad-hoc clears ToDS", BcmGetLe16(out) & kBcmFcToDs, 0);
	eqBytes("ad-hoc addr1 is the destination", out + 4, kPeer, 6);
	eqBytes("ad-hoc addr3 is the BSSID", out + 16, kBssid, 6);

	/* The Protected bit follows the context, not the payload. */
	initCtx(&c);
	c.protect = 1;
	ethLen = buildEth(eth, kPeer, kSelf, 0x0800, 2);
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	ok("protect sets the Protected bit",
	   (BcmGetLe16(out) & kBcmFcProtected) != 0);

	/* Trap 3: a length below 0x0600 means LLC is already present, so no second
	 * SNAP header is added. */
	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kSelf, 0x0004, 4);
	(void)BcmEtherToWlan(&c, eth, ethLen, out, sizeof(out), &outLen);
	eqU32("an 802.3 length field suppresses the SNAP header", outLen, 24 + 4);
	eqBytes("the LLC bytes are passed straight through",
	        out + 24, "\x40\x41\x42\x43", 4);

	/* Refusals. */
	initCtx(&c);
	r = BcmEtherToWlan(&c, eth, 13, out, sizeof(out), &outLen);
	eqU32("a runt Ethernet frame is refused", r, kBcmEtherTooShort);

	initCtx(&c);
	ethLen = buildEth(eth, kPeer, kSelf, 0x0800, 4);
	r = BcmEtherToWlan(&c, eth, ethLen, out, 20, &outLen);
	eqU32("too small an output buffer is refused", r, kBcmEtherNoRoom);
	eqU32("and a refused frame consumes no sequence number", c.seq, 0);
}

/* --------------------------------------------------------- receive side --- */

/* Build a received 802.11 data frame from the AP. */
static uint32_t buildRx(uint8_t *buf, uint16_t fc,
                        const uint8_t *a1, const uint8_t *a2, const uint8_t *a3,
                        uint16_t seqCtl, const uint8_t *body, uint32_t bodyLen) {
	BcmPutLe16(buf + 0, fc);
	BcmPutLe16(buf + 2, 0);
	memcpy(buf + 4, a1, 6);
	memcpy(buf + 10, a2, 6);
	memcpy(buf + 16, a3, 6);
	BcmPutLe16(buf + 22, seqCtl);
	if (bodyLen) memcpy(buf + 24, body, bodyLen);
	return 24 + bodyLen;
}

static void testRx(void) {
	BcmEtherCtx c;
	uint8_t wlan[256], out[256];
	uint32_t wlanLen, outLen;
	BcmEtherResult r;
	/* SNAP + IPv4 + four payload bytes. */
	static const uint8_t snapIp[] = {
		0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00, 0x08, 0x00,
		0x50, 0x51, 0x52, 0x53
	};

	printf("\n-- receive: address mapping and LLC stripping --\n");

	initCtx(&c);

	/* Row 2: from the AP. FromDS set, ToDS clear. addr1 = DA (us),
	 * addr2 = BSSID, addr3 = SA. */
	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
	                  kSelf, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
	r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
	eqU32("a data frame from the AP is accepted", r, kBcmEtherOk);
	eqU32("Ethernet length is 14 + payload", outLen, 14 + 4);
	eqBytes("destination comes from addr1", out, kSelf, 6);
	eqBytes("source comes from addr3, not addr2", out + 6, kPeer, 6);
	eqBytes("the type is recovered big-endian", out + 12, "\x08\x00", 2);
	eqBytes("payload survives", out + 14, "\x50\x51\x52\x53", 4);

	/* Row 1: IBSS. addr2 is the source, and reading addr3 would give the
	 * BSSID instead -- a frame that looks fine and comes from nobody. */
	wlanLen = buildRx(wlan, kBcmFcTypeData,
	                  kSelf, kPeer, kBssid, 0, snapIp, sizeof(snapIp));
	r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
	eqU32("an IBSS data frame is accepted", r, kBcmEtherOk);
	eqBytes("IBSS source comes from addr2", out + 6, kPeer, 6);

	/* Both OUIs unwrap the same way. */
	{
		uint8_t body[sizeof(snapIp)];
		memcpy(body, snapIp, sizeof(snapIp));
		body[5] = 0xF8;                      /* bridge-tunnel OUI */
		BcmPutBe16(body + 6, kBcmEtherTypeAarp);
		wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
		                  kSelf, kBssid, kPeer, 0, body, sizeof(body));
		r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
		eqU32("a bridge-tunnelled frame is accepted", r, kBcmEtherOk);
		eqBytes("and yields its real Ethernet type", out + 12, "\x80\xF3", 2);
	}

	/* QoS data: two extra header bytes. Reading them as payload would shift
	 * every byte of every frame from an 802.11e AP by two. */
	{
		uint8_t qos[2 + sizeof(snapIp)];
		BcmPutLe16(qos, 0x0000);
		memcpy(qos + 2, snapIp, sizeof(snapIp));
		wlanLen = buildRx(wlan,
		                  kBcmFcTypeData | kBcmFcFromDs |
		                      (kBcmFcSubtypeQosData << kBcmFcSubtypeShift),
		                  kSelf, kBssid, kPeer, 0, qos, sizeof(qos));
		r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
		eqU32("a QoS data frame is accepted", r, kBcmEtherOk);
		eqBytes("with the QoS control field skipped, not delivered",
		        out + 14, "\x50\x51\x52\x53", 4);

		/* A-MSDU bit set in the QoS control field. */
		BcmPutLe16(qos, 0x0080);
		wlanLen = buildRx(wlan,
		                  kBcmFcTypeData | kBcmFcFromDs |
		                      (kBcmFcSubtypeQosData << kBcmFcSubtypeShift),
		                  kSelf, kBssid, kPeer, 0, qos, sizeof(qos));
		r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
		eqU32("an A-MSDU aggregate is refused, not half-delivered",
		      r, kBcmEtherAmsdu);
	}

	printf("\n-- receive: every refusal has its own reason --\n");

	wlanLen = buildRx(wlan, kBcmFcTypeMgmt, kSelf, kBssid, kPeer, 0,
	                  snapIp, sizeof(snapIp));
	eqU32("a management frame is not data",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherNotData);

	wlanLen = buildRx(wlan, kBcmFcTypeData | 0x0001, kSelf, kBssid, kPeer, 0,
	                  snapIp, sizeof(snapIp));
	eqU32("protocol version 1 is refused before anything else is read",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherBadVersion);

	/* Null-function data, subtype 4: a power-management signal with no body. */
	wlanLen = buildRx(wlan, kBcmFcTypeData | (0x4 << kBcmFcSubtypeShift),
	                  kSelf, kBssid, kPeer, 0, NULL, 0);
	eqU32("a null-function frame reports as not-data, not as a runt",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherNotData);

	{
		static const uint8_t bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
		wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
		                  bcast, kBssid, kSelf, 0, snapIp, sizeof(snapIp));
		eqU32("our own broadcast, relayed back by the AP, is dropped",
		      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
		      kBcmEtherOwnFrame);
		wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
		                  bcast, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
		eqU32("someone else's broadcast still comes through",
		      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
		      kBcmEtherOk);
	}

	/* Both halves of the fragmentation test, because the LAST fragment has
	 * more-frags CLEAR and is caught only by its fragment number. */
	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs | kBcmFcMoreFrags,
	                  kSelf, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
	eqU32("more-frags is refused",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherFragmented);

	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
	                  kSelf, kBssid, kPeer, 0x0002, snapIp, sizeof(snapIp));
	eqU32("a trailing fragment (more-frags clear, frag 2) is also refused",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherFragmented);

	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcToDs | kBcmFcFromDs,
	                  kSelf, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
	eqU32("four-address WDS is refused rather than misread",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherWrongDirection);

	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcToDs,
	                  kBssid, kSelf, kPeer, 0, snapIp, sizeof(snapIp));
	eqU32("a frame headed for the AP is not ours to deliver",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherWrongDirection);

	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs | kBcmFcProtected,
	                  kSelf, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
	eqU32("an encrypted frame is refused, not delivered as ciphertext",
	      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
	      kBcmEtherBadSnap);

	{
		uint8_t body[sizeof(snapIp)];
		memcpy(body, snapIp, sizeof(snapIp));
		body[3] = 0x08; body[4] = 0x00; body[5] = 0x07;   /* AppleTalk's OUI */
		body[6] = 0x80; body[7] = 0x9B;
		wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
		                  kSelf, kBssid, kPeer, 0, body, sizeof(body));
		eqU32("SNAP with another OUI (AppleTalk) goes up as 802.3",
		      BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen),
		      kBcmEtherOk);
		eqU32("  length in the type field", (uint32_t)(out[12] << 8 | out[13]), sizeof(body));
		eqU32("  LLC and SNAP header kept", memcmp(out + 14, body, sizeof(body)) == 0, 1);
	}

	/* Raw 802.2 LLC, no SNAP: rebuilt as an 802.3 frame with a length. */
	{
		static const uint8_t llc[] = { 0x04, 0x04, 0x03, 0x11, 0x22 };
		wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
		                  kSelf, kBssid, kPeer, 0, llc, sizeof(llc));
		r = BcmWlanToEther(&c, wlan, wlanLen, out, sizeof(out), &outLen);
		eqU32("a non-SNAP LLC frame becomes 802.3", r, kBcmEtherOk);
		eqU32("its type field carries the length", BcmGetBe16(out + 12),
		      sizeof(llc));
		eqBytes("and the LLC header is preserved", out + 14, llc, sizeof(llc));
	}

	eqU32("a header-only frame is too short",
	      BcmWlanToEther(&c, wlan, 23, out, sizeof(out), &outLen),
	      kBcmEtherTooShort);

	wlanLen = buildRx(wlan, kBcmFcTypeData | kBcmFcFromDs,
	                  kSelf, kBssid, kPeer, 0, snapIp, sizeof(snapIp));
	eqU32("too small an output buffer is refused",
	      BcmWlanToEther(&c, wlan, wlanLen, out, 10, &outLen),
	      kBcmEtherNoRoom);
}

/* ------------------------------------------------------------ round trip --- */

/* The weakest claim in the file, and labelled as such: this proves the two
 * functions are inverses, which would still hold if both were wrong in the
 * same way. The literal byte assertions above are what pin the format. */
static void testRoundTrip(void) {
	BcmEtherCtx c;
	uint8_t eth[1600], wlan[1700], back[1600];
	uint32_t ethLen, wlanLen, backLen;
	uint16_t types[] = { 0x0800, 0x0806, 0x809B, 0x80F3, 0x8137, 0x86DD };
	unsigned i;

	printf("\n-- round trip (proves inverseness, not correctness) --\n");

	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		char label[64];
		initCtx(&c);
		ethLen = buildEth(eth, kPeer, kSelf, types[i], 100);

		if (BcmEtherToWlan(&c, eth, ethLen, wlan, sizeof(wlan), &wlanLen)
		    != kBcmEtherOk) {
			printf("FAIL round trip %04x: ToWlan refused\n", types[i]);
			failures++;
			continue;
		}

		/* Re-address the frame from row 3 (station -> AP) into row 2 (AP ->
		 * station) WITHOUT changing which host it is from or to. That
		 * distinction is the whole trick of this test and it was got wrong
		 * once: the obvious edit swaps DA and SA, which builds the *reply*
		 * rather than the same packet observed on the other side, and then the
		 * round trip fails on a mock error that looks exactly like a mapping
		 * bug. DA stays kPeer, SA stays kSelf; only their positions move. */
		BcmPutLe16(wlan, (uint16_t)((BcmGetLe16(wlan) & ~kBcmFcToDs) |
		                            kBcmFcFromDs));
		memcpy(wlan + 4,  kPeer,  6);   /* addr1 = DA, was addr3 */
		memcpy(wlan + 10, kBssid, 6);   /* addr2 = BSSID */
		memcpy(wlan + 16, kSelf,  6);   /* addr3 = SA, was addr2 */

		/* Observed by the peer it is addressed to: as ourselves we would
		 * (rightly) drop it as our own frame relayed back. */
		memcpy(c.self, kPeer, 6);
		if (BcmWlanToEther(&c, wlan, wlanLen, back, sizeof(back), &backLen)
		    != kBcmEtherOk) {
			printf("FAIL round trip %04x: WlanToEther refused\n", types[i]);
			failures++;
			continue;
		}

		sprintf(label, "type %04x survives the round trip intact", types[i]);
		if (backLen == ethLen && memcmp(back, eth, ethLen) == 0) {
			printf("ok   %s\n", label);
		} else {
			printf("FAIL %s: %lu vs %lu bytes\n", label,
			       (unsigned long)backLen, (unsigned long)ethLen);
			failures++;
		}
	}

	/* The encapsulation overhead constant has to be big enough for the worst
	 * case, or a transmit buffer sized from it would overflow. */
	eqU32("kBcmWlanEncapMax covers header + QoS + SNAP",
	      kBcmWlanEncapMax, 24 + 2 + 8);
}

/* The station-address predicate. Small, but it is the gate the SPROM's MAC
 * address has to pass before the driver adopts it, and every case here
 * corresponds to a way a wrong SPROM offset actually reads back. */
static void testStationAddr(void) {
	const uint8_t good[6]      = { 0x00, 0x14, 0xA4, 0x2C, 0x1D, 0x0E };
	const uint8_t zeros[6]     = { 0, 0, 0, 0, 0, 0 };
	const uint8_t ones[6]      = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	const uint8_t multicast[6] = { 0x01, 0x00, 0x5E, 0x00, 0x00, 0x01 };
	const uint8_t localAdmin[6]= { 0x02, 0x4F, 0x39, 0x4C, 0x47, 0x01 };
	const uint8_t lastByteOdd[6]={ 0x00, 0x14, 0xA4, 0x2C, 0x1D, 0x0F };

	printf("\n-- station address --\n");

	ok("a real Apple OUI address is accepted",
	   BcmEtherCheckStationAddr(good) == kBcmAddrOk);
	ok("all zeros is refused as such",
	   BcmEtherCheckStationAddr(zeros) == kBcmAddrAllZeros);

	/* All-ones is BOTH all-ones and multicast. The order of the tests decides
	 * which is reported, and all-ones is the more specific diagnosis -- it says
	 * "blank flash", where "multicast" would send the reader looking for an
	 * address-filter bug that does not exist. */
	ok("all ones is reported as all-ones, not as multicast",
	   BcmEtherCheckStationAddr(ones) == kBcmAddrAllOnes);

	ok("a multicast address is refused",
	   BcmEtherCheckStationAddr(multicast) == kBcmAddrMulticast);

	/* Locally administered is bit 1, multicast is bit 0. Confusing the two
	 * would reject the driver's own placeholder address, which is exactly the
	 * one it falls back to. */
	ok("locally administered is accepted (bit 1 is not bit 0)",
	   BcmEtherCheckStationAddr(localAdmin) == kBcmAddrOk);

	/* Only the FIRST octet carries the group bit. An implementation that
	 * tested the last byte -- or that treated the address as an integer and
	 * tested its low bit -- would fail here and pass everything above. */
	ok("an odd LAST byte does not make it multicast",
	   BcmEtherCheckStationAddr(lastByteOdd) == kBcmAddrOk);

	ok("NULL is refused rather than dereferenced",
	   BcmEtherCheckStationAddr(NULL) != kBcmAddrOk);

	ok("every verdict has a name",
	   BcmAddrVerdictName(kBcmAddrOk)[0] != 0 &&
	   BcmAddrVerdictName(kBcmAddrAllZeros)[0] != 0 &&
	   BcmAddrVerdictName(kBcmAddrAllOnes)[0] != 0 &&
	   BcmAddrVerdictName(kBcmAddrMulticast)[0] != 0);
}

int main(void) {
	testByteOrders();
	testTxHeaderBytes();
	testBridgeTunnel();
	testTxDetails();
	testRx();
	testRoundTrip();
	testStationAddr();

	printf("\n%s\n", failures ? "FAILED" : "all ok");
	return failures ? 1 : 0;
}
