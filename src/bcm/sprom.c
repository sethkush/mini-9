/* os9lives -- BCM43xx SPROM decoding; see sprom.h for provenance and caveats */

#include <stddef.h>

#include "sprom.h"

/* ------------------------------------------------------------- offsets ---- */

/* One table, so that when the card contradicts the wiki there is exactly one
 * place to fix. Byte offsets into the SPROM image.
 *
 * kNoOffset marks a field the revision does not carry. Revisions 4/5/8 are
 * included for completeness but are not what a BCM4318 is expected to have --
 * the target card should be rev 1-3 -- and are correspondingly less checked.
 */
#define kNoOffset 0xFFFF

typedef struct SpromLayout {
	uint8_t  revision;
	uint16_t size;         /* bytes to read and CRC over */
	/* Byte offset of the CRC byte itself, and therefore also the number of
	 * bytes the CRC covers. The wiki tabulates this as a *word* offset with
	 * "bits 15-8", so the byte is one past it: the rev 1-3 CRC sits at 0x7F,
	 * sharing the word at 0x7E with the revision byte below it. That also
	 * squares with the prose, which says the CRC covers "the first 127 bytes".
	 * Writing 0x7E here instead cost a CRC that never validated. */
	uint16_t crcOffset;
	uint16_t revOffset;    /* where the revision byte lives */
	uint16_t macOffset;
	uint16_t boardRevOff;
	uint16_t boardFlagsOff;
	uint16_t boardFlags2Off;
	uint16_t countryOff;
} SpromLayout;

/* Board revision, flags and country for revisions 1 to 3 are as FreeBSD's
 * nvram_map has them. Revision 1 has no country characters, only a code in the
 * low half of byte 0x5D; see rev1Country. */
static const SpromLayout gLayouts[] = {
	/* rev  size  crc    rev    mac     brev   bflags  bflags2  cc     */
	/* Revision 1 keeps three separate MAC addresses (il0/et0/et1); il0macaddr
	 * at 0x48 is the wireless one. Revisions 2 and 3 have a single macaddr at
	 * 0x4C. This is the field the two readings of the wiki disagreed on, so it
	 * is the first thing to check against real hardware. */
	{ 1, kSpromSizeR123, 0x7F,  0x7E,  0x48, 0x5C, 0x72, kNoOffset, kNoOffset },
	{ 2, kSpromSizeR123, 0x7F,  0x7E,  0x4C, 0x5C, 0x72, 0x48,      0x76 },
	{ 3, kSpromSizeR123, 0x7F,  0x7E,  0x4C, 0x5C, 0x72, 0x4E,      0x76 },
	/* The rev 4+ CRC position is the least certain row here: the page gives
	 * 0x1B6 for rev 4/5 and 0x1B7 for rev 8, but "bits 15-8" of an odd offset
	 * does not parse, so one of the two is a typo upstream. Not the target
	 * card's revision, so left as the more literal reading. */
	{ 4, kSpromSizeR458, 0x1B7, 0x1B6, 0x4C, 0x42, 0x44, 0x48,      0x52 },
	{ 5, kSpromSizeR458, 0x1B7, 0x1B6, 0x4C, 0x42, 0x44, 0x48,      0x52 },
	{ 8, kSpromSizeR458, 0x1B7, 0x1B6, 0x8C, 0x82, 0x84, 0x88,      0x92 }
};

#define kNumLayouts ((int)(sizeof(gLayouts) / sizeof(gLayouts[0])))

/* Signature that marks a revision 4+ image, at 0x0040 (rev 4) or 0x0080
 * (rev 8), per the wiki. Used only to decide which layout family applies. */
#define kSpromSignature   0x5372
#define kSpromSigOffsetR4 0x0040
#define kSpromSigOffsetR8 0x0080

static const SpromLayout *layoutForRevision(uint8_t rev) {
	int i;
	for (i = 0; i < kNumLayouts; i++) {
		if (gLayouts[i].revision == rev) return &gLayouts[i];
	}
	return NULL;
}

/* ----------------------------------------------------------- accessors ---- */

