/* os9lives -- the BCM43xx native driver
 *
 * Finds the card, brings it up, and joins the portable parts to Mac OS 9: the
 * station (../bcm/station.c), the radio (../bwn/radio.h), the DMA rings, and the
 * handoff to the Open Transport module. */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <Devices.h>
#include <DriverServices.h>
#include <NameRegistry.h>
#include <Power.h>
#include <PCI.h>

#include "../bcm/backplane.h"
#include "../bcm/bringup.h"
#include "../bcm/chipset.h"
#include "../bcm/core80211.h"
#include "../bcm/firmware.h"
#include "../bcm/dma.h"
#include "../bcm/pcibus.h"
#include "../bcm/mgmt.h"
#include "../bcm/regdom.h"
#include "../bcm/sprom.h"
#include "../bcm/station.h"
#include "../bcm/bcmctl.h"
#include "../bwn/radio.h"
#include "bcm43xx_ids.h"
#include "bcmmmio.h"
#include "interrupt.h"
#include "sleepfix.h"
#include "log.h"
#include "pci.h"
#include "rings.h"
#include "hwtest.h"
#include "synth.h"

/* Exported to the PEF container; see bcmwl.exp */
OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents pb, IOCommandCode code,
                    IOCommandKind kind);

static DriverRefNum gRefNum;
#ifdef HW_SMOKE_TEST
#define DRVSTATIC /* visible to hwtest.c */
#else
#define DRVSTATIC static
#endif

DRVSTATIC RegEntryID gDevice;
static Boolean gStarted;

/* The bus and everything reached through it. Static because the BcmBus holds
 * a pointer to gPciBus, so gPciBus has to outlive every sequence that uses it
 * -- which is all of them, for the lifetime of the driver. */
DRVSTATIC BcmMmioContext gMmio;
DRVSTATIC BcmPciBus gPciBus;
DRVSTATIC BcmBus gBus;
DRVSTATIC Bcm80211Core gCore;
static BcmIntrContext gIntr;

/* What is known about this particular card. */
DRVSTATIC BcmChipset gChip;
DRVSTATIC SpromInfo  gSprom;
static int gHaveSprom;

/* The rings and the frame path. Static for the same reason as the bus: the
 * interrupt handler holds pointers to them and runs at times when nothing else
 * in this file is on the stack. */
static BcmRings gRings;
static BcmRingSet gRingSet;

/* The connection: scanning, joining, keys, both data directions. All of its
 * logic is in ../bcm/station.c, where the host tests can reach it; this file
 * supplies the card and the OS. `gSta.ether.self` comes from the SPROM. */
static BcmStation gSta;
static int gStaInited;

/* The DMA engines are running and the card may be asked to transmit. Not the
 * same as gRingSet.valid, which is true as soon as the memory exists -- including
 * in the emulator, where the registers behind it belong to another card. */
static int gFramePathUp;

/* The frame handoff, shared with the Open Transport module -- see
 * ../common/handoff.h. Static and never freed: it is published on the Name
 * Registry node and the other fragment holds its address, so its lifetime has
 * to be the driver's lifetime and not a heap block's. */
static BcmHandoff gHandoff;

/* What the microcode said its revision was, once it was running. Zero until
 * then, and the transmit path is unreachable before then anyway. */
DRVSTATIC uint32_t gUcodeRev;

static uint16_t  gRegdomMask = kRegdomMaskFcc;
static uint8_t   gScanChannels[14];
static uint8_t   gScanChannelCount;

static void FlushDescriptors(void *ctx);

/* ---------------------------------------------------- the station's hooks --- */

static void logBringupLine(void *ctx, const char *fmt, ...);

/* Transmitting claims and reclaims slots in a ring that the bottom half also
 * reclaims from, and both change the same count. So it is done at the bottom
 * half's own level, where the two cannot interleave. */
typedef struct TxCall {
	const uint8_t *frame;
	uint32_t len;
	uint8_t rate, fallback;
} TxCall;

static OSStatus TxAtSecondary(void *p1, void *p2) {
	const TxCall *c = (const TxCall *)p1;
	uint16_t before = gRingSet.tx.head;
	int ok;
	(void)p2;
	ok = BcmTxEnqueue(&gRingSet, &gBus, gCore.coreAddr, c->frame, c->len,
	                  c->rate, c->fallback, gUcodeRev);
	/* Management frames other than probes: the join, one line each. Not
	 * beacons or probe responses: as a base station or IBSS the driver sends
	 * ten beacons a second, and they flushed everything else out of the log. */
	if (c->len > 0 && (c->frame[0] & 0x0C) == 0 && c->frame[0] != 0x40 &&
	    c->frame[0] != 0x80 && c->frame[0] != 0x50) {
		uint32_t b = gRingSet.tx.engineBase;
		LogPrintf("tx: fc %02x%02x len %lu rate %u ok %d slot %u->%u used %u"
		          " index %08lx status %08lx\n", c->frame[1], c->frame[0],
		          (unsigned long)c->len, (unsigned)c->rate, ok, (unsigned)before,
		          (unsigned)gRingSet.tx.head, (unsigned)gRingSet.tx.used,
		          (unsigned long)gBus.read32(gBus.ctx, gCore.coreAddr, b + kBcmDmaTxIndex),
		          (unsigned long)gBus.read32(gBus.ctx, gCore.coreAddr, b + kBcmDmaTxStatus));
	}
	return ok;
}

/* CallSecondaryInterruptHandler2 itself declined (a negative status, seen
 * as -1 now and then under upload, with the ring nearly empty): the frame
 * never reached the ring and can be tried again. HandoffTransmit reads this
 * to say busy instead of refused. */
static int gTxSihDeclined;
static uint32_t gTxSihDeclinedCount;

static int StaTx(void *ctx, const uint8_t *frame, uint32_t len,
                 uint8_t rate, uint8_t fallback) {
	TxCall c;
	(void)ctx;
	if (!gFramePathUp) return 0;
	c.frame = frame;
	c.len = len;
	c.rate = rate;
	c.fallback = fallback;
	{
		OSStatus r;
		ExecutionLevel lv = CurrentExecutionLevel();
		uint32_t drop = gRingSet.txDropped, longf = gRingSet.txTooLong;
		if (lv == kSecondaryInterruptLevel)
			r = TxAtSecondary(&c, NULL);
		else
			r = CallSecondaryInterruptHandler2(TxAtSecondary, NULL, &c, NULL);
		/* An OSStatus from CallSecondaryInterruptHandler2 is negative, and must
		 * not read as "sent". */
		if (r < 0 && lv != kSecondaryInterruptLevel) {
			gTxSihDeclined = 1;
			gTxSihDeclinedCount++;
			return 0;
		}
		if (r != 1) {
			LogPrintf("tx: refused (%ld) level %d len %lu rate %u fc %02x%02x;"
			          " dropped %lu->%lu toolong %lu->%lu used %u\n",
			          (long)r, (int)lv, (unsigned long)len, (unsigned)rate,
			          frame[1], frame[0], (unsigned long)drop,
			          (unsigned long)gRingSet.txDropped, (unsigned long)longf,
			          (unsigned long)gRingSet.txTooLong, (unsigned)gRingSet.tx.used);
			return 0;
		}
		return 1;
	}
}

static void StaSetChannel(void *ctx, uint8_t channel) {
	(void)ctx;
	if (!gFramePathUp) return;
	if (!BcmRadioSetChannel(channel))
		LogPrintf("radio: could not tune to channel %u\n", (unsigned)channel);
	gRingSet.channel = BcmRadioChannel();
}

/* The card acknowledges only frames sent to the address it was told is its own,
 * and it is told that here as well: an AP whose replies go unacknowledged gives
 * up on us during authentication. */
static void StaSetBssid(void *ctx, const uint8_t *bssid) {
	(void)ctx;
	if (gFramePathUp)
		Bcm80211SetMacAddress(&gBus, gCore.coreAddr, gSta.ether.self, bssid);
}

/* Timers fire at secondary interrupt level, where the station may not run: it
 * transmits, and the transmit ring belongs to deferred task level. So expiry is
 * queued as an event like any received frame. */
enum {
	kTimerRadio = kBcmStaTimerCount,   /* periodic recalibration */
	kTimerRestart,                     /* the core has to be started again */
	kTimerBeacon,                      /* IBSS: our beacon, sent from here */
	kTimerCount
};
static TimerID gStaTimer[kTimerCount];
static int     gStaTimerArmed[kTimerCount];

static OSStatus StaTimerFired(void *p1, void *p2);
static void PumpIfAlone(void);

static void StaTimerArm(uint32_t t, uint32_t ms) {
	AbsoluteTime when = AddDurationToAbsolute(
	    (Duration)ms * durationMillisecond, UpTime());
	if (SetInterruptTimer(&when, StaTimerFired, (void *)t,
	                      &gStaTimer[t]) == noErr)
		gStaTimerArmed[t] = 1;
}

static OSStatus StaTimerFired(void *p1, void *p2) {
	uint32_t t = (uint32_t)p1;
	(void)p2;

	gStaTimerArmed[t] = 0;
	/* A full queue must not lose the event: a scan or a handshake would then
	 * wait for it forever. */
	if (!BcmHandoffStageEvent(&gHandoff, kBcmEventTimer, t, NULL, 0))
		StaTimerArm(t, 20);
	BcmHandoffNotifyIfPending(&gHandoff);
	PumpIfAlone();     /* timers run at secondary interrupt level */
	return noErr;
}

static void SetTimer(uint32_t t, uint32_t ms) {
	if (gStaTimerArmed[t]) {
		CancelTimer(gStaTimer[t], NULL);
		gStaTimerArmed[t] = 0;
	}
	if (ms != 0) StaTimerArm(t, ms);
}

static void StaTimer(void *ctx, BcmStaTimer t, uint32_t ms) {
	(void)ctx;
	SetTimer((uint32_t)t, ms);
}

/* BcmIntrContext.failed. Secondary interrupt level. */
static void CoreFailed(void) { SetTimer(kTimerRestart, 1); }

static void StaLink(void *ctx, int up) {
	(void)ctx;
	gHandoff.linkUp = up;
}

/* IBSS beacons. OpenFWWF sends none from templates, so the driver does:
 * every interval, through the ordinary transmit ring at 1 Mbps, with a
 * timestamp from UpTime. Peers do not need exact TBTTs to find and join. */
static uint8_t  gBeacon[128];
static uint32_t gBeaconLen;
static uint16_t gBeaconTu;

static void SetTimer(uint32_t t, uint32_t ms);

static void StaBeacon(void *ctx, const uint8_t *frame, uint32_t len, uint16_t tu) {
	(void)ctx;
	if (frame == NULL || len > sizeof(gBeacon) || len < 36) {
		gBeaconLen = 0;
		SetTimer(kTimerBeacon, 0);
		if (gFramePathUp) Bcm80211SetInfraMode(&gBus, gCore.coreAddr, 1);
		return;
	}
	memcpy(gBeacon, frame, len);
	gBeaconLen = len;
	gBeaconTu = tu ? tu : 100;
	if (gFramePathUp) {
		if (gSta.ap) Bcm80211SetApMode(&gBus, gCore.coreAddr);
		else         Bcm80211SetInfraMode(&gBus, gCore.coreAddr, 0);
	}
	SetTimer(kTimerBeacon, 1);
}

static void SendBeacon(void) {
	uint64_t us;
	Nanoseconds ns;
	int i;
	if (gBeaconLen == 0) return;
	ns = AbsoluteToNanoseconds(UpTime());
	us = (((uint64_t)ns.hi << 32) | ns.lo) / 1000u;
	for (i = 0; i < 8; i++) gBeacon[24 + i] = (uint8_t)(us >> (8 * i));
	(void)StaTx(NULL, gBeacon, gBeaconLen, kBcmRate1Mb, 0);
	SetTimer(kTimerBeacon, ((uint32_t)gBeaconTu * 1024u + 999u) / 1000u);
}

static uint32_t StaEntropy(void *ctx) {
	AbsoluteTime t = UpTime();
	(void)ctx;
	return t.lo;
}

static uint32_t StaTxPending(void *ctx) {
	(void)ctx;
	return gRingSet.tx.used;
}

