/* os9lives -- BSS scan result aging
 *
 * Tracks when each BSS entry was last seen and removes stale ones. Works
 * alongside the existing BcmBssList in mgmt.h — maintains a parallel
 * timestamp array indexed the same way.
 *
 * The caller's idea of "time" is a uint32_t passed to Touch and Expire.
 * It can be ticks, seconds, or any monotonic counter. The maxAge parameter
 * to Expire uses the same units.
 *
 * No dynamic allocation, no OS dependency.
 */

#ifndef OS9LIVES_BSSAGE_H
#define OS9LIVES_BSSAGE_H

#include <stdint.h>

#include "mgmt.h"

#define kBssAgeMaxEntries  kBcmMaxBssEntries

typedef struct BssAgeCtx {
	uint32_t timestamps[kBssAgeMaxEntries];
} BssAgeCtx;

/* Zero all timestamps. */
void BssAgeInit(BssAgeCtx *ctx);

/* Mark entry `index` as seen at time `now`. */
void BssAgeTouch(BssAgeCtx *ctx, uint8_t index, uint32_t now);

/* Remove entries older than `maxAge` from both the BcmBssList and the
 * timestamp array. Returns the number of entries removed. */
uint8_t BssAgeExpire(BssAgeCtx *ctx, BcmBssList *list,
                     uint32_t now, uint32_t maxAge);

#endif /* OS9LIVES_BSSAGE_H */
