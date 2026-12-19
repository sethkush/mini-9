/*
 * os9lives -- USB mouse driver for the Gtech receiver (1a81:1021, interface 1).
 *
 * A USB interface driver, built after Apple's DDK MouseModule sample
 * (docs/research-usb-mouse.md). It matches the one interface by vendor,
 * product and interface number, which outranks Apple's class-level mouse
 * driver, and does what that driver does -- ask for the boot protocol, read the
 * interrupt pipe, move the pointer through the Cursor Device Manager -- with
 * two differences:
 *
 *   - The right button is a control-click: the Control bit of the KeyMap
 *     low-memory global is set for the length of the press, so the Event
 *     Manager stamps the mouse-down with controlKey and the Contextual Menu
 *     Manager opens a menu.
 *   - The wheel is counted (status record below). Turning it into scrolling
 *     needs code running inside the front application; that comes later.
 *
 * Execution levels: the dispatch procs run at task time; every USB completion,
 * and so HandleReport, runs at deferred-task level. Nothing below allocates
 * memory or calls the Toolbox from a completion. Cursor Device Manager calls
 * from a completion are what Apple's own driver does.
 *
 * Status: a record in the system heap, published as Gestalt 'GtMs', read from
 * the harness with `gestalt GtMs 72` (layout in UsbMouseStatus).
 *
 * Build with -DMATCH_QEMU to match QEMU's usb-mouse (0627:0001, interface 0)
 * for testing in the emulator.
 */
#include <MacTypes.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <CursorDevices.h>
#include <USB.h>
#include <Power.h>
#include <MixedMode.h>
#include <Notification.h>
#include <stddef.h>
#include <string.h>

#ifdef MATCH_QEMU
#define kVendor     0x0627
#define kProduct    0x0001
#define kInterface  0
#else
#define kVendor     0x1A81
#define kProduct    0x1021
#define kInterface  1
#endif

#define kStatusSelector 'GtMs'
#define kRetries        3

/* USB.h is mac68k-packed throughout, as Apple's headers are; check that gcc
 * laid these out the way the USB expert reads them. */
_Static_assert(sizeof(USBDriverDescription) == 64, "USBDriverDescription layout");
_Static_assert(offsetof(USBDriverDescription, usbDriverLoadingOptions) == 60, "loading options");
_Static_assert(sizeof(USBClassDriverPluginDispatchTable) == 24, "dispatch table");
_Static_assert(sizeof(USBPB) == 72, "USBPB layout");

/* Read from the harness. Append only; bump version on any change. */
typedef struct {
	uint32_t version;       /* 3 */
	uint32_t state;         /* last stage started (enum below) */
	uint32_t loads;         /* InitializeInterface calls */
	uint32_t reports;       /* interrupt reads completed */
	uint32_t errors;        /* completions with an error */
	int32_t  lastError;
	uint32_t lastErrorStage;
	uint32_t ctrlClicks;    /* right-button presses turned into control-clicks */
	int32_t  wheel;         /* sum of wheel notches, up positive */
	uint32_t wheelEvents;
	uint32_t maxPacket;
	uint8_t  last[8];       /* the latest report */
	uint32_t lastLen;
	uint32_t cdmError;      /* CursorDeviceNewDevice result */
	uint32_t finalized;
	uint32_t refused;       /* a second matching interface, turned away */
	uint32_t notMouse;      /* matched, but not a boot mouse: turned away */
	uint32_t wakes;         /* wakes from sleep seen (version 2) */
	uint32_t renewals;      /* cursor device made again: the list changed (version 3) */
} UsbMouseStatus;

enum { kStIdle, kStConfigure, kStSetProtocol, kStFindPipe, kStRead, kStStopped };

typedef struct {
	USBPB          pb;              /* first: the completion gets this back */
	USBInterfaceRef iface;
	USBPipeRef     pipe;
	uint8_t        ifaceNum;
	uint32_t       stage;
	int            retries;
	Boolean        pending;
	Boolean        removing;
	uint8_t        buttons;         /* last logical button state (any pressed) */
	Boolean        ctrlOurs;        /* we set the Control bit in KeyMap */
	Boolean        restart;         /* woke from sleep: set the interface up again */
	volatile Boolean sleeping;      /* from sleep until the task-time restart */
	CursorDevicePtr cdm;
	uint8_t        report[8];
} Mouse;

static Mouse gMouse;
static UsbMouseStatus *gSt;

/* KeyMap, the low-memory key bitmap: key code k is bit (k & 7) of byte k >> 3.
 * Control is key code 0x3B. */