static void StationInit(const uint8_t *mac) {
	static const BcmStaOps ops = {
		NULL, StaTx, StaSetChannel, StaSetBssid, StaTimer, StaLink,
		StaEntropy, logBringupLine, StaBeacon, StaTxPending
	};
	BcmStaInit(&gSta, &ops, mac);
	gStaInited = 1;
}

static OSStatus StationInitAtSecondary(void *p1, void *p2) {
	(void)p2;
	StationInit((const uint8_t *)p1);
	return noErr;
}

/* The transmit hook the OT module calls, running at DEFERRED TASK level in the
 * OT fragment but executing here, in ours, where the rings and the bus are.
 *
 * It shares the station with EventHandler, which runs at the same level, and the
 * transmit ring with the bottom half, which StaTx deals with. */
static uint32_t gTxAtLevel[8];   /* transmit calls by execution level */

static int HandoffTransmit(void *ctx, const uint8_t *eth, uint32_t length) {
	ExecutionLevel lv = CurrentExecutionLevel();
	(void)ctx;
	gTxAtLevel[lv & 7]++;

	/* Counted before any test, so that requested-minus-refused is exactly the
	 * number that reached the ring. Counting after the tests would make a
	 * refused frame invisible in both counters at once. */
	gHandoff.txRequested++;
	BcmHandoffTraceEth(&gHandoff, 'T', eth, length);

	if (!gFramePathUp) {
		/* Nothing can really be transmitted. On an emulator loopback build the
		 * frame is staged straight back as a received one instead, which is what
		 * lets a client prove both directions without a radio. In every real
		 * build this is a no-op macro evaluating to 0. */
		if (SynthLoopback(eth, length)) return 1;

		gHandoff.txRefused++;
		return 0;
	}
	/* Two slots kept back for management and EAPOL frames. Busy is not a
	 * refusal: the OT module holds the frame and sends it when slots free up
	 * (see txWaiting in handoff.h). Read without a lock: a stale count only
	 * makes us say busy once too often, and the wake-up covers that. */
	if (gRingSet.tx.used + 2 >= kBcmTxSlots) return kBcmTxBusy;
	/* Away on another channel for a background scan, or about to be: the
	 * frame would go out where the AP is not listening. */
	if (gSta.txHold) return kBcmTxBusy;
	gTxSihDeclined = 0;
	if (!BcmStaSendEthernet(&gSta, eth, length)) {
		if (gTxSihDeclined) return kBcmTxBusy;
		gHandoff.txRefused++;
		return 0;
	}
	return 1;
}

/* The latency trace (handoff.h), oldest first, in microseconds since the
 * first entry shown. The time base rate is measured here against UpTime. */
static uint32_t TbNow(void) { uint32_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }

static void LogTrace(void) {
	uint32_t n = gHandoff.traceNext, first, i, t0, tb0, tb1;
	uint64_t ns0, ns1, hz;
	tb0 = TbNow();
	ns0 = AbsoluteToNanoseconds(UpTime()).lo | ((uint64_t)AbsoluteToNanoseconds(UpTime()).hi << 32);
	do {
		Nanoseconds x = AbsoluteToNanoseconds(UpTime());
		ns1 = ((uint64_t)x.hi << 32) | x.lo;
	} while (ns1 - ns0 < 2000000);
	tb1 = TbNow();
	hz = (uint64_t)(tb1 - tb0) * 1000000000ULL / (ns1 - ns0);
	if (hz == 0) hz = 1;
	LogPrintf("trace: %lu events, time base %lu Hz; kinds P interrupt B drained(n)"
	          " W rx-data(rate.seq) R staged O to-OT T tx-request S tx-status(ack)\n",
	          (unsigned long)n, (unsigned long)hz);
	first = n > kBcmTraceSlots ? n - kBcmTraceSlots : 0;
	if (first == n) return;
	t0 = gHandoff.trace[first % kBcmTraceSlots].tb;
	for (i = first; i < n; i += 4) {
		uint32_t us[4], k;
		const BcmTraceEntry *e[4];
		for (k = 0; k < 4; k++) {
			e[k] = &gHandoff.trace[(i + (i + k < n ? k : 0)) % kBcmTraceSlots];
			us[k] = (uint32_t)((uint64_t)(e[k]->tb - t0) * 1000000ULL / hz);
		}
		if (i + 4 <= n)
			LogPrintf("trace: %lu%c%u.%u %lu%c%u.%u %lu%c%u.%u %lu%c%u.%u\n",
			    (unsigned long)(us[0] / 1000), e[0]->kind, (unsigned)e[0]->type, (unsigned)e[0]->seq,
			    (unsigned long)(us[1] / 1000), e[1]->kind, (unsigned)e[1]->type, (unsigned)e[1]->seq,
			    (unsigned long)(us[2] / 1000), e[2]->kind, (unsigned)e[2]->type, (unsigned)e[2]->seq,
			    (unsigned long)(us[3] / 1000), e[3]->kind, (unsigned)e[3]->type, (unsigned)e[3]->seq);
		else
			for (k = 0; i + k < n; k++) {
				const BcmTraceEntry *x = &gHandoff.trace[(i + k) % kBcmTraceSlots];
				LogPrintf("trace: %lu%c%u.%u\n",
				    (unsigned long)((uint64_t)(x->tb - t0) * 1000ULL / hz), x->kind,
				    (unsigned)x->type, (unsigned)x->seq);
			}
	}
}

/* Everything staged for the driver itself: received management frames, the WPA2
 * handshake, and expired timers. Deferred task level. */
static void RestartCore(void);

static void OnTimer(uint32_t t) {
	switch (t) {
	case kTimerRadio:
		if (!gFramePathUp) break;
		BcmRadioPeriodic();
		SetTimer(kTimerRadio, kBcmRadioPeriodMs);
		break;
	case kTimerRestart:
		RestartCore();
		break;
	case kTimerBeacon:
		if (gFramePathUp) SendBeacon();
		break;
	default:
		BcmStaOnTimer(&gSta, (BcmStaTimer)t);
		break;
	}
}

static void EventHandler(void *ctx, uint32_t kind, uint32_t aux,
                         const uint8_t *data, uint32_t length) {
	(void)ctx;
	switch (kind) {
	case kBcmEventMgmt:  BcmStaOnMgmt(&gSta, data, length, (uint8_t)aux); break;
	case kBcmEventEapol: BcmStaOnEapol(&gSta, data, length);              break;
	case kBcmEventTimer: OnTimer(aux);                                break;
	default: break;
	}
}

/* SpromDump prints through a caller-supplied printf-alike so that the decoder
 * stays free of any logging dependency. This is that hook. */
static void logSpromLine(void *ctx, const char *fmt, ...) {
	va_list ap;
	(void)ctx;
	va_start(ap, fmt);
	LogVPrintf(fmt, ap);
	va_end(ap);
}

/* Allocate the DMA rings and frame buffers.
 *
 * Called BEFORE any chip access, and that placement is deliberate rather than
 * incidental. Nothing in here touches a device register: it asks Mac OS 9 for
 * memory, wires it down, and finds out where it landed physically. The chip has
 * no bearing on any of that.
 *
 * Putting it first has a concrete payoff. This is the first code in the project
 * to exercise PoolAllocateResident, PrepareMemoryForIO, or the contiguity
 * check -- none of that path has ever run -- and BringUpBackplane refuses to
 * continue past its byte-order gate on any card that is not a Broadcom part.
 * An earlier version of this ran after that gate, which meant the ONE thing the
 * emulator's stand-in RTL8139 could have proven was the one thing it never
 * reached. Now `make emu` answers all of it:
 *
 *   - whether GetLogicalPageSize() really reports 4096 on this machine, which
 *     every contiguity argument in the driver rests on;
 *   - whether PrepareMemoryForIO fills in a physical mapping table the way
 *     Apple's PCI book describes;
 *   - whether physical addresses land under 1GB, which is the difference
 *     between these descriptors being usable at all and this whole approach
 *     needing a bounce buffer.
 *
 * The engines are not started here: StartFramePath does that, once there is
 * microcode to run them. */
static void AllocateRings(void) {
	BcmDmaMemResult r = BcmRingsCreate(&gRings, &gRingSet);

	if (r != kBcmDmaMemOk) {
		LogPrintf("rings: allocation failed: %s\n", BcmDmaMemResultName(r));
		return;
	}

	gRingSet.descFlush = FlushDescriptors;
	gRingSet.descFlushCtx = NULL;

	/* Note what is deliberately NOT done here: BcmIntrSetRings.
	 *
	 * It would look natural, and it would be silently undone. BcmIntrInstall
	 * memsets the whole context, so a ring pointer handed over before the
	 * handler is installed is erased by the install -- leaving a driver whose
	 * bottom half counts rxNoRings for rings that demonstrably exist, with
	 * nothing in the log to connect the two. So the handover happens right
	 * after the install instead; see BringUpBackplane. */
}

/* The firmware blob.
 *
 * Declared weak-ish rather than included: scripts/make-firmware.py generates
 * src/ndrv/fwblob.c from firmware the user supplies, and that file is not in the
 * repository because OpenFWWF is the only redistributable option and even that
 * is the user's to fetch. A build without it links these two symbols from the
 * fallback definitions below and the driver reports, in one line, that there is
 * no firmware -- which is a diagnosis, not a crash.
 *
 * HAVE_FWBLOB is defined by the build when a real blob is compiled in. */
#ifdef HAVE_FWBLOB
extern const uint8_t kBcmFwBlob[];
extern const uint32_t kBcmFwBlobLen;
#else
static const uint8_t kBcmFwBlob[1] = { 0 };
static const uint32_t kBcmFwBlobLen = 0;
#endif

static void logBringupLine(void *ctx, const char *fmt, ...) {
	va_list ap;
	(void)ctx;
	va_start(ap, fmt);
	LogVPrintf(fmt, ap);
	va_end(ap);
}

/* ------------------------------------------------------- the radio --- */

static uint32_t NowMs(void *ctx) {
	Nanoseconds n = AbsoluteToNanoseconds(UpTime());
	(void)ctx;
	return (uint32_t)((((uint64_t)n.hi << 32) | n.lo) / 1000000u);
}

/* The three points in the bring-up where the radio has a part. */
static int HookAttachRadio(void *ctx) {
	BcmRadioConfig c;
	uint32_t board = gPciBus.ops.cfgRead32(gPciBus.ops.ctx, kPCISubsystemVID);
	(void)ctx;

	memset(&c, 0, sizeof(c));
	c.bus = &gBus;
	c.coreAddr = gCore.coreAddr;
	c.coreRev = gCore.revision;
	c.chipId = gChip.chipId;
	c.chipRev = gChip.chipRev;
	c.chipPkg = gChip.chipPkg;
	c.boardVendor = (uint16_t)(board & 0xFFFF);
	c.boardType = (uint16_t)(board >> 16);

	/* Calibration from an image that fails its checksum is worse than none:
	 * zeros select the table the PHY code has built in. */
	if (gHaveSprom && gSprom.crc != kSpromCrcNone && gSprom.revision <= 3) {
		c.boardRev = gSprom.boardRev;
		c.boardFlags = gSprom.boardFlags;
		c.pa0b0 = gSprom.pa0b0;
		c.pa0b1 = gSprom.pa0b1;
		c.pa0b2 = gSprom.pa0b2;
		c.idleTssi = gSprom.idleTssi;
		c.maxPower = gSprom.maxPower;
		c.japan = gSprom.countryCode[0] == 'J' && gSprom.countryCode[1] == 'P';
	}
	if (c.maxPower == 0) c.maxPower = 60;    /* 15 dBm, modest for this radio */
	c.txPowerDbm = 20;                       /* maxPower is the real limit */
	c.nowMs = NowMs;
	c.log = logBringupLine;
	return BcmRadioAttach(&c);
}

static void HookInitGpio(void *ctx) { (void)ctx; BcmRadioGpioInit(); }
static int  HookInitRadio(void *ctx) { (void)ctx; return BcmRadioInit(); }

/* Load firmware into the 802.11 core and run the twenty-six-step init.
 *
 * Everything here is sequenced by BcmBringup, which stops at the first step that
 * fails and says which. This function's whole job is to supply the parameters
 * and print the report -- deliberately, because the ordering rules are subtle
 * enough that they belong in one tested place rather than spread through a
 * driver function that cannot be tested at all.
 */
