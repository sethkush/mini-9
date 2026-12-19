/* os9lives -- firmware container parser; see firmware.h */

#include <stddef.h>
#include <string.h>

#include "firmware.h"

/* The container layout, byte for byte, so that the parser below and
 * scripts/make-firmware.py can be checked against one another by reading:
 *
 *   offset  size  field
 *   0       4     magic 'BCMF'
 *   4       2     version
 *   6       2     flags
 *   8       2     claimed microcode revision
 *   10      2     section count
 *   12      4     reserved (zero)
 *   16      -     section table, `count` entries of 12 bytes:
 *                   0  2  type
 *                   2  2  reserved
 *                   4  4  length
 *                   8  4  offset from the start of the blob
 *   ...           payload, in any order; the table is authoritative
 *
 * All big-endian. Assembled from bytes rather than cast, so the host tests
 * exercise the same code path as the target -- see the note in firmware.h.
 */

const char *BcmFwResultName(BcmFwResult r) {
	switch (r) {
	case kBcmFwOk:                   return "ok";
	case kBcmFwNoBlob:               return "no blob";
	case kBcmFwTooSmall:             return "shorter than a header";
	case kBcmFwBadMagic:             return "bad magic -- not a firmware blob";
	case kBcmFwBadVersion:           return "container version not understood";
	case kBcmFwTooManySections:      return "too many sections";
	case kBcmFwSectionOutOfRange:    return "a section runs past the end";
	case kBcmFwSectionOverlapsHeader: return "a section overlaps the header";
	case kBcmFwSectionNotWords:      return "a word section is not a multiple of 4";
	case kBcmFwNoUcode:              return "no microcode section";
	case kBcmFwEmptySection:         return "an empty section";
	case kBcmFwResultCount:          break;
	}
	return "unknown";
}

const char *BcmFwSectionName(uint16_t type) {
	switch (type) {
	case kBcmFwSectionUcode:      return "microcode";
	case kBcmFwSectionPcm:        return "PCM";
	case kBcmFwSectionInitvals:   return "initvals";
	case kBcmFwSectionBsInitvals: return "band-switch initvals";
	default:                      return "unknown";
	}
}

static uint16_t be16(const uint8_t *p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

/* Which sections are streamed to the chip as 32-bit words, and therefore must
 * be a whole number of them. Initvals are NOT: they are a sequence of
 * variable-width entries with their own header, walked by initvals.c. */
static int isWordSection(uint16_t type) {
	return (type == kBcmFwSectionUcode || type == kBcmFwSectionPcm);
}

BcmFwResult BcmFwParse(BcmFirmware *fw, const uint8_t *blob,
                       uint32_t blobLen) {
	uint32_t tableBytes, headerTotal, i;
	uint16_t count;

	if (fw == NULL) return kBcmFwNoBlob;
	memset(fw, 0, sizeof(*fw));
	if (blob == NULL || blobLen == 0) return kBcmFwNoBlob;

	if (blobLen < kBcmFwHeaderSize) return kBcmFwTooSmall;

	if (be32(blob) != kBcmFwMagic) return kBcmFwBadMagic;

	fw->version = be16(blob + 4);
	if (fw->version != kBcmFwVersion) return kBcmFwBadVersion;

	fw->flags = be16(blob + 6);
	fw->claimedUcodeRev = be16(blob + 8);
	count = be16(blob + 10);

	if (count == 0) return kBcmFwNoUcode;
	if (count > kBcmFwMaxSections) return kBcmFwTooManySections;

	/* The table itself has to fit before any entry in it is read. Computed as a
	 * 32-bit product that cannot overflow -- count is already bounded above by
	 * kBcmFwMaxSections, which is why that check comes first. */
	tableBytes = (uint32_t)count * kBcmFwSectionSize;
	headerTotal = kBcmFwHeaderSize + tableBytes;
	if (blobLen < headerTotal) return kBcmFwTooSmall;

	fw->sectionCount = count;

	for (i = 0; i < count; i++) {
		const uint8_t *entry = blob + kBcmFwHeaderSize + i * kBcmFwSectionSize;
		uint16_t type = be16(entry + 0);
		uint32_t length = be32(entry + 4);
		uint32_t offset = be32(entry + 8);

		if (length == 0) return kBcmFwEmptySection;

		/* Written as a subtraction, so that offset + length cannot wrap past
		 * 2^32 and come out as a small number that passes. Same shape, and the
		 * same reason, as BcmDmaMemSlice and BcmDmaMemPageSlice. */
		if (offset > blobLen || length > blobLen - offset)
			return kBcmFwSectionOutOfRange;

		/* A section starting inside the header or the section table is either a
		 * builder bug or a deliberately malformed blob. Either way the payload
		 * it describes is not payload, and streaming the section table into the
		 * PSM as microcode is a specific and avoidable way to hang the core. */
		if (offset < headerTotal) return kBcmFwSectionOverlapsHeader;

		if (isWordSection(type) && (length % 4) != 0)
			return kBcmFwSectionNotWords;

		fw->sections[i].type = type;
		fw->sections[i].length = length;
		fw->sections[i].data = blob + offset;
	}

	/* Microcode is the one section that is not optional: without it the PSM has
	 * nothing to run, and every later step -- the revision read, the initvals,
	 * the whole of core init -- is talking to a dead core. Checked after the
	 * loop so that a blob with a malformed section reports the malformation
	 * rather than this. */
	if (BcmFwFind(fw, kBcmFwSectionUcode) == NULL) {
		memset(fw, 0, sizeof(*fw));
		return kBcmFwNoUcode;
	}

	fw->blob = blob;
	fw->blobLen = blobLen;
	fw->valid = 1;
	return kBcmFwOk;
}

const BcmFwSection *BcmFwFind(const BcmFirmware *fw, uint16_t type) {
	uint16_t i;

	if (fw == NULL) return NULL;

	/* Deliberately not gated on fw->valid: BcmFwParse itself calls this to
	 * check for the microcode section before declaring the firmware valid.
	 * sectionCount is already bounded by then. */
	for (i = 0; i < fw->sectionCount && i < kBcmFwMaxSections; i++) {
		if (fw->sections[i].type == type) return &fw->sections[i];
	}
	return NULL;
}

uint32_t BcmFwWordCount(const BcmFwSection *section) {
	if (section == NULL) return 0;
	return section->length / 4;
}

int BcmFwWord(const BcmFwSection *section, uint32_t index, uint32_t *out) {
	if (section == NULL || out == NULL) return 0;
	if (index >= BcmFwWordCount(section)) return 0;
	*out = be32(section->data + index * 4);
	return 1;
}

void BcmFwDump(const BcmFirmware *fw, BcmFwPrintf print, void *ctx) {
	uint16_t i;

	if (print == NULL) return;
	if (fw == NULL || !fw->valid) {
		print(ctx, "fw: no valid firmware\n");
		return;
	}

	print(ctx, "fw: container v%u, %u sections, %u bytes,"
	           " claims microcode rev %u\n",
	      (unsigned)fw->version, (unsigned)fw->sectionCount,
	      (unsigned)fw->blobLen, (unsigned)fw->claimedUcodeRev);

	for (i = 0; i < fw->sectionCount; i++) {
		print(ctx, "fw:   %s (type %u): %u bytes",
		      BcmFwSectionName(fw->sections[i].type),
		      (unsigned)fw->sections[i].type,
		      (unsigned)fw->sections[i].length);
		if (isWordSection(fw->sections[i].type))
			print(ctx, ", %u words", (unsigned)BcmFwWordCount(&fw->sections[i]));
		print(ctx, "\n");
	}
}
