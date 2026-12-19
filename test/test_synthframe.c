/* Host tests for the synthetic ARP request.
 *
 * WHY THIS FILE EXISTS AT ALL
 * --------------------------
 * These frames are the harness that will exercise the entire Open Transport
 * path on the emulator -- handoff, deferred task, allocb/putnext, DLPI, and the
 * transmit hook on the way back. If a field is at the wrong offset, TCP/IP does
 * the correct thing with a malformed ARP request and ignores it silently, and
 * the observable result is "staged, nothing came back" -- exactly what a
 * detached OT module, a dead deferred task, or an unbound provider each look
 * like. The fixture must be above suspicion before it is used to judge anything
 * else.
 *
 * So every offset below is a literal, computed by hand from RFC 826 laid over an
 * Ethernet II frame, and deliberately NOT written in terms of the kOff*
 * constants in synthframe.c. Using those would make the test agree with the
 * implementation by construction -- which is the whole failure mode being
 * guarded against.
 *
 *   0  dst MAC        6  src MAC       12  ethertype
 *  14  htype         16  ptype         18  hlen    19  plen
 *  20  oper          22  sender MAC    28  sender IP
 *  32  target MAC    38  target IP     -> 42 total
 */

#include <stdio.h>
#include <string.h>

#include "../src/common/synthframe.c"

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
	printf("FAIL %s: got", what);
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)got)[i]); }
	printf(" want");
	{ size_t i; for (i = 0; i < n; i++) printf(" %02x", ((const uint8_t *)want)[i]); }
	printf("\n");
	failures++;
}

static const uint8_t kPeer[6] = { 0x02, 0x4F, 0x39, 0x53, 0x59, 0x4E };

/* 192.168.9.1 and 192.168.9.9, so that the two are distinguishable in every
 * byte position that matters and neither is a palindrome. */
#define kSender 0xC0A80901UL
#define kTarget 0xC0A80909UL

static void testLayout(void) {
	uint8_t f[64];
	uint32_t len;

	printf("\n-- the frame, field by field, against RFC 826 --\n");

	memset(f, 0xCC, sizeof(f));
	len = SynthBuildArpRequest(f, sizeof(f), kPeer, kSender, kTarget, kSynthEtherTypeArp);

	eqU32("the frame is 42 bytes", len, 42);
	eqU32("which is what the header promises", len, kSynthArpFrameLen);

	/* --- the Ethernet header --- */

	eqBytes("destination is broadcast", f + 0,
	        "\xFF\xFF\xFF\xFF\xFF\xFF", 6);
	eqBytes("source is the imaginary peer", f + 6, kPeer, 6);
	eqBytes("ethertype 0x0806, big-endian on the wire", f + 12, "\x08\x06", 2);

	/* The EtherType is a parameter so the same frame can be aimed at either the
	 * IP stack (0x0806, which answers) or at the probe's bound SAP (0x88B5,
	 * which proves delivery without any guest TCP/IP configuration). It must
	 * land big-endian in both cases and must not disturb anything else. */
	{
		uint8_t g[64];
		SynthBuildArpRequest(g, sizeof(g), kPeer, kSender, kTarget, 0x88B5);
		eqBytes("an overridden ethertype is written big-endian",
		        g + 12, "\x88\xB5", 2);
		eqBytes("and the ARP body is untouched by it", g + 14, f + 14, 28);
	}

	/* --- the ARP payload --- */

	eqBytes("hardware type 1 (Ethernet)", f + 14, "\x00\x01", 2);
	eqBytes("protocol type 0x0800 (IPv4)", f + 16, "\x08\x00", 2);
	eqU32("hardware address length 6", f[18], 6);
	eqU32("protocol address length 4", f[19], 4);
	eqBytes("operation 1 (request, not reply)", f + 20, "\x00\x01", 2);

	eqBytes("sender hardware address", f + 22, kPeer, 6);
	eqBytes("sender protocol address 192.168.9.1", f + 28,
	        "\xC0\xA8\x09\x01", 4);

	/* The field the whole frame exists to ask about. A non-zero target hardware
	 * address makes this a gratuitous ARP: well-formed, accepted, and answered by
	 * nobody -- which would silently cost the transmit half of the test while
	 * every counter still looked healthy. */
	eqBytes("target hardware address is ZERO in a request", f + 32,
	        "\x00\x00\x00\x00\x00\x00", 6);
	eqBytes("target protocol address 192.168.9.9", f + 38,
	        "\xC0\xA8\x09\x09", 4);

	/* Nothing written past the frame. */
	eqU32("byte 42 is untouched", f[42], 0xCC);
}

static void testByteOrder(void) {
	uint8_t f[64];

	printf("\n-- byte order, which is the classic way to get this wrong --\n");

	/* An address whose four octets are all different, so a reversed or
	 * half-reversed write cannot coincidentally produce the right bytes. A test
	 * using 192.168.1.1 would pass with the middle two swapped. */
	SynthBuildArpRequest(f, sizeof(f), kPeer, 0x0A0B0C0DUL, 0x01020304UL, kSynthEtherTypeArp);

	eqBytes("sender IP 0x0A0B0C0D writes 0a 0b 0c 0d, not reversed",
	        f + 28, "\x0A\x0B\x0C\x0D", 4);
	eqBytes("target IP 0x01020304 writes 01 02 03 04",
	        f + 38, "\x01\x02\x03\x04", 4);

	/* And the two are not swapped with each other, which a single-address test
	 * could never detect. */
	ok("sender and target are not interchanged",
	   f[28] == 0x0A && f[38] == 0x01);
}

static void testRefusals(void) {
	uint8_t f[64];

	printf("\n-- refusals --\n");

	ok("a NULL buffer is refused",
	   SynthBuildArpRequest(NULL, 64, kPeer, kSender, kTarget, kSynthEtherTypeArp) == 0);
	ok("a NULL sender MAC is refused",
	   SynthBuildArpRequest(f, 64, NULL, kSender, kTarget, kSynthEtherTypeArp) == 0);

	/* Refused rather than truncated. A short buffer that got a partial frame
	 * would be staged and delivered as a runt, and the failure would surface
	 * three layers away. */
	ok("a buffer one byte too small is refused",
	   SynthBuildArpRequest(f, kSynthArpFrameLen - 1, kPeer,
	                        kSender, kTarget, kSynthEtherTypeArp) == 0);
	eqU32("a buffer of exactly the right size is accepted",
	      SynthBuildArpRequest(f, kSynthArpFrameLen, kPeer, kSender, kTarget, kSynthEtherTypeArp),
	      kSynthArpFrameLen);
}

static void testPeerAddressIsSane(void) {
	printf("\n-- the imaginary peer's address is a legal station address --\n");

	/* The group bit would make it a multicast source address, which is illegal
	 * and which some stacks drop outright -- silently, and the frame would never
	 * reach the code under test. */
	ok("the peer MAC does not have the group bit set", (kPeer[0] & 0x01) == 0);

	/* Locally administered, so it cannot collide with a real vendor's
	 * assignment on whatever network the emulator is bridged to. */
	ok("and it is locally administered", (kPeer[0] & 0x02) != 0);
}

int main(void) {
	printf("Synthetic ARP frame tests\n");

	testLayout();
	testByteOrder();
	testRefusals();
	testPeerAddressIsSane();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
