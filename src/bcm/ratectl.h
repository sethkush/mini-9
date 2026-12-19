/* os9lives -- 802.11g rate adaptation (AMRR-style)
 *
 * Picks the best TX rate based on ACK success/failure feedback from the
 * hardware. Pure state machine with no OS dependency — the driver feeds
 * outcomes and the controller recommends rates.
 *
 * ALGORITHM
 * ---------
 * AMRR (Adaptive Multi-Rate Retry), simplified for a single-rate scheme
 * (no multi-rate retry chain, since the BCM43xx microcode handles fallback
 * retries internally).
 *
 * Every kRateCtlInterval transmissions, the controller evaluates:
 *   - If success rate >= kRateCtlThreshUp (90%) for kRateCtlProbeCount
 *     consecutive intervals → try the next higher rate.
 *   - If success rate < kRateCtlThreshDown (50%) → drop to the next lower
 *     rate immediately (no patience for failures).
 *   - Otherwise, hold the current rate.
 *
 * On a rate increase, if the very first interval at the new rate has a
 * success rate below kRateCtlThreshDown, we fall back immediately rather
 * than waiting for the full probe count — "tried it, didn't work" is a
 * fast signal.
 *
 * RATE TABLE
 * ----------
 * 802.11g has 12 rates in two modulations:
 *   CCK:  1, 2, 5.5, 11 Mbps
 *   OFDM: 6, 9, 12, 18, 24, 36, 48, 54 Mbps
 *
 * The table is sorted by throughput. The controller indexes into it.
 * Rates not in the BSS's supported set are skipped.
 *
 * SOURCES
 * -------
 * The AMRR algorithm is described in:
 *   M. Lacage, M. H. Manshaei, T. Turletti. "IEEE 802.11 Rate Adaptation:
 *   A Practical Approach." MSWiM 2004.
 * This implementation simplifies several details (no retry chain, no EWMA
 * smoothing) that are unnecessary for a single-rate controller.
 */

#ifndef OS9LIVES_RATECTL_H
#define OS9LIVES_RATECTL_H

#include <stdint.h>

/* The full 802.11g rate table, sorted by throughput. Indices are used
 * throughout; the actual rate code (in 500 kbps units) is looked up. */
#define kRateCtlTableSize   12

/* Tuning constants. */
#define kRateCtlInterval    10   /* evaluate every N transmissions */
#define kRateCtlThreshUp    90   /* % success to consider going up */
#define kRateCtlThreshDown  50   /* % success to immediately go down */
#define kRateCtlProbeCount  3    /* consecutive good intervals before up */

typedef struct RateCtlCtx {
    /* Current rate index into the rate table. */
    uint8_t  rateIdx;

    /* Allowed rate mask: bit N set means rate table entry N is usable.
     * Filled from the BSS's supported rates during association. */
    uint16_t allowedMask;

    /* Counters for the current evaluation interval. */
    uint16_t txCount;
    uint16_t txSuccess;

    /* How many consecutive intervals have met the "go up" threshold. */
    uint8_t  upCount;

    /* Set for one interval after a rate increase. If the first interval
     * at the new rate fails badly, we fall back immediately. */
    uint8_t  probing;

    /* Lifetime counters for diagnostics. */
    uint32_t totalTx;
    uint32_t totalSuccess;
    uint32_t rateChanges;

    /* Per-rate TX/ACK counters. Shows which rates actually work on a given
     * link — the single most useful diagnostic on first hardware contact. */
    uint32_t perRateTx[kRateCtlTableSize];
    uint32_t perRateAck[kRateCtlTableSize];
} RateCtlCtx;

/* Initialise the controller. Starts at the lowest allowed rate. */
void RateCtlInit(RateCtlCtx *ctx, uint16_t allowedMask);

/* Build an allowed-rate mask from a BSS's supported rates array.
 * `rates` is in 500 kbps units (the format BcmBssInfo uses).
 * Returns a bitmask suitable for RateCtlInit. */
uint16_t RateCtlMaskFromRates(const uint8_t *rates, uint8_t count);

/* Report a TX outcome. Call once per transmitted frame.
 *   acked: 1 if the frame was acknowledged, 0 if it failed.
 *
 * Internally adjusts the rate when an interval boundary is crossed.
 * The new rate (if any) takes effect on the next call to RateCtlGetRate. */
void RateCtlTxDone(RateCtlCtx *ctx, int acked);

/* Get the current recommended rate code (in 500 kbps units, same as
 * kBcmRate* constants). */
uint8_t RateCtlGetRate(const RateCtlCtx *ctx);

/* Get the fallback rate: the next lower allowed rate, or the same rate
 * if there is no lower one. Used to fill the BCM43xx TX header's
 * fallback PLCP. */
uint8_t RateCtlGetFallbackRate(const RateCtlCtx *ctx);

/* Get the current rate index (for logging). */
uint8_t RateCtlGetIndex(const RateCtlCtx *ctx);

/* Human-readable name for a rate code. */
const char *RateCtlRateName(uint8_t rateCode);

/* Per-rate TX/ACK stats. Returns the rate code for index `idx`, or 0 if
 * out of range. Fills tx and ack counts. */
uint8_t RateCtlPerRateStats(const RateCtlCtx *ctx, int idx,
                            uint32_t *tx, uint32_t *ack);

#endif /* OS9LIVES_RATECTL_H */