DRVSTATIC int BringUpCore(void) {
	BcmFirmware fw;
	BcmFwResult fwr;
	BcmBringupParams params;
	BcmBringupReport report;

	if (kBcmFwBlobLen == 0) {
		LogPrintf("fw: NO FIRMWARE COMPILED IN -- the core cannot start.\n");
		LogPrintf("fw: build src/ndrv/fwblob.c with scripts/make-firmware.py"
		          " and rebuild with HAVE_FWBLOB\n");
		return 0;
	}

	/* Parsed and fully validated before a single chip write. BcmBringup refuses
	 * an unvalidated firmware rather than parsing it itself, so this order is
	 * enforced rather than merely intended -- see firmware.h on why a partial
	 * upload has no recovery short of a core reset. */
	fwr = BcmFwParse(&fw, kBcmFwBlob, kBcmFwBlobLen);
	if (fwr != kBcmFwOk) {
		LogPrintf("fw: the compiled-in blob is unusable: %s\n",
		          BcmFwResultName(fwr));
		return 0;
	}
	BcmFwDump(&fw, logBringupLine, NULL);

	memset(&params, 0, sizeof(params));
	params.firmware = &fw;
	params.coreFlags = kBcm80211TmslGModeEnable;
	params.attachRadio = HookAttachRadio;
	params.initGpio = HookInitGpio;
	params.initRadio = HookInitRadio;

	params.init.coreRev = gCore.revision;

	/* Every field left zero is a step Bcm80211CoreInit reports as needing the
	 * caller. The address is programmed by StartFramePath. */
	params.init.fastPowerupDelay = gChip.powerupDelay;
	params.init.slotTime = kBcm80211SlotTimeLong;
	params.init.shortRetry = kBcmDefaultShortRetry;
	params.init.longRetry = kBcmDefaultLongRetry;
	params.init.havePlainRetryLimits = 1;
	params.init.shortFallbackRetry = kBcmDefaultShortFbRetry;
	params.init.longFallbackRetry = kBcmDefaultLongFbRetry;
	params.init.haveRetryLimits = 1;

	LogPrintf("bringup: starting the core\n");
	(void)BcmBringup(&gBus, gCore.coreAddr, &params, &report);

	/* Printed whether it worked or not, and this is the point of the whole
	 * design: a failure names the step it stopped at, and a success still lists
	 * every init step that was skipped for want of documentation or parameters.
	 * "What did we not do?" has a printed answer either way. */
	BcmBringupDump(&report, logBringupLine, NULL);
	Bcm80211DumpInitReport(&report.init, logBringupLine, NULL);

	/* Kept because the transmit path needs it: the TX header is 0x64 bytes for
	 * microcode 351 and 0x68 for 410 and later, so a wrong value here puts
	 * every outbound frame's payload four bytes out of place. Taken from what
	 * the chip reported rather than from what the container claimed -- those
	 * can disagree, and report.revMismatch says when they did. */
	gUcodeRev = report.ucodeRev;
	return report.ok;
}

/* Make the receive ring's descriptors visible to the card.
 *
 * Called by BcmRingSetStart at the one instant where it matters -- after the
 * last descriptor is written and before the engine is enabled. See the note on
 * BcmRingFlush in ringset.h; the short version is that a G4's write-back cache
 * can hold those writes while the card reads stale memory, and on a freshly
 * allocated ring stale memory means a descriptor of length zero pointing at
 * physical address zero.
 *
 * Both descriptor regions are checkpointed. The transmit ring has nothing in it
 * worth flushing yet, but it costs one call and removes the need for a reader to
 * work out which of the two this covers. */
static void FlushDescriptors(void *ctx) {
	OSStatus err;
	(void)ctx;

	err = BcmDmaRegionCheckpointOutput(&gRings.rxDesc);
	if (err != noErr)
		LogPrintf("dma: rx descriptor checkpoint failed (%ld) -- the card may"
		          " read stale descriptors\n", (long)err);

	err = BcmDmaRegionCheckpointOutput(&gRings.txDesc);
	if (err != noErr)
		LogPrintf("dma: tx descriptor checkpoint failed (%ld)\n", (long)err);
}

/* Turn on the frame path: bus mastering, the DMA engines, then interrupts.
 *
 * The order here is the last piece of sequencing in the driver and every step of
 * it is load-bearing:
 *
 *   1. BUS MASTERING FIRST. Until this bit is set the card cannot initiate a bus
 *      transaction at all, so an enabled DMA engine would simply never move
 *      anything -- no error, no interrupt, an empty receive ring and a transmit
 *      ring that fills up and stops. It has been deliberately off for three
 *      milestones (see PCIEnableMemorySpace) precisely because there was nothing
 *      to master for; now there is. Doing it before the engines are enabled also
 *      avoids a window in which the engine tries and is refused.
 *
 *   2. THE ENGINES. BcmRingSetStart posts every receive buffer, flushes the
 *      cache through the hook above, and only then enables the receive engine.
 *
 *   3. THE RINGS TO THE INTERRUPT PATH, before interrupts are enabled rather
 *      than after. The bottom half tolerates NULL rings, but an interrupt
 *      arriving in the gap would be counted as rxNoRings for rings that exist.
 *
 *   4. THE MAC, which starts receiving at once and so needs the rings first.
 *
 *   5. INTERRUPTS LAST. From this line onwards the card can interrupt at any
 *      time, and everything it might report about must already be true.
 */
static int StartFramePath(void) {
	uint16_t cmd;

	if (!gRingSet.valid) {
		LogPrintf("frames: no rings -- allocation failed earlier, nothing to"
		          " start\n");
		return 0;
	}

	cmd = PCIEnableMemoryAndMaster(&gDevice);
	if (!(cmd & kPCICmdBusMaster)) {
		/* Refusing to continue. An enabled engine that cannot master the bus is
		 * the quietest possible failure: the ring stays empty and every counter
		 * reads zero, which is indistinguishable from "no traffic on this
		 * network". Better to say so here. */
		LogPrintf("frames: bus mastering did not enable (cmd=%04x) -- refusing"
		          " to start the DMA engines\n", (unsigned)cmd);
		return 0;
	}
	LogPrintf("frames: bus mastering enabled (cmd=%04x)\n", (unsigned)cmd);

	if (!BcmRingSetStart(&gRingSet, &gBus, gCore.coreAddr,
	                     FlushDescriptors, NULL)) {
		LogPrintf("frames: the DMA engines did not start\n");
		return 0;
	}
	LogPrintf("frames: DMA engines running, %u receive buffers posted\n",
	          (unsigned)gRingSet.rx.used);

	BcmIntrSetRings(&gIntr, &gRingSet, &gSta, &gHandoff);
	gIntr.failed = CoreFailed;
	gFramePathUp = 1;
	gRingSet.channel = BcmRadioChannel();
	StaSetBssid(NULL, gSta.ether.bssid);
	BcmRadioStart();
	SetTimer(kTimerRadio, kBcmRadioPeriodMs);

	if (!gIntr.installed) {
		/* Without a handler the card would assert its line and nobody would
		 * acknowledge it, which on a shared line wedges the machine rather than
		 * just this driver. The engines stay running -- they are harmless
		 * without interrupts, and polling them from a status log is still
		 * useful -- but the chip's interrupt mask stays shut. */
		LogPrintf("frames: no interrupt handler installed -- leaving chip"
		          " interrupts MASKED\n");
		return 0;
	}

	gIntr.fatalDma = 0;
	gIntr.live = 1;
	BcmIntrEnable(&gBus, gCore.coreAddr, kBcmIntrWanted, kBcmDmaIrqMaskEngine0,
	              kBcmDmaIrqMaskTxOnly);
	BcmIntrControllerEnable(&gIntr);
	LogPrintf("frames: chip interrupts ENABLED, and the source at the interrupt"
	          " controller -- the card is live\n");
	return 1;
}

/* Take the chip out of service, leaving the driver in place. */
static void StopFramePath(void) {
	SetTimer(kTimerRadio, 0);
	gFramePathUp = 0;
	gIntr.live = 0;
	BcmIntrDisable(&gBus, gCore.coreAddr);
	BcmRadioStop();
	if (!BcmDmaStopAllEngines(&gBus, gCore.coreAddr))
		LogPrintf("dma: an engine did not stop\n");
}

/* A DMA engine does not recover from an error by itself, and restarting only the
 * engine leaves the microcode's queues out of step with it. So everything goes
 * again from the core reset, and then the network we were on. Deferred task
 * level; takes a noticeable fraction of a second. */
static void RestartCore(void) {
	static uint32_t restarts;
	uint8_t bssid[6], apSsid[32], apSsidLen = 0, apCh = 0, roam[32], roamLen;
	WepKey apKey;
	int rejoin = BcmMlmeGetState(&gSta.mlme) == kBcmMlmeAssociated;
	int reAp = gSta.ap;

	memcpy(bssid, gSta.mlme.target.bssid, 6);
	memset(&apKey, 0, sizeof(apKey));
	if (reAp) {                         /* the base station comes back too */
		const BcmKeySlot *k = &gSta.wpa.group[gSta.wpa.wepTx];
		memcpy(apSsid, gSta.apSsid, sizeof(apSsid));
		apSsidLen = gSta.apSsidLen;
		apCh = gSta.apChannel;
		if (gSta.secure && (k->rawLen == 5 || k->rawLen == 13)) {
			memcpy(apKey.key, k->raw, k->rawLen);
			apKey.len = (uint8_t)k->rawLen;
		}
		BcmStaStopAp(&gSta);
	}
	StopFramePath();
	memcpy(roam, gSta.roamSsid, sizeof(roam));
	roamLen = gSta.roamSsidLen;
	BcmStaDisconnect(&gSta);
	memcpy(gSta.roamSsid, roam, sizeof(roam));      /* still the network to go back to */
	gSta.roamSsidLen = roamLen;

	if (++restarts > 10) {
		LogPrintf("core: failed %u times -- leaving the radio off\n",
		          (unsigned)restarts);
		return;
	}
	LogPrintf("core: restarting (%u)\n", (unsigned)restarts);
	if (!BringUpCore() || !StartFramePath()) {
		LogPrintf("core: the restart failed\n");
		return;
	}
	if (rejoin) (void)BcmStaJoin(&gSta, bssid);
	if (reAp) (void)BcmStaStartAp(&gSta, apSsid, apSsidLen, apCh, apKey.len ? &apKey : NULL);
	memset(&apKey, 0, sizeof(apKey));
}

/* Take the station address from a decoded SPROM image -- if it is one.
 *
 * The bring-up comment has been saying for a while that plumbing this through
 * is "a small change" held back until a real log settled whether the decode
 * produces an address or uninitialised flash. This is that change, with the
 * settling done by the code rather than by a human reading hex: four tests,
 * each ruling out a specific way the read can go wrong, and a refusal that says
 * which one fired.
 *
 */
static void AdoptMacAddress(const SpromInfo *info) {
	const uint8_t *m = info->macAddr;
	BcmAddrVerdict v;

	if (info->blank) {
		LogPrintf("mac: SPROM is blank (all 0xFFFF) -- no address to adopt\n");
		return;
	}

	/* The tests themselves live in ether.c, where they can be exercised on the
	 * build host. A card whose SPROM offset we read wrongly lands on one of
	 * them surprisingly often -- a byte taken from the middle of some other
	 * field has the group bit set half the time. */
	v = BcmEtherCheckStationAddr(m);
	if (v != kBcmAddrOk) {
		LogPrintf("mac: SPROM address %02x:%02x:%02x:%02x:%02x:%02x refused"
		          " (%s)\n", m[0], m[1], m[2], m[3], m[4], m[5],
		          BcmAddrVerdictName(v));
		return;
	}

	/* At secondary interrupt level: this runs in a start-up stage, at task
	 * level, and a deferred task can be in the station at the same moment. */
	(void)CallSecondaryInterruptHandler2(StationInitAtSecondary, NULL,
	                                     (void *)m, NULL);
	memcpy(gHandoff.macAddress, m, kBcmEtherAddrLen);
	gHandoff.haveAddress = 1;

	LogPrintf("mac: adopted %02x:%02x:%02x:%02x:%02x:%02x%s\n",
	          m[0], m[1], m[2], m[3], m[4], m[5],
	          info->crc == kSpromCrcNone ? " (SPROM CRC did NOT verify)" : "");
}