#define kKeyMapCtrl   ((volatile uint8_t *)(0x174 + (0x3B >> 3)))
#define kCtrlMask     (1u << (0x3B & 7))

static void Kick(void);
static uint32_t CdmSignature(void);
static void RenewLater(void);
static uint32_t gCdmSig;     /* the cursor device list when ours was made */

static void CtrlRelease(void) {
	if (gMouse.ctrlOurs) {
		*kKeyMapCtrl &= (uint8_t)~kCtrlMask;
		gMouse.ctrlOurs = false;
	}
}

/* Boot-protocol mouse report: buttons, dx, dy, and (on most mice) wheel. */
static void HandleReport(const uint8_t *r, uint32_t n) {
	uint8_t b, logical;
	if (gSt) {
		gSt->reports++;
		memcpy(gSt->last, r, n < 8 ? n : 8);
		gSt->lastLen = n;
	}
	if (n < 3 || gMouse.cdm == NULL) return;
	if (CdmSignature() != gCdmSig) RenewLater();
	b = r[0];
	if ((int8_t)r[1] != 0 || (int8_t)r[2] != 0)
		CursorDeviceMove(gMouse.cdm, (int8_t)r[1], (int8_t)r[2]);
	logical = (b & 0x07) ? 1 : 0;
	if (logical && !gMouse.buttons) {
		/* A press with the right button alone (or with others, starting with
		 * it) is a control-click -- unless Control is already down. */
		if ((b & 0x02) && !(*kKeyMapCtrl & kCtrlMask)) {
			*kKeyMapCtrl |= kCtrlMask;
			gMouse.ctrlOurs = true;
			if (gSt) gSt->ctrlClicks++;
		}
		CursorDeviceButtonDown(gMouse.cdm);
	} else if (!logical && gMouse.buttons) {
		CursorDeviceButtonUp(gMouse.cdm);
		CtrlRelease();
	}
	gMouse.buttons = logical;
	if (n >= 4 && r[3] != 0 && gSt) {
		gSt->wheel += (int8_t)r[3];
		gSt->wheelEvents++;
	}
}

static void InitPB(USBReference ref) {
	USBPB *pb = &gMouse.pb;
	memset(pb, 0, sizeof(*pb));
	pb->pbLength = sizeof(USBPB);
	pb->pbVersion = kUSBCurrentPBVersion;
	pb->usbReference = ref;
}

static void Completion(USBPB *pb);

static void Fail(OSStatus err) {
	if (gSt) {
		gSt->errors++;
		gSt->lastError = err;
		gSt->lastErrorStage = gMouse.stage;
	}
}

/* Start the transaction for the current stage. A positive result means
 * queued; the completion carries on. */
static void Kick(void) {
	USBPB *pb = &gMouse.pb;
	OSStatus err;
	if (gMouse.removing) { gMouse.stage = kStStopped; return; }
	if (gSt) gSt->state = gMouse.stage;
	switch (gMouse.stage) {
	case kStConfigure:
		InitPB(gMouse.iface);
		pb->usbCompletion = (USBCompletion)Completion;
		gMouse.pending = true;
		err = USBConfigureInterface(pb);
		break;
	case kStSetProtocol:
		InitPB(gMouse.iface);
		pb->usb.cntl.BMRequestType = USBMakeBMRequestType(kUSBOut, kUSBClass, kUSBInterface);
		pb->usb.cntl.BRequest = kHIDRqSetProtocol;
		pb->usb.cntl.WValue = kHIDBootProtocolValue;
		pb->usb.cntl.WIndex = gMouse.ifaceNum;
		pb->usbCompletion = (USBCompletion)Completion;
		gMouse.pending = true;
		err = USBDeviceRequest(pb);
		break;
	case kStFindPipe:
		InitPB(gMouse.iface);
		pb->usbFlags = kUSBIn;
		pb->usbClassType = kUSBInterrupt;
		pb->usbCompletion = (USBCompletion)Completion;
		gMouse.pending = true;
		err = USBFindNextPipe(pb);
		break;
	case kStRead:
		InitPB(gMouse.pipe);
		pb->usbBuffer = gMouse.report;
		pb->usbReqCount = gSt && gSt->maxPacket && gSt->maxPacket <= 8 ? gSt->maxPacket : 8;
		pb->usbCompletion = (USBCompletion)Completion;
		gMouse.pending = true;
		err = USBIntRead(pb);
		break;
	default:
		return;
	}
	if (err < 0) {      /* refused outright: no completion will come */
		gMouse.pending = false;
		Fail(err);
		gMouse.stage = kStStopped;
		CtrlRelease();
	}
}

