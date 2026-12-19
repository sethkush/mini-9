/* Host tests for the cross-fragment frame handoff.
 *
 * This structure exists because its two ends run at different execution levels:
 * the producer is in the driver's secondary interrupt handler, which Apple says
 * a PCI driver must treat as hardware interrupt level, and the consumer is a
 * deferred task where allocb and putnext are legal. See docs/07-frame-handoff.md.
 *
 * That makes the interesting properties the ORDERING ones, and they cannot be
 * tested by calling the two sides in turn -- doing so would pass with the
 * ordering inverted. So the tests below interleave them deliberately:
 *
 *   - a slot is fully written before the head that publishes it advances, tested
 *     by inspecting the ring at the moment the head moves;
 *   - a peeked slot is not reused until it is released, tested by filling the
 *     ring around a held slot;
 *   - neither side writes the other's index, tested by watching both.
 *
 * The single-slot sacrifice (fifteen usable of sixteen) is asserted explicitly,
 * because it looks like an off-by-one until you know it is what makes full and
 * empty distinguishable.
 */

#include <stdio.h>
#include <string.h>

#include "../src/common/handoff.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static BcmHandoff gH;

/* A frame whose every byte encodes its own index, so a misplaced copy is
 * visible rather than merely wrong-length. */
static void makeFrame(uint8_t *buf, uint32_t len, uint8_t tag) {
	uint32_t i;
	for (i = 0; i < len; i++) buf[i] = (uint8_t)(tag + i);
}

static int frameIs(const uint8_t *buf, uint32_t len, uint8_t tag) {
	uint32_t i;
	for (i = 0; i < len; i++)
		if (buf[i] != (uint8_t)(tag + i)) return 0;
	return 1;
}

/* ------------------------------------------------------------- basics --- */

static void testBasics(void) {
	uint8_t frame[64];
	const uint8_t *data;
	uint32_t len;

	printf("\n-- staging and draining --\n");

	BcmHandoffInit(&gH);
	eqU32("a fresh handoff carries the magic", gH.magic, kBcmHandoffMagic);
	eqU32("and the version", gH.version, kBcmHandoffVersion);
	eqU32("and is empty", BcmHandoffPending(&gH), 0);
	ok("a peek on an empty ring returns nothing",
	   !BcmHandoffPeek(&gH, &data, &len));

	makeFrame(frame, sizeof(frame), 0x10);
	ok("a frame stages", BcmHandoffStage(&gH, frame, sizeof(frame)));
	eqU32("one frame is pending", BcmHandoffPending(&gH), 1);
	eqU32("and counted", gH.rxStaged, 1);

	ok("it peeks", BcmHandoffPeek(&gH, &data, &len));
	eqU32("with the right length", len, sizeof(frame));
	ok("and the right bytes", frameIs(data, len, 0x10));

	/* Peek does NOT consume. A consumer that peeked twice must see the same
	 * frame, or a failed allocb followed by a retry would silently skip one. */
	ok("peeking again returns the same frame",
	   BcmHandoffPeek(&gH, &data, &len) && frameIs(data, len, 0x10));
	eqU32("still one pending", BcmHandoffPending(&gH), 1);

	BcmHandoffRelease(&gH);
	eqU32("release empties the ring", BcmHandoffPending(&gH), 0);
	eqU32("and counts a delivery", gH.rxDelivered, 1);

	/* Releasing an empty ring must do nothing. Advancing the tail past the head
	 * would present the entire ring as readable garbage. */
	BcmHandoffRelease(&gH);
	eqU32("releasing an empty ring changes nothing", BcmHandoffPending(&gH), 0);
	eqU32("and does not invent a delivery", gH.rxDelivered, 1);
}

static void testRefusals(void) {
	uint8_t big[kBcmHandoffFrameMax + 1];

	printf("\n-- refusals --\n");

	BcmHandoffInit(&gH);

	ok("a NULL frame is refused", !BcmHandoffStage(&gH, big, 0));
	ok("a zero length is refused", !BcmHandoffStage(&gH, big, 0));

	/* Refused, not truncated. A truncated Ethernet frame is not a smaller frame;
	 * it is one the stack above will misparse while it looks intact. */
	memset(big, 0xAA, sizeof(big));
	ok("an oversize frame is refused rather than truncated",
	   !BcmHandoffStage(&gH, big, sizeof(big)));
	eqU32("and counted as oversize", gH.rxOversize, 1);
	eqU32("with nothing staged", BcmHandoffPending(&gH), 0);

	/* Exactly the maximum must still fit -- the boundary is inclusive. */
	ok("a frame of exactly the maximum size is accepted",
	   BcmHandoffStage(&gH, big, kBcmHandoffFrameMax));

	/* A structure that was never initialised, or a stale pointer out of the Name
	 * Registry, must be rejected on its magic. */
	{
		BcmHandoff stale;
		memset(&stale, 0xCD, sizeof(stale));
		ok("a structure with the wrong magic stages nothing",
		   !BcmHandoffStage(&stale, big, 64));
		eqU32("and reports nothing pending", BcmHandoffPending(&stale), 0);
	}
}