/* The station address from the SPROM, while the driver loads -- before
 * TCP/IP opens the port (about 23 s into startup on the mini, where the chip
 * stage runs at 27 s). TCP/IP keeps the address it first sees in DL_INFO_ACK
 * for DHCP and ARP, rebinding or not: with the placeholder it sent DHCP
 * DISCOVERs for 02:4f:39:4c:47:01, which only a router that broadcasts its
 * offers answers. Apple's driver read the SPROM at initialisation too.
 *
 * Loading is otherwise kept off the card, because a load that fails fails at
 * every boot. So this is the read-only part of BringUpBackplane and nothing
 * more: it needs the crystal already running (one config read says; Open
 * Firmware leaves it on, and our log has never shown it off), turns on memory
 * decoding as the chip stage would, and takes the address only if the byte
 * order checks out, the SPROM CRC verifies and the address passes the same
 * tests as AdoptMacAddress. Anything else, and the placeholder stands as
 * before; the chip stage reads the SPROM again regardless. */
static void EarlySpromAddress(void) {
#ifndef EMU_ANY_BAR
	void *bars[6];
	BcmPciOps ops;
	static uint16_t words[kSpromMaxWords];
	SpromInfo info;

	PCIFindLogicalBARs(&gDevice, bars);
	if (bars[0] == NULL) { LogPrintf("early mac: no BAR0\n"); return; }
	gMmio.device = &gDevice;
	gMmio.bar0 = (volatile uint8_t *)bars[0];
	BcmMmioMakeOps(&gMmio, &ops);
	if (!BcmCrystalIsOn(&ops)) { LogPrintf("early mac: crystal off, not touching the card\n"); return; }
	if (!(PCIEnableMemorySpace(&gDevice) & kPCICmdMemSpace)) { LogPrintf("early mac: no memory space\n"); return; }
	BcmPciBusInit(&gPciBus, &ops);
	BcmPciBusBind(&gPciBus, &gBus);
	if (BcmPciCheckByteOrder(&gPciBus, BcmCoreAddress(0)) != kBcmByteOrderOk) {
		LogPrintf("early mac: byte order check failed\n"); return;
	}
	BcmPciReadSprom(&gPciBus, kBcmSpromWindowLow, words, kSpromSizeR458 / 2);
	memset(&info, 0, sizeof(info));
	if (!SpromDecode(words, kSpromSizeR458 / 2, &info) || info.blank ||
	    info.crc == kSpromCrcNone || BcmEtherCheckStationAddr(info.macAddr) != kBcmAddrOk) {
		LogPrintf("early mac: SPROM not usable yet\n"); return;
	}
	StationInit(info.macAddr);
	memcpy(gHandoff.macAddress, info.macAddr, kBcmEtherAddrLen);
	gHandoff.haveAddress = 1;
	LogPrintf("early mac: %02x:%02x:%02x:%02x:%02x:%02x from the SPROM at load\n",
	          info.macAddr[0], info.macAddr[1], info.macAddr[2],
	          info.macAddr[3], info.macAddr[4], info.macAddr[5]);
#endif
}

/* Everything around the 802.11 core, once, before the core is touched. */
DRVSTATIC void SetUpChip(void) {
	BcmChipsetInit(&gBus, BcmCoreCount(&gBus, kBcmMaxCores), &gChip);
	BcmBridgeInit(&gBus, &gChip);
	LogPrintf("bcm: chip %04x rev %u package %u, ChipCommon rev %u,"
	          " PCI core rev %u\n", (unsigned)gChip.chipId,
	          (unsigned)gChip.chipRev, (unsigned)gChip.chipPkg,
	          (unsigned)gChip.ccRev, (unsigned)gChip.pciRev);
	LogPrintf("bcm: fast clock %s, power-up delay %u us\n",
	          gChip.clockForced ? "held on" : "not controlled",
	          (unsigned)gChip.powerupDelay);
	if (!BcmRouteInterrupt(&gBus, &gPciBus.ops, &gChip, gCore.coreIndex))
		LogPrintf("bcm: could not route the core's interrupt\n");
}

/* Walk the backplane, identify what is there, and read the SPROM.
 *
 * Then firmware, the core and the frame path. Each stage is gated on the last. */
static int BringUpBackplane(void) {
	void *bars[6];
	BcmPciOps ops;
	BcmByteOrder order;
	uint32_t i;

	PCIFindLogicalBARs(&gDevice, bars);

#ifdef EMU_ANY_BAR
	/* Emulator builds only. The stand-in RTL8139 puts its registers in I/O
	 * space, so BAR0 is never mapped and the check below stops the driver
	 * before any of this code runs -- which leaves the MMIO accessors, the
	 * window logic and the byte-order check untested on a real Mac OS 9
	 * machine, which is the one thing the emulator is for.
	 *
	 * So under `make emu` we take whichever memory BAR exists. The chip
	 * behind it is not a Broadcom part and the byte-order check will refuse
	 * it -- correctly, and that refusal executing is the point. This must
	 * never be defined for a real build: on the mini, BAR0 is the register
	 * window and falling back to another BAR would talk to the wrong thing. */
	if (bars[0] == NULL) {
		int b;
		for (b = 1; b < 6; b++) {
			if (bars[b] != NULL) {
				LogPrintf("bcm: EMULATOR BUILD -- BAR0 absent, using BAR%d\n", b);
				bars[0] = bars[b];
				break;
			}
		}
	}
#endif

	if (bars[0] == NULL) {
		LogPrintf("bcm: BAR0 is not mapped -- cannot reach the chip\n");
		return 0;
	}

	/* Memory space only. Bus mastering stays off until there are DMA rings
	 * worth mastering for; see PCIEnableMemorySpace for why that matters more
	 * on this OS than it would elsewhere. */
	if (!(PCIEnableMemorySpace(&gDevice) & kPCICmdMemSpace)) {
		LogPrintf("bcm: memory space did not enable -- stopping here\n");
		return 0;
	}

	gMmio.device = &gDevice;
	gMmio.bar0 = (volatile uint8_t *)bars[0];
	BcmMmioMakeOps(&gMmio, &ops);
	BcmPciBusInit(&gPciBus, &ops);
	BcmPciBusBind(&gPciBus, &gBus);

#ifndef EMU_ANY_BAR
	/* A chip whose crystal is off does not answer at all. Not under the
	 * emulator: these are configuration registers of another card there. */
	if (BcmCrystalOn(&ops)) LogPrintf("bcm: crystal was off, turned on\n");
#endif

	/* Settle the byte-order question before trusting a single other value.
	 * Everything below reads registers, and a byte-order fault would make all
	 * of it wrong in a way that still looks like data. */
	order = BcmPciCheckByteOrder(&gPciBus, BcmCoreAddress(0));
	LogPrintf("bcm: MMIO byte order %s\n", BcmByteOrderName(order));
	if (order != kBcmByteOrderOk) {
		LogPrintf("bcm: refusing to go further -- see bcmmmio.c\n");
		return 0;
	}

	/* Enumerate. An unknown core is information, not an error, so everything
	 * found gets logged rather than only the one we want. */
	LogPrintf("bcm: walking the backplane\n");
	for (i = 0; i < BcmCoreCount(&gBus, kBcmMaxCores); i++) {
		BcmCoreId id;

		BcmReadCoreId(&gBus, BcmCoreAddress(i), &id);
		if (id.vendor != kBcmVendorBroadcom) continue;

		LogPrintf("bcm:   core %u: %s rev %u (type %03x)%s\n",
		          (unsigned)i, BcmCoreTypeName(id.coreType),
		          (unsigned)id.revision, (unsigned)id.coreType,
		          BcmCoreIsEnabled(&gBus, BcmCoreAddress(i)) ? " [enabled]" : "");
	}

	if (Bcm80211FindCore(&gBus, BcmCoreCount(&gBus, kBcmMaxCores), &gCore)) {
		LogPrintf("bcm: 802.11 core at index %u, revision %u\n",
		          (unsigned)gCore.coreIndex, (unsigned)gCore.revision);
		SetUpChip();
		LogPrintf("bcm: DMA engine: %s\n",
		          BcmDmaSupported(gCore.revision) ? "32-bit (supported)"
		                                          : "64-bit (NOT implemented)");
	} else {
		LogPrintf("bcm: no 802.11 core found -- the register map is wrong\n");
	}

	/* The SPROM is not behind the core window, so this works regardless of
	 * what the enumeration above found. It is also the best single check
	 * available: a MAC address either looks like one or it does not. */
	{
		static uint16_t words[kSpromMaxWords];

		BcmPciReadSprom(&gPciBus, kBcmSpromWindowLow, words, kSpromSizeR458 / 2);
		if (SpromDecode(words, kSpromSizeR458 / 2, &gSprom)) {
			gHaveSprom = !gSprom.blank;
			SpromDump(words, kSpromSizeR458 / 2, logSpromLine, NULL);
			AdoptMacAddress(&gSprom);

			gRegdomMask = RegdomChannelMask(gSprom.countryCode);
			{
				int ch;
				gScanChannelCount = 0;
				for (ch = 1; ch <= 14; ch++) {
					if (RegdomChannelAllowed(gRegdomMask, ch))
						gScanChannels[gScanChannelCount++] = (uint8_t)ch;
				}
			}
			LogPrintf("regdom: country=\"%c%c\" mask=%04x channels=%u\n",
			          gSprom.countryCode[0] ? gSprom.countryCode[0] : '?',
			          gSprom.countryCode[1] ? gSprom.countryCode[1] : '?',
			          (unsigned)gRegdomMask,
			          (unsigned)gScanChannelCount);

		} else {
			LogPrintf("bcm: SPROM decode refused the image\n");
		}
	}

	if (gPciBus.windowRetries || gPciBus.windowFailures) {
		LogPrintf("bcm: window switches=%u retries=%u failures=%u\n",
		          (unsigned)gPciBus.windowSwitches,
		          (unsigned)gPciBus.windowRetries,
		          (unsigned)gPciBus.windowFailures);
	}

	/* Interrupts: install the handler, do NOT enable them at the chip.
	 *
	 * Installing is safe on its own. The handler only ever runs when something
	 * asserts the shared line, and the first thing it does is ask the card
	 * whether the interrupt was its own -- so a card that has been told nothing
	 * is interesting answers no and passes it straight on. That is worth
	 * exercising by itself: it proves the driver-ist property exists, that our
	 * handler installs, and that the ownership test declines cleanly.
	 *
	 * Enabling is the opposite. BcmIntrEnable must not be called until the
	 * rings exist and the bottom half has something to drain, because the
	 * moment it is called the card can interrupt, and a bottom half with no
	 * rings would acknowledge receive-done events for frames nobody collects.
	 * That is a lost-frame path rather than a crash, but it is also a lie in
	 * the counters, which are the only visibility this layer has. */
#ifdef EMU_ANY_BAR
	/* Not under the emulator. The card we are bound to there is an RTL8139,
	 * and offsets 0x0128/0x012C are somebody else's registers entirely. The
	 * ownership test could read anything from them -- including a value that
	 * happens to intersect our mask, at which point we would claim an interrupt
	 * belonging to the real Ethernet driver and mask a line we do not own.
	 * On real hardware this path runs; here it is skipped deliberately. */
	LogPrintf("intr: skipped -- emulator build, the registers are not ours\n");
#else
	if (gCore.found) {
		if (BcmIntrInstall(&gIntr, &gDevice, &gBus, gCore.coreAddr,
		                   kBcmIntrWanted) == noErr) {
			/* After the install, never before: the install memsets the whole
			 * context, so a ring pointer handed over earlier would be erased
			 * by it. See the note at the end of AllocateRings.
			 *
			 * Conditional on `valid`, which BcmRingSetInit leaves clear on any
			 * failure -- handing over a half-built set would be the opposite
			 * mistake, and the bottom half's NULL check is what makes declining
			 * to hand it over safe. */
			BcmIntrSetRings(&gIntr, gRingSet.valid ? &gRingSet : NULL,
			                &gSta, &gHandoff);

			/* Deliberately not BcmIntrEnable. See above. */
			LogPrintf("intr: chip interrupts remain masked until rings exist\n");
		}
	} else {
		LogPrintf("intr: no 802.11 core, nothing to install a handler for\n");
	}
#endif

	return gCore.found;
}

/* ---------------------------------------------------------- start-up --- */

static uint8_t gStageDone;      /* last stage that succeeded */
static uint8_t gStageFailed;    /* stage that last failed, 0 if none */