/* Deferred-task level. */
static void Completion(USBPB *pb) {
	gMouse.pending = false;
	if (gMouse.sleeping) return;    /* aborted at sleep; restarted after wake */
	if (gMouse.restart && !gMouse.removing) {
		/* The read aborted at wake: start over from the configuration. */
		gMouse.restart = false;
		if (gMouse.buttons && gMouse.cdm) CursorDeviceButtonUp(gMouse.cdm);
		gMouse.buttons = 0;
		CtrlRelease();
		gMouse.retries = kRetries;
		gMouse.pipe = 0;
		gMouse.stage = kStConfigure;
		Kick();
		return;
	}
	if (pb->usbStatus != noErr) {
		Fail(pb->usbStatus);
		if (gMouse.stage == kStRead) {
			/* Never leave a button held, or Control set. */
			if (gMouse.buttons && gMouse.cdm) CursorDeviceButtonUp(gMouse.cdm);
			gMouse.buttons = 0;
			CtrlRelease();
		}
		if (pb->usbStatus == kUSBAbortedError || gMouse.removing || --gMouse.retries <= 0) {
			gMouse.stage = kStStopped;
			if (gSt) gSt->state = kStStopped;
			return;
		}
		if (gMouse.stage == kStSetProtocol) {
			/* A mouse that refuses SET_PROTOCOL still reports; go on. */
			gMouse.stage = kStFindPipe;
		} else if (gMouse.pipe) {
			USBPipeState ps;
			if (USBGetPipeStatusByReference(gMouse.pipe, &ps) == noErr && ps != kUSBActive)
				USBClearPipeStallByReference(gMouse.pipe);
		}
		Kick();
		return;
	}
	gMouse.retries = kRetries;
	switch (gMouse.stage) {
	case kStConfigure:  gMouse.stage = kStSetProtocol; break;
	case kStSetProtocol: gMouse.stage = kStFindPipe; break;
	case kStFindPipe:
		gMouse.pipe = pb->usbReference;
		if (gSt) gSt->maxPacket = pb->usb.cntl.WValue;
		gMouse.stage = kStRead;
		break;
	case kStRead:
		HandleReport(gMouse.report, pb->usbActCount);
		break;
	default:
		return;
	}
	Kick();
}

/* The status record outlives the driver (the harness may read it after an
 * unplug), so it is allocated once in the system heap and found again. */
static void FindStatus(void) {
	long v = 0;
	if (Gestalt(kStatusSelector, &v) == noErr && v != 0) {
		gSt = (UsbMouseStatus *)v;
		return;
	}
	gSt = (UsbMouseStatus *)NewPtrSysClear(sizeof(UsbMouseStatus));
	if (gSt == NULL) return;
	gSt->version = 3;
	if (NewGestaltValue(kStatusSelector, (long)gSt) != noErr) {
		DisposePtr((Ptr)gSt);
		gSt = NULL;
	}
}

/* ---- dispatch procs: task time ---- */

static OSStatus InitDevice(USBDeviceRef device, USBDeviceDescriptorPtr d, UInt32 power) {
	(void)device; (void)d; (void)power;
	return kUSBInternalErr;     /* interface driver only */
}

/* The Cursor Device Manager's device list, as one number. */
static uint32_t CdmSignature(void) {
	CursorDevicePtr d = NULL;
	uint32_t sig = 0;
	int n = 0;
	while (n++ < 32 && CursorDeviceNextDevice(&d) == noErr && d != NULL)
		sig = sig * 31u + (uint32_t)d;
	return sig;
}

static void NewCursorDevice(void) {
	OSErr err;
	if (gMouse.cdm != NULL) return;
	err = CursorDeviceNewDevice(&gMouse.cdm);
	if (gSt) gSt->cdmError = (uint32_t)err;
	if (err != noErr) gMouse.cdm = NULL;
	else {
		int i;
		CursorDeviceSetButtons(gMouse.cdm, 3);
		for (i = 1; i <= 3; i++) CursorDeviceButtonOp(gMouse.cdm, i, kButtonSingleClick, 0);
		CursorDeviceSetAcceleration(gMouse.cdm, 1L << 16);
		CursorDeviceUnitsPerInch(gMouse.cdm, 400L << 16);
	}
	gCdmSig = CdmSignature();
}