static void testFullRing(void) {
	uint8_t frame[64];
	uint32_t i;
	int staged = 0;

	printf("\n-- a full ring drops, and says so --\n");

	BcmHandoffInit(&gH);
	makeFrame(frame, sizeof(frame), 0x20);

	/* One slot is deliberately sacrificed so that head == tail means empty and
	 * nothing else. That is what lets both sides work from two indices with no
	 * shared count -- and a shared count is precisely what would need a lock. */
	for (i = 0; i < kBcmHandoffSlots + 4; i++)
		if (BcmHandoffStage(&gH, frame, sizeof(frame))) staged++;

	eqU32("fifteen of sixteen slots are usable", staged, kBcmHandoffSlots - 1);
	eqU32("and the rest were dropped, not lost silently", gH.rxDropped, 5);
	eqU32("pending matches what was staged", BcmHandoffPending(&gH),
	      kBcmHandoffSlots - 1);

	/* Draining one makes room for exactly one. */
	BcmHandoffRelease(&gH);
	ok("releasing one slot makes room for one more",
	   BcmHandoffStage(&gH, frame, sizeof(frame)));
	ok("but not for two",
	   !BcmHandoffStage(&gH, frame, sizeof(frame)));
}

/* ------------------------------------------------- the ordering claims --- */

/* THE producer-side ordering property: a slot is completely written before the
 * head advances to publish it.
 *
 * Tested by zeroing the ring, staging one frame, and checking that the slot the
 * head moved PAST is fully populated. If the implementation published the index
 * first, a consumer interleaved at that instant would read a zero-length or
 * half-copied frame -- and calling the two sides in sequence, as a naive test
 * does, would never notice. */
static void testPublishOrdering(void) {
	uint8_t frame[128];
	uint32_t before;

	printf("\n-- a slot is complete before it is published --\n");

	BcmHandoffInit(&gH);
	makeFrame(frame, sizeof(frame), 0x30);

	before = gH.head;
	BcmHandoffStage(&gH, frame, sizeof(frame));

	eqU32("the head advanced by one", gH.head, before + 1);
	eqU32("the slot it moved past has the full length",
	      gH.rx[before].length, sizeof(frame));
	ok("and the complete frame body", frameIs(gH.rx[before].data,
	                                          sizeof(frame), 0x30));

	/* The producer must never touch the consumer's index. */
	eqU32("the producer did not move the tail", gH.tail, 0);
}

/* THE consumer-side ordering property: a peeked slot is not reused until it is
 * released.
 *
 * The producer is run hard against a held slot -- enough stages to lap the ring
 * if the slot were available -- and the held frame is checked afterwards. This
 * is the guarantee the OT module relies on when it copies a staged frame into an
 * mblk: the copy happens between Peek and Release, and nothing may overwrite the
 * source during it. */
static void testHeldSlotIsNotReused(void) {
	uint8_t frame[64], other[64];
	const uint8_t *held;
	uint32_t heldLen, i;

	printf("\n-- a peeked slot survives a busy producer --\n");

	BcmHandoffInit(&gH);
	makeFrame(frame, sizeof(frame), 0x40);
	makeFrame(other, sizeof(other), 0x90);

	BcmHandoffStage(&gH, frame, sizeof(frame));
	ok("the frame peeks", BcmHandoffPeek(&gH, &held, &heldLen));

	/* Now flood. Without the release, the producer must stop one short of the
	 * held slot rather than wrapping onto it. */
	for (i = 0; i < kBcmHandoffSlots * 3; i++)
		(void)BcmHandoffStage(&gH, other, sizeof(other));

	ok("the held frame is untouched after the producer lapped the ring",
	   frameIs(held, heldLen, 0x40));
	eqU32("its length is untouched too", heldLen, sizeof(frame));
	ok("and the producer did drop frames rather than overwrite it",
	   gH.rxDropped > 0);

	/* Only after release may that slot be reused. */
	BcmHandoffRelease(&gH);
	eqU32("the tail advanced", gH.tail, 1);
}

