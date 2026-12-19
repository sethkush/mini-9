/* os9lives -- the synthetic receive path; see synth.h
 *
 * The whole file is inside the EMU_SYNTH_FRAMES guard, so a real build compiles
 * it to nothing at all.
 */

#include "synth.h"

#ifdef EMU_SYNTH_FRAMES

#include <string.h>

#include <DriverServices.h>

#include "../common/synthbeacon.h"
#include "../common/synthframe.h"
#include "log.h"

/* The frame builder lives in ../common/synthframe.c so that it can be executed
 * on the build host -- a wrong ARP field offset produces a frame TCP/IP
 * correctly ignores, which is indistinguishable from every other reason nothing
 * came back. See that header. */

#ifndef EMU_SYNTH_LOOPBACK
/* The imaginary peer's hardware address. Only the timer builds frames; in
 * loopback mode every frame originates from a real client above us, which is
 * rather the point of that mode.
 *
 * Locally administered (bit 1 of the first octet) and NOT multicast (bit 0
 * clear), so it is a legal station address that cannot collide with a real
 * vendor's assignment. The tail spells "SYN", so a frame from this address in a
 * packet trace is immediately recognisable as manufactured -- which matters
 * precisely because these frames are otherwise indistinguishable from real ones
 * to the code under test. */
static const uint8_t kSynthPeerMac[6] = { 0x02, 0x4F, 0x39, 0x53, 0x59, 0x4E };
#endif

static BcmHandoff *gHandoff;
static TimerID     gTimer;
static int         gRunning;
static int         gTimerArmed;

/* Counters. The comparison that matters is `staged` against the handoff's own
 * rxDelivered: equal means the whole chain worked, staged-with-zero-delivered
 * means the OT module never attached or its deferred task never ran, and
 * staged-greater-than-delivered means frames were dropped somewhere in
 * between -- three different faults that would otherwise all present as "the
 * network does not work". */
static uint32_t gStaged;
static uint32_t gRefused;
static uint32_t gTicks;
static uint32_t gLooped;
static uint32_t gBeaconsStaged;

/* The imaginary AP that sends beacons. Locally-administered, not multicast. */
static const uint8_t kSynthApBssid[6] = { 0x02, 0x53, 0x59, 0x4E, 0x41, 0x50 };

#ifndef EMU_SYNTH_LOOPBACK
/* SECONDARY INTERRUPT LEVEL -- the same level as the real bottom half, which is
 * the entire reason this is a timer handler and not a task-time loop. Every
 * restriction that applies in BcmSecondaryHandler applies here: no allocation,
 * and nothing from Open Transport beyond the notify hook, which is itself only
 * allowed to schedule.
 *
 * The frame buffer is a local. That is safe here and only here: it is 42 bytes,
 * where the real path's staging buffers are struct members precisely because
 * they are kilobytes. */
static OSStatus SynthTimerHandler(void *p1, void *p2) {
	uint8_t frame[kSynthArpFrameLen];
	uint32_t len;

	(void)p1;
	(void)p2;

	if (!gRunning) return noErr;

	/* Cleared before re-arming, so that a failure to re-arm below leaves this
	 * false rather than claiming a timer that does not exist. */
	gTimerArmed = 0;
	gTicks++;

	len = SynthBuildArpRequest(frame, sizeof(frame), kSynthPeerMac,
	                           (uint32_t)kSynthSenderIp,
	                           (uint32_t)kSynthTargetIp,
	                           (uint16_t)kSynthEtherType);

	if (len != 0 && BcmHandoffStage(gHandoff, frame, len)) gStaged++;
	else                                                   gRefused++;

	/* Every 5th tick, also stage a beacon in the management queue. This
	 * exercises the management frame path (management queue → deferred task →
	 * MgmtFrameHandler → MLME) alongside the data path. */
	if ((gTicks % 5) == 0) {
		uint8_t beacon[kSynthBeaconMaxLen];
		uint32_t blen = SynthBuildBeacon(beacon, sizeof(beacon),
		                                 kSynthApBssid,
		                                 (const uint8_t *)"os9lives", 8,
		                                 6);
		if (blen != 0 && BcmHandoffStageMgmt(gHandoff, beacon, blen))
			gBeaconsStaged++;
	}

	/* The same call the real bottom half makes, after staging rather than
	 * before -- one wake per batch, even though a batch here is one frame. */
	BcmHandoffNotifyIfPending(gHandoff);

	/* Re-arm, unless we have sent enough. Re-arming from inside the handler
	 * rather than using SetPersistentTimer keeps the stop condition in one
	 * place: not re-arming IS stopping, so there is no window in which a
	 * cancelled run fires once more. */
	if (gTicks < (uint32_t)kSynthFrameLimit) {
		AbsoluteTime when = AddDurationToAbsolute(kSynthIntervalMs, UpTime());
		if (SetInterruptTimer(&when, SynthTimerHandler, NULL, &gTimer) == noErr)
			gTimerArmed = 1;
	} else {
		gRunning = 0;
	}

	return noErr;
}
#endif /* !EMU_SYNTH_LOOPBACK */

/* Stage an outbound frame straight back as a received one.
 *
 * Runs at whatever level DlpiWritePut was called at -- STREAMS write level,
 * which may be task or interrupt time. Either is fine: this is a memcpy into
 * shared memory and a scheduling call, exactly like the timer path, and neither
 * allocates.
 *
 * In timer mode this returns 0 immediately, leaving the caller to refuse the
 * frame as it normally would. The two modes never both produce -- see synth.h
 * on why that is a correctness requirement and not a preference. */