/* Drop our cursor device and make another: what an unplug and plug does. */
static void RenewCursorDevice(void) {
	if (gMouse.cdm) {
		CursorDevicePtr old = gMouse.cdm;
		gMouse.cdm = NULL;           /* completions skip moves meanwhile */
		if (gMouse.buttons) CursorDeviceButtonUp(old);
		gMouse.buttons = 0;
		CursorDeviceDisposeDevice(old);
	}
	NewCursorDevice();
}

/* ---- another cursor device came or went ----
 * When another pointing device is added or removed (the Bluetooth module
 * restarting, the Magic Mouse connecting), the Cursor Device Manager goes on
 * taking clicks from our device but ignores its moves, as after a sleep. A
 * completion notices the change in the device list; making a new device
 * allocates memory, so it is done at task time, from a Notification Manager
 * response procedure (NMInstall may be called at interrupt time; with no
 * mark, icon, sound or string the response runs at once and nothing shows). */
static pascal void RenewProc(NMRecPtr r);
static RoutineDescriptor gRenewRD = BUILD_ROUTINE_DESCRIPTOR(uppNMProcInfo, RenewProc);
static NMRec gRenewNM;
static volatile Boolean gRenewQueued;

static pascal void RenewProc(NMRecPtr r) {
	NMRemove(r);
	gRenewQueued = false;
	if (gMouse.removing || !gMouse.cdm || CdmSignature() == gCdmSig) return;
	if (gSt) gSt->renewals++;
	RenewCursorDevice();
}

static void RenewLater(void) {
	if (gRenewQueued || gMouse.removing) return;
	memset(&gRenewNM, 0, sizeof(gRenewNM));
	gRenewNM.qType = nmType;
	gRenewNM.nmResp = (NMUPP)&gRenewRD;
	if (NMInstall(&gRenewNM) == noErr) gRenewQueued = true;
}

/* ---- sleep ----
 * After a real sleep the receiver comes back with a new device reference and
 * the read queued before sleep never completes. At wake the read is aborted
 * and the interface set up again, as for a new mouse. The Power Manager calls
 * this at task level. */
static long SleepProc(long message, SleepQRecPtr q);
static RoutineDescriptor gSleepRD = BUILD_ROUTINE_DESCRIPTOR(uppSleepQProcInfo, SleepProc);
static SleepQRec gSleepQ;
static Boolean gSleepQIn;

/* At wake, nothing touches the Cursor Device Manager from here: a click
 * that wakes the Mac completes the read while other drivers are rebuilding
 * their cursor devices, and a completion walking that list then froze the
 * Mac (2026-12-16: a USB mouse click froze every wake, a key never did).
 * So from sleep until after wake, completions do nothing (the read stays
 * queued, so that a click still wakes the Mac),
 * and the restart (new cursor device, interface set up again) runs at task
 * time, from a Notification Manager response, once the wake is over. */
static pascal void WakeProc(NMRecPtr r);
static RoutineDescriptor gWakeRD = BUILD_ROUTINE_DESCRIPTOR(uppNMProcInfo, WakeProc);
static NMRec gWakeNM;
static volatile Boolean gWakeQueued;

static pascal void WakeProc(NMRecPtr r) {
	NMRemove(r);
	gWakeQueued = false;
	if (gMouse.removing) return;
	if (gSt) gSt->wakes++;
	/* After a real sleep the Cursor Device Manager takes clicks from our
	 * cursor device but ignores its moves; a new device (what an unplug and
	 * plug does) moves again. */
	RenewCursorDevice();
	if (gMouse.pending && gMouse.pipe) {
		gMouse.restart = true;
		gMouse.sleeping = false;
		if (USBAbortPipeByReference(gMouse.pipe) == noErr) return;   /* completion restarts */
	}
	gMouse.restart = false;
	gMouse.pending = false;          /* the pipe is gone, and its read with it */
	gMouse.sleeping = false;
	if (gMouse.iface && (gMouse.stage == kStRead || gMouse.stage == kStStopped)) {
		gMouse.retries = kRetries;
		gMouse.pipe = 0;
		gMouse.stage = kStConfigure;
		Kick();
	}
}