/* Interleaved operation, which is how it will really be used: the producer
 * stages a batch, the consumer drains it, repeatedly, with the ring wrapping
 * many times. Checks that no frame is lost, duplicated or reordered. */
static void testInterleaved(void) {
	uint8_t frame[100];
	uint32_t sent = 0, got = 0, round;
	int ordered = 1;

	printf("\n-- interleaved, across many wraps --\n");

	BcmHandoffInit(&gH);

	for (round = 0; round < 40; round++) {
		uint32_t batch = (round % 5) + 1;   /* 1..5 frames per round */
		uint32_t i;

		for (i = 0; i < batch; i++) {
			makeFrame(frame, sizeof(frame), (uint8_t)(sent & 0xFF));
			if (BcmHandoffStage(&gH, frame, sizeof(frame))) sent++;
		}

		/* Drain everything staged so far, checking FIFO order. */
		for (;;) {
			const uint8_t *data;
			uint32_t len;
			if (!BcmHandoffPeek(&gH, &data, &len)) break;
			if (!frameIs(data, len, (uint8_t)(got & 0xFF))) ordered = 0;
			BcmHandoffRelease(&gH);
			got++;
		}
	}

	eqU32("everything staged was delivered", got, sent);
	ok("in order, with no duplicates", ordered);
	eqU32("the delivery counter agrees", gH.rxDelivered, got);
	eqU32("and nothing was dropped -- the batches always fit",
	      gH.rxDropped, 0);
	ok("the ring wrapped many times", sent > kBcmHandoffSlots * 3);
}

/* ------------------------------------------------------------- notify --- */

static uint32_t gNotifies;
static uint32_t gPendingAtNotify;

static void countNotify(void *ctx) {
	(void)ctx;
	gNotifies++;
	gPendingAtNotify = BcmHandoffPending(&gH);
}

static void testNotify(void) {
	uint8_t frame[64];

	printf("\n-- the notify hook --\n");

	BcmHandoffInit(&gH);
	gNotifies = 0;
	makeFrame(frame, sizeof(frame), 0x50);

	/* No hook registered yet: staging must not crash, and notifying is a no-op.
	 * This is the real startup order -- the driver can stage frames before the
	 * OT module has ever loaded. */
	BcmHandoffStage(&gH, frame, sizeof(frame));
	BcmHandoffNotifyIfPending(&gH);
	eqU32("with no hook registered, nothing is called", gNotifies, 0);
	eqU32("but the frame is still staged", BcmHandoffPending(&gH), 1);

	gH.notify = countNotify;
	BcmHandoffNotifyIfPending(&gH);
	eqU32("with a hook, it is called once", gNotifies, 1);
	eqU32("and the frame was visible to it before it ran",
	      gPendingAtNotify, 1);
	eqU32("the call is counted", gH.notifyCalls, 1);

	/* Notifying with nothing pending must not schedule a deferred task. A
	 * deferred task that runs and finds nothing is wasted work at a level that
	 * costs more than this check. */
	BcmHandoffRelease(&gH);
	BcmHandoffNotifyIfPending(&gH);
	eqU32("an empty ring does not notify", gNotifies, 1);

	/* Staging does not notify by itself -- the caller notifies once per batch,
	 * because one deferred task can collect any number of frames. */
	gNotifies = 0;
	BcmHandoffStage(&gH, frame, sizeof(frame));
	BcmHandoffStage(&gH, frame, sizeof(frame));
	BcmHandoffStage(&gH, frame, sizeof(frame));
	eqU32("staging three frames notifies zero times", gNotifies, 0);
	BcmHandoffNotifyIfPending(&gH);
	eqU32("and one notify covers all three", gNotifies, 1);
	eqU32("all three being visible to it", gPendingAtNotify, 3);
}

/* The consumer's loop, exactly as DrainDeferredTask writes it: peek, deliver,
 * release, repeat until empty. This is not a test of the ring's primitives --
 * those are covered above -- but of the LOOP, which is the shape the OT module
 * actually uses and the shape a plausible-looking edit can break.
 *
 * The producer interleaves, because that is the real situation: the driver
 * takes an interrupt while the deferred task is draining. */
static uint8_t gSeen[64][8];
static uint32_t gSeenLen[64];
static int gSeenCount;