static const char *StageName(uint8_t st) {
	switch (st) {
	case kBcmStageHwTest: return "hwtest";
	case kBcmStageChip:   return "chip";
	case kBcmStageCore:   return "core";
	case kBcmStageFrames: return "frames";
	default:              return "?";
	}
}

static OSStatus FramesAtSecondary(void *p1, void *p2) {
	(void)p1; (void)p2;
	return StartFramePath() ? noErr : statusErr;
}

#ifdef EMU_ANY_BAR
/* Emulator builds only. A stage on the emulator is over in milliseconds, which
 * proves nothing about the one property that matters: that a caller watching
 * the log sees the lines while the stage is still running, at task level, as a
 * real stage that hangs would leave them. So it is made to take two seconds. */
static void EmuSlowStage(void) {
	int k;
	for (k = 1; k <= 8; k++) {
		AbsoluteTime until = AddDurationToAbsolute(250 * durationMillisecond,
		                                           UpTime());
		LogPrintf("start: emulator, slow step %d of 8\n", k);
		while (AbsoluteDeltaToDuration(until, UpTime()) > 0) { }
	}
}
#else
#define EmuSlowStage() ((void)0)
#endif

/* One stage, in order. Task level: see bcmctl.h. */
static OSStatus RunStage(uint8_t st) {
	OSStatus err;
	int ok = 0;

	if (st < 1 || st > kBcmStageCount) return paramErr;
	if (gStageFailed) {
		/* Half-done stages are not undone, and running one twice would, among
		 * other things, install the interrupt handler twice. */
		LogPrintf("start: stage %s already failed -- restart the Mac first\n",
		          StageName(gStageFailed));
		return paramErr;
	}
	if (st != gStageDone + 1) {
		LogPrintf("start: stage %s refused -- the next stage is %s\n",
		          StageName(st), StageName((uint8_t)(gStageDone + 1)));
		return paramErr;
	}
	LogPrintf("start: stage %u (%s) begins\n", (unsigned)st, StageName(st));

	switch (st) {
	case kBcmStageHwTest:
#ifdef HW_SMOKE_TEST
		/* First, with nothing else running: it resets the core and runs the DMA
		 * engines itself, which must not happen under a live driver. */
		LogPrintf("hwtest: %d stages passed\n", HwSmokeTest());
#else
		LogPrintf("start: no smoke test in this build\n");
#endif
		ok = 1;
		break;
	case kBcmStageChip:
		/* Before any chip access, on purpose -- see AllocateRings. It needs no
		 * device register, and putting it ahead of the byte-order gate is what
		 * lets the emulator prove the DMA memory path on a card that is not
		 * ours. */
		AllocateRings();
		EmuSlowStage();
		ok = BringUpBackplane();
		break;
	case kBcmStageCore:
		ok = gCore.found && BringUpCore();
		break;
	case kBcmStageFrames:
		ok = CallSecondaryInterruptHandler2(FramesAtSecondary, NULL, NULL,
		                                    NULL) == noErr;
		break;
	}

	if (ok) {
		gStageDone = st;
		gStageFailed = 0;
		err = noErr;
	} else {
		gStageFailed = st;
		err = statusErr;
	}
	LogPrintf("start: stage %u (%s) %s\n", (unsigned)st, StageName(st),
	          ok ? "done" : "FAILED");
	return err;
}

/* Only task-level lines: an interrupt handler's line must not run the caller's
 * Open Transport code. */
static void (*gStageLines)(void *);
static void *gStageLinesCtx;

static void StageLineHook(void *ctx) {
	(void)ctx;
	if (gStageLines != NULL && CurrentExecutionLevel() == kTaskLevel)
		gStageLines(gStageLinesCtx);
}

static int32_t RunStageDirect(uint8_t st, void (*lines)(void *), void *ctx) {
	OSStatus err;
	gStageLines = lines;
	gStageLinesCtx = ctx;
	if (lines != NULL) LogSetHook(StageLineHook, NULL);
	err = RunStage(st);
	LogSetHook(NULL, NULL);
	gStageLines = NULL;
	return (int32_t)err;
}

static BcmStartEntry gStartEntry = { kBcmStartMagic, RunStageDirect };

/* Startup watch: for the first 90 s after the driver loads, log the current
 * application (low-memory CurApName) whenever it changes, from a timer at
 * secondary interrupt level -- which keeps running when an application holds
 * the Mac in a synchronous call. Names who is behind a startup stall. */
static TimerID gWatchTimer;
static int     gWatchArmed, gWatchLeft;
static unsigned char gWatchLast[32];
/* ------------------------------------------------------------- power --- */

/* Sleep and wake, from the Power Manager's device power handler (and from
 * kBcmCtlPower, to test them without sleeping the Mac). Sleep leaves the
 * network politely, stops the frame path and turns the card's crystal off;
 * the card may lose power altogether while the Mac sleeps. Wake restores the
 * PCI configuration if it was lost, turns the crystal on, starts the core
 * from reset (the firmware again), and then looks for the network we were on,
 * on every channel -- the Mac may have been carried somewhere else. */
static struct {
	int asleep;
	int wakeFailed;           /* the core did not come back: a wake request retries */
	uint8_t roam[32], roamLen;
	int reAp;
	uint8_t apSsid[32], apSsidLen, apCh;
	WepKey apKey;
	UInt32 cfgCmd, cfgBar0, cfgIntr;
	uint32_t sleeps;
} gSleep;

static OSStatus gPowerHandlerErr = 1;   /* 1: never installed */

static OSStatus SleepAtSecondary(void *p1, void *p2) {
	(void)p1; (void)p2;
	memcpy(gSleep.roam, gSta.roamSsid, sizeof(gSleep.roam));
	gSleep.roamLen = gSta.roamSsidLen;
	gSleep.reAp = gSta.ap;
	memset(&gSleep.apKey, 0, sizeof(gSleep.apKey));
	if (gSleep.reAp) {
		const BcmKeySlot *k = &gSta.wpa.group[gSta.wpa.wepTx];
		memcpy(gSleep.apSsid, gSta.apSsid, sizeof(gSleep.apSsid));
		gSleep.apSsidLen = gSta.apSsidLen;
		gSleep.apCh = gSta.apChannel;
		if (gSta.secure && (k->rawLen == 5 || k->rawLen == 13)) {
			memcpy(gSleep.apKey.key, k->raw, k->rawLen);
			gSleep.apKey.len = (uint8_t)k->rawLen;
		}
		BcmStaStopAp(&gSta);
	}
	BcmStaDisconnect(&gSta);           /* the AP hears that we are going */
	StopFramePath();
	return noErr;
}

static OSStatus WakeAtSecondary(void *p1, void *p2) {
	(void)p1; (void)p2;
	if (!StartFramePath()) return statusErr;
	if (gSleep.reAp) {
		(void)BcmStaStartAp(&gSta, gSleep.apSsid, gSleep.apSsidLen, gSleep.apCh,
		                    gSleep.apKey.len ? &gSleep.apKey : NULL);
	} else if (gSleep.roamLen != 0) {
		memcpy(gSta.roamSsid, gSleep.roam, sizeof(gSleep.roam));
		gSta.roamSsidLen = gSleep.roamLen;
		(void)BcmStaAutoJoin(&gSta, gSleep.roam, gSleep.roamLen,
		                     gScanChannels, gScanChannelCount, 30);
	}
	memset(&gSleep.apKey, 0, sizeof(gSleep.apKey));
	return noErr;
}

static OSStatus SleepCard(void) {
	BcmPciOps ops;
	if (gSleep.asleep) return noErr;
	gSleep.asleep = 1;
	gSleep.sleeps++;
	if (gStageDone < kBcmStageFrames) {
		LogPrintf("power: sleep (the card was not started)\n");
		return noErr;
	}
	LogPrintf("power: sleep %u\n", (unsigned)gSleep.sleeps);
	(void)CallSecondaryInterruptHandler2(SleepAtSecondary, NULL, NULL, NULL);
	(void)ExpMgrConfigReadLong(&gDevice, (LogicalAddress)kPCICommand, &gSleep.cfgCmd);
	(void)ExpMgrConfigReadLong(&gDevice, (LogicalAddress)0x10, &gSleep.cfgBar0);
	(void)ExpMgrConfigReadLong(&gDevice, (LogicalAddress)0x3C, &gSleep.cfgIntr);
	BcmMmioMakeOps(&gMmio, &ops);
	if (BcmCrystalOff(&ops)) LogPrintf("power: crystal off\n");
	return noErr;
}

static OSStatus WakeCard(void) {
	BcmPciOps ops;
	UInt32 v = 0;
	if (!gSleep.asleep && !gSleep.wakeFailed) return noErr;
	if (gSleep.wakeFailed) LogPrintf("power: retrying the wake that failed\n");
	gSleep.asleep = 0;
	if (gStageDone < kBcmStageFrames) {
		LogPrintf("power: wake (the card was not started)\n");
		return noErr;
	}
	LogPrintf("power: wake\n");
	/* The slot may have been powered off: its configuration with it. */
	(void)ExpMgrConfigReadLong(&gDevice, (LogicalAddress)0x10, &v);
	if (v != gSleep.cfgBar0) {
		LogPrintf("power: PCI configuration lost (BAR0 %08lx, was %08lx) -- restoring\n",
		          (unsigned long)v, (unsigned long)gSleep.cfgBar0);
		(void)ExpMgrConfigWriteLong(&gDevice, (LogicalAddress)0x10, gSleep.cfgBar0);
		(void)ExpMgrConfigWriteLong(&gDevice, (LogicalAddress)0x3C, gSleep.cfgIntr);
		(void)ExpMgrConfigWriteWord(&gDevice, (LogicalAddress)kPCICommand,
		                            (UInt16)(gSleep.cfgCmd & 0xFFFF));
	}
	(void)PCIEnableMemorySpace(&gDevice);
	BcmMmioMakeOps(&gMmio, &ops);
	if (BcmCrystalOn(&ops)) LogPrintf("power: crystal on\n");

	/* A real sleep may cut the slot's power, and with it everything the chip
	 * stage programmed: the BAR0 window (so the cached one is wrong), the fast
	 * clock, the PCI bridge's DMA translation and the interrupt routing. The
	 * simulated sleep only stops the crystal, which keeps all of that, so it
	 * cannot show the difference. SetUpChip only writes registers and is
	 * harmless to repeat. A card still powering up gets three tries, a quarter
	 * of a second apart; bring-up on a card with no power gives up after a
	 * handful of reads (test/test_bringup.c, "a card with no power"). */
	{
		int tries;
		for (tries = 1; ; tries++) {
			BcmPciInvalidateWindow(&gPciBus);
			SetUpChip();
			if (BringUpCore()) break;
			if (tries == 3) {
				/* Turn AirPort On (WirelessOnOff) sends a wake request, which
				 * comes back here: WiFi need not wait for a restart. */
				LogPrintf("power: the core did not come back\n");
				gSleep.wakeFailed = 1;
				return noErr;              /* never hold up the wake */
			}
			LogPrintf("power: the core did not come back (try %d) -- again\n",
			          tries);
			{
				AbsoluteTime until = AddDurationToAbsolute(
				    250 * durationMillisecond, UpTime());
				while (AbsoluteDeltaToDuration(until, UpTime()) > 0) { }
			}
			(void)BcmCrystalOn(&ops);
		}
	}
	gSleep.wakeFailed = 0;
	if (CallSecondaryInterruptHandler2(WakeAtSecondary, NULL, NULL, NULL) != noErr)
		LogPrintf("power: the frame path did not come back\n");
	else if (gSleep.roamLen)
		LogPrintf("power: awake; looking for the network we were on\n");
	else
		LogPrintf("power: awake\n");
	return noErr;
}

