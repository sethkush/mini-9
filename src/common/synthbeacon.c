/* os9lives -- synthetic beacon builder; see synthbeacon.h */

#include <stddef.h>
#include <string.h>

#include "synthbeacon.h"

static void putLe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v & 0xFF);
	p[1] = (uint8_t)(v >> 8);
}

uint32_t SynthBuildBeacon(uint8_t *out, uint32_t outCap,
                          const uint8_t *bssid,
                          const uint8_t *ssid, uint8_t ssidLen,
                          uint8_t channel) {
	uint32_t pos = 0;
	uint32_t need;
	static const uint8_t kBroadcast[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};

	if (out == NULL || bssid == NULL) return 0;

	/* MAC header (24) + timestamp (8) + beacon interval (2) + capability (2)
	 * + SSID IE (2 + ssidLen) + DS Params IE (3) + Rates IE (4, minimal) */
	need = 24 + 12 + (2 + ssidLen) + 3 + 4;
	if (need > outCap) return 0;

	/* Frame control: beacon = subtype 8, type 0 (management).
	 * FC word = 0x0080, little-endian on wire: 80 00. */
	out[pos++] = 0x80;
	out[pos++] = 0x00;

	/* Duration. */
	putLe16(out + pos, 0); pos += 2;

	/* Addr1 = DA = broadcast. */
	memcpy(out + pos, kBroadcast, 6); pos += 6;
	/* Addr2 = SA = BSSID. */
	memcpy(out + pos, bssid, 6); pos += 6;
	/* Addr3 = BSSID. */
	memcpy(out + pos, bssid, 6); pos += 6;
	/* Sequence control. */
	putLe16(out + pos, 0); pos += 2;

	/* Timestamp (8 bytes, LE). Arbitrary nonzero value. */
	memset(out + pos, 0, 8);
	out[pos] = 0x01;
	pos += 8;

	/* Beacon interval: 100 TU. */
	putLe16(out + pos, 100); pos += 2;

	/* Capability: ESS + short preamble. */
	putLe16(out + pos, 0x0021); pos += 2;

	/* SSID IE. */
	out[pos++] = 0;          /* tag */
	out[pos++] = ssidLen;
	if (ssidLen > 0 && ssid != NULL) {
		memcpy(out + pos, ssid, ssidLen);
		pos += ssidLen;
	}

	/* DS Parameter Set IE: channel. */
	out[pos++] = 3;          /* tag */
	out[pos++] = 1;
	out[pos++] = channel;

	/* Supported Rates IE: 1 Mbit/s (basic) + 11 Mbit/s. Minimal but valid. */
	out[pos++] = 1;          /* tag */
	out[pos++] = 2;
	out[pos++] = 0x82;       /* 1 Mbit/s, basic */
	out[pos++] = 0x96;       /* 11 Mbit/s, basic */

	return pos;
}