static long SleepProc(long message, SleepQRecPtr q) {
	(void)q;
	if (gMouse.removing) return 0;
	if ((message == kSleepDemand || message == kSleepNow) && !gMouse.sleeping) {
		gMouse.sleeping = true;
		if (gMouse.buttons && gMouse.cdm) CursorDeviceButtonUp(gMouse.cdm);
		gMouse.buttons = 0;
		CtrlRelease();
		/* The read stays queued: with it stopped, a click no longer woke
		 * the Mac (2026-12-16). Its completion only clears pending. */
		return 0;
	}
	if ((message == kSleepWakeUp || message == kSleepRevoke) && !gWakeQueued) {
		memset(&gWakeNM, 0, sizeof(gWakeNM));
		gWakeNM.qType = nmType;
		gWakeNM.nmResp = (NMUPP)&gWakeRD;
		if (NMInstall(&gWakeNM) == noErr) gWakeQueued = true;
		else gMouse.sleeping = false;
	}
	return 0;
}

static void SleepQOn(void) {
	if (gSleepQIn) return;
	gSleepQ.sleepQType = sleepQType;
	gSleepQ.sleepQProc = (SleepQUPP)&gSleepRD;
	SleepQInstall(&gSleepQ);
	gSleepQIn = true;
}

static void SleepQOff(void) {
	if (!gSleepQIn) return;
	SleepQRemove(&gSleepQ);
	gSleepQIn = false;
}

static OSStatus InitInterface(UInt32 num, USBInterfaceDescriptorPtr id,
                              USBDeviceDescriptorPtr dd, USBInterfaceRef ref) {
	OSStatus err;
	(void)num; (void)dd;
	FindStatus();
	if (gSt) gSt->loads++;
	/* A vendor/product/interface match doesn't look at the class: make sure
	 * this is a boot mouse (QEMU, for one, gives every HID device one ID). */
	if (id->interfaceClass != kUSBHIDInterfaceClass ||
	    id->interfaceSubClass != kUSBBootInterfaceSubClass ||
	    id->interfaceProtocol != kUSBMouseInterfaceProtocol) {
		if (gSt) gSt->notMouse++;
		return kUSBInternalErr;
	}
	/* One mouse at a time (the state is global, as in Apple's sample): a second
	 * matching interface while the first is live is left to Apple's driver. */
	if (gMouse.stage != kStIdle && gMouse.stage != kStStopped && !gMouse.removing) {
		if (gSt) gSt->refused++;
		return kUSBDeviceBusy;
	}
	(void)err;
	NewCursorDevice();
	gMouse.iface = ref;
	gMouse.ifaceNum = id->interfaceNumber;
	gMouse.pipe = 0;
	gMouse.retries = kRetries;
	gMouse.removing = false;
	gMouse.buttons = 0;
	gMouse.stage = kStConfigure;
	gMouse.restart = false;
	SleepQOn();
	Kick();
	return noErr;
}

static OSStatus Finalize(USBDeviceRef device, USBDeviceDescriptorPtr d) {
	(void)device; (void)d;
	gMouse.removing = true;
	SleepQOff();
	if (gRenewQueued) { NMRemove(&gRenewNM); gRenewQueued = false; }
	CtrlRelease();
	if (gMouse.cdm) {
		if (gMouse.buttons) CursorDeviceButtonUp(gMouse.cdm);
		CursorDeviceDisposeDevice(gMouse.cdm);
		gMouse.cdm = NULL;
	}
	gMouse.buttons = 0;
	if (gSt) gSt->finalized++;
	return noErr;
}

static OSStatus Notify(USBDriverNotification what, void *p, UInt32 refcon) {
	(void)p; (void)refcon;
	if (what == kNotifyDriverBeingRemoved) {
		gMouse.removing = true;
		CtrlRelease();
		if (gMouse.pending) {
			if (gMouse.pipe && USBAbortPipeByReference(gMouse.pipe) != noErr)
				gMouse.pending = false;
			gMouse.pipe = 0;
			return kUSBDeviceBusy;
		}
	}
	return noErr;
}

/* ---- exports ---- */

USBDriverDescription TheUSBDriverDescription = {
	kTheUSBDriverDescriptionSignature,
	kInitialUSBDriverDescriptor,
	{ kVendor, kProduct, 0, 0 },
	{ 0, kInterface, kUSBHIDInterfaceClass, kUSBBootInterfaceSubClass, kUSBMouseInterfaceProtocol },
	{ "\pOS9LivesUSBMouse", kUSBHIDInterfaceClass, kUSBBootInterfaceSubClass, { 0x01, 0x00, 0x80, 0x00 } },
	kUSBInterfaceMatchOnly
};

USBClassDriverPluginDispatchTable TheClassDriverPluginDispatchTable = {
	kClassDriverPluginVersion,
	NULL,
	InitDevice,
	InitInterface,
	Finalize,
	Notify
};