uint8_t SpromByte(const uint16_t *words, uint32_t nwords, uint32_t byteOffset) {
	uint32_t w = byteOffset >> 1;

	if (words == NULL || w >= nwords) return 0xFF;
	/* Byte 2k is the low half of word k. The wiki's "byte-reversing each 16 bit
	 * word" describes the same thing from the other direction: a naive
	 * big-endian dump of the words has each pair the wrong way round. */
	return (byteOffset & 1) ? (uint8_t)(words[w] >> 8)
	                        : (uint8_t)(words[w] & 0xFF);
}

static uint16_t spromWord(const uint16_t *words, uint32_t nwords, uint32_t off) {
	return (uint16_t)(SpromByte(words, nwords, off) |
	                  ((uint16_t)SpromByte(words, nwords, off + 1) << 8));
}

static uint32_t spromLong(const uint16_t *words, uint32_t nwords, uint32_t off) {
	return (uint32_t)spromWord(words, nwords, off) |
	       ((uint32_t)spromWord(words, nwords, off + 2) << 16);
}

/* ----------------------------------------------------------------- CRC ---- */

/* The wiki gives the polynomial as x^8 + x^7 + x^6 + x^4 + x^2 + 1 but does not
 * say whether the implementation is bit-reflected, and the two forms disagree.
 * Dropping the x^8 term leaves 0xD5 MSB-first; its bit reversal is 0xAB.
 * Both are computed and the caller is told which matched, if either. */
#define kPolyMsb  0xD5
#define kPolyRefl 0xAB

uint8_t SpromCrc8Msb(const uint16_t *words, uint32_t nwords, uint32_t nbytes) {
	uint8_t crc = 0xFF;
	uint32_t i;
	int b;

	for (i = 0; i < nbytes; i++) {
		crc ^= SpromByte(words, nwords, i);
		for (b = 0; b < 8; b++) {
			crc = (uint8_t)((crc & 0x80) ? ((crc << 1) ^ kPolyMsb) : (crc << 1));
		}
	}
	return (uint8_t)(crc ^ 0xFF);
}

uint8_t SpromCrc8Reflected(const uint16_t *words, uint32_t nwords, uint32_t nbytes) {
	uint8_t crc = 0xFF;
	uint32_t i;
	int b;

	for (i = 0; i < nbytes; i++) {
		crc ^= SpromByte(words, nwords, i);
		for (b = 0; b < 8; b++) {
			crc = (uint8_t)((crc & 0x01) ? ((crc >> 1) ^ kPolyRefl) : (crc >> 1));
		}
	}
	return (uint8_t)(crc ^ 0xFF);
}

/* -------------------------------------------------------------- decode ---- */

static int imageIsBlank(const uint16_t *words, uint32_t nwords) {
	uint32_t i;
	for (i = 0; i < nwords; i++) {
		if (words[i] != 0xFFFF) return 0;
	}
	return 1;
}

/* Work out which layout applies.
 *
 * The wiki's procedure is: read 128 bytes and check the CRC; if it passes, the
 * revision is the low byte at 0x7E. Otherwise it may be a rev 4+ image, which
 * carries a signature at 0x0040 (or 0x0080 for rev 8) and its revision at
 * 0x1B6.
 *
 * We cannot lean on the CRC for this, because we do not yet know which CRC
 * variant the card uses -- so the signature is checked first, and the revision
 * byte is otherwise taken at face value and flagged as untrusted if it names a
 * revision we have no layout for.
 */
static const SpromLayout *detectLayout(const uint16_t *words, uint32_t nwords,
                                       SpromInfo *info) {
	const SpromLayout *layout;
	uint8_t rev;

	if (spromWord(words, nwords, kSpromSigOffsetR8) == kSpromSignature) {
		rev = SpromByte(words, nwords, 0x1B6);
		layout = layoutForRevision(rev);
		if (layout != NULL) { info->revisionTrusted = 1; return layout; }
	}
	if (spromWord(words, nwords, kSpromSigOffsetR4) == kSpromSignature) {
		rev = SpromByte(words, nwords, 0x1B6);
		layout = layoutForRevision(rev);
		if (layout != NULL) { info->revisionTrusted = 1; return layout; }
	}

	rev = SpromByte(words, nwords, 0x7E);
	layout = layoutForRevision(rev);
	if (layout != NULL && rev <= 3) {
		info->revisionTrusted = 1;
		return layout;
	}

	/* Nothing recognisable. Fall back to revision 1 so the caller still gets a
	 * decode to look at, but say plainly that it is a guess. */
	info->revisionTrusted = 0;
	return layoutForRevision(1);
}

