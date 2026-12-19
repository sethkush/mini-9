/* os9lives -- the core-dependent initial values blob
 *
 * Core init step 9 says "write core-dependent initial values" and gives no
 * table. There is no table: the values are a per-chip blob that ships with the
 * firmware, and the driver's job is only to walk it and perform the writes.
 * That is what this file does.
 *
 * The format, from b43_write_initvals:
 *
 *   repeat until the blob is consumed:
 *     u16 big-endian  offsetAndSize
 *                       bit 15    -- set means a 32-bit value follows
 *                       bits 14-0 -- register offset within the core window
 *     u16 or u32 big-endian value
 *
 * Big-endian on the wire regardless of host. On a G4 that means the words
 * arrive in host order and the conversion below is a no-op in practice -- but
 * it is written out explicitly anyway, because "no-op on this host" is a fact
 * about the host, not about the format, and the next reader should not have to
 * work out which one the code was relying on.
 *
 * Why a separate file
 * -------------------
 * This is the only part of core init that parses attacker-adjacent data. The
 * blob comes off disk, and a malformed one must be REJECTED rather than
 * partially applied: half a set of initial values leaves the chip in a state
 * no documentation describes. Keeping the parser separate from the bus writes
 * means it can be tested exhaustively against truncated and malformed input
 * without a chip or even a mock.
 *
 * Source: b43 main.c b43_write_initvals, b43.h B43_IV_OFFSET_MASK/B43_IV_32BIT.
 */

#ifndef OS9LIVES_INITVALS_H
#define OS9LIVES_INITVALS_H

#include <stdint.h>

#include "backplane.h"

#define kBcmIvOffsetMask 0x7FFF
#define kBcmIv32Bit      0x8000

/* Offsets are into the core's 4KB window. b43 rejects anything at or above
 * 0x1000, which is the whole window -- so the check is "does this address a
 * register in this core at all". */
#define kBcmIvMaxOffset  0x1000

typedef enum BcmInitvalsResult {
	kBcmIvOk = 0,
	kBcmIvTruncated,      /* the blob ended mid-record */
	kBcmIvBadOffset,      /* a record addressed outside the core window */
	kBcmIvNoBus           /* nothing to write through */
} BcmInitvalsResult;

typedef struct BcmInitvalsStats {
	uint32_t records;     /* records applied */
	uint32_t writes16;
	uint32_t writes32;
	uint32_t bytesRead;
	uint16_t failOffset;  /* the offset of the record that failed, if any */
} BcmInitvalsStats;

/* Validate a blob without touching hardware. Always call this first: Apply
 * calls it too, so a blob that fails here never produces a single write. */
BcmInitvalsResult BcmInitvalsValidate(const uint8_t *blob, uint32_t len,
                                      BcmInitvalsStats *stats);

/* Validate, then apply. Returns kBcmIvOk only if every record was written.
 * Nothing is written unless the whole blob validates first -- see the note
 * above about partial application. */
BcmInitvalsResult BcmInitvalsApply(const BcmBus *bus, uint32_t coreAddr,
                                   const uint8_t *blob, uint32_t len,
                                   BcmInitvalsStats *stats);

const char *BcmInitvalsResultName(BcmInitvalsResult r);

#endif /* OS9LIVES_INITVALS_H */
