/* os9lives -- BCM43xx SPROM decoding
 *
 * The SPROM is the small serial EEPROM on the card holding its per-board
 * configuration: MAC address, board revision and flags, country code, antenna
 * configuration, and the PHY calibration values that make the radio work at
 * all. Nothing about bring-up can be right without reading it.
 *
 * This file is deliberately free of any Mac OS or hardware dependency. It takes
 * an array of 16-bit words that somebody else read off the card and decodes
 * them, which means the whole thing is testable on the build host -- see
 * test/test_sprom.c. That matters more than usual here: the Mac mini is not
 * available, so logic that can be exercised without it should be.
 *
 * Provenance and a warning about it
 * ---------------------------------
 * Field offsets come from the community reverse-engineering wiki at
 * bcm-v4.sipsolutions.net/SPROM/, which is the reference the project brief
 * names. They are NOT verified against a real card, and two readings of that
 * page disagreed about where the rev 1-3 MAC address lives (0x48 vs 0x4C).
 * So the offsets live in one table, per revision, marked with a confidence
 * note, and `SpromDump` exists to print the raw image so the truth can be read
 * off the hardware and the table corrected in one place.
 *
 * The tests exercise the *decoder* -- CRC, word/byte order, revision dispatch,
 * bounds -- not the correctness of Broadcom's layout. No host test can tell us
 * whether 0x48 is the right offset; only the card can.
 */

#ifndef OS9LIVES_SPROM_H
#define OS9LIVES_SPROM_H

#include <stdint.h>

/* Sizes, in bytes, per the wiki: revisions 1-3 are 128 bytes, revisions 4, 5
 * and 8 are 440, and nothing exceeds 512. */
#define kSpromSizeR123   128
#define kSpromSizeR458   440
#define kSpromSizeMax    512
#define kSpromMaxWords   (kSpromSizeMax / 2)

/* Which CRC variant verified, if any. The wiki gives the polynomial
 * (x^8+x^7+x^6+x^4+x^2+1) but not whether the implementation is bit-reflected,
 * and those produce different results. Rather than guess and then reject a
 * perfectly good SPROM, we try both and report which matched. */
typedef enum SpromCrcResult {
	kSpromCrcNone = 0,   /* neither variant matched -- suspect, not fatal */
	kSpromCrcMsbFirst,   /* polynomial 0xD5, MSB-first */
	kSpromCrcReflected   /* polynomial 0xAB, reflected */
} SpromCrcResult;

typedef struct SpromInfo {
	uint8_t  revision;
	uint8_t  macAddr[6];
	uint16_t boardRev;
	uint32_t boardFlags;
	uint32_t boardFlags2;
	char     countryCode[3];  /* two characters and a NUL; empty if unknown */

	/* Transmit power calibration, revisions 1 to 3 only. 0 means the card does
	 * not say. maxPower is in quarter dBm. */
	int16_t  pa0b0, pa0b1, pa0b2;
	uint8_t  maxPower;
	int8_t   idleTssi;

	SpromCrcResult crc;
	uint8_t  crcStored;
	uint8_t  crcComputedMsb;
	uint8_t  crcComputedRefl;

	/* True when the image is entirely 0xFFFF. An unprogrammed or unreadable
	 * SPROM reads that way, and it is worth distinguishing from a corrupt one:
	 * one means "no card data", the other means "we read it wrong". */
	int      blank;

	/* True when the revision came from a documented offset rather than a guess.
	 * See sprom.c -- revision detection differs between the <=3 and >=4 layouts
	 * and the page's own description of the fallback is ambiguous. */
	int      revisionTrusted;
} SpromInfo;

/* Read the byte at a SPROM byte offset out of the word array.
 *
 * The SPROM is 16-bit addressed and the wiki quotes byte offsets, so this is
 * the one place the two conventions meet. Byte 2k is the low half of word k.
 * Returns 0xFF (the unprogrammed value) for out-of-range offsets rather than
 * reading off the end.
 */
uint8_t SpromByte(const uint16_t *words, uint32_t nwords, uint32_t byteOffset);

/* CRC8 over the first (nbytes - 1) bytes, per the wiki: initial value 0xFF,
 * final XOR 0xFF. Exposed so the tests can build valid synthetic images. */
uint8_t SpromCrc8Msb(const uint16_t *words, uint32_t nwords, uint32_t nbytes);
uint8_t SpromCrc8Reflected(const uint16_t *words, uint32_t nwords, uint32_t nbytes);

/* Decode. Never fails and never refuses: a bad CRC is reported in
 * info->crc and the fields are decoded anyway, because during bring-up a
 * plausible-looking MAC address from a CRC-failing image is evidence and
 * silence is not. Returns 0 if the inputs were unusable (NULL, or too short).
 */
int SpromDecode(const uint16_t *words, uint32_t nwords, SpromInfo *info);

/* Human-readable one-line-per-item dump through a caller-supplied printf-alike,
 * so the driver can send it to the log ring and the tests to stdout. */
typedef void (*SpromPrintf)(void *ctx, const char *fmt, ...);
void SpromDump(const uint16_t *words, uint32_t nwords,
               SpromPrintf print, void *ctx);

#endif /* OS9LIVES_SPROM_H */