static const char *rev1Country(uint8_t code) {
	switch (code & 0x0F) {
	case 1: return "TH";
	case 2: return "IL";
	case 3: return "JO";
	case 4: return "CN";
	case 5: return "JP";
	case 6: return "US";
	case 7: return "DE";          /* "Europe": any ETSI country will do */
	default: return "";
	}
}

/* Unprogrammed flash reads as all ones, which is never a real value here. */
static int16_t calWord(const uint16_t *words, uint32_t nwords, uint32_t off) {
	uint16_t v = spromWord(words, nwords, off);
	return v == 0xFFFF ? 0 : (int16_t)v;
}

static void decodeCalibration(const uint16_t *words, uint32_t nwords,
                              SpromInfo *info) {
	uint8_t v;
	info->pa0b0 = calWord(words, nwords, 0x5E);
	info->pa0b1 = calWord(words, nwords, 0x60);
	info->pa0b2 = calWord(words, nwords, 0x62);
	v = SpromByte(words, nwords, 0x68);
	info->maxPower = v == 0xFF ? 0 : v;
	v = SpromByte(words, nwords, 0x70);
	info->idleTssi = v == 0xFF ? 0 : (int8_t)v;
}

int SpromDecode(const uint16_t *words, uint32_t nwords, SpromInfo *info) {
	const SpromLayout *layout;
	int i;

	if (words == NULL || info == NULL || nwords == 0) return 0;

	for (i = 0; i < (int)sizeof(SpromInfo); i++) ((char *)info)[i] = 0;

	info->blank = imageIsBlank(words, nwords);

	layout = detectLayout(words, nwords, info);
	if (layout == NULL) return 0;
	info->revision = layout->revision;

	/* CRC over everything except the CRC byte itself. */
	info->crcStored = SpromByte(words, nwords, layout->crcOffset);
	info->crcComputedMsb = SpromCrc8Msb(words, nwords, layout->crcOffset);
	info->crcComputedRefl = SpromCrc8Reflected(words, nwords, layout->crcOffset);
	if (info->crcStored == info->crcComputedMsb) {
		info->crc = kSpromCrcMsbFirst;
	} else if (info->crcStored == info->crcComputedRefl) {
		info->crc = kSpromCrcReflected;
	} else {
		info->crc = kSpromCrcNone;
	}

	/* MAC address.
	 *
	 * Stored as three 16-bit words. Which byte of each word comes first on the
	 * wire is not something the wiki states plainly, and getting it wrong
	 * yields a MAC with the right bytes in the wrong order -- which looks
	 * plausible and is completely wrong. The order below treats each word as
	 * big-endian, matching how these are conventionally displayed; SpromDump
	 * prints the other order too so the card can settle it.
	 */
	if (layout->macOffset != kNoOffset) {
		for (i = 0; i < 3; i++) {
			uint16_t w = spromWord(words, nwords, layout->macOffset + i * 2);
			info->macAddr[i * 2]     = (uint8_t)(w >> 8);
			info->macAddr[i * 2 + 1] = (uint8_t)(w & 0xFF);
		}
	}

	if (layout->boardRevOff != kNoOffset)
		info->boardRev = (layout->revision <= 3)
			? SpromByte(words, nwords, layout->boardRevOff)
			: spromWord(words, nwords, layout->boardRevOff);

	/* Board flags are 16-bit in the rev 1-3 layout and 32-bit from rev 4. */
	if (layout->boardFlagsOff != kNoOffset) {
		info->boardFlags = (layout->revision <= 3)
			? (uint32_t)spromWord(words, nwords, layout->boardFlagsOff)
			: spromLong(words, nwords, layout->boardFlagsOff);
	}
	if (layout->revision <= 3) {
		if (info->boardFlags == 0xFFFF) info->boardFlags = 0;
		decodeCalibration(words, nwords, info);
	}
	if (layout->boardFlags2Off != kNoOffset) {
		info->boardFlags2 = (layout->revision <= 3)
			? (uint32_t)spromWord(words, nwords, layout->boardFlags2Off)
			: spromLong(words, nwords, layout->boardFlags2Off);
	}

	if (layout->countryOff != kNoOffset) {
		info->countryCode[0] = (char)SpromByte(words, nwords, layout->countryOff);
		info->countryCode[1] = (char)SpromByte(words, nwords, layout->countryOff + 1);
		info->countryCode[2] = 0;
		if (info->countryCode[0] < 'A' || info->countryCode[0] > 'Z' ||
		    info->countryCode[1] < 'A' || info->countryCode[1] > 'Z')
			info->countryCode[0] = info->countryCode[1] = 0;
	} else if (layout->revision == 1) {
		const char *cc = rev1Country(SpromByte(words, nwords, 0x5D));
		info->countryCode[0] = cc[0];
		info->countryCode[1] = cc[0] ? cc[1] : 0;
	}

	return 1;
}

