/* Host tests for beacon loss detection. */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/beaconmon.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void testInit(void) {
	BeaconMonCtx ctx;

	printf("\n-- init --\n");

	BeaconMonInit(&ctx, 7);
	eqU32("threshold", ctx.threshold, 7);
	eqU32("miss count", ctx.missCount, 0);
	ok("not lost", !BeaconMonIsLost(&ctx));
	ok("not active", !ctx.active);
}

static void testBeaconsKeepAlive(void) {
	BeaconMonCtx ctx;
	int i;

	printf("\n-- beacons keep it alive --\n");

	BeaconMonInit(&ctx, 5);
	BeaconMonReset(&ctx);

	for (i = 0; i < 20; i++) {
		BeaconMonBeaconReceived(&ctx);
		ok("tick returns ok", BeaconMonTick(&ctx) == 1);
	}
	ok("not lost after 20 ticks with beacons", !BeaconMonIsLost(&ctx));
	eqU32("beacon count", ctx.beaconsRx, 20);
	eqU32("zero loss events", ctx.lossEvents, 0);
}

static void testLossDetection(void) {
	BeaconMonCtx ctx;
	int i;

	printf("\n-- loss after threshold missed ticks --\n");

	BeaconMonInit(&ctx, 5);
	BeaconMonReset(&ctx);

	/* First beacon, then nothing. */
	BeaconMonBeaconReceived(&ctx);

	for (i = 0; i < 4; i++) {
		ok("not lost yet", BeaconMonTick(&ctx) == 1);
	}
	ok("5th tick triggers loss", BeaconMonTick(&ctx) == 0);
	ok("is lost", BeaconMonIsLost(&ctx));
	eqU32("one loss event", ctx.lossEvents, 1);

	/* Further ticks stay lost but don't re-increment. */
	ok("still lost on 6th tick", BeaconMonTick(&ctx) == 0);
	eqU32("still one loss event", ctx.lossEvents, 1);
}

static void testRecovery(void) {
	BeaconMonCtx ctx;
	int i;

	printf("\n-- recovery after beacon received --\n");

	BeaconMonInit(&ctx, 3);
	BeaconMonReset(&ctx);

	/* Miss enough to trigger loss. */
	for (i = 0; i < 3; i++) BeaconMonTick(&ctx);
	ok("lost", BeaconMonIsLost(&ctx));

	/* Beacon arrives — should recover. */
	BeaconMonBeaconReceived(&ctx);
	ok("recovered", !BeaconMonIsLost(&ctx));
	ok("tick returns ok after recovery", BeaconMonTick(&ctx) == 1);
}

static void testResetClears(void) {
	BeaconMonCtx ctx;
	int i;

	printf("\n-- reset clears loss state --\n");

	BeaconMonInit(&ctx, 3);
	BeaconMonReset(&ctx);

	for (i = 0; i < 3; i++) BeaconMonTick(&ctx);
	ok("lost before reset", BeaconMonIsLost(&ctx));

	BeaconMonReset(&ctx);
	ok("not lost after reset", !BeaconMonIsLost(&ctx));
	eqU32("miss count cleared", ctx.missCount, 0);
}

static void testStopDisables(void) {
	BeaconMonCtx ctx;

	printf("\n-- stop disables monitoring --\n");

	BeaconMonInit(&ctx, 3);
	BeaconMonReset(&ctx);
	BeaconMonStop(&ctx);

	ok("tick returns ok when stopped", BeaconMonTick(&ctx) == 1);
	ok("not lost when stopped", !BeaconMonIsLost(&ctx));
}

static void testInactiveIgnoresBeacons(void) {
	BeaconMonCtx ctx;

	printf("\n-- inactive ignores beacons --\n");

	BeaconMonInit(&ctx, 3);
	/* Not activated with Reset. */
	BeaconMonBeaconReceived(&ctx);
	eqU32("beacon not counted", ctx.beaconsRx, 0);
}

static void testMultipleLossEvents(void) {
	BeaconMonCtx ctx;

	printf("\n-- multiple loss events --\n");

	BeaconMonInit(&ctx, 2);
	BeaconMonReset(&ctx);

	/* First loss. */
	BeaconMonTick(&ctx);
	BeaconMonTick(&ctx);
	eqU32("first loss event", ctx.lossEvents, 1);

	/* Recovery and second loss. */
	BeaconMonBeaconReceived(&ctx);
	BeaconMonTick(&ctx);
	BeaconMonTick(&ctx);
	eqU32("second loss event", ctx.lossEvents, 2);
}

static void testRssiTracking(void) {
    BeaconMonCtx ctx;

    printf("\n-- RSSI tracking --\n");

    BeaconMonInit(&ctx, 10);
    BeaconMonReset(&ctx);

    eqU32("no RSSI before samples", BeaconMonRssiAvg(&ctx), 0);
    ok("not valid yet", !ctx.rssiValid);

    BeaconMonBeaconReceivedWithRssi(&ctx, 40);
    ok("valid after first sample", ctx.rssiValid);
    eqU32("avg after first sample", BeaconMonRssiAvg(&ctx), 40);
    eqU32("min", ctx.rssiMin, 40);
    eqU32("max", ctx.rssiMax, 40);
    eqU32("last", ctx.rssiLast, 40);

    /* Feed several samples at 50 — average should converge toward 50. */
    {
        int i;
        for (i = 0; i < 20; i++)
            BeaconMonBeaconReceivedWithRssi(&ctx, 50);
    }
    ok("avg converged toward 50", BeaconMonRssiAvg(&ctx) >= 48);
    eqU32("min unchanged", ctx.rssiMin, 40);
    eqU32("max updated", ctx.rssiMax, 50);

    /* A low sample should update min. */
    BeaconMonBeaconReceivedWithRssi(&ctx, 10);
    eqU32("min updated", ctx.rssiMin, 10);
    eqU32("last updated", ctx.rssiLast, 10);

    /* NULL guard. */
    eqU32("NULL avg", BeaconMonRssiAvg(NULL), 0);
}

static void testNullGuards(void) {
	printf("\n-- NULL guards --\n");

	BeaconMonInit(NULL, 5);
	ok("init NULL", 1);

	BeaconMonReset(NULL);
	ok("reset NULL", 1);

	BeaconMonStop(NULL);
	ok("stop NULL", 1);

	BeaconMonBeaconReceived(NULL);
	ok("beacon NULL", 1);

	ok("tick NULL returns ok", BeaconMonTick(NULL) == 1);
	ok("isLost NULL returns 0", BeaconMonIsLost(NULL) == 0);
}

static void testThresholdOne(void) {
	BeaconMonCtx ctx;

	printf("\n-- threshold of 1 --\n");

	BeaconMonInit(&ctx, 1);
	BeaconMonReset(&ctx);

	ok("first tick without beacon triggers loss", BeaconMonTick(&ctx) == 0);
	ok("is lost", BeaconMonIsLost(&ctx));
}

static void testZeroThreshold(void) {
	BeaconMonCtx ctx;

	printf("\n-- zero threshold clamped to 1 --\n");

	BeaconMonInit(&ctx, 0);
	eqU32("threshold clamped to 1", ctx.threshold, 1);
}

int main(void) {
	printf("Beacon loss detection tests\n");

	testInit();
	testBeaconsKeepAlive();
	testLossDetection();
	testRecovery();
	testResetClears();
	testStopDisables();
	testInactiveIgnoresBeacons();
	testMultipleLossEvents();
	testRssiTracking();
	testNullGuards();
	testThresholdOne();
	testZeroThreshold();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
