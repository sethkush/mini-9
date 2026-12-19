/* os9lives -- the firmware container: one blob, validated before the chip sees it
 *
 * The 802.11 core does nothing until microcode is running on its PSM. Linux
 * b43 ships that microcode as several separate files -- ucode5.fw, pcm5.fw,
 * b0g0initvals5.fw and friends -- each with an 8-byte header, extracted from a
 * proprietary driver or built from OpenFWWF. This file defines a single
 * container holding all of them, and the parser that refuses a bad one.
 *
 * Why one container instead of b43's several files
 * -----------------------------------------------
 * Not tidiness. Three reasons, in order of how much they matter:
 *
 * 1. ATOMICITY. The upload sequence cannot be undone. Once microcode has been
 *    streamed into the core there is no "put it back" -- the only recovery is a
 *    full core reset. So every byte of every section has to be validated
 *    BEFORE the first write, and that is only possible if they arrive
 *    together. Four files invite four separate validations and a chip left
 *    half-loaded when the third one turns out to be truncated. This is the same
 *    argument initvals.c already makes for its own blob, applied one level up.
 *
 * 2. Mac OS 9 file I/O during driver start is somewhere between awkward and
 *    illegal depending on how early the loader runs us. One blob compiled into
 *    the driver's own data is available at every point in the driver's life,
 *    with no ordering question and no failure mode. A production driver would
 *    read a file; a bring-up driver should not be debugging the File Manager
 *    and the PSM at the same time.
 *
 * 3. A version and a section table in one place means the driver can say
 *    "firmware container version 2, four sections, microcode 15,048 bytes"
 *    in one log line, which is the line that answers "is the firmware even
 *    there?" -- the first question when the PSM does not start.
 *
 * Byte order
 * ----------
 * Everything in the container is BIG-endian, including the microcode words.
 * That is the natural choice for a PowerPC target and it matches b43's own
 * headers, but it is stated and it is tested rather than assumed: the parser
 * assembles multi-byte values from bytes explicitly, so it behaves identically
 * on the little-endian machine the host tests run on. A cast to uint32_t*
 * would have worked on the target and quietly produced byte-swapped microcode
 * in every test, which is the wrong way round for catching it.
 *
 * What this does NOT do
 * --------------------
 * It does not know what good microcode looks like. It checks structure, not
 * content: that every section lies inside the blob, that word-streamed
 * sections are a whole number of words, that nothing overlaps the header. A
 * container full of zeros passes. The chip's own microcode-revision report,
 * read back after the PSM starts, is the only real check that the right bytes
 * arrived -- see Bcm80211ReadUcodeInfo.
 */

#ifndef OS9LIVES_FIRMWARE_H
#define OS9LIVES_FIRMWARE_H

#include <stdint.h>

/* 'BCMF'. Checked first, because a wrong magic is overwhelmingly the likeliest
 * failure -- it means the blob is not what the caller thinks it is at all, and
 * every other field would be nonsense read from the middle of something else. */
#define kBcmFwMagic   0x42434D46UL
#define kBcmFwVersion 1

#define kBcmFwHeaderSize  16
#define kBcmFwSectionSize 12
#define kBcmFwMaxSections 8

/* Section types. Numbered rather than named by string so that an unknown
 * section is a number in a log line and not a chance to read past the blob. */
#define kBcmFwSectionUcode      1  /* PSM microcode, streamed as 32-bit words */
#define kBcmFwSectionPcm        2  /* PCM microcode, likewise */
#define kBcmFwSectionInitvals   3  /* per-chip initial values; see initvals.h */
#define kBcmFwSectionBsInitvals 4  /* band-switch initvals, applied per band */

typedef enum BcmFwResult {
	kBcmFwOk = 0,
	kBcmFwNoBlob,
	kBcmFwTooSmall,        /* shorter than a header */
	kBcmFwBadMagic,
	kBcmFwBadVersion,
	kBcmFwTooManySections,
	kBcmFwSectionOutOfRange,  /* a section runs past the end of the blob */
	kBcmFwSectionOverlapsHeader,
	kBcmFwSectionNotWords,    /* a word-streamed section is not a multiple of 4 */
	kBcmFwNoUcode,            /* the one section without which nothing works */
	kBcmFwEmptySection,
	kBcmFwResultCount
} BcmFwResult;

const char *BcmFwResultName(BcmFwResult r);
const char *BcmFwSectionName(uint16_t type);

typedef struct BcmFwSection {
	uint16_t       type;
	uint32_t       length;
	const uint8_t *data;    /* into the caller's blob; not copied */
} BcmFwSection;

typedef struct BcmFirmware {
	const uint8_t *blob;
	uint32_t       blobLen;

	uint16_t       version;
	uint16_t       flags;
	/* What the container CLAIMS the microcode revision is. Informational only:
	 * the chip reports its own after the PSM starts, and that report is the
	 * authority. Kept so the two can be compared and disagreement logged --
	 * a container built from the wrong files is otherwise invisible. */
	uint16_t       claimedUcodeRev;

	uint16_t       sectionCount;
	BcmFwSection   sections[kBcmFwMaxSections];

	int            valid;
} BcmFirmware;

/* Parse and fully validate. On anything other than kBcmFwOk the firmware is
 * left invalid and no section pointer in it may be used -- there is no partial
 * success, for the reason in the header comment. */
BcmFwResult BcmFwParse(BcmFirmware *fw, const uint8_t *blob, uint32_t blobLen);

/* Find a section, or NULL. A missing optional section is a normal outcome, not
 * an error: not every chip has band-switch initvals. */
const BcmFwSection *BcmFwFind(const BcmFirmware *fw, uint16_t type);

/* Read the `index`th big-endian 32-bit word of a section. Bounds-checked
 * against the section, which is the point: the upload loop walks these by
 * index, and an off-by-one at the end of the microcode would stream a word
 * assembled from bytes belonging to the next section. */
int BcmFwWord(const BcmFwSection *section, uint32_t index, uint32_t *out);

/* How many whole 32-bit words a section holds. */
uint32_t BcmFwWordCount(const BcmFwSection *section);

typedef void (*BcmFwPrintf)(void *ctx, const char *fmt, ...);
void BcmFwDump(const BcmFirmware *fw, BcmFwPrintf print, void *ctx);

#endif /* OS9LIVES_FIRMWARE_H */
