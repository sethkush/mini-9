/*
 * os9lives -- Apple Cinema HD Display driver (05ac:9223, interface 0).
 *
 * The aluminum Cinema HD Display is controlled over USB: a low-speed HID
 * device behind the display's own hub, usage page 0x80 (Monitor). Its report
 * descriptor (read from the display):
 *
 *   report 0x02  feature, 257 bytes   EDID
 *   report 0x10  feature              brightness (VESA page 0x82, 0x10), 0..255
 *   report 0xD6  feature              power mode, 0..4
 *   report 0xE7  feature              0..7 (not named)
 *   report 0xE4  input                sent on the interrupt pipe
 *
 * Mac OS 9 has no driver for it (Apple's USBAppleMonitorModule stops at
 * 9218), so the USB Manager asked to look for one on the Internet at every
 * startup. This driver claims it, sets the brightness (SET_REPORT 0x10:
 * report id, value) and keeps the brightness it last read in its control
 * block, so the Brightness control strip module shows it. The display's own
 * touch buttons change the brightness without us: whatever comes on the
 * interrupt pipe, and every refresh the strip asks for, reads it back
 * (GET_REPORT 0x10).
 *
 * After a USB reset the display reads 0 until a computer sets it; the
 * control block says so (known = 0) and the strip then sets the saved level.
 *
 * Execution levels: dispatch procs and SetBrightness/Refresh run at task
 * time; completions at deferred-task level. Two parameter blocks: one for the
 * interrupt pipe, one for control requests (one at a time; a request made
 * while one is in flight is remembered and sent from its completion).
 *
 * Control block: Gestalt 'o9Dp' (DispCtl below), in the system heap, found
 * again if the driver is loaded again. Harness: `gestalt o9Dp 64`.
 */
#include <MacTypes.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <USB.h>
#include <stddef.h>
#include <string.h>

#define kVendor     0x05AC
#define kProduct    0x9223
#define kInterface  0
#define kSelector   'o9Dp'
#define kRetries    3

enum { kRptBrightness = 0x10 };

_Static_assert(sizeof(USBDriverDescription) == 64, "USBDriverDescription layout");
_Static_assert(sizeof(USBClassDriverPluginDispatchTable) == 24, "dispatch table");
_Static_assert(sizeof(USBPB) == 72, "USBPB layout");

/* Shared with src/brightstrip. Append only; bump version on any change. */
typedef struct DispCtl {
	UInt32 magic;           /* 'o9Dp' */
	UInt32 version;         /* 1 */
	UInt32 present;         /* the display's interface is ours */
	UInt32 generation;      /* +1 at each InitInterface (a new display or USB reset) */
	UInt32 known;           /* brightness below has been read or set since then */
	UInt32 brightness;      /* 0..255 */
	UInt32 changes;         /* +1 whenever brightness changes (the strip redraws) */
	UInt32 sets, gets, inputs, errors;
	SInt32 lastError;
	UInt8  lastInput[8];
	UInt32 lastInputLen;
	OSStatus (*setBrightness)(UInt32 v);    /* task time */
	OSStatus (*refresh)(void);              /* task time: read it back */
	/* version 2: the interrupt pipe, for finding out what the display sends */
	UInt32 inStage;         /* kStIdle.. kStStopped */
	UInt32 inReads;         /* reads queued */
	SInt32 inStatus;        /* the last read's completion status */
	UInt32 inPipe;
} DispCtl;

typedef struct {
	USBPB pb;               /* first: completions get this back */
	int   busy;
	int   wantSet;          /* a set waiting: value in setValue */
	UInt32 setValue;
	int   wantGet;
	int   doing;            /* kSet or kGet in flight */
	UInt8 buf[4];
} Ctrl;
enum { kNone, kSet, kGet };

typedef struct {
	USBPB pb;
	USBInterfaceRef iface;
	USBPipeRef pipe;
	UInt8 ifaceNum;
	int stage;
	int retries;
	int removing;
	UInt8 report[8];
} Intr;
enum { kStIdle, kStConfigure, kStFindPipe, kStRead, kStStopped };

static DispCtl *gCtl;
static Ctrl gCtrl;
static Intr gIn;

static void InitPB(USBPB *pb, USBReference ref, void *completion) {
	memset(pb, 0, sizeof(*pb));
	pb->pbLength = sizeof(USBPB);
	pb->pbVersion = kUSBCurrentPBVersion;
	pb->usbReference = ref;
	pb->usbCompletion = (USBCompletion)completion;
}

static void Fail(OSStatus e) {
	if (gCtl) { gCtl->errors++; gCtl->lastError = e; }
}

/* ---- control requests ---- */

static void CtrlDone(USBPB *pb);

