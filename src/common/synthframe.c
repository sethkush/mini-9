/* os9lives -- see synthframe.h */

#include <stddef.h>
#include <string.h>

#include "synthframe.h"

static const uint8_t kBroadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static void putBe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xFF);
}

static void putBe32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)((v >> 16) & 0xFF);
	p[2] = (uint8_t)((v >> 8) & 0xFF);
	p[3] = (uint8_t)(v & 0xFF);
}

/* Offsets, from RFC 826 laid over an Ethernet II frame. Named rather than
 * inlined as literals, because "+22" and "+28" in a row are exactly where a
 * transcription slip hides -- and because the test asserts against the same
 * names, so a wrong constant fails rather than agreeing with itself.
 *
 *   0  dst MAC (6)        6  src MAC (6)       12  ethertype (2)
 *  14  htype (2)         16  ptype (2)         18  hlen (1)   19  plen (1)
 *  20  oper (2)          22  sender MAC (6)    28  sender IP (4)
 *  32  target MAC (6)    38  target IP (4)
 */
#define kOffEthDst     0
#define kOffEthSrc     6
#define kOffEthType    12
#define kOffArpHType   14
#define kOffArpPType   16
#define kOffArpHLen    18
#define kOffArpPLen    19
#define kOffArpOper    20
#define kOffArpSha     22
#define kOffArpSpa     28
#define kOffArpTha     32
#define kOffArpTpa     38

#define kArpHTypeEthernet 1
#define kArpPTypeIpv4     0x0800
#define kArpOperRequest   1

uint32_t SynthBuildArpRequest(uint8_t *out, uint32_t outCap,
                              const uint8_t *senderMac,
                              uint32_t senderIp, uint32_t targetIp,
                              uint16_t etherType) {
	if (out == NULL || senderMac == NULL) return 0;
	if (outCap < kSynthArpFrameLen) return 0;

	memcpy(out + kOffEthDst, kBroadcast, 6);
	memcpy(out + kOffEthSrc, senderMac, 6);
	putBe16(out + kOffEthType, etherType);

	putBe16(out + kOffArpHType, kArpHTypeEthernet);
	putBe16(out + kOffArpPType, kArpPTypeIpv4);
	out[kOffArpHLen] = 6;
	out[kOffArpPLen] = 4;
	putBe16(out + kOffArpOper, kArpOperRequest);

	memcpy(out + kOffArpSha, senderMac, 6);
	putBe32(out + kOffArpSpa, senderIp);

	/* Zero in a request. This is the field being asked about, and filling it in
	 * would make the frame a gratuitous ARP -- which is well-formed, is accepted,
	 * and provokes no reply. That would quietly cost us the transmit half of the
	 * test while leaving every counter looking healthy. */
	memset(out + kOffArpTha, 0, 6);
	putBe32(out + kOffArpTpa, targetIp);

	return kSynthArpFrameLen;
}
