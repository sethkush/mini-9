/* os9lives -- 802.11g rate adaptation; see ratectl.h */

#include <stddef.h>

#include "ratectl.h"
#include "frame.h"

/* The rate table, sorted by throughput. Index 0 is the slowest. */
static const uint8_t kRateTable[kRateCtlTableSize] = {
    kBcmRate1Mb,     /*  0 */
    kBcmRate2Mb,     /*  1 */
    kBcmRate5p5Mb,   /*  2 */
    kBcmRate6Mb,     /*  3 */
    kBcmRate9Mb,     /*  4 */
    kBcmRate11Mb,    /*  5 */
    kBcmRate12Mb,    /*  6 */
    kBcmRate18Mb,    /*  7 */
    kBcmRate24Mb,    /*  8 */
    kBcmRate36Mb,    /*  9 */
    kBcmRate48Mb,    /* 10 */
    kBcmRate54Mb     /* 11 */
};

static const char *kRateNames[kRateCtlTableSize] = {
    "1",  "2",  "5.5", "6",  "9",  "11",
    "12", "18", "24",  "36", "48", "54"
};

static uint8_t findLowestAllowed(uint16_t mask) {
    uint8_t i;
    for (i = 0; i < kRateCtlTableSize; i++)
        if (mask & (1u << i)) return i;
    return 0;
}

static uint8_t findNextUp(uint16_t mask, uint8_t from) {
    uint8_t i;
    for (i = (uint8_t)(from + 1); i < kRateCtlTableSize; i++)
        if (mask & (1u << i)) return i;
    return from;
}

static uint8_t findNextDown(uint16_t mask, uint8_t from) {
    int i;
    for (i = (int)from - 1; i >= 0; i--)
        if (mask & (1u << i)) return (uint8_t)i;
    return from;
}

uint16_t RateCtlMaskFromRates(const uint8_t *rates, uint8_t count) {
    uint16_t mask = 0;
    uint8_t i, j;

    if (rates == NULL) return 0;

    for (i = 0; i < count; i++) {
        uint8_t r = (uint8_t)(rates[i] & 0x7F);
        for (j = 0; j < kRateCtlTableSize; j++) {
            if (kRateTable[j] == r) {
                mask |= (uint16_t)(1u << j);
                break;
            }
        }
    }

    /* Always allow 1 Mbps as a fallback — if nothing matched, at least
     * the lowest rate is available. */
    if (mask == 0) mask = 1;

    return mask;
}

void RateCtlInit(RateCtlCtx *ctx, uint16_t allowedMask) {
    if (ctx == NULL) return;

    {
        uint8_t *p = (uint8_t *)ctx;
        size_t i;
        for (i = 0; i < sizeof(*ctx); i++) p[i] = 0;
    }

    ctx->allowedMask = allowedMask ? allowedMask : 1;
    ctx->rateIdx = findLowestAllowed(ctx->allowedMask);
}

static void evaluate(RateCtlCtx *ctx) {
    uint16_t pct;

    if (ctx->txCount == 0) return;

    pct = (uint16_t)((ctx->txSuccess * 100u) / ctx->txCount);

    if (pct < kRateCtlThreshDown ||
        (ctx->probing && pct < kRateCtlThreshUp)) {
        /* Bad interval, or a probe rate that isn't sustaining the up
         * threshold — drop immediately. The probe check makes rate
         * increases self-correcting: a rate we just climbed to gets one
         * interval to prove itself, and anything short of sustained
         * success sends us back down. */
        uint8_t prev = ctx->rateIdx;
        ctx->rateIdx = findNextDown(ctx->allowedMask, ctx->rateIdx);
        ctx->upCount = 0;
        ctx->probing = 0;
        if (ctx->rateIdx != prev) ctx->rateChanges++;
    } else if (pct >= kRateCtlThreshUp) {
        ctx->probing = 0;
        ctx->upCount++;
        if (ctx->upCount >= kRateCtlProbeCount) {
            uint8_t next = findNextUp(ctx->allowedMask, ctx->rateIdx);
            if (next != ctx->rateIdx) {
                ctx->rateIdx = next;
                ctx->probing = 1;
                ctx->rateChanges++;
            }
            ctx->upCount = 0;
        }
    } else {
        /* Middle ground — hold. */
        ctx->upCount = 0;
        ctx->probing = 0;
    }

    ctx->txCount = 0;
    ctx->txSuccess = 0;
}

void RateCtlTxDone(RateCtlCtx *ctx, int acked) {
    if (ctx == NULL) return;

    ctx->txCount++;
    ctx->totalTx++;
    if (ctx->rateIdx < kRateCtlTableSize) {
        ctx->perRateTx[ctx->rateIdx]++;
        if (acked) ctx->perRateAck[ctx->rateIdx]++;
    }
    if (acked) {
        ctx->txSuccess++;
        ctx->totalSuccess++;
    }

    if (ctx->txCount >= kRateCtlInterval)
        evaluate(ctx);
}

uint8_t RateCtlGetRate(const RateCtlCtx *ctx) {
    if (ctx == NULL) return kBcmRate1Mb;
    if (ctx->rateIdx >= kRateCtlTableSize) return kBcmRate1Mb;
    return kRateTable[ctx->rateIdx];
}

static int isCck(uint8_t rate) {
    return rate == kBcmRate1Mb || rate == kBcmRate2Mb ||
           rate == kBcmRate5p5Mb || rate == kBcmRate11Mb;
}

/* The next rate down of the same modulation, or the rate itself if it is the
 * slowest. FreeBSD's bwn_get_fbrate never crosses from OFDM to CCK either. */
uint8_t RateCtlGetFallbackRate(const RateCtlCtx *ctx) {
    uint8_t cur = RateCtlGetRate(ctx);
    int i;
    if (ctx == NULL) return kBcmRate1Mb;
    for (i = (int)ctx->rateIdx - 1; i >= 0; i--)
        if ((ctx->allowedMask & (1u << i)) &&
            isCck(kRateTable[i]) == isCck(cur)) return kRateTable[i];
    return cur;
}

uint8_t RateCtlGetIndex(const RateCtlCtx *ctx) {
    if (ctx == NULL) return 0;
    return ctx->rateIdx;
}

const char *RateCtlRateName(uint8_t rateCode) {
    uint8_t i;
    for (i = 0; i < kRateCtlTableSize; i++)
        if (kRateTable[i] == rateCode) return kRateNames[i];
    return "?";
}

uint8_t RateCtlPerRateStats(const RateCtlCtx *ctx, int idx,
                            uint32_t *tx, uint32_t *ack) {
    if (ctx == NULL || idx < 0 || idx >= kRateCtlTableSize) {
        if (tx) *tx = 0;
        if (ack) *ack = 0;
        return 0;
    }
    if (tx) *tx = ctx->perRateTx[idx];
    if (ack) *ack = ctx->perRateAck[idx];
    return kRateTable[idx];
}