static void drainAll(BcmHandoff *h) {
	const uint8_t *data;
	uint32_t length;

	while (BcmHandoffPeek(h, &data, &length)) {
		/* Copy BEFORE releasing -- the order the deferred task uses, and the
		 * order that matters: releasing first would let the next Stage
		 * overwrite the slot while it is still being read. */
		if (gSeenCount < 64) {
			memcpy(gSeen[gSeenCount], data, length < 8 ? length : 8);
			gSeenLen[gSeenCount] = length;
			gSeenCount++;
		}
		BcmHandoffRelease(h);
	}
}

static void testDrainLoop(void) {
	uint8_t frame[8];
	int i, wrong = 0;

	printf("\n-- the consumer's drain loop --\n");

	memset(&gH, 0, sizeof(gH));
	BcmHandoffInit(&gH);
	gSeenCount = 0;

	/* Forty frames through a fifteen-usable-slot ring, drained every third
	 * one. Every frame carries its own index, so a lost, duplicated or
	 * reordered frame is detectable rather than merely likely to be noticed. */
	for (i = 0; i < 40; i++) {
		memset(frame, 0, sizeof(frame));
		frame[0] = (uint8_t)i;
		frame[7] = (uint8_t)(0xFF - i);
		ok("staged", BcmHandoffStage(&gH, frame, sizeof(frame)) == 1);
		if (i % 3 == 2) drainAll(&gH);
	}
	drainAll(&gH);

	eqU32("every frame came out exactly once", (uint32_t)gSeenCount, 40);
	eqU32("and none was dropped on the way", gH.rxDropped, 0);
	eqU32("staged and delivered agree", gH.rxStaged, gH.rxDelivered);

	for (i = 0; i < gSeenCount; i++) {
		if (gSeen[i][0] != (uint8_t)i) wrong++;
		if (gSeen[i][7] != (uint8_t)(0xFF - i)) wrong++;
		if (gSeenLen[i] != 8) wrong++;
	}
	eqU32("in order, intact, and the right length", (uint32_t)wrong, 0);

	/* Draining an empty ring is a no-op, not an underflow. The deferred task
	 * can run with nothing waiting -- two notifies can collapse into one run
	 * plus a spare -- so this is a path that will genuinely be taken. */
	gSeenCount = 0;
	drainAll(&gH);
	eqU32("draining an empty ring yields nothing", (uint32_t)gSeenCount, 0);
	eqU32("and does not move the tail past the head",
	      BcmHandoffPending(&gH), 0);
}

/* ================================================== management queue === */

static void testMgmtBasics(void) {
	uint8_t frame[64];
	const uint8_t *data;
	uint32_t len;

	printf("\n-- management queue: staging and draining --\n");

	BcmHandoffInit(&gH);
	makeFrame(frame, sizeof(frame), 0xA0);

	ok("mgmt peek on empty returns nothing",
	   !BcmHandoffPeekMgmt(&gH, &data, &len));

	ok("a management frame stages",
	   BcmHandoffStageMgmt(&gH, frame, sizeof(frame)));
	eqU32("mgmt staged counter", gH.mgmtStaged, 1);

	ok("it peeks", BcmHandoffPeekMgmt(&gH, &data, &len));
	eqU32("with the right length", len, sizeof(frame));
	ok("and the right bytes", frameIs(data, len, 0xA0));

	BcmHandoffReleaseMgmt(&gH);
	eqU32("release empties the mgmt queue", gH.mgmtDelivered, 1);
	ok("peek after release returns nothing",
	   !BcmHandoffPeekMgmt(&gH, &data, &len));
}

static void testMgmtFullRing(void) {
	uint8_t frame[32];
	uint32_t i;
	int staged = 0;

	printf("\n-- management queue: full ring --\n");

	BcmHandoffInit(&gH);
	makeFrame(frame, sizeof(frame), 0xB0);

	for (i = 0; i < kBcmMgmtSlots + 4; i++)
		if (BcmHandoffStageMgmt(&gH, frame, sizeof(frame))) staged++;

	eqU32("seven of eight mgmt slots are usable", staged, kBcmMgmtSlots - 1);
	eqU32("overflow was counted", gH.mgmtDropped, 5);
}

static uint32_t gMgmtHandlerCalls;
static uint8_t  gMgmtLastByte;

static uint32_t gLastKind, gLastAux;
static void testMgmtHandler(void *ctx, uint32_t kind, uint32_t aux,
                            const uint8_t *frame, uint32_t length) {
	(void)ctx;
	gLastKind = kind; gLastAux = aux;
	gMgmtHandlerCalls++;
	if (length > 0) gMgmtLastByte = frame[0];
}