/* Start the next waiting request, if none is in flight. Any level. */
static void CtrlKick(void) {
	USBPB *pb = &gCtrl.pb;
	OSStatus err;
	if (gCtrl.busy || gIn.removing || !gIn.iface) return;
	if (gCtrl.wantSet) {
		gCtrl.wantSet = 0;
		gCtrl.doing = kSet;
		InitPB(pb, gIn.iface, CtrlDone);
		gCtrl.buf[0] = kRptBrightness;
		gCtrl.buf[1] = (UInt8)gCtrl.setValue;
		pb->usb.cntl.BMRequestType = USBMakeBMRequestType(kUSBOut, kUSBClass, kUSBInterface);
		pb->usb.cntl.BRequest = kHIDRqSetReport;
		pb->usb.cntl.WValue = (kHIDRtFeatureReport << 8) | kRptBrightness;
		pb->usb.cntl.WIndex = gIn.ifaceNum;
		pb->usbBuffer = gCtrl.buf;
		pb->usbReqCount = 2;
	} else if (gCtrl.wantGet) {
		gCtrl.wantGet = 0;
		gCtrl.doing = kGet;
		InitPB(pb, gIn.iface, CtrlDone);
		memset(gCtrl.buf, 0, sizeof(gCtrl.buf));
		pb->usb.cntl.BMRequestType = USBMakeBMRequestType(kUSBIn, kUSBClass, kUSBInterface);
		pb->usb.cntl.BRequest = kHIDRqGetReport;
		pb->usb.cntl.WValue = (kHIDRtFeatureReport << 8) | kRptBrightness;
		pb->usb.cntl.WIndex = gIn.ifaceNum;
		pb->usbBuffer = gCtrl.buf;
		pb->usbReqCount = 2;
	} else return;
	gCtrl.busy = 1;
	err = USBDeviceRequest(pb);
	if (err < 0) { gCtrl.busy = 0; gCtrl.doing = kNone; Fail(err); }
}

static void Learned(UInt32 v) {
	if (!gCtl) return;
	if (!gCtl->known || gCtl->brightness != v) gCtl->changes++;
	gCtl->brightness = v;
	gCtl->known = 1;
}

static void CtrlDone(USBPB *pb) {
	int what = gCtrl.doing;
	gCtrl.busy = 0;
	gCtrl.doing = kNone;
	if (pb->usbStatus != noErr) Fail(pb->usbStatus);
	else if (what == kSet) {
		if (gCtl) gCtl->sets++;
		Learned(gCtrl.buf[1]);
	} else if (what == kGet && pb->usbActCount >= 2 && gCtrl.buf[0] == kRptBrightness) {
		if (gCtl) gCtl->gets++;
		/* 0 right after a USB reset means "not set by a computer yet", not
		 * black: the screen is lit. Leave it unknown for the strip to set. */
		if (gCtrl.buf[1] != 0 || (gCtl && gCtl->known)) Learned(gCtrl.buf[1]);
	}
	CtrlKick();
}

static OSStatus SetBrightness(UInt32 v) {
	if (!gIn.iface || gIn.removing) return kUSBInternalErr;
	if (v > 255) v = 255;
	gCtrl.setValue = v;
	gCtrl.wantSet = 1;
	CtrlKick();
	return noErr;
}

static OSStatus Refresh(void) {
	if (!gIn.iface || gIn.removing) return kUSBInternalErr;
	gCtrl.wantGet = 1;
	CtrlKick();
	return noErr;
}

/* ---- the interrupt pipe: the display's own buttons ---- */

static void InDone(USBPB *pb);

static void InKick(void) {
	USBPB *pb = &gIn.pb;
	OSStatus err;
	if (gIn.removing) { gIn.stage = kStStopped; return; }
	switch (gIn.stage) {
	case kStConfigure:
		InitPB(pb, gIn.iface, InDone);
		err = USBConfigureInterface(pb);
		break;
	case kStFindPipe:
		InitPB(pb, gIn.iface, InDone);
		pb->usbFlags = kUSBIn;
		pb->usbClassType = kUSBInterrupt;
		err = USBFindNextPipe(pb);
		break;
	case kStRead:
		if (gCtl) gCtl->inReads++;
		InitPB(pb, gIn.pipe, InDone);
		pb->usbBuffer = gIn.report;
		pb->usbReqCount = sizeof(gIn.report);
		err = USBIntRead(pb);
		break;
	default:
		return;
	}
	if (err < 0) { Fail(err); gIn.stage = kStStopped; }
}