static OSStatus PowerHandler(UInt32 message, void *param, UInt32 refCon,
                             RegEntryID *entry) {
	(void)refCon; (void)entry;
	switch (message) {
	case kSleepRequest:
	case kSleepRevoke:
		return noErr;
	case kSleepDemand:
		SleepFixApply();
		return SleepCard();
	case kSleepWakeUp:
		SleepFixReport();
		return WakeCard();
	case kGetPowerInfo:
		/* Before a sleep, the Power Manager adds up the standby power every
		 * slot card asks for (the card's PCI power-management register: 375 mA,
		 * 1875 mW, for PME wake from D3cold) against what the machine offers.
		 * The mini offers none, so the sum alone refuses sleep with "a device
		 * installed which does not support sleep". We don't wake the Mac from
		 * the card, and WakeCard rebuilds a card that lost power, so no standby
		 * power is needed. */
		if (param != NULL) {
			DevicePowerInfo *info = (DevicePowerInfo *)param;
			info->sleepPowerNeeded = 0;
			info->flags &= ~kDeviceCanAssertPMEDuringSleep;
			info->flags |= kDevicePCIPowerOffAllowed;
		}
		return noErr;
	default:
		return kPowerMgtMessageNotHandled;
	}
}

static OSStatus WatchFired(void *p1, void *p2);

static void WatchArm(void) {
	AbsoluteTime when = AddDurationToAbsolute(500 * durationMillisecond, UpTime());
	gWatchArmed = SetInterruptTimer(&when, WatchFired, NULL, &gWatchTimer) == noErr;
}

static OSStatus WatchFired(void *p1, void *p2) {
	const unsigned char *name = (const unsigned char *)0x910;   /* CurApName */
	unsigned n = name[0] < 31 ? name[0] : 31, i;
	(void)p1; (void)p2;
	gWatchArmed = 0;
	for (i = 0; i <= n && name[i] == gWatchLast[i]; i++) { }
	if (i <= n) {
		char b[32];
		for (i = 0; i <= n; i++) gWatchLast[i] = name[i];
		for (i = 0; i < n; i++) b[i] = (char)name[i + 1];
		b[n] = 0;
		LogPrintf("watch: current application \"%s\"\n", b);
	}
	if (--gWatchLeft > 0) WatchArm();
	return noErr;
}

static void WatchStop(void) {
	gWatchLeft = 0;
	if (gWatchArmed) { CancelTimer(gWatchTimer, NULL); gWatchArmed = 0; }
}

static OSStatus DriverStart(DriverInitInfo *info) {
	char nodeName[64];
	RegPropertyValueSize size;

	gRefNum = info->refNum;
	gDevice = info->deviceEntry;

	LogInit(&gDevice);
	LogPrintf("\n--- os9lives BCM43xx NDRV 0.0.1d1, refNum=%d ---\n", gRefNum);
	gWatchLeft = 180;
	WatchArm();

	/* Log the node we were matched against. If this disagrees with what
	 * driverdesc.c asked for, the loader's matching rules are not what we think
	 * they are, and that is worth knowing loudly. */
	size = sizeof(nodeName) - 1;
	if (RegistryPropertyGet(&gDevice, "name", nodeName, &size) == noErr) {
		nodeName[size < sizeof(nodeName) ? size : sizeof(nodeName) - 1] = 0;
		LogPrintf("node: matched \"%s\"\n", nodeName);
	} else {
		LogPrintf("node: could not read our own name property\n");
	}

	PCILogConfigHeader(&gDevice);

	/* Publish the frame handoff before anything can produce a frame. It is
	 * published even though nothing is in it yet, and even if every later step
	 * fails: the OT module attaches to it at ITS load time, which is not
	 * ordered against ours, so it has to exist from the earliest moment we can
	 * make it exist. An OT module that finds nothing gives up quietly and never
	 * looks again -- there is no retry, because a fragment cannot poll.
	 *
	 * The property value is the address, not the structure -- see findprop.h,
	 * where getting that backwards is the documented trap. */
	BcmHandoffInit(&gHandoff);
	gHandoff.transmit = HandoffTransmit;
	gHandoff.transmitCtx = NULL;
	gHandoff.mgmtHandler = EventHandler;
	gHandoff.mgmtHandlerCtx = NULL;
	{
		BcmHandoff *p = &gHandoff;
		if (RegistryPropertyCreate(&gDevice, kBcmHandoffProperty,
		                           &p, sizeof(BcmHandoff *)) != noErr)
			LogPrintf("handoff: could not publish -- the OT module will find"
			          " nothing and no frames will move\n");
		else
			LogPrintf("handoff: published at %p (%lu bytes, %d slots)\n",
			          (void *)p, (unsigned long)sizeof(gHandoff),
			          kBcmHandoffSlots);
	}

	{
		BcmStartEntry *p = &gStartEntry;
		if (RegistryPropertyCreate(&gDevice, kBcmStartProperty, &p,
		                           sizeof(BcmStartEntry *)) != noErr)
			LogPrintf("start: could not publish the entry point\n");
	}

	EarlySpromAddress();

	/* Nothing past this point touches the card, and the DMA memory is not
	 * allocated here either: that is the first part of the chip stage. See
	 * bcmctl.h. Loading is kept to logging and Name Registry properties,
	 * because a driver that fails while loading fails at every boot, and only
	 * someone at the Mac can take it out again. */

	/* No usable SPROM address. On the emulator that is normal. On a real card
	 * the station still works, under a locally administered address. */
	if (!gStaInited) {
		static const uint8_t kFallbackMac[6] = {0x02,0x4F,0x39,0x4C,0x47,0x01};
		StationInit(kFallbackMac);
		if (gFramePathUp) StaSetBssid(NULL, gSta.ether.bssid);
		LogPrintf("sta: using a fallback address\n");
	}
	if (gScanChannelCount == 0) {
		uint8_t ch;
		for (ch = 1; ch <= 11; ch++) gScanChannels[gScanChannelCount++] = ch;
	}

	/* AFTER BringUpBackplane, not inside it, and this placement is load-bearing
	 * rather than tidy.
	 *
	 * BringUpBackplane returns early on any card that is not a Broadcom part --
	 * "refusing to go further" at the byte-order gate -- which on the emulator is
	 * ALWAYS, since the stand-in is an RTL8139. An earlier version armed the
	 * timer at the end of that function, so on the one machine this code exists
	 * to be tested on, it never ran once. The first emulator boot reported
	 * staged=0 and deferred runs=0 and looked like a handoff failure.
	 *
	 * Nothing about manufacturing frames depends on the chip. The dependency was
	 * imaginary and it cost a boot cycle to find. On a real build this is a
	 * no-op macro and the line vanishes; see synth.h. */
	SynthStart(&gHandoff);

	{
		OSStatus e = AddDevicePowerHandler(&gDevice, PowerHandler, 0, "wlan");
		gPowerHandlerErr = e;
		LogPrintf("power: sleep and wake handler %s (%ld)\n",
		          e == noErr ? "installed" : "NOT installed", (long)e);
		SleepFixBootCheck();
	}

	gStarted = true;
#ifdef START_AT_BOOT
	{
		uint8_t st;
		for (st = 1; st <= kBcmStageCount; st++)
			if (RunStage(st) != noErr) break;
	}
#else
	LogPrintf("start: the card is untouched until asked (harnessctl start)\n");
#endif
	return noErr;
}

static OSStatus DriverStop(void) {
	LogPrintf("--- driver stopping ---\n");
	(void)RemoveDevicePowerHandler(&gDevice);

	/* Before anything else. An installed handler outliving the driver that owns
	 * it is the one shutdown mistake here that takes the machine down rather
	 * than just this driver: the platform would keep dispatching interrupts to
	 * code that has been unloaded. BcmIntrUninstall masks the chip first and
	 * puts the previous handler back, and is a no-op if we never installed. */
	/* Before the interrupt teardown, and well before the handoff is invalidated.
	 * The synthetic timer fires at secondary interrupt level and stages into the
	 * handoff, so it has to be stopped while both are still valid. */
	{
		int t;
		for (t = 0; t < kTimerCount; t++) SetTimer((uint32_t)t, 0);
	}
	WatchStop();
	gFramePathUp = 0;
	SynthStop();
	SynthLogCounters();

	(void)BcmIntrUninstall(&gIntr);

	/* STOP THE DMA ENGINES, and this is no longer the formality it was when the
	 * engines were never started.
	 *
	 * Masking an interrupt stops the driver being TOLD about DMA; it does not
	 * stop the DMA. An engine still enabled here goes on writing received frames
	 * into pages that are about to be handed back to the system heap and reused
	 * by something else -- the one teardown mistake in this driver that corrupts
	 * another part of the machine rather than just this driver, and one that
	 * would surface minutes later with nothing pointing back here.
	 *
	 * Bounded, like every wait in this driver: 10ms per engine in 10µs steps.
	 * A refusal to stop is logged and then ignored, because there is no better
	 * option -- the driver is being torn down either way, and reporting it is
	 * strictly more useful than hanging. */
	if (gCore.found) BcmRadioStop();
	if (gCore.found && gRingSet.valid) {
		if (!BcmDmaStopAllEngines(&gBus, gCore.coreAddr))
			LogPrintf("dma: an engine did not reach Disabled -- freeing its ring"
			          " memory anyway, which is a known risk\n");
		else
			LogPrintf("dma: all engines stopped\n");
	}

	/* Only now is the memory safe to release. */
	BcmIntrSetRings(&gIntr, NULL, NULL, NULL);

	/* The handoff outlives the rings but not the driver. Clearing the transmit
	 * hook matters for the same reason the OT module clears its notify hook:
	 * this fragment is going away, and a stale function pointer into it is a
	 * call into unmapped memory. The OT module may still hold the address of
	 * the structure itself, which is why the magic is cleared too -- that is
	 * the check every one of its entry points makes before touching anything. */
	gHandoff.linkUp = 0;
	gHandoff.transmit = NULL;
	gHandoff.magic = 0;

	/* And take the property down, so a later fragment does not find an address
	 * in our unloaded BSS. The magic clear above is the belt; this is the
	 * braces, and it is the one of the two that stops the pointer being handed
	 * out again at all. */
	(void)RegistryPropertyDelete(&gDevice, kBcmHandoffProperty);
	gStartEntry.magic = 0;
	(void)RegistryPropertyDelete(&gDevice, kBcmStartProperty);

	LogPrintf("ratectl: rate=%s tx=%lu ok=%lu changes=%lu\n",
	          RateCtlRateName(RateCtlGetRate(&gSta.rateCtl)),
	          (unsigned long)gSta.rateCtl.totalTx,
	          (unsigned long)gSta.rateCtl.totalSuccess,
	          (unsigned long)gSta.rateCtl.rateChanges);
	{
		int ri;
		for (ri = 0; ri < kRateCtlTableSize; ri++) {
			uint32_t tx, ack;
			uint8_t rate = RateCtlPerRateStats(&gSta.rateCtl, ri, &tx, &ack);
			if (tx > 0)
				LogPrintf("ratectl:   %s Mbps: tx=%lu ack=%lu (%lu%%)\n",
				          RateCtlRateName(rate),
				          (unsigned long)tx, (unsigned long)ack,
				          (unsigned long)(ack * 100 / tx));
		}
	}
	LogPrintf("beaconmon: beacons=%lu losses=%lu\n",
	          (unsigned long)gSta.beaconMon.beaconsRx,
	          (unsigned long)gSta.beaconMon.lossEvents);
	if (gSta.beaconMon.rssiValid)
		LogPrintf("beaconmon: signal avg=%d last=%d min=%d max=%d dBm\n",
		          (int)(int8_t)BeaconMonRssiAvg(&gSta.beaconMon),
		          (int)(int8_t)gSta.beaconMon.rssiLast,
		          (int)(int8_t)gSta.beaconMon.rssiMin,
		          (int)(int8_t)gSta.beaconMon.rssiMax);
	if (BcmRadioFaults() != 0)
		LogPrintf("radio: %u internal checks failed\n",
		          (unsigned)BcmRadioFaults());

	LogPrintf("wpa: key=%s txPn=%08lx:%08lx rxPn=%08lx:%08lx\n",
	          BcmWpaHasKey(&gSta.wpa) ? "installed" : "none",
	          (unsigned long)(gSta.wpa.txPn >> 32),
	          (unsigned long)(gSta.wpa.txPn & 0xFFFFFFFFUL),
	          (unsigned long)(gSta.wpa.rxPnLast >> 32),
	          (unsigned long)(gSta.wpa.rxPnLast & 0xFFFFFFFFUL));
	LogPrintf("wpa: gtk=%s index=%u rxPn=%08lx:%08lx\n",
	          BcmWpaHasGtk(&gSta.wpa) ? "installed" : "none",
	          (unsigned)gSta.wpa.gtkIndex,
	          (unsigned long)(gSta.wpa.gtkRxPnLast >> 32),
	          (unsigned long)(gSta.wpa.gtkRxPnLast & 0xFFFFFFFFUL));
	LogPrintf("wpa: pmk=%s eapol=%s\n",
	          gSta.havePmk ? "configured" : "none",
	          EapolStateName(EapolGetState(&gSta.eapol)));

	BcmRingsDestroy(&gRings);

	gStarted = false;
	return noErr;
}

