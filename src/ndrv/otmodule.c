/* os9lives -- Open Transport STREAMS driver layer (milestone 4 skeleton)
 *
 * See docs/05-ot-dlpi-driver.md for the contract and where it came from.
 *
 * Scope of this file right now: satisfy the Open Transport module contract well
 * enough that OT loads and registers us, and log every entry point it calls. No
 * DLPI message handling, no transmit, no receive. The question being answered is
 * "does Open Transport adopt this driver at all", which is unproven and has to
 * come before anything that depends on it.
 *
 * This used to be compiled into the driver itself, on the reading of
 * OpenTransportKernel.h that a PCI card driver is one file that is both an NDRV
 * and an OT STREAMS driver. It is now built into a separate file of type
 * 'shlb': OT could not load the fragment out of an 'ndrv' file at all, and
 * src/otmod/otmod.r records the experiment that established that. The code is
 * unchanged by the move -- only its packaging.
 */

/* The STREAMS structures are only declared when OTKERNEL is set. module_info in
 * particular has PowerPC-specific alignment applied by the header itself, so it
 * must come from Apple's declaration rather than a local copy. */
#ifndef OTKERNEL
	#define OTKERNEL 1
#endif

#include <OpenTransport.h>
#include <OpenTransportKernel.h>
#include <OpenTransportProtocol.h>

#include <NameRegistry.h>

#include "../common/findhandoff.h"
#include "../common/findlog.h"
#include "dlpi.h"
#include "log.h"

/* ------------------------------------------------- the receive handoff ---- */

/* Three facts decide the shape of everything below, and they are established
 * with citations in docs/07-frame-handoff.md:
 *
 *   1. The driver's bottom half runs at what Open Transport considers HARDWARE
 *      interrupt level, so it may not call allocb or putnext.
 *   2. OTScheduleDriverDeferredTask exists precisely so a driver can escape
 *      that level: "used by a driver at interrupt time to schedule a deferred
 *      task to run their interrupt processing code."
 *   3. allocb and putnext are legal at deferred task level.
 *
 * So: the driver stages frames into shared memory and calls our notify hook at
 * interrupt level; the hook schedules the deferred task and does nothing else;
 * the deferred task does the STREAMS work.
 *
 * The hook lives HERE, in the OT fragment, rather than in the driver, because
 * OTScheduleDriverDeferredTask comes from OpenTptModuleLib -- which the NDRV
 * does not link and cannot link without dragging Open Transport into a
 * fragment that loads before it. Each fragment calls only what it can reach.
 */

static OTDeferredTaskRef gDeferredTask;

/* Link state tracking for OTChangePortState notifications.
 * The port ref is read from the handoff (the scanner wrote it there, or we
 * look it up by name). When the driver's linkUp transitions, we tell OT so
 * TCP/IP starts or stops accordingly. */
static int      gLastLinkUp;
static OTPortRef gPortRef;

/* Diagnostics for the one thing about this arrangement that is documented to
 * vary between machines; see the DV45 note on the scheduling call below. */
static UInt32 gNotifyAtTask;      /* the hook ran NOT at interrupt level */
static UInt32 gScheduleFailed;    /* OTScheduleDriverDeferredTask said no */
static UInt32 gDeferredRuns;

static pascal void DrainDeferredTask(void *arg);

/* Called BY THE DRIVER, AT INTERRUPT LEVEL. Everything that is true of the
 * driver's bottom half is true here.
 *
 * It schedules and returns. It does not drain the ring -- draining needs
 * allocb, which is exactly what this level forbids and exactly what the
 * deferred task exists to reach. */
static void HandoffNotify(void *ctx) {
	(void)ctx;

	if (gDeferredTask == 0) return;

	/* OTIsAtInterruptLevel is cheap and this is the only place the answer is
	 * interesting: if the driver ever calls the hook from task time the whole
	 * scheduling dance is unnecessary, and a counter that stays at zero across
	 * a busy run confirms the interrupt-level reading rather than assuming it. */
	if (!OTIsAtInterruptLevel()) gNotifyAtTask++;

	/* OTEnterInterrupt tells Open Transport we are at interrupt time, which is
	 * what makes the scheduling call legal. Paired with OTLeaveInterrupt on
	 * every path out -- there is only one path out, deliberately. */
	OTEnterInterrupt();
	if (!OTScheduleDriverDeferredTask(gDeferredTask)) {
		/* Already scheduled and not yet run, most likely -- which is harmless,
		 * because one run drains everything staged by the time it happens.
		 * Counted rather than logged: this runs at interrupt level and on a
		 * busy network it would be the most frequent line in the log. */
		gScheduleFailed++;
	}
	OTLeaveInterrupt();
}