void SpromDump(const uint16_t *words, uint32_t nwords,
               SpromPrintf print, void *ctx) {
	SpromInfo info;
	int i;

	if (print == NULL) return;

	if (!SpromDecode(words, nwords, &info)) {
		print(ctx, "sprom: nothing to decode (%u words)\n", (unsigned)nwords);
		return;
	}

	if (info.blank) {
		print(ctx, "sprom: image is entirely 0xFFFF -- unprogrammed, or not "
		           "actually being read\n");
	}

	print(ctx, "sprom: revision %u (%s)\n", (unsigned)info.revision,
	      info.revisionTrusted ? "from a documented offset" : "GUESSED");
	print(ctx, "sprom: crc stored %02x, msb %02x, reflected %02x -> %s\n",
	      info.crcStored, info.crcComputedMsb, info.crcComputedRefl,
	      info.crc == kSpromCrcMsbFirst ? "MSB-first matches" :
	      info.crc == kSpromCrcReflected ? "reflected matches" : "NEITHER matches");
	print(ctx, "sprom: mac %02x:%02x:%02x:%02x:%02x:%02x\n",
	      info.macAddr[0], info.macAddr[1], info.macAddr[2],
	      info.macAddr[3], info.macAddr[4], info.macAddr[5]);
	/* The byte-swapped reading, because which one is right is exactly the
	 * question hardware has to answer. */
	print(ctx, "sprom: mac %02x:%02x:%02x:%02x:%02x:%02x (words byte-swapped)\n",
	      info.macAddr[1], info.macAddr[0], info.macAddr[3],
	      info.macAddr[2], info.macAddr[5], info.macAddr[4]);
	print(ctx, "sprom: boardrev %04x flags %08x flags2 %08x cc \"%s\"\n",
	      info.boardRev, (unsigned)info.boardFlags, (unsigned)info.boardFlags2,
	      info.countryCode);

	print(ctx, "sprom: pa0 %04x %04x %04x maxpower %u idle tssi %d\n",
	      (unsigned)(uint16_t)info.pa0b0, (unsigned)(uint16_t)info.pa0b1,
	      (unsigned)(uint16_t)info.pa0b2, (unsigned)info.maxPower,
	      (int)info.idleTssi);

	/* And the raw image, because every offset above is unverified and a dump is
	 * the only thing that lets them be corrected from the outside. */
	for (i = 0; i < (int)nwords; i += 8) {
		int j;
		print(ctx, "sprom: %03x:", (unsigned)(i * 2));
		for (j = 0; j < 8 && (i + j) < (int)nwords; j++) {
			print(ctx, " %04x", words[i + j]);
		}
		print(ctx, "\n");
	}
}
