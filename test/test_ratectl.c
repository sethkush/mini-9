/* Host tests for the 802.11g rate adaptation controller. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/frame.h"
#include "../src/bcm/ratectl.c"

static int failures;

static void ok(const char *what, int cond) {
    if (cond) printf("ok   %s\n", what);
    else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
    if (got == want) printf("ok   %s (%lu)\n", what, got);
    else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

/* Feed N successful transmissions. */
static void feedSuccess(RateCtlCtx *ctx, int n) {
    int i;
    for (i = 0; i < n; i++) RateCtlTxDone(ctx, 1);
}

/* Feed N failed transmissions. */
static void feedFail(RateCtlCtx *ctx, int n) {
    int i;
    for (i = 0; i < n; i++) RateCtlTxDone(ctx, 0);
}

static void testInit(void) {
    RateCtlCtx ctx;

    printf("\n-- init --\n");

    RateCtlInit(&ctx, 0xFFF);
    eqU32("starts at index 0", ctx.rateIdx, 0);
    eqU32("rate is 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);
    eqU32("zero tx count", ctx.txCount, 0);
    eqU32("zero total tx", ctx.totalTx, 0);

    /* Init with only high rates allowed. */
    RateCtlInit(&ctx, (1 << 8) | (1 << 11)); /* 24 and 54 Mbps */
    eqU32("starts at lowest allowed (24 Mbps)", RateCtlGetRate(&ctx), kBcmRate24Mb);
}

static void testRateUp(void) {
    RateCtlCtx ctx;

    printf("\n-- rate increases on sustained success --\n");

    RateCtlInit(&ctx, 0xFFF);
    eqU32("initial rate", RateCtlGetRate(&ctx), kBcmRate1Mb);

    /* Need kRateCtlProbeCount (3) consecutive good intervals to go up.
     * Each interval is kRateCtlInterval (10) transmissions. */
    feedSuccess(&ctx, 10);  /* interval 1: 100% */
    eqU32("after 1 good interval, still at 1 Mbps",
          RateCtlGetRate(&ctx), kBcmRate1Mb);

    feedSuccess(&ctx, 10);  /* interval 2: 100% */
    eqU32("after 2 good intervals, still at 1 Mbps",
          RateCtlGetRate(&ctx), kBcmRate1Mb);

    feedSuccess(&ctx, 10);  /* interval 3: 100% → go up */
    eqU32("after 3 good intervals, moved to 2 Mbps",
          RateCtlGetRate(&ctx), kBcmRate2Mb);

    eqU32("one rate change", ctx.rateChanges, 1);
}

static void testRateDown(void) {
    RateCtlCtx ctx;

    printf("\n-- rate drops immediately on failure --\n");

    /* Start at a high rate by feeding enough successes. */
    RateCtlInit(&ctx, 0xFFF);

    /* Climb to index 1 (2 Mbps). */
    feedSuccess(&ctx, 30);
    eqU32("at 2 Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);

    /* Now send a bad interval: < 50% success. */
    feedFail(&ctx, 10);  /* 0% success → drop */
    eqU32("dropped back to 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);
}

static void testHoldOnMiddle(void) {
    RateCtlCtx ctx;

    printf("\n-- holds rate on middling success --\n");

    RateCtlInit(&ctx, 0xFFF);

    /* Climb to 2 Mbps. */
    feedSuccess(&ctx, 30);
    eqU32("at 2 Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);

    /* First good interval clears the probe flag. */
    feedSuccess(&ctx, 10);
    eqU32("still at 2 Mbps after probe cleared", RateCtlGetRate(&ctx), kBcmRate2Mb);
    ok("probing cleared", ctx.probing == 0);

    /* 70% success: above the down threshold, below the up threshold.
     * With probing cleared, this should hold rather than drop. */
    {
        int i;
        for (i = 0; i < 7; i++) RateCtlTxDone(&ctx, 1);
        for (i = 0; i < 3; i++) RateCtlTxDone(&ctx, 0);
    }
    eqU32("stays at 2 Mbps with 70%", RateCtlGetRate(&ctx), kBcmRate2Mb);
    eqU32("upCount reset", ctx.upCount, 0);
}

static void testSkipsDisallowedRates(void) {
    RateCtlCtx ctx;

    printf("\n-- skips rates not in allowed mask --\n");

    /* Only allow 1 Mbps and 11 Mbps (indices 0 and 5). */
    RateCtlInit(&ctx, (1 << 0) | (1 << 5));
    eqU32("starts at 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);

    /* Climb: should jump straight from 1 → 11, skipping 2/5.5/6/9. */
    feedSuccess(&ctx, 30);
    eqU32("jumped to 11 Mbps", RateCtlGetRate(&ctx), kBcmRate11Mb);
}

static void testCannotGoAboveMax(void) {
    RateCtlCtx ctx;

    printf("\n-- stays at max rate --\n");

    /* Only allow 1 and 2 Mbps. */
    RateCtlInit(&ctx, (1 << 0) | (1 << 1));
    feedSuccess(&ctx, 30); /* → 2 Mbps */
    eqU32("at 2 Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);

    /* More successes should not crash or go higher. */
    feedSuccess(&ctx, 30);
    eqU32("still at 2 Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);
}

static void testCannotGoBelowMin(void) {
    RateCtlCtx ctx;

    printf("\n-- stays at min rate --\n");

    RateCtlInit(&ctx, 0xFFF);
    eqU32("at 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);

    /* Failure should not crash or go lower. */
    feedFail(&ctx, 10);
    eqU32("still at 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);
}

static void testMaskFromRates(void) {
    uint8_t rates[] = {
        kBcmRate1Mb, kBcmRate2Mb, kBcmRate5p5Mb, kBcmRate11Mb,
        kBcmRate6Mb, kBcmRate12Mb, kBcmRate24Mb, kBcmRate54Mb
    };
    uint16_t mask;

    printf("\n-- mask from BSS rates --\n");

    mask = RateCtlMaskFromRates(rates, 8);
    ok("1 Mbps allowed", (mask & (1 << 0)) != 0);
    ok("2 Mbps allowed", (mask & (1 << 1)) != 0);
    ok("5.5 Mbps allowed", (mask & (1 << 2)) != 0);
    ok("11 Mbps allowed", (mask & (1 << 5)) != 0);
    ok("6 Mbps allowed", (mask & (1 << 3)) != 0);
    ok("12 Mbps allowed", (mask & (1 << 6)) != 0);
    ok("24 Mbps allowed", (mask & (1 << 8)) != 0);
    ok("54 Mbps allowed", (mask & (1 << 11)) != 0);
    ok("9 Mbps not allowed", (mask & (1 << 4)) == 0);
    ok("48 Mbps not allowed", (mask & (1 << 10)) == 0);

    /* Rates with BSS-basic bit set (bit 7). */
    {
        uint8_t basicRates[] = { kBcmRate6Mb | 0x80, kBcmRate12Mb | 0x80 };
        uint16_t m2 = RateCtlMaskFromRates(basicRates, 2);
        ok("basic-bit rates parsed", (m2 & (1 << 3)) != 0);
        ok("basic-bit rates parsed (12)", (m2 & (1 << 6)) != 0);
    }
}

static void testNullGuards(void) {
    printf("\n-- NULL guards --\n");

    RateCtlInit(NULL, 0xFFF);
    ok("init NULL doesn't crash", 1);

    RateCtlTxDone(NULL, 1);
    ok("txDone NULL doesn't crash", 1);

    eqU32("getRate NULL returns 1 Mbps", RateCtlGetRate(NULL), kBcmRate1Mb);

    eqU32("mask from NULL returns fallback", RateCtlMaskFromRates(NULL, 0), 0);
}

static void testClimbToMax(void) {
    RateCtlCtx ctx;

    printf("\n-- climb from 1 to 54 Mbps --\n");

    RateCtlInit(&ctx, 0xFFF);

    /* Feed enough successes to climb to the top. Each rate increase needs
     * 3 good intervals (30 TXes). 12 rate steps × 30 = 360 max. */
    feedSuccess(&ctx, 400);

    ok("reached 54 Mbps", RateCtlGetRate(&ctx) == kBcmRate54Mb);
    ok("rate changes > 0", ctx.rateChanges > 0);
    eqU32("rate changes = 11", ctx.rateChanges, 11);
}

static void testRateName(void) {
    printf("\n-- rate names --\n");

    ok("1 Mbps name", strcmp(RateCtlRateName(kBcmRate1Mb), "1") == 0);
    ok("54 Mbps name", strcmp(RateCtlRateName(kBcmRate54Mb), "54") == 0);
    ok("5.5 Mbps name", strcmp(RateCtlRateName(kBcmRate5p5Mb), "5.5") == 0);
    ok("unknown rate", strcmp(RateCtlRateName(99), "?") == 0);
}

static void testLifetimeCounters(void) {
    RateCtlCtx ctx;

    printf("\n-- lifetime counters --\n");

    RateCtlInit(&ctx, 0xFFF);
    feedSuccess(&ctx, 15);
    feedFail(&ctx, 5);

    eqU32("total tx", ctx.totalTx, 20);
    eqU32("total success", ctx.totalSuccess, 15);
}

static void testFallbackRate(void) {
    RateCtlCtx ctx;

    printf("\n-- fallback rate --\n");

    /* At the lowest rate, fallback is the same rate. */
    RateCtlInit(&ctx, 0xFFF);
    eqU32("fallback at 1Mbps is 1Mbps", RateCtlGetFallbackRate(&ctx), kBcmRate1Mb);

    /* Climb to 2 Mbps, fallback should be 1 Mbps. */
    feedSuccess(&ctx, 30);
    eqU32("at 2Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);
    eqU32("fallback is 1Mbps", RateCtlGetFallbackRate(&ctx), kBcmRate1Mb);

    /* With only high rates allowed, fallback wraps to the lowest allowed. */
    RateCtlInit(&ctx, (1 << 8) | (1 << 9));  /* 24 + 36 Mbps only */
    eqU32("starts at 24Mbps", RateCtlGetRate(&ctx), kBcmRate24Mb);
    eqU32("fallback at lowest allowed is itself", RateCtlGetFallbackRate(&ctx), kBcmRate24Mb);

    feedSuccess(&ctx, 30);
    eqU32("climbed to 36Mbps", RateCtlGetRate(&ctx), kBcmRate36Mb);
    eqU32("fallback is 24Mbps", RateCtlGetFallbackRate(&ctx), kBcmRate24Mb);

    /* NULL guard. */
    /* 6 Mbit/s is OFDM and the rate below it, 5.5, is not. */
    RateCtlInit(&ctx, 0x0FFF);
    ctx.rateIdx = 3;
    eqU32("the slowest OFDM rate does not fall to CCK",
          RateCtlGetFallbackRate(&ctx), kBcmRate6Mb);
    ctx.rateIdx = 5;
    eqU32("11 falls to 5.5, not to an OFDM rate",
          RateCtlGetFallbackRate(&ctx), kBcmRate5p5Mb);

    eqU32("NULL ctx fallback", RateCtlGetFallbackRate(NULL), kBcmRate1Mb);
}

static void testProbeDropback(void) {
    RateCtlCtx ctx;

    printf("\n-- probe rate drops back on middling success --\n");

    RateCtlInit(&ctx, 0xFFF);

    /* Climb to 2 Mbps. */
    feedSuccess(&ctx, 30);
    eqU32("at 2 Mbps", RateCtlGetRate(&ctx), kBcmRate2Mb);
    ok("probing flag set", ctx.probing == 1);

    /* A middling interval (70%) at the probe rate should drop back,
     * even though 70% is above the down threshold (50%). */
    {
        int i;
        for (i = 0; i < 7; i++) RateCtlTxDone(&ctx, 1);
        for (i = 0; i < 3; i++) RateCtlTxDone(&ctx, 0);
    }
    eqU32("probe dropped back to 1 Mbps", RateCtlGetRate(&ctx), kBcmRate1Mb);
    ok("probing cleared", ctx.probing == 0);
}

int main(void) {
    printf("802.11g rate adaptation tests\n");

    testInit();
    testRateUp();
    testRateDown();
    testHoldOnMiddle();
    testSkipsDisallowedRates();
    testCannotGoAboveMax();
    testCannotGoBelowMin();
    testMaskFromRates();
    testNullGuards();
    testClimbToMax();
    testRateName();
    testFallbackRate();
    testProbeDropback();
    testLifetimeCounters();

    printf("\n%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