/* DEFERRED TASK LEVEL. allocb and putnext are legal here and nowhere earlier.
 *
 * ONE CAVEAT, from Technical Q&A DV45: on some systems a deferred task
 * scheduled from a secondary interrupt handler executes IMMEDIATELY, before the
 * scheduling call returns -- which would mean this body runs at interrupt level
 * after all, on some machines and not others, with allocb illegal again. DV45's
 * fix is to raise the interrupt mask around the scheduling call.
 *
 * That fix is not applied here, and this is a deliberate, recorded choice
 * rather than an oversight. DV45 is about the Deferred Task Manager's DTInstall;
 * this is OT's own driver-specific scheduler, which the header documents for
 * exactly this use. Rather than defend against a trap that may not apply, the
 * first line below MEASURES whether it does. If gDeferredAtInterrupt is ever
 * non-zero, DV45 applies to OT's scheduler too and this comment becomes a bug
 * report with the evidence attached. */
static UInt32 gDeferredAtInterrupt;

static pascal void DrainDeferredTask(void *arg) {
	BcmHandoff *h = (BcmHandoff *)arg;
	const UInt8 *data;
	UInt32 length;

	gDeferredRuns++;

	if (OTIsAtInterruptLevel()) {
		/* See above. Refusing to do the STREAMS work is the only safe answer:
		 * the frames stay staged and the next notify schedules another run,
		 * which on a machine that always behaves this way means nothing is ever
		 * delivered -- a visible, diagnosable failure rather than the
		 * intermittent corruption an illegal allocb would produce. */
		gDeferredAtInterrupt++;
		return;
	}

	if (h == NULL) return;

	while (BcmHandoffPeek(h, &data, &length)) {
		/* Deliver, then release -- in that order and not the other way round.
		 * The slot becomes the producer's to overwrite the instant it is
		 * released, so releasing first would hand the driver a buffer that
		 * DlpiDeliverFrame is still copying out of.
		 *
		 * Released unconditionally, including when delivery failed. A frame
		 * nobody could take is still a frame the driver must get its slot back
		 * for; holding the slot would convert a full upstream queue into a
		 * wedged receive path. dlpi.c counts what it dropped. */
		BcmHandoffTraceEth(h, 'O', data, length);
		DlpiDeliverFrame(data, length);
		BcmHandoffRelease(h);
	}

	/* Management frames. The handler runs in the driver's fragment at
	 * deferred-task level, where TX ring access is safe. Drained after
	 * data so that a handler that transmits (e.g. an auth response
	 * triggering an assoc request) does not compete with the data path. */
	BcmHandoffDrainMgmt(h);

	/* Transmit slots freed while frames were held back: resume the writers.
	 * Checked on every run, not only on the driver's wake-up -- during an
	 * upload the peer's ACKs bring us here constantly, so a missed wake-up
	 * costs one frame time, not a stalled stream. */
	if (h->txWaiting) DlpiWakeWriters();

	/* Link state transitions, as Apple's AirPort driver reports them. When
	 * the card says "connected" (Hermes link status 1, its code at 0x34d0;
	 * and again when keys are done, 0xbb20), it calls
	 *     OTChangePortState(port, kOTPortNetworkChange, 1)
	 * -- the event it picks at 0x680 once Gestalt('otvr') says OT 2.5.2 or
	 * later. That is what makes TCP/IP start over on the new network: it
	 * unbinds, binds again and asks for a fresh DHCP lease (measured on the
	 * mini: moving from the Linux test AP's network to the home AP took it from
	 * 10.99.0.92 to 192.168.1.88). It does NOT relearn the hardware address
	 * for DHCP: it keeps the one from its first DL_INFO_ACK, which is why
	 * main.c reads the SPROM address while the driver loads. Also measured:
	 * kOTProviderIsReconnected/Disconnected and kOTPortOnline/Offline both
	 * reach OT, and TCP/IP ignores them. Nothing is sent on link down: the
	 * next link up is what matters. Checked every drain rather
	 * than on a separate timer -- the drain runs at least once per received
	 * frame, so the notification is prompt. */
	if (gPortRef != 0) {
		int up = h->linkUp;
		if (up != gLastLinkUp) {
			if (up) {
				OTChangePortState(gPortRef, kOTPortNetworkChange, 1);
				LogPrintf("ot: link up -- network change sent to OT\n");
			} else {
				LogPrintf("ot: link down\n");
			}
			gLastLinkUp = up;
		}
	}
}