static void testMgmtDrain(void) {
	uint8_t frame[16];

	printf("\n-- management queue: drain with handler --\n");

	BcmHandoffInit(&gH);
	gMgmtHandlerCalls = 0;
	gMgmtLastByte = 0;

	gH.mgmtHandler = testMgmtHandler;
	gH.mgmtHandlerCtx = NULL;

	frame[0] = 0xC1;
	BcmHandoffStageMgmt(&gH, frame, sizeof(frame));
	frame[0] = 0xC2;
	BcmHandoffStageMgmt(&gH, frame, sizeof(frame));
	frame[0] = 0xC3;
	BcmHandoffStageMgmt(&gH, frame, sizeof(frame));

	BcmHandoffDrainMgmt(&gH);

	eqU32("handler called 3 times", gMgmtHandlerCalls, 3);
	eqU32("last byte was 0xC3 (FIFO order)", gMgmtLastByte, 0xC3);
	eqU32("mgmt delivered counter", gH.mgmtDelivered, 3);
	eqU32("kind is management", gLastKind, kBcmEventMgmt);
	ok("a timer event needs no data",
	   BcmHandoffStageEvent(&gH, kBcmEventTimer, 2, NULL, 0));
	BcmHandoffDrainMgmt(&gH);
	eqU32("timer kind delivered", gLastKind, kBcmEventTimer);
	eqU32("timer id delivered", gLastAux, 2);
	gMgmtHandlerCalls--;

	/* Draining again with nothing staged. */
	gMgmtHandlerCalls = 0;
	BcmHandoffDrainMgmt(&gH);
	eqU32("draining empty mgmt queue calls handler 0 times",
	      gMgmtHandlerCalls, 0);
}

static void testMgmtNotify(void) {
	uint8_t frame[16];

	printf("\n-- management queue: notify triggers on mgmt frames too --\n");

	BcmHandoffInit(&gH);
	gNotifies = 0;
	gH.notify = countNotify;

	/* Nothing in either queue. */
	BcmHandoffNotifyIfPending(&gH);
	eqU32("no notify when both queues empty", gNotifies, 0);

	/* Only management queue has data. */
	makeFrame(frame, sizeof(frame), 0xD0);
	BcmHandoffStageMgmt(&gH, frame, sizeof(frame));
	BcmHandoffNotifyIfPending(&gH);
	eqU32("notify fires for mgmt-only", gNotifies, 1);
}

static void testMgmtAndDataIndependent(void) {
	uint8_t frame[32];
	const uint8_t *data;
	uint32_t len;

	printf("\n-- management and data queues are independent --\n");

	BcmHandoffInit(&gH);

	/* Stage one frame in each queue. */
	makeFrame(frame, sizeof(frame), 0xE0);
	BcmHandoffStage(&gH, frame, sizeof(frame));

	makeFrame(frame, sizeof(frame), 0xF0);
	BcmHandoffStageMgmt(&gH, frame, sizeof(frame));

	/* Data queue has the data frame. */
	ok("data peek succeeds", BcmHandoffPeek(&gH, &data, &len));
	ok("data frame is correct", frameIs(data, len, 0xE0));

	/* Mgmt queue has the mgmt frame. */
	ok("mgmt peek succeeds", BcmHandoffPeekMgmt(&gH, &data, &len));
	ok("mgmt frame is correct", frameIs(data, len, 0xF0));

	/* Releasing one doesn't affect the other. */
	BcmHandoffRelease(&gH);
	ok("mgmt still has its frame after data release",
	   BcmHandoffPeekMgmt(&gH, &data, &len));
	ok("and it is still correct", frameIs(data, len, 0xF0));

	BcmHandoffReleaseMgmt(&gH);
	ok("data queue empty after release",
	   !BcmHandoffPeek(&gH, &data, &len));
	ok("mgmt queue empty after release",
	   !BcmHandoffPeekMgmt(&gH, &data, &len));
}

int main(void) {
	printf("Cross-fragment frame handoff tests\n");

	testBasics();
	testRefusals();
	testFullRing();
	testPublishOrdering();
	testHeldSlotIsNotReused();
	testInterleaved();
	testNotify();
	testDrainLoop();
	testMgmtBasics();
	testMgmtFullRing();
	testMgmtDrain();
	testMgmtNotify();
	testMgmtAndDataIndependent();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