int SynthLoopback(const uint8_t *eth, uint32_t length) {
#ifndef EMU_SYNTH_LOOPBACK
	(void)eth; (void)length;
	return 0;
#else
	if (gHandoff == NULL) return 0;

	if (!BcmHandoffStage(gHandoff, eth, length)) {
		gRefused++;
		return 0;
	}
	gStaged++;
	gLooped++;

	/* Notified immediately rather than batched. The timer path batches because
	 * it produces on a schedule and knows when a burst ends; here each frame
	 * arrives from a separate client call with no way to know another is
	 * coming, so deferring the wake would stall the last frame indefinitely. */
	BcmHandoffNotifyIfPending(gHandoff);
	return 1;
#endif
}

void SynthStart(BcmHandoff *handoff) {
	AbsoluteTime when;

	if (handoff == NULL) return;
	if (gRunning) return;

	gHandoff = handoff;
	gRunning = 1;
	gStaged = gRefused = gTicks = gLooped = 0;

#ifdef EMU_SYNTH_LOOPBACK
	/* No timer. The loopback is the only producer in this mode, which is what
	 * keeps the ring single-producer; see synth.h. */
	(void)when;
	LogPrintf("synth: LOOPBACK MODE -- no timer; frames sent down by a client"
	          " are staged straight back up\n");
	LogPrintf("synth: send from a bound endpoint and you should receive your"
	          " own frame; that is both directions in one observation\n");
	return;
#else
	when = AddDurationToAbsolute(kSynthIntervalMs, UpTime());
	if (SetInterruptTimer(&when, SynthTimerHandler, NULL, &gTimer) != noErr) {
		LogPrintf("synth: SetInterruptTimer failed -- no synthetic frames, so"
		          " the Open Transport path will not be exercised\n");
		gRunning = 0;
		return;
	}
	gTimerArmed = 1;

	LogPrintf("synth: ARMED -- %d ARP requests for %lu.%lu.%lu.%lu every %dms\n",
	          kSynthFrameLimit,
	          (unsigned long)((kSynthTargetIp >> 24) & 0xFF),
	          (unsigned long)((kSynthTargetIp >> 16) & 0xFF),
	          (unsigned long)((kSynthTargetIp >> 8) & 0xFF),
	          (unsigned long)(kSynthTargetIp & 0xFF),
	          kSynthIntervalMs);
	LogPrintf("synth: ethertype %04x%s\n", (unsigned)kSynthEtherType,
	          kSynthEtherType == kSynthEtherTypeArp
	              ? " (real ARP -- needs TCP/IP bound to our port to be answered)"
	              : " (NOT ARP -- aimed at a bound SAP to prove delivery)");
	LogPrintf("synth: these frames are MANUFACTURED -- emulator builds only\n");
#endif
}

void SynthStop(void) {
	/* The flag first, then the cancel. A timer that fires between the two sees
	 * gRunning false, does nothing and does not re-arm; doing it the other way
	 * round leaves a window where the handler re-arms the timer we just
	 * cancelled, and that timer would fire into an unloaded fragment. */
	gRunning = 0;

	if (gTimerArmed) {
		AbsoluteTime remaining;
		(void)CancelTimer(gTimer, &remaining);
		gTimerArmed = 0;
	}

	/* gHandoff is deliberately NOT cleared. It points at a static in this same
	 * fragment, so it cannot dangle, and SynthLogCounters needs it afterwards to
	 * report how many of the staged frames were actually delivered -- which is
	 * the single most useful number this file produces. */
}

/* How many frames the consumer took, or 0 if the handoff is no longer usable.
 * Guarded on the magic because DriverStop clears it during teardown, and the
 * order of the two calls should not be something a reader has to verify. */
static uint32_t synthDelivered(void) {
	if (gHandoff == NULL || gHandoff->magic != kBcmHandoffMagic) return 0;
	return gHandoff->rxDelivered;
}

void SynthLogCounters(void) {
	uint32_t delivered = synthDelivered();

	LogPrintf("synth: ticks=%u staged=%u looped=%u refused=%u delivered=%u"
	          " beacons=%u\n",
	          (unsigned)gTicks, (unsigned)gStaged, (unsigned)gLooped,
	          (unsigned)gRefused, (unsigned)delivered,
	          (unsigned)gBeaconsStaged);

	/* The diagnosis, spelled out, because this is the line the whole exercise
	 * exists to produce and reading it should not require holding the design in
	 * your head. */
	if (gStaged == 0)
		LogPrintf("synth: nothing was staged -- the timer never fired\n");
	else if (delivered == 0)
		LogPrintf("synth: staged frames were NEVER DELIVERED -- the OT module"
		          " did not attach, or its deferred task never ran\n");
	else if (delivered < gStaged)
		LogPrintf("synth: %u of %u frames were dropped between staging and"
		          " delivery\n",
		          (unsigned)(gStaged - delivered), (unsigned)gStaged);
	else
		/* Carefully worded. This says the frames were drained out of the ring by
		 * the OT fragment's deferred task -- it does NOT say a client received
		 * them, because the consumer releases a slot whether or not anything
		 * upstream took the frame. The number that answers THAT is dlpi.c's
		 * rx delivered/no-listener pair, printed by DlpiLogCounters from the
		 * other fragment. Both lines are needed to tell "TCP/IP got it" from
		 * "nothing was bound to our SAP". */
		LogPrintf("synth: every staged frame was drained by the OT fragment"
		          " -- see the dlpi: rx line for whether a client took them\n");
}

#endif /* EMU_SYNTH_FRAMES */