static void *csParamPtr(const CntrlParam *cp) {
	void *p;
	memcpy(&p, cp->csParam, sizeof(p));
	return p;
}

/* Control calls arrive at task level, and a deferred task can interrupt one
 * halfway through and find the station or the transmit ring half updated. Running
 * the work at secondary interrupt level keeps the two apart: no deferred task is
 * ever in progress when task-level code is running, and none can start until the
 * secondary handler returns.
 *
 * No page fault can be serviced there, so the caller's parameters are copied
 * into the driver's own memory first. */
static union {
	BcmCtlScanReq scan;
	BcmCtlJoinReq join;
	BcmCtlPmkReq  pmk;
	BcmCtlIbssReq ibss;
	BcmCtlWepReq  wep;
	BcmCtlApReq   ap;
	BcmCtlAutoJoinReq autoJoin;
} gCtl;

/* Until Open Transport has the port open nobody runs the deferred task, and a
 * scan has to work before then. The caller polls; that is enough to turn the
 * crank. */
static void PumpIfAlone(void) {
	if (gHandoff.notify == NULL) BcmHandoffDrainMgmt(&gHandoff);
}

static OSStatus ControlAtSecondary(void *p1, void *p2) {
	(void)p2;
	PumpIfAlone();

	switch ((uint32_t)p1) {
	case kBcmCtlScan: {
		const uint8_t *channels = gScanChannels;
		uint8_t n = gScanChannelCount;
		if (gCtl.scan.channelCount > 0) {
			channels = gCtl.scan.channels;
			n = gCtl.scan.channelCount;
			if (n > sizeof(gCtl.scan.channels)) n = sizeof(gCtl.scan.channels);
		}
		BcmStaYield(&gSta);           /* ours first, auto-join's after */
		/* Joined: scan without leaving the network (status bgScanning). */
		if (gSta.ready && !gSta.ap && !gSta.ibss)
			return BcmStaBgScan(&gSta, channels, n) || gSta.bgPhase ? noErr : statusErr;
		return BcmStaScan(&gSta, channels, n, gCtl.scan.ssid,
		                  gCtl.scan.ssidLen) ? noErr : statusErr;
	}
	case kBcmCtlScanAbort:
		BcmStaScanAbort(&gSta);
		return noErr;

	case kBcmCtlJoin: {
		BcmStaJoinResult r;
		BcmStaPreempt(&gSta);         /* the user's choice, not auto-join's */
		r = BcmStaJoin(&gSta, gCtl.join.bssid);
		if (r == kBcmStaJoinStarted) return noErr;
		LogPrintf("ctl: join refused (%d)\n", (int)r);
		return statusErr;
	}
	case kBcmCtlDisconnect:
		BcmStaDisconnect(&gSta);
		return noErr;

	case kBcmCtlAutoJoin:
		if (gCtl.autoJoin.ssidLen == 0 || gCtl.autoJoin.ssidLen > sizeof(gCtl.autoJoin.ssid))
			return paramErr;
		return BcmStaAutoJoin(&gSta, gCtl.autoJoin.ssid, gCtl.autoJoin.ssidLen,
		                      gScanChannels, gScanChannelCount,
		                      gCtl.autoJoin.tries ? gCtl.autoJoin.tries : 1) ? noErr : statusErr;

	case kBcmCtlCreateIbss: {
		WepKey keys[4];
		int wep = gCtl.ibss.keyLen == 5 || gCtl.ibss.keyLen == 13, ok;
		if (gCtl.ibss.ssidLen == 0 || gCtl.ibss.ssidLen > sizeof(gCtl.ibss.ssid)) return paramErr;
		if (wep) {
			memset(keys, 0, sizeof(keys));
			memcpy(keys[0].key, gCtl.ibss.key, gCtl.ibss.keyLen);
			keys[0].len = gCtl.ibss.keyLen;
			BcmStaSetWep(&gSta, keys, 0, 0);
			memset(keys, 0, sizeof(keys));
		}
		ok = BcmStaStartIbss(&gSta, gCtl.ibss.ssid, gCtl.ibss.ssidLen,
		                     gCtl.ibss.channel, wep);
		memset(&gCtl, 0, sizeof(gCtl));
		return ok ? noErr : statusErr;
	}

	case kBcmCtlSetPmk:
		BcmStaSetPmk(&gSta, gCtl.pmk.pmk);
		memset(&gCtl, 0, sizeof(gCtl));
		return noErr;

	case kBcmCtlStartAp: {
		WepKey k;
		int ok;
		memset(&k, 0, sizeof(k));
		if (gCtl.ap.keyLen == 5 || gCtl.ap.keyLen == 13) {
			memcpy(k.key, gCtl.ap.key, gCtl.ap.keyLen);
			k.len = gCtl.ap.keyLen;
		}
		if (!gFramePathUp) { memset(&gCtl, 0, sizeof(gCtl)); return notOpenErr; }
		ok = BcmStaStartAp(&gSta, gCtl.ap.ssid, gCtl.ap.ssidLen, gCtl.ap.channel,
		                   k.len ? &k : NULL);
		memset(&k, 0, sizeof(k));
		memset(&gCtl, 0, sizeof(gCtl));
		return ok ? noErr : paramErr;
	}

	case kBcmCtlStopAp:
		BcmStaStopAp(&gSta);
		return noErr;

	case kBcmCtlSetWep: {
		WepKey k[4];
		memset(k, 0, sizeof(k));
		if (gCtl.wep.len == 5 || gCtl.wep.len == 13) {
			memcpy(k[0].key, gCtl.wep.key, gCtl.wep.len);
			k[0].len = gCtl.wep.len;
			BcmStaSetWep(&gSta, k, 0, gCtl.wep.shared);
		} else {
			BcmStaSetWep(&gSta, NULL, 0, 0);
		}
		memset(k, 0, sizeof(k));
		memset(&gCtl, 0, sizeof(gCtl));
		return noErr;
	}

	case kBcmCtlPoll:
		return noErr;

	case kBcmCtlDhcpProbe: {
		/* One broadcast DHCP DISCOVER through the encrypted link. A router
		 * that answers has decrypted what we sent, and we decrypt its answer:
		 * both directions of the data path, with TCP/IP left alone. */
		static uint8_t f[kBcmDhcpDiscoverLen];
		uint32_t xid = (uint32_t)UpTime().lo | 1, n;
		if (!gFramePathUp || !gSta.ready) {
			LogPrintf("dhcp: the link is not up\n");
			return notOpenErr;
		}
		n = BcmDhcpBuildDiscover(f, sizeof(f), gSta.ether.self, xid);
		gIntr.dhcpReplies = 0;
		gIntr.dhcpXid = xid;
		if (n == 0 || !BcmStaSendEthernet(&gSta, f, n)) {
			LogPrintf("dhcp: the station refused the DISCOVER\n");
			return ioErr;
		}
		LogPrintf("dhcp: DISCOVER sent, xid %08lx, %lu bytes\n",
		          (unsigned long)xid, (unsigned long)n);
		return noErr;
	}
	case kBcmCtlTrace:
		LogTrace();
		return noErr;
	case kBcmCtlStats: {
		uint32_t c = gCore.coreAddr;
		LogPrintf("stats: power handler %s (%ld), %u sleeps%s\n",
		          gPowerHandlerErr == noErr ? "installed" : "not installed",
		          (long)gPowerHandlerErr, (unsigned)gSleep.sleeps,
		          gSleep.wakeFailed ? ", LAST WAKE FAILED (Turn AirPort On retries)" : "");
		BcmRadioLogState();
		/* Only controller 0's receive registers exist (see dma.c). */
		LogPrintf("stats: intr taken %lu spurious %lu deadbus %lu queued %lu qfail %lu bottom %lu fatal %lu\n",
		          (unsigned long)gIntr.taken, (unsigned long)gIntr.spurious, (unsigned long)gIntr.deadBus,
		          (unsigned long)gIntr.queued, (unsigned long)gIntr.queueFailed,
		          (unsigned long)gIntr.bottomHalves, (unsigned long)gIntr.fatalDma);
		LogPrintf("stats: last reason %08lx dma0 %08lx dma1 %08lx\n", (unsigned long)gIntr.lastGeneral,
		          (unsigned long)gIntr.lastDma0, (unsigned long)gIntr.lastDma1);
		LogPrintf("stats: rx drained %lu badfcs %lu mgmt %lu converted %lu staged %lu underflow %lu norings %lu\n",
		          (unsigned long)gIntr.rxDrained, (unsigned long)gIntr.rxBadFcs, (unsigned long)gIntr.rxMgmtStaged,
		          (unsigned long)gIntr.rxConverted, (unsigned long)gIntr.rxStaged,
		          (unsigned long)gIntr.rxUnderflow, (unsigned long)gIntr.rxNoRings);
		LogPrintf("stats: tx reaped %lu status %lu acked %lu noack %lu errors %lu\n",
		          (unsigned long)gIntr.txReaped, (unsigned long)gIntr.txStatusRead,
		          (unsigned long)gIntr.txAcked, (unsigned long)gIntr.txNoAck, (unsigned long)gIntr.txErrors);
		LogPrintf("stats: tx from OT %lu, refused %lu, held back %lu, space wakes %lu\n",
		          (unsigned long)gHandoff.txRequested, (unsigned long)gHandoff.txRefused,
		          (unsigned long)gHandoff.txBusy, (unsigned long)gHandoff.txWakes);
		LogPrintf("stats: background scans %lu, reconnects %lu, roams %lu\n",
		          (unsigned long)gSta.bgScans, (unsigned long)gSta.reconnects,
		          (unsigned long)gSta.roams);
		LogPrintf("stats: tx retried after the secondary handler declined: %lu\n",
		          (unsigned long)gTxSihDeclinedCount);
		LogPrintf("stats: tx calls by level: task %lu swi %lu sih %lu hw %lu other %lu\n",
		          (unsigned long)gTxAtLevel[kTaskLevel], (unsigned long)gTxAtLevel[kSoftwareInterruptLevel],
		          (unsigned long)gTxAtLevel[kSecondaryInterruptLevel],
		          (unsigned long)gTxAtLevel[kHardwareInterruptLevel],
		          (unsigned long)(gTxAtLevel[2] + gTxAtLevel[3] + gTxAtLevel[4] + gTxAtLevel[7]));
		LogPrintf("stats: rx ether ipv4 %lu arp %lu eapol %lu other %lu\n",
		          (unsigned long)gIntr.rxIpv4, (unsigned long)gIntr.rxArp,
		          (unsigned long)gIntr.rxEapol, (unsigned long)gIntr.rxOtherType);
		if (gIntr.dhcpXid != 0) {
			const BcmDhcpReply *r = &gIntr.dhcpReply;
			if (gIntr.dhcpReplies == 0)
				LogPrintf("dhcp: no reply yet to xid %08lx\n", (unsigned long)gIntr.dhcpXid);
			else
				LogPrintf("dhcp: %lu replies; last type %u (%s) offers %u.%u.%u.%u"
				          " from server %u.%u.%u.%u router %u.%u.%u.%u"
				          " mac %02x:%02x:%02x:%02x:%02x:%02x\n",
				          (unsigned long)gIntr.dhcpReplies, (unsigned)r->type,
				          r->type == 2 ? "OFFER" : r->type == 5 ? "ACK" :
				          r->type == 6 ? "NAK" : "?",
				          r->yiaddr[0], r->yiaddr[1], r->yiaddr[2], r->yiaddr[3],
				          r->server[0], r->server[1], r->server[2], r->server[3],
				          r->router[0], r->router[1], r->router[2], r->router[3],
				          r->srcMac[0], r->srcMac[1], r->srcMac[2],
				          r->srcMac[3], r->srcMac[4], r->srcMac[5]);
		}
		LogPrintf("stats: rx types mgmt %lu ctl %lu data %lu; mgmt queue full %lu;"
		          " sta notjoined %lu foreign %lu decryptfail %lu\n",
		          (unsigned long)gIntr.rxType[0], (unsigned long)gIntr.rxType[1],
		          (unsigned long)gIntr.rxType[2], (unsigned long)gIntr.rxMgmtFull,
		          (unsigned long)gSta.rxNotJoined, (unsigned long)gSta.rxForeign,
		          (unsigned long)gSta.rxDecryptFailed);
		{
			int k;
			for (k = 0; k < kBcmEtherResultCount; k++)
				if (gRingSet.rxRefused[k])
					LogPrintf("stats: rx refused[%d] %lu\n", k, (unsigned long)gRingSet.rxRefused[k]);
		}
		{
			uint32_t n = gIntr.txLogNext, i0 = n > 16 ? n - 16 : 0, i;
			for (i = i0; i < n; i++) {
				uint32_t k = i & 15;
				BcmTxStatus t;
				BcmDecodeTxStatus(gIntr.txLog0[k], gIntr.txLog1[k], &t);
				LogPrintf("stats: txst %08lx %08lx fc %04x rate %u: id %u ack %u frames %u rts %u supp %u im %u phy %02x\n",
				          (unsigned long)gIntr.txLog0[k], (unsigned long)gIntr.txLog1[k],
				          (unsigned)gIntr.txLogFc[k], (unsigned)gIntr.txLogRate[k],
				          (unsigned)t.frameId, (unsigned)t.ackReceived, (unsigned)t.frameCount,
				          (unsigned)t.rtsCount, (unsigned)t.suppressReason, (unsigned)t.intermediate,
				          (unsigned)t.phyStatus);
			}
		}
		if (c != 0) {
			LogPrintf("stats: macctl %08lx intr %08lx mask %08lx dma0 intr %08lx mask %08lx\n",
			          (unsigned long)gBus.read32(gBus.ctx, c, kBcm80211RegMacControl),
			          (unsigned long)gBus.read32(gBus.ctx, c, kBcm80211RegMacIntrStatus),
			          (unsigned long)gBus.read32(gBus.ctx, c, kBcm80211RegMacIntrMask),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0020),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0024));
			LogPrintf("stats: rx ctl %08lx ring %08lx index %08lx status %08lx; tx(1) ctl %08lx status %08lx\n",
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0210),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0214),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0218),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x021C),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x0220),
			          (unsigned long)gBus.read32(gBus.ctx, c, 0x022C));
		}
		LogPrintf("stats: rx ring head %u tail %u used %u\n", (unsigned)gRingSet.rx.head,
		          (unsigned)gRingSet.rx.tail, (unsigned)gRingSet.rx.used);
		return noErr;
	}

	default:
		return paramErr;
	}
}