static void InDone(USBPB *pb) {
	if (gCtl) { gCtl->inStatus = pb->usbStatus; gCtl->inStage = gIn.stage; }
	if (pb->usbStatus != noErr) {
		Fail(pb->usbStatus);
		if (pb->usbStatus == kUSBAbortedError || gIn.removing || --gIn.retries <= 0) {
			gIn.stage = kStStopped;
			return;
		}
		if (gIn.pipe) {
			USBPipeState ps;
			if (USBGetPipeStatusByReference(gIn.pipe, &ps) == noErr && ps != kUSBActive)
				USBClearPipeStallByReference(gIn.pipe);
		}
		InKick();
		return;
	}
	gIn.retries = kRetries;
	switch (gIn.stage) {
	case kStConfigure:
		gIn.stage = kStFindPipe;
		/* configured: now the brightness can be read */
		gCtrl.wantGet = 1;
		CtrlKick();
		break;
	case kStFindPipe:
		gIn.pipe = pb->usbReference;
		if (gCtl) gCtl->inPipe = gIn.pipe;
		gIn.stage = kStRead;
		break;
	case kStRead:
		if (gCtl) {
			UInt32 n = pb->usbActCount > 8 ? 8 : pb->usbActCount;
			gCtl->inputs++;
			memcpy(gCtl->lastInput, gIn.report, n);
			gCtl->lastInputLen = pb->usbActCount;
		}
		gCtrl.wantGet = 1;          /* a button: read what it did */
		CtrlKick();
		break;
	default:
		return;
	}
	InKick();
}

/* ---- control block ---- */

static void FindCtl(void) {
	long v = 0;
	if (Gestalt(kSelector, &v) == noErr && v != 0) { gCtl = (DispCtl *)v; return; }
	gCtl = (DispCtl *)NewPtrSysClear(sizeof(DispCtl));
	if (!gCtl) return;
	gCtl->magic = kSelector;
	gCtl->version = 2;
	if (NewGestaltValue(kSelector, (long)gCtl) != noErr) { DisposePtr((Ptr)gCtl); gCtl = NULL; }
}

/* ---- dispatch procs: task time ---- */

static OSStatus InitDevice(USBDeviceRef device, USBDeviceDescriptorPtr d, UInt32 power) {
	(void)device; (void)d; (void)power;
	return kUSBInternalErr;     /* interface driver only */
}

static OSStatus InitInterface(UInt32 num, USBInterfaceDescriptorPtr id,
                              USBDeviceDescriptorPtr dd, USBInterfaceRef ref) {
	(void)num; (void)dd;
	if (id->interfaceClass != kUSBHIDInterfaceClass) return kUSBInternalErr;
	if (gIn.stage != kStIdle && gIn.stage != kStStopped && !gIn.removing) return kUSBDeviceBusy;
	FindCtl();
	memset(&gCtrl, 0, sizeof(gCtrl));
	gIn.iface = ref;
	gIn.ifaceNum = id->interfaceNumber;
	gIn.pipe = 0;
	gIn.retries = kRetries;
	gIn.removing = 0;
	gIn.stage = kStConfigure;
	if (gCtl) {
		gCtl->known = 0;
		gCtl->setBrightness = SetBrightness;
		gCtl->refresh = Refresh;
		gCtl->generation++;
		gCtl->present = 1;
		gCtl->changes++;
	}
	InKick();
	return noErr;
}

static OSStatus Finalize(USBDeviceRef device, USBDeviceDescriptorPtr d) {
	(void)device; (void)d;
	gIn.removing = 1;
	if (gCtl) {
		gCtl->present = 0;
		gCtl->known = 0;
		gCtl->setBrightness = NULL;     /* our code is going away */
		gCtl->refresh = NULL;
		gCtl->changes++;
	}
	gIn.iface = 0;
	return noErr;
}

static OSStatus Notify(USBDriverNotification what, void *p, UInt32 refcon) {
	(void)p; (void)refcon;
	if (what == kNotifyDriverBeingRemoved) {
		gIn.removing = 1;
		if (gCtl) { gCtl->present = 0; gCtl->setBrightness = NULL; gCtl->refresh = NULL; }
		if (gIn.stage == kStRead && gIn.pipe) {
			USBAbortPipeByReference(gIn.pipe);
			gIn.pipe = 0;
		}
		if (gCtrl.busy) return kUSBDeviceBusy;
	}
	return noErr;
}

/* ---- exports ---- */

USBDriverDescription TheUSBDriverDescription = {
	kTheUSBDriverDescriptionSignature,
	kInitialUSBDriverDescriptor,
	{ kVendor, kProduct, 0, 0 },
	{ 0, kInterface, kUSBHIDInterfaceClass, 0, 0 },
	{ "\pOS9LivesCinemaHD", kUSBHIDInterfaceClass, 0, { 0x01, 0x00, 0x80, 0x00 } },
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