/* ------------------------------------------------------------- STREAMS ---- */

#ifndef kModuleID
#define kModuleID   7357            /* arbitrary; must not collide with OT's own */
/* "radio", as Apple's AirPort driver: the AirPort application and control
 * strip recognise an AirPort port by this module name (docs/airport-re). */
#endif
#ifndef kModuleName
#define kModuleName "radio"
#endif

/* Ethernet-ish packet size bounds. 1500 is the classic MTU; the minimum is 0
 * because DLPI control messages carry no data. */
/* NOT the header's module_info. OpenTransportProtocol.h wraps that struct in
 * "#pragma options align=power", which gcc ignores, so it inherits the
 * surrounding pack(2): mi_idname lands at offset 2 instead of 4. OT reads the
 * name at offset 4, gets half a pointer, and crashes in OTStrLength the moment
 * TCP/IP plumbs onto this port (seen on the mini, StdLog, R3 = B15E0000).
 * This copy has the natural PowerPC layout OT was built with. */
typedef struct {
	unsigned short mi_idnum;
	unsigned short mi_pad;
	char          *mi_idname;
	long           mi_minpsz;
	long           mi_maxpsz;
	unsigned long  mi_hiwat;
	unsigned long  mi_lowat;
} __attribute__((aligned(4))) NativeModuleInfo;

_Static_assert(__builtin_offsetof(NativeModuleInfo, mi_idname) == 4,
               "module_info must have the PowerPC layout OT expects");
_Static_assert(sizeof(NativeModuleInfo) == 24, "module_info size");

static NativeModuleInfo gModuleInfo = {
	kModuleID,          /* mi_idnum  */
	0,
	kModuleName,        /* mi_idname */
	0,                  /* mi_minpsz */
	1500,               /* mi_maxpsz */
	16384,              /* mi_hiwat  -- flow control high water */
	4096                /* mi_lowat  */
};

static OTInt32 wlOpen(queue *q, dev_t *dev, OTInt32 flag, OTInt32 sflag,
                      cred_t *cred);
static OTInt32 wlClose(queue *q, OTInt32 flag, cred_t *cred);
static OTInt32 wlWritePut(queue *q, msgb *mp);
static OTInt32 wlWriteService(queue *q);
static OTInt32 wlReadService(queue *q);

static qinit gReadInit = {
	NULL,               /* qi_putp  -- nothing puts messages *up* into us */
	wlReadService,      /* qi_srvp  */
	wlOpen,             /* qi_qopen */
	wlClose,            /* qi_qclose */
	NULL,               /* qi_qadmin */
	(module_info *)&gModuleInfo,
	NULL                /* qi_mstat -- optional statistics */
};

static qinit gWriteInit = {
	wlWritePut,         /* qi_putp  -- where DLPI requests and data arrive */
	wlWriteService,     /* qi_srvp  */
	NULL,               /* open/close are declared on the read side only */
	NULL,
	NULL,
	(module_info *)&gModuleInfo,
	NULL
};

static streamtab gStreamTab = {
	&gReadInit,         /* st_rdinit */
	&gWriteInit,        /* st_wrinit */
	NULL,               /* st_muxrinit -- not a multiplexor */
	NULL                /* st_muxwinit */
};

/* Per the header's instructions for PCI card drivers: kOTModIsDriver always,
 * kOTModUpperIsDLPI because we speak DLPI upward, kOTModUsesInterrupts because
 * we are a PCI driver using the Name Registry. Never kOTModIsModule. */
static install_info gInstallInfo = {
	&gStreamTab,
	kOTModIsDriver | kOTModUpperIsDLPI | kOTModUsesInterrupts,
	SQLVL_MODULE,       /* serialise every entry point while nothing is proven */
	NULL,               /* install_buddy */
	0,                  /* ref_load  -- must be 0 */
	0                   /* ref_count -- must be 0 */
};

/* ------------------------------------------------------- OT entry points --- */

/* Called once at boot, before the driver is installed into the OT module
 * registry. The cookie is an OTPCIInfo whose first field is our Name Registry
 * entry, so this is the earliest point at which we could look at the card. */