static OSStatus HandleControl(CntrlParam *cp) {
	void *req = csParamPtr(cp);
	uint32_t need = 0;

	if (!gStaInited) return statusErr;

	if (cp->csCode == kBcmCtlPower) {        /* task level, as the Power Manager calls */
		UInt32 sleep;
		if (req == NULL) return paramErr;
		memcpy(&sleep, req, sizeof(sleep));
		return sleep ? SleepCard() : WakeCard();
	}
	/* Asleep, the card does not answer (its crystal is off): nothing else
	 * runs until the wake. */
	if (gSleep.asleep) return statusErr;

	/* Not at secondary level, unlike everything below: see bcmctl.h. */
	if (cp->csCode == kBcmCtlStart) {
		BcmCtlStartReq r;
		if (req == NULL) return paramErr;
		memcpy(&r, req, sizeof(r));
		return RunStage(r.stage);
	}

	switch (cp->csCode) {
	case kBcmCtlScan:   need = req ? sizeof(gCtl.scan) : 0; break;
	case kBcmCtlJoin:   need = sizeof(gCtl.join); break;
	case kBcmCtlSetPmk: need = sizeof(gCtl.pmk);  break;
	case kBcmCtlSetWep: need = sizeof(gCtl.wep);  break;
	case kBcmCtlStartAp: need = sizeof(gCtl.ap);  break;
	case kBcmCtlCreateIbss: need = sizeof(gCtl.ibss); break;
	case kBcmCtlAutoJoin: need = sizeof(gCtl.autoJoin); break;
	default: break;
	}
	if (need != 0 && req == NULL) return paramErr;
	memset(&gCtl, 0, sizeof(gCtl));
	if (need != 0) memcpy(&gCtl, req, need);

	return CallSecondaryInterruptHandler2(ControlAtSecondary, NULL,
	                                      (void *)(uint32_t)cp->csCode, NULL);
}

static void FillSecurity(BcmStsBssEntry *e, const BcmBssInfo *bss) {
	BcmSecChoice ch;
	BcmSecKind k = BcmMgmtChooseSecurity(bss, &ch);
	const char *n;
	uint32_t i;
	e->joinable = (k == kBcmSecKindOpen || k == kBcmSecKindWep || k == kBcmSecKindPsk);
	e->needsKey = (k == kBcmSecKindWep || k == kBcmSecKindPsk);
	if (k == kBcmSecKindPsk)
		n = ch.wpa1 ? (ch.pairwise == kBcmCipherCcmp ? "WPA-PSK-CCMP" : "WPA-PSK")
		            : (ch.pairwise == kBcmCipherCcmp && ch.group == kBcmCipherCcmp
		               ? "WPA2-PSK" : "WPA2-PSK-TKIP");
	else
		n = BcmSecClassName(BcmMgmtSecurityClass(bss));
	for (i = 0; n[i] != 0 && i < sizeof(e->security) - 1; i++)
		e->security[i] = n[i];
	e->security[i] = 0;
}

/* Carried through the station as a byte, 0 if unknown; see interrupt.c. */
static int16_t SignalDbm(uint8_t v) { return v ? (int16_t)((int)v - 256) : 0; }

static OSStatus HandleStatus(CntrlParam *cp) {
	switch (cp->csCode) {
	case kBcmStsGetState: {
		BcmStsState *out = (BcmStsState *)csParamPtr(cp);
		if (out == NULL) return paramErr;

		memset(out, 0, sizeof(*out));
		out->mlmeState = (uint8_t)BcmMlmeGetState(&gSta.mlme);
		memcpy(out->bssid, gSta.ether.bssid, kBcmEtherAddrLen);
		if (BcmMlmeGetState(&gSta.mlme) == kBcmMlmeAssociated)
			out->channel = gSta.mlme.target.channel;
		out->aid = gSta.mlme.aid;
		out->linkUp = (uint8_t)gSta.ready;
		out->havePmk = (uint8_t)gSta.havePmk;
		out->haveKey = (uint8_t)BcmWpaHasKey(&gSta.wpa);
		out->bssCount = BcmBssListCount(&gSta.mlme.bssList);
		if (BcmMlmeGetState(&gSta.mlme) == kBcmMlmeAssociated) {
			memcpy(out->ssid, gSta.mlme.target.ssid, gSta.mlme.target.ssidLen);
			out->ssidLen = gSta.mlme.target.ssidLen;
			out->txRate = RateCtlGetRate(&gSta.rateCtl);
			out->rssi = (int8_t)BeaconMonRssiAvg(&gSta.beaconMon);
		}
		out->rxDecryptOk = gSta.rxDecryptOk;
		out->rxDecryptFailed = gSta.rxDecryptFailed;
		out->failStatus = gSta.lastFailStatus;
		out->dropReason = gSta.lastDropReason;
		out->wep = (uint8_t)(gSta.sec.kind == kBcmSecKindWep);
		out->apMode = (uint8_t)gSta.ap;
		out->apClients = (uint8_t)BcmStaApClientCount(&gSta);
		out->bgScanning = (uint8_t)(gSta.bgPhase != 0);
		if (gSta.ap) {
			out->channel = gSta.apChannel;
			memcpy(out->ssid, gSta.apSsid, gSta.apSsidLen);
			out->ssidLen = gSta.apSsidLen;
		}
		return noErr;
	}

	case kBcmStsGetBssList: {
		BcmStsBssList *out = (BcmStsBssList *)csParamPtr(cp);
		uint8_t i, n, expired;

		if (out == NULL) return paramErr;

		expired = BssAgeExpire(&gSta.bssAge, &gSta.mlme.bssList, gSta.scanTick, 300);
		if (expired > 0)
			LogPrintf("bssage: expired %u stale entries\n", (unsigned)expired);

		memset(out, 0, sizeof(*out));
		n = BcmBssListCount(&gSta.mlme.bssList);
		out->count = n;

		for (i = 0; i < n; i++) {
			const BcmBssInfo *bss = &gSta.mlme.bssList.entries[i];
			BcmStsBssEntry *e = &out->entries[i];

			memcpy(e->bssid, bss->bssid, 6);
			memcpy(e->ssid, bss->ssid, bss->ssidLen);
			e->ssidLen = bss->ssidLen;
			e->channel = bss->channel;
			e->rssi = SignalDbm(bss->jssi);
			e->beaconInterval = bss->beaconInterval;
			e->capability = bss->capabilityInfo;
			e->hasRsn = bss->rsn.present ? 1 : 0;
			e->hasWpa = bss->wpa.present ? 1 : 0;
			FillSecurity(e, bss);
		}
		return noErr;
	}

	case kBcmStsGetStage: {
		BcmStsStage *out = (BcmStsStage *)csParamPtr(cp);
		if (out == NULL) return paramErr;
		out->done = gStageDone;
		out->failed = gStageFailed;
		return noErr;
	}

	case kBcmStsIpBound: {
		uint8_t *out = (uint8_t *)csParamPtr(cp);
		if (out == NULL) return paramErr;
		*out = (uint8_t)(gHandoff.ipBound != 0);
		return noErr;
	}

	case kBcmStsGetIbss: {
		uint8_t *out = (uint8_t *)csParamPtr(cp);
		if (out == NULL) return paramErr;
		*out = (uint8_t)gSta.ibss;
		return noErr;
	}

	case kBcmStsGetMac: {
		BcmStsMac *out = (BcmStsMac *)csParamPtr(cp);
		if (out == NULL) return paramErr;
		memcpy(out->mac, gHandoff.macAddress, sizeof(out->mac));
		return noErr;
	}

	case kBcmStsGetBssInfo: {
		BcmStsBssEntry *out = (BcmStsBssEntry *)csParamPtr(cp);
		if (out == NULL) return paramErr;

		memset(out, 0, sizeof(*out));
		if (BcmMlmeGetState(&gSta.mlme) != kBcmMlmeAssociated)
			return statusErr;

		memcpy(out->bssid, gSta.mlme.target.bssid, 6);
		memcpy(out->ssid, gSta.mlme.target.ssid, gSta.mlme.target.ssidLen);
		out->ssidLen = gSta.mlme.target.ssidLen;
		out->channel = gSta.mlme.target.channel;
		out->rssi = SignalDbm(BeaconMonRssiAvg(&gSta.beaconMon));
		out->beaconInterval = gSta.mlme.target.beaconInterval;
		out->capability = gSta.mlme.target.capabilityInfo;
		out->hasRsn = gSta.mlme.target.rsn.present ? 1 : 0;
		out->hasWpa = gSta.mlme.target.wpa.present ? 1 : 0;
		FillSecurity(out, &gSta.mlme.target);
		return noErr;
	}

	default:
		return paramErr;
	}
}

OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents pb, IOCommandCode code,
                    IOCommandKind kind) {
	OSStatus err = paramErr;

	(void)spaceID;

	switch (code) {
	case kInitializeCommand:
	case kReplaceCommand:
		err = DriverStart(pb.initialInfo);
		break;

	case kFinalizeCommand:
	case kSupersededCommand:
		err = DriverStop();
		break;

	case kOpenCommand:
	case kCloseCommand:
		err = noErr;
		break;

	case kReadCommand:
	case kWriteCommand:
		err = paramErr;
		break;

	case kControlCommand:
		err = HandleControl((CntrlParam *)pb.pb);
		break;

	case kStatusCommand:
		err = HandleStatus((CntrlParam *)pb.pb);
		break;

	default:
		err = paramErr;
		break;
	}

	/* Asynchronous commands must be completed explicitly; immediate ones
	 * return their result directly. Getting this backwards is a classic way to
	 * hang the Device Manager rather than see an error. */
	if (err <= noErr && (kind & kImmediateIOCommandKind) == 0) {
		return IOCommandIsComplete(cmdID, err);
	}
	return err;
}
