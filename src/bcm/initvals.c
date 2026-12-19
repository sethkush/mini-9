/* os9lives -- core-dependent initial values; see initvals.h */

#include <stddef.h>

#include "initvals.h"

/* Explicit big-endian reads. Not memcpy-and-swap, and not a cast to a wider
 * pointer: the records are 2- and 4-byte fields packed with no padding, so a
 * 32-bit value can land on an odd address. On PowerPC an unaligned load is
 * merely slow, but this code is also compiled and tested on the build host,
 * and there it is undefined. Byte at a time is correct everywhere. */
static uint16_t be16(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void clearStats(BcmInitvalsStats *s) {
	if (s == NULL) return;
	s->records = 0;
	s->writes16 = 0;
	s->writes32 = 0;
	s->bytesRead = 0;
	s->failOffset = 0;
}

/* One pass over the blob. `bus` may be NULL, in which case nothing is written
 * and this is pure validation -- which is how Validate and Apply stay the same
 * code and cannot disagree about what a valid blob is. */
static BcmInitvalsResult walk(const BcmBus *bus, uint32_t coreAddr,
                              const uint8_t *blob, uint32_t len,
                              BcmInitvalsStats *stats) {
	uint32_t pos = 0;

	clearStats(stats);
	if (blob == NULL) return kBcmIvTruncated;

	while (pos < len) {
		uint16_t head, offset;
		int is32;

		if (len - pos < 2) {
			if (stats) stats->bytesRead = pos;
			return kBcmIvTruncated;
		}
		head = be16(blob + pos);
		pos += 2;

		is32 = (head & kBcmIv32Bit) != 0;
		offset = (uint16_t)(head & kBcmIvOffsetMask);

		if (offset >= kBcmIvMaxOffset) {
			if (stats) {
				stats->bytesRead = pos;
				stats->failOffset = offset;
			}
			return kBcmIvBadOffset;
		}

		if (is32) {
			uint32_t value;

			if (len - pos < 4) {
				if (stats) {
					stats->bytesRead = pos;
					stats->failOffset = offset;
				}
				return kBcmIvTruncated;
			}
			value = be32(blob + pos);
			pos += 4;

			if (bus && bus->write32)
				bus->write32(bus->ctx, coreAddr, offset, value);
			if (stats) stats->writes32++;
		} else {
			uint16_t value;

			if (len - pos < 2) {
				if (stats) {
					stats->bytesRead = pos;
					stats->failOffset = offset;
				}
				return kBcmIvTruncated;
			}
			value = be16(blob + pos);
			pos += 2;

			if (bus && bus->write16)
				bus->write16(bus->ctx, coreAddr, offset, value);
			if (stats) stats->writes16++;
		}

		if (stats) stats->records++;
	}

	if (stats) stats->bytesRead = pos;
	return kBcmIvOk;
}

BcmInitvalsResult BcmInitvalsValidate(const uint8_t *blob, uint32_t len,
                                      BcmInitvalsStats *stats) {
	return walk(NULL, 0, blob, len, stats);
}

BcmInitvalsResult BcmInitvalsApply(const BcmBus *bus, uint32_t coreAddr,
                                   const uint8_t *blob, uint32_t len,
                                   BcmInitvalsStats *stats) {
	BcmInitvalsResult r;

	clearStats(stats);
	if (bus == NULL || bus->write16 == NULL || bus->write32 == NULL)
		return kBcmIvNoBus;

	/* Validate the WHOLE blob before writing any of it. Two passes over a few
	 * kilobytes costs nothing, and it is the only way to guarantee the chip
	 * never sees a partial set of initial values -- a state that no
	 * documentation covers and that would be indistinguishable, at bring-up,
	 * from a PHY that simply does not work. */
	r = walk(NULL, 0, blob, len, stats);
	if (r != kBcmIvOk) return r;

	return walk(bus, coreAddr, blob, len, stats);
}

const char *BcmInitvalsResultName(BcmInitvalsResult r) {
	switch (r) {
	case kBcmIvOk:        return "ok";
	case kBcmIvTruncated: return "blob ended mid-record";
	case kBcmIvBadOffset: return "record addressed outside the core window";
	case kBcmIvNoBus:     return "no bus";
	default:              return "?";
	}
}