OTResult ValidateHardware(OTPCIInfo *param) {
	LogPrintf("ot: ValidateHardware(pciInfo=%p)\n", (void *)param);

#ifndef OT_NO_PCI
	if (param == NULL) {
		LogPrintf("ot: no OTPCIInfo -- refusing\n");
		return -1;
	}
#else
	if (param == NULL) return noErr;        /* no card: a port of the host's (Bluetooth PAN) */
#endif

	/* The driver's ring, not ours -- see ../common/findlog.h. Every entry point
	 * does this, because a fragment does not get to choose which of its entry
	 * points OT calls first: an earlier version attached only here, and the
	 * lines GetOTInstallInfo logged went into an unpublished buffer nobody could
	 * read, which looked exactly like OT never calling us at all. */
	AttachToPublishedLog();

	LogPrintf("ot: configuration info %p, length %lu\n",
	          param->fConfigurationInfo,
	          (unsigned long)param->fConfigurationLength);

	/* Milestone 4 will validate the chip here. For now accept anything: the
	 * point of this build is to find out whether OT calls us at all. */
	return noErr;
}

install_info *GetOTInstallInfo(void) {
	AttachToPublishedLog();
	LogPrintf("ot: GetOTInstallInfo -> flags=%08x sqlvl=%u\n",
	          (unsigned)gInstallInfo.install_flags,
	          (unsigned)gInstallInfo.install_sqlvl);
	return &gInstallInfo;
}

Boolean InitStreamModule(void *portInfo) {
	BcmHandoff *h;

	AttachToPublishedLog();
	LogPrintf("ot: InitStreamModule(portInfo=%p)\n", portInfo);

	/* Find the driver's staging ring and plug ourselves into it.
	 *
	 * Task time, which is what makes both halves of this legal: the registry
	 * walk inside AttachToPublishedHandoff, and OTCreateDeferredTask, neither
	 * of which may run at interrupt level. This is the reason the work is here
	 * and not in the notify hook -- creating the task lazily on first use would
	 * put OTCreateDeferredTask at interrupt level, where it is illegal. */
	h = FindPublishedHandoff();
	if (h == NULL) {
		/* Not fatal. The module still loads and still answers DLPI control
		 * messages; it simply has no frames. Said plainly because the two
		 * causes -- driver did not load, driver loaded but failed to publish --
		 * both look like "the network does not work" from above. */
		LogPrintf("ot: no published handoff -- the driver is absent or did not"
		          " publish; no frames will move\n");
		return true;
	}

	/* Created BEFORE the notify hook is registered. The moment the hook is
	 * visible the driver may call it from interrupt level, and a hook that
	 * fires with gDeferredTask still zero silently drops every frame in the
	 * window. Ordering, not luck. */
	gDeferredTask = OTCreateDeferredTask(NewOTProcessUPP(DrainDeferredTask), h);
	if (gDeferredTask == 0) {
		LogPrintf("ot: OTCreateDeferredTask failed -- refusing to register the"
		          " notify hook, since it would have nothing to schedule\n");
		return true;
	}

	if (AttachToPublishedHandoff(HandoffNotify, h) == NULL) {
		/* FindPublishedHandoff succeeded a moment ago, so this cannot normally
		 * happen; if it does, the task would leak. */
		OTDestroyDeferredTask(gDeferredTask);
		gDeferredTask = 0;
		return true;
	}

	/* Look up the port ref the scanner registered. Needed for
	 * OTChangePortState link notifications. */
	{
		/* The KERNEL OTFindPort: one argument, and it returns OT's own record.
		 * The client routine of the same name takes a record to fill in. */
		TPortRecord *port = NULL;
		OTItemCount i;
		/* By module: OT chose the port's name ("enetN"). */
		for (i = 0; (port = OTGetIndexedPort(i)) != NULL; i++)
			if (port->fModuleName && OTStrEqual(port->fModuleName, kModuleName)) break;
		if (port != NULL) {
			gPortRef = port->fRef;
			gLastLinkUp = 0;
			LogPrintf("ot: found port \"%s\" ref=%08x for link notifications\n",
			          port->fPortName ? port->fPortName : "?",
			          (unsigned)gPortRef);
		} else {
			LogPrintf("ot: port \"%s\" not found — link notifications disabled\n",
			          kModuleName);
		}
	}

	LogPrintf("ot: receive path ready -- deferred task %ld, handoff %p\n",
	          (long)gDeferredTask, (void *)h);
	return true;
}

void TerminateStreamModule(void *portInfo) {
	AttachToPublishedLog();
	LogPrintf("ot: TerminateStreamModule(portInfo=%p)\n", portInfo);

	/* Withdraw the hook FIRST, then destroy the task. The reverse order leaves
	 * a live hook scheduling a destroyed task, and the hook is called from
	 * interrupt level where there is nothing to catch the mistake. */
	DetachFromPublishedHandoff();

	if (gDeferredTask != 0) {
		OTDestroyDeferredTask(gDeferredTask);
		gDeferredTask = 0;
	}

	DlpiLogCounters();
	LogPrintf("ot: deferred runs=%lu schedule-failed=%lu at-interrupt=%lu"
	          " notify-at-task=%lu\n",
	          (unsigned long)gDeferredRuns, (unsigned long)gScheduleFailed,
	          (unsigned long)gDeferredAtInterrupt,
	          (unsigned long)gNotifyAtTask);

	/* The one line that would change the design if it ever prints. See the
	 * DV45 note on DrainDeferredTask. */
	if (gDeferredAtInterrupt != 0)
		LogPrintf("ot: WARNING the deferred task ran AT INTERRUPT LEVEL %lu"
		          " times -- DV45 applies to OT's scheduler and the mask fix"
		          " is needed\n", (unsigned long)gDeferredAtInterrupt);
}

/* ---------------------------------------------------------- STREAMS glue --- */

static OTInt32 wlOpen(queue *q, dev_t *dev, OTInt32 flag, OTInt32 sflag,
                      cred_t *cred) {
	StreamState *s;

	(void)flag; (void)cred;
	/* Safe here: a stream open runs at task time. Deliberately NOT done in the
	 * put and service routines below, which can run at interrupt time where a
	 * Name Registry walk has no business being. */
	AttachToPublishedLog();
	LogPrintf("ot: open(dev=%p sflag=%d)\n", (void *)dev, (int)sflag);

	/* Re-opening an already-open queue is legal and must not allocate twice. */
	if (q->q_ptr != NULL) return 0;

	/* `q` here is the READ side: wlOpen is declared in gReadInit, so STREAMS
	 * hands us the read queue. That is exactly the direction frames travel
	 * upward, which is what DlpiDeliverFrame needs -- passing the write side
	 * would build a provider that answers control messages correctly and
	 * delivers every received frame back down towards the card. */
	s = DlpiAllocStream(q);
	if (s == NULL) {
		/* ENOSR: out of STREAMS resources. Failing the open is the only honest
		 * answer -- carrying on with no state would leave every later message
		 * unanswered, which the client sees as a hang. */
		LogPrintf("ot: open refused -- no stream state left\n");
		return ENOSR;
	}

	/* Both queues of the pair point at the same state, which is how the read
	 * side will find it when frames start arriving. */
	q->q_ptr = (char *)s;
	OTHERQ(q)->q_ptr = (char *)s;
	return 0;
}

static OTInt32 wlClose(queue *q, OTInt32 flag, cred_t *cred) {
	(void)flag; (void)cred;
	LogPrintf("ot: close\n");

	DlpiFreeStream((StreamState *)q->q_ptr);
	q->q_ptr = NULL;
	OTHERQ(q)->q_ptr = NULL;
	return 0;
}

/* Everything from the layers above arrives here: DLPI requests and outbound
 * frames. The dispatch itself lives in dlpi.c, which takes ownership of the
 * message in every case -- this used to log the type and leak the block. */
static OTInt32 wlWritePut(queue *q, msgb *mp) {
	if (mp == NULL) return 0;
	DlpiWritePut(q, mp, (StreamState *)q->q_ptr);
	return 0;
}

static OTInt32 wlWriteService(queue *q) {
	if (q->q_ptr != NULL) DlpiWriteService(q, (StreamState *)q->q_ptr);
	else flushq(q, FLUSHALL);
	return 0;
}

/* Received frames, queued by DlpiDeliverFrame from the deferred task, go up
 * from here -- in STREAMS' own time, never while a stream is being plumbed.
 * Flow control: when the stream above is full, the rest wait here and the
 * routine runs again when it drains (back-enabling). */
static OTInt32 wlReadService(queue *q) {
	mblk_t *mp;
	while ((mp = getq(q)) != NULL) {
		if (q->q_ptr == NULL) { freemsg(mp); continue; }    /* closing */
		if (!canputnext(q)) { (void)putbq(q, mp); break; }
		putnext(q, mp);
	}
	return 0;
}
