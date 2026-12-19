/*
 * os9lives -- os9lives Bluetooth: a Bluetooth HID host for the Mac mini G4's
 * internal module, a background-only application in the Extensions folder.
 *
 * The module (CSR, BT 1.2) starts in HID proxy mode, where its own firmware
 * connects the paired mouse and keyboard -- but only at power-on, so a device
 * switched on later never connects (docs/research-bt-proxy-pairing.md). This
 * switches the module to HCI mode and is the host itself:
 *
 *   USB     the HCI device (05ac:8204): commands on the control pipe, events
 *           on the interrupt pipe, ACL data on the bulk pipes.
 *   HCI     reset, the link keys stored in the module (paired from Mac OS X),
 *           page scan on so devices reconnect when switched on or clicked,
 *           each paired device paged once at startup.
 *   L2CAP   just what HID needs: connect, configure, disconnect, echo, info.
 *   HID     the boot protocol; mouse reports move the pointer through the
 *           Cursor Device Manager straight from the USB completion.
 *
 * Everything after startup runs in the USB completion routines: HCI events,
 * ACL data, the commands and data they answer with. OS 9 gives applications
 * no time while it tracks the mouse (a menu, a drag), and a host that needs
 * task time then can neither take a device that calls nor see a button come
 * up. The main loop only starts things, makes pointer devices, and writes the
 * log file; what it changes it changes through CallSecondaryInterruptHandler2,
 * which runs after any completion in progress, never during one.
 *
 * Status and a log for the harness: Gestalt 'btLg' -> BtLog (peek it); the
 * log is also appended to "os9lives Bluetooth Log" in the Preferences folder,
 * so it outlives a crash.
 */
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <AppleEvents.h>
#include <CursorDevices.h>
#include <Events.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <NameRegistry.h>
#include <OSUtils.h>
#include <Processes.h>
#include <Notification.h>
#include <Script.h>
#include <TextUtils.h>
#include <USB.h>
#include "sbc.h"
#include <Power.h>
#include <DriverServices.h>
#include <Files.h>
#include <Timer.h>
#include <Components.h>
#include <Sound.h>
#include <CodeFragments.h>
#include "../common/handoff.h"
#include "../btpan/btpan.h"
#include "btsettings.h"
#include <LowMem.h>
#include <Folders.h>
#include <Resources.h>
#include <Devices.h>
#include <DriverServices.h>

/* ------------------------------------------------------------------ log */

enum { kLogSize = 12000 };
typedef struct {
	uint32_t magic;             /* 'btLg' */
	uint32_t version;           /* 1 */
	uint32_t len;               /* bytes of text, wraps to 0 when full */
	uint32_t wraps;
	char     text[kLogSize];
} BtLog;
static BtLog *gLog;
static char gPend[4096];            /* not yet in the log file */
static volatile uint32_t gPendLen;

static void Log(const char *fmt, ...) {
	char line[200];
	va_list ap;
	int n;
	unsigned long t = TickCount();
	if (!gLog) return;
	n = snprintf(line, sizeof(line), "%6lu.%lu ", t / 60, (t % 60) / 6);
	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
	line[n++] = '\n';
	if (gLog->len + n > kLogSize) { gLog->len = 0; gLog->wraps++; }
	memcpy(gLog->text + gLog->len, line, n);
	gLog->len += n;
	if (gPendLen + n <= sizeof(gPend)) { memcpy(gPend + gPendLen, line, n); gPendLen += n; }
}

static void LogHex(const char *what, const uint8_t *b, unsigned n) {
	char s[160];
	unsigned i, k = 0;
	for (i = 0; i < n && k + 4 < sizeof(s); i++) k += snprintf(s + k, sizeof(s) - k, " %02x", b[i]);
	Log("%s%s%s", what, s, n * 3 + 4 > sizeof(s) ? " ..." : "");
}

static void LogInit(void) {
	long v;
	if (Gestalt('btLg', &v) == noErr && v) gLog = (BtLog *)v;
	else {
		gLog = (BtLog *)NewPtrSysClear(sizeof(BtLog));
		if (gLog && NewGestaltValue('btLg', (long)gLog) != noErr) { DisposePtr((Ptr)gLog); gLog = NULL; }
	}
	if (gLog) { gLog->magic = 'btLg'; gLog->version = 1; }
}

/* ---- text: Mac OS Roman (what OS 9 shows) <-> UTF-8 (what Bluetooth
 * sends). Characters 0x80..0xFF of Mac OS Roman, as Unicode (generated from
 * Python's mac_roman codec). */
static const uint16_t kRoman[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
	0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

/* Mac OS Roman C string -> UTF-8, at most n-1 bytes and a 0. */
static void RomanToUtf8(const char *in, uint8_t *out, unsigned n) {
	unsigned k = 0;
	for (; *in && k + 1 < n; in++) {
		uint8_t c = (uint8_t)*in;
		uint16_t u = c < 0x80 ? c : kRoman[c - 0x80];
		if (u < 0x80) out[k++] = (uint8_t)u;
		else if (u < 0x800) { if (k + 3 > n) break; out[k++] = (uint8_t)(0xC0 | u >> 6); out[k++] = (uint8_t)(0x80 | (u & 0x3F)); }
		else { if (k + 4 > n) break; out[k++] = (uint8_t)(0xE0 | u >> 12); out[k++] = (uint8_t)(0x80 | (u >> 6 & 0x3F)); out[k++] = (uint8_t)(0x80 | (u & 0x3F)); }
	}
	out[k] = 0;
}

/* UTF-8 (a device's name) -> Mac OS Roman C string; what Roman lacks is '?'. */
static void Utf8ToRoman(const uint8_t *in, unsigned len, char *out, unsigned n) {
	unsigned i = 0, k = 0;
	while (i < len && in[i] && k + 1 < n) {
		uint32_t u = in[i];
		int more = u < 0x80 ? 0 : u < 0xE0 ? 1 : u < 0xF0 ? 2 : 3;
		if (more) u &= 0x3F >> more;
		i++;
		while (more-- && i < len) u = u << 6 | (in[i++] & 0x3F);
		if (u < 0x80) out[k++] = (char)u;
		else {
			int c;
			for (c = 0; c < 128 && kRoman[c] != u; c++) ;
			out[k++] = c < 128 ? (char)(0x80 + c) : '?';
		}
	}
	out[k] = 0;
}

/* ------------------------------------------------------- control block */

#include "btctl.h"
#include "../btmic/btmic.h"

static BtCtl *gCtl;

static void CtlInit(void) {
	long v;
	if (Gestalt('btCt', &v) == noErr && v) {
		gCtl = (BtCtl *)v;
		/* Left by an older host, smaller than this one's: a new block, the
		 * old one's fields carried over (the old block is left, as the strip
		 * may hold it this moment). */
		if ((unsigned long)GetPtrSize((Ptr)gCtl) < sizeof(BtCtl)) {
			BtCtl *n = (BtCtl *)NewPtrSysClear(sizeof(BtCtl));
			if (n) {
				BlockMoveData(gCtl, n, GetPtrSize((Ptr)gCtl));
				if (ReplaceGestaltValue('btCt', (long)n) == noErr) gCtl = n;
				else DisposePtr((Ptr)n);
			}
			if ((unsigned long)GetPtrSize((Ptr)gCtl) < sizeof(BtCtl)) gCtl = NULL;    /* never write past it */
		}
	} else {
		gCtl = (BtCtl *)NewPtrSysClear(sizeof(BtCtl));
		if (gCtl && NewGestaltValue('btCt', (long)gCtl) != noErr) { DisposePtr((Ptr)gCtl); gCtl = NULL; }
		if (gCtl) gCtl->remoteWake = 1;
	}
	if (gCtl) { gCtl->magic = 'btCt'; gCtl->version = 6; gCtl->running = 1; }
}

/* ------------------------------------------------------------------ USB */

static uint16_t le16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put16be(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t get16be(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put32le(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void put32be(uint8_t *p, uint32_t v) { put16be(p, (uint16_t)(v >> 16)); put16be(p + 2, (uint16_t)v); }

static void Done(USBPB *pb) { pb->usbRefcon = 1; }

static void InitPB(USBPB *pb, USBReference ref) {
	memset(pb, 0, sizeof(*pb));
	pb->pbLength = sizeof(*pb);
	pb->pbVersion = kUSBCurrentPBVersion;
	pb->usbReference = ref;
	pb->usbCompletion = (USBCompletion)Done;
}

/* An asynchronous call run to completion at task time; 1 = still pending. */
static OSStatus Run(OSStatus (*fn)(USBPB *), USBPB *pb, unsigned long ticks) {
	EventRecord ev;
	unsigned long end = TickCount() + ticks;
	OSStatus err;
	pb->usbRefcon = 0;
	err = fn(pb);
	if (err < 0) return err;
	while (pb->usbRefcon == 0 && (long)(TickCount() - end) < 0) (void)WaitNextEvent(0, &ev, 1, NULL);
	return pb->usbRefcon ? pb->usbStatus : 1;
}

static void Pause(unsigned long ticks);

static int Descriptor(USBDeviceRef ref, USBDeviceDescriptor *dd) {
	memset(dd, 0, sizeof(*dd));
	return USBGetDeviceDescriptor(&ref, dd, sizeof(*dd)) == noErr && dd->descType == 1;
}

/* The module in proxy mode, a live reference (see src/btconnect). */
static int FindProxy(USBDeviceRef *out) {
	USBDeviceRef ref = 0;
	CFragConnectionID conn;
	USBDeviceDescriptor dd;
	int n = 0;
	while (USBGetNextDeviceByClass(&ref, &conn, kUSBAnyClass, kUSBAnySubClass, kUSBAnyProtocol) == noErr && n++ < 64) {
		CFragConnectionID c = 0;
		USBDeviceRef r = ref;
		if (Descriptor(ref, &dd) && le16(dd.vendor) == 0x05ac && le16(dd.product) == 0x1000 &&
		    USBGetDriverConnectionID(&r, &c) == noErr && c != 0) { *out = ref; return 1; }
	}
	return 0;
}

/* The module in HCI mode: no driver takes it, so it is found in the Name Registry. */
static int FindHci(USBDeviceRef *out) {
	RegEntryID e;
	UInt32 ref = 0;
	RegPropertyValueSize sz = sizeof(ref);
	USBDeviceDescriptor dd;
	int ok = 0;
	RegistryEntryIDInit(&e);
	if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:usb:hub:interface", &e) == noErr &&
	    RegistryPropertyGet(&e, "deviceRef", &ref, &sz) == noErr && ref &&
	    Descriptor((USBDeviceRef)ref, &dd) && le16(dd.vendor) == 0x05ac && (le16(dd.product) & 0xff00) == 0x8200) {
		*out = (USBDeviceRef)ref;
		ok = 1;
	}
	RegistryEntryIDDispose(&e);
	return ok;
}

/* Software Update's "look for the software on the Internet?" for the HCI
 * device, which no driver takes: answered Cancel while we start. */
static void CancelLocatorQuestion(void) {
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	EvQElPtr q = NULL;
	memset(&info, 0, sizeof(info));
	info.processInfoLength = sizeof(info);
	if (GetFrontProcess(&psn) != noErr || GetProcessInformation(&psn, &info) != noErr) return;
	if (info.processSignature != 'swup') return;
	if (PPostEvent(keyDown, (0x2FUL << 8) | '.', &q) == noErr && q) q->evtQModifiers = cmdKey;
	q = NULL;
	if (PPostEvent(keyUp, (0x2FUL << 8) | '.', &q) == noErr && q) q->evtQModifiers = cmdKey;
	Log("cancelled Software Update's question");
}

static unsigned long gCancelUntil;

static void Pause(unsigned long ticks) {
	EventRecord ev;
	unsigned long end = TickCount() + ticks;
	while ((long)(TickCount() - end) < 0) {
		(void)WaitNextEvent(0, &ev, 6, NULL);
		if ((long)(TickCount() - gCancelUntil) < 0) CancelLocatorQuestion();
	}
}

static volatile int gQuitting;    /* completions end without queueing more */
static USBDeviceRef gDev;
static USBInterfaceRef gIf;
static USBPipeRef gEvPipe, gAclIn, gAclOut;
static uint16_t gEvMax = 16;

/* The module's configuration, interfaces and endpoints, to the log: the
 * voice (SCO) endpoints are isochronous ones in interface 1's alternate
 * settings. */
static void LogConfig(USBDeviceRef dev) {
	static USBPB pb;
	static uint8_t buf[512];
	unsigned i, n;
	InitPB(&pb, dev);
	pb.usb.cntl.BMRequestType = 0x80; pb.usb.cntl.BRequest = 6;
	pb.usb.cntl.WValue = 0x0200; pb.usb.cntl.WIndex = 0;
	pb.usbReqCount = sizeof(buf); pb.usbBuffer = buf;
	if (Run(USBDeviceRequest, &pb, 120) != noErr) { Log("configuration descriptor: not read"); return; }
	n = pb.usbActCount;
	Log("configuration descriptor: %u bytes", n);
	for (i = 0; i + 2 <= n && buf[i] >= 2; i += buf[i]) {
		const uint8_t *q = buf + i;
		if (q[1] == 4 && q[0] >= 9)
			Log("  interface %u alt %u: class %02x/%02x/%02x, %u endpoints", q[2], q[3], q[5], q[6], q[7], q[4]);
		else if (q[1] == 5 && q[0] >= 7)
			Log("    endpoint %02x: %s, max %u, interval %u", q[2],
			    (q[3] & 3) == 1 ? "isochronous" : (q[3] & 3) == 2 ? "bulk" : (q[3] & 3) == 3 ? "interrupt" : "control",
			    q[4] | q[5] << 8, q[6]);
	}
}

/* The voice pipes (voice.inc): interface 1, alternate 2 = one 16-bit voice
 * channel, 17 bytes a frame. The USB Manager takes the alternate setting in
 * usbOther of USBConfigureInterface; the module needs SET_INTERFACE too. */
static USBInterfaceRef gVoiceIf;
static USBPipeRef gScoIn, gScoOut;
static void ProbeVoice(void) {
	static USBPB pb;
	OSStatus err;
	int alt;
	InitPB(&pb, gDev); pb.usb.cntl.WIndex = 1;
	if ((err = Run(USBNewInterfaceRef, &pb, 120)) != noErr) { Log("voice: NewInterfaceRef %ld", (long)err); return; }
	gVoiceIf = pb.usbReference;
	for (alt = 2; alt >= 1; alt--) {
		InitPB(&pb, gVoiceIf); pb.usbOther = (UInt8)alt;
		err = Run(USBConfigureInterface, &pb, 120);
		Log("voice: ConfigureInterface usbOther=%d: %ld", alt, (long)err);
		if (err != noErr) continue;
		InitPB(&pb, gVoiceIf); pb.usbFlags = kUSBIn; pb.usbClassType = kUSBIsoc;
		err = Run(USBFindNextPipe, &pb, 120);
		Log("voice: isoc in pipe: %ld, max %u", (long)err, pb.usb.cntl.WValue);
		if (err == noErr) gScoIn = pb.usbReference;
		InitPB(&pb, gVoiceIf); pb.usbFlags = kUSBOut; pb.usbClassType = kUSBIsoc;
		err = Run(USBFindNextPipe, &pb, 120);
		Log("voice: isoc out pipe: %ld, max %u", (long)err, pb.usb.cntl.WValue);
		if (err == noErr) gScoOut = pb.usbReference;
		if (gScoIn) break;
	}
	if (!gScoIn || !gScoOut) { Log("voice: no voice pipes; headsets will not work"); return; }
	/* USBConfigureInterface sets up our side only: the module stays in
	 * alternate 0 (no voice) until told by SET_INTERFACE. */
	InitPB(&pb, gDev);
	pb.usb.cntl.BMRequestType = 0x01; pb.usb.cntl.BRequest = 11;
	pb.usb.cntl.WValue = (USBRqValue)alt; pb.usb.cntl.WIndex = 1;
	err = Run(USBDeviceRequest, &pb, 120);
	Log("voice: module set to alternate %d: %ld", alt, (long)err);
}

static OSStatus OpenHci(void) {
	static USBPB pb;
	USBDeviceRef dev;
	OSStatus err;
	int i;
	if (!FindHci(&dev)) {
		if (!FindProxy(&dev)) { Log("no Bluetooth module"); return -1; }
		gCancelUntil = TickCount() + 40 * 60;
		InitPB(&pb, dev);
		pb.usb.cntl.BMRequestType = 0x40;       /* vendor: switch to HCI (hid2hci --method=csr) */
		(void)Run(USBDeviceRequest, &pb, 120);
		for (i = 0; i < 20 && !FindHci(&dev); i++) Pause(30);
		if (i == 20) { Log("the module did not switch to HCI mode"); return -2; }
		Log("module switched to HCI mode");
	}
	gDev = dev;
	LogConfig(dev);
	InitPB(&pb, dev);
	pb.usbClassType = 0xE0; pb.usbOther = 0xFF;
	if ((err = Run(USBFindNextInterface, &pb, 120)) != noErr) { Log("FindNextInterface %ld", (long)err); return err; }
	{
		UInt16 cfg = pb.usb.cntl.WValue, ifn = pb.usb.cntl.WIndex;
		InitPB(&pb, dev); pb.usb.cntl.WValue = cfg;
		if ((err = Run(USBSetConfiguration, &pb, 120)) != noErr) { Log("SetConfiguration %ld", (long)err); return err; }
		InitPB(&pb, dev); pb.usb.cntl.WIndex = ifn;
		if ((err = Run(USBNewInterfaceRef, &pb, 120)) != noErr) { Log("NewInterfaceRef %ld", (long)err); return err; }
		gIf = pb.usbReference;
	}
	InitPB(&pb, gIf);
	if ((err = Run(USBConfigureInterface, &pb, 120)) != noErr) { Log("ConfigureInterface %ld", (long)err); return err; }
	InitPB(&pb, gIf); pb.usbFlags = kUSBIn; pb.usbClassType = kUSBInterrupt;
	if ((err = Run(USBFindNextPipe, &pb, 120)) != noErr) { Log("no event pipe %ld", (long)err); return err; }
	gEvPipe = pb.usbReference;
	if (pb.usb.cntl.WValue && pb.usb.cntl.WValue <= 64) gEvMax = pb.usb.cntl.WValue;
	InitPB(&pb, gIf); pb.usbFlags = kUSBIn; pb.usbClassType = kUSBBulk;
	if ((err = Run(USBFindNextPipe, &pb, 120)) != noErr) { Log("no ACL in pipe %ld", (long)err); return err; }
	gAclIn = pb.usbReference;
	InitPB(&pb, gIf); pb.usbFlags = kUSBOut; pb.usbClassType = kUSBBulk;
	if ((err = Run(USBFindNextPipe, &pb, 120)) != noErr) { Log("no ACL out pipe %ld", (long)err); return err; }
	gAclOut = pb.usbReference;
	Log("HCI device %08lx: event pipe (max %u), ACL in, ACL out", (unsigned long)gDev, gEvMax);
	ProbeVoice();
	return noErr;
}

/* ---- events: an interrupt read always queued; the completion appends to a
 * ring that the main loop takes whole events from. */
enum { kEvRing = 4096 };
static uint8_t gEvRing[kEvRing];
static volatile uint32_t gEvHead, gEvTail;     /* written by completion / main loop */
static USBPB gEvPB;
static uint8_t gEvPkt[64];
static volatile int gEvDead;

static void EvRead(void);
static uint32_t TakeEvent(uint8_t *out);
static void Event(const uint8_t *e, uint32_t n);
static void EvDone(USBPB *pb) {
	static uint8_t e[260];
	uint32_t i, n;
	if (pb->usbStatus == noErr) {
		for (i = 0; i < pb->usbActCount; i++) {
			uint32_t h = gEvHead;
			if (((h + 1) % kEvRing) == gEvTail) break;     /* full: drop */
			gEvRing[h] = gEvPkt[i];
			gEvHead = (h + 1) % kEvRing;
		}
		while ((n = TakeEvent(e)) != 0) Event(e, n);
		if (!gQuitting) EvRead();
	} else if (!gQuitting) gEvDead = 1;
}
static void EvRead(void) {
	InitPB(&gEvPB, gEvPipe);
	gEvPB.usbCompletion = (USBCompletion)EvDone;
	gEvPB.usbBuffer = gEvPkt;
	gEvPB.usbReqCount = gEvMax;
	if (USBIntRead(&gEvPB) < 0) gEvDead = 1;
}
static uint32_t EvAvail(void) { return (gEvHead + kEvRing - gEvTail) % kEvRing; }
static uint8_t EvAt(uint32_t i) { return gEvRing[(gEvTail + i) % kEvRing]; }

/* One whole event (code, length, parameters) into out; its size, or 0. */
static uint32_t TakeEvent(uint8_t *out) {
	uint32_t n, i;
	if (EvAvail() < 2) return 0;
	n = 2u + EvAt(1);
	if (EvAvail() < n) return 0;
	for (i = 0; i < n; i++) out[i] = EvAt(i);
	gEvTail = (gEvTail + n) % kEvRing;
	return n;
}

/* ---- commands: sent at task time, one at a time (the module takes one). */
static uint8_t gCmdQ[16][260];
static int gCmdN;
static volatile int gCmdBusy;       /* sent, its Command Complete / Status not yet here */
static volatile int gCtlBusy;       /* the control request itself still in flight */
static USBPB gCmdPB;
static uint8_t gSending[260];

static void CmdPump(void);
static void CmdSent(USBPB *pb) {
	gCtlBusy = 0;
	if (pb->usbStatus != noErr) { Log("command %04x not sent (%ld)", get16(gSending), (long)pb->usbStatus); gCmdBusy = 0; }
	CmdPump();
}

static void CmdPump(void) {
	if (gCmdBusy || gCtlBusy || gCmdN == 0 || gQuitting) return;
	memcpy(gSending, gCmdQ[0], 3u + gCmdQ[0][2]);
	memmove(gCmdQ[0], gCmdQ[1], (size_t)(gCmdN - 1) * sizeof(gCmdQ[0]));
	gCmdN--;
	InitPB(&gCmdPB, gDev);
	gCmdPB.usbCompletion = (USBCompletion)CmdSent;
	gCmdPB.usb.cntl.BMRequestType = 0x20;   /* class, device: an HCI command */
	gCmdPB.usbBuffer = gSending;
	gCmdPB.usbReqCount = 3u + gSending[2];
	gCtlBusy = gCmdBusy = 1;
	if (USBDeviceRequest(&gCmdPB) < 0) { gCtlBusy = gCmdBusy = 0; Log("command %04x refused", get16(gSending)); }
}

static void Cmd(uint16_t op, const void *par, uint8_t n) {
	uint8_t *b;
	if (gCmdN == 16) { Log("command queue full: %04x dropped", op); return; }
	b = gCmdQ[gCmdN++];
	put16(b, op); b[2] = n;
	if (n) memcpy(b + 3, par, n);
	CmdPump();
}

/* ------------------------------------------------------------- devices */

enum { kMaxDev = 8 };
enum { kIdle, kPaging, kConnected, kReady };
typedef struct {
	uint8_t  addr[6];                   /* little-endian, as HCI has it */
	uint8_t  key[16];
	int      haveKey;
	int      state;
	uint16_t handle;
	int      weInitiated;
	uint16_t ctlLocal, ctlRemote, intLocal, intRemote;
	uint8_t  ctlCfg, intCfg;            /* bit 0: theirs accepted, bit 1: ours accepted */
	int      hidReady;
	CursorDevicePtr cdm;
	uint8_t  buttons;
	uint32_t reports;
	int      pairing;                   /* being paired now: answer the PIN */
	char     pin[8];                    /* the PIN for it: "0000", or digits shown to type on it */
	int      temp;                      /* key for this run only: not saved */
	int      isMouse;                   /* has sent a mouse report: wants a pointer device */
	int      sniff;                     /* the link is in sniff mode */
	uint8_t  kbMods, kbKeys[6];         /* keyboard: the last report */
	int      inFlight;                  /* ACL packets in the module, not completed */
	int      wantAudio;                 /* paged to be headphones: AVDTP, not HID */
	int      forgotten;                 /* unpaired by the user: not listed until paired again */
	int      moduleKey;                 /* the module's own store has a key for it */
	uint16_t avSigLocal, avSigRemote, avMedLocal, avMedRemote, avMtu;
	int      wantPan;                   /* paged for networking: BNEP, not HID */
	uint16_t panLocal, panRemote;       /* the BNEP channel (PSM 15) */
	uint8_t  panCfg, panSetup;
	uint16_t rfLocal, rfRemote;         /* RFCOMM (PSM 3): serial port, file exchange */
	uint8_t  rfCfg, rfInit, rfMux;      /* rfInit: we started the RFCOMM session */
	uint16_t rfTxMtu;                   /* their L2CAP MTU on it */
	uint16_t sdpLocal, sdpRemote;       /* SDP (PSM 1): they ask what we offer */
	uint8_t  sdpCfg;
	uint8_t  sdpClient, sdpAsked;       /* we opened SDP to find their serial port */
	uint8_t  wantSer, serCh, rfSabm0;   /* dialing their serial port: its channel */
	uint8_t  dialSend;                  /* the dial is to send a file (Object Push) */
	uint8_t  dialVoice;                 /* the dial is to a headset (voice.inc) */
	uint8_t  encrypted;                 /* the link is encrypted (so authenticated) */
	uint8_t  dialRetried;               /* the dial lost its link once already */
	uint16_t rxLen, rxWant, rxCid;      /* an L2CAP packet longer than one ACL packet */
	uint8_t  rx[1700];
	uint8_t  avSigCfg, avMedCfg;
	uint16_t avcLocal, avcRemote;       /* AVCTP (PSM 23): their remote control buttons (avrcp.inc) */
	uint8_t  avcCfg;
	uint8_t  avTheirs;                  /* the headphones set the stream up (configured, opened): started by us on a sound */
	char     name[32];
	uint8_t  cod[3];                    /* class of device, once seen (0: not yet) */
	int      isKeyboard;                /* has sent a keyboard report */
} Dev;
static Dev gDevs[kMaxDev];
static int gPower = 1;                  /* Bluetooth on (the panel's setting) */
static volatile int gSettingsDirty;
static uint8_t gPanSaved[6];     /* the network access point as the settings file has it */
static uint8_t gMeSaved[6];      /* the module's address as the settings file has it */
static uint8_t gSerSaved[6];     /* the serial port's device as the settings file has it */
static uint8_t gVoiceSaved[6];   /* the sound input headset, likewise */
static int gNDev;
static uint16_t gNextCid = 0x40;
static uint8_t gSigId = 1;

static Dev *DevByAddr(const uint8_t *a, int add) {
	int i;
	for (i = 0; i < gNDev; i++) if (!memcmp(gDevs[i].addr, a, 6)) return &gDevs[i];
	if (!add || gNDev == kMaxDev) return NULL;
	memset(&gDevs[gNDev], 0, sizeof(Dev));
	memcpy(gDevs[gNDev].addr, a, 6);
	return &gDevs[gNDev++];
}
static Dev *DevByHandle(uint16_t h) {
	int i;
	for (i = 0; i < gNDev; i++) if (gDevs[i].state >= kConnected && gDevs[i].handle == h) return &gDevs[i];
	return NULL;
}

/* ---- ACL out: a queue of ACL packets, each write started by the last
 * one's completion, no more in the module than it has buffers for (HCI flow
 * control: Number Of Completed Packets gives them back). An L2CAP PDU
 * longer than the module's ACL packets goes as a start and continuations. */
enum { kOutSlots = 64, kOutMax = 1028 };
static uint8_t gOut[kOutSlots][kOutMax];
static uint16_t gOutLen[kOutSlots];
static uint32_t gOutHead, gOutTail;
static volatile int gOutBusy;
static USBPB gAclOutPB;
static uint16_t gAclMax = 192;          /* module's ACL data length, from Read Buffer Size */
static int gAclCredits = 8;
static uint32_t gAclSentN, gAclDoneN;

static uint32_t gWrT0, gWrSum, gWrMax, gWrN;    /* bulk write times, timebase ticks, for the log */
static void AclPump(void);
static void AclSent(USBPB *pb) {
	uint32_t t;
	__asm__ volatile ("mftb %0" : "=r"(t));
	t -= gWrT0; gWrSum += t; gWrN++; if (t > gWrMax) gWrMax = t;
	if (pb->usbStatus != noErr) Log("ACL write failed (%ld)", (long)pb->usbStatus);
	gOutTail = (gOutTail + 1) % kOutSlots;
	gOutBusy = 0;
	AclPump();
}
static uint32_t gAclDropped;
static void AclPump(void) {
	Dev *d;
	if (gOutBusy || gQuitting || gAclCredits <= 0) return;
	/* Packets queued for a link that has since gone: the module drops data
	 * for a handle it no longer has and never says so, so each one written
	 * would cost a buffer for good (a link lost mid-stream used them all). */
	while (gOutHead != gOutTail && (d = DevByHandle(get16(gOut[gOutTail]) & 0x0FFF)) == NULL) {
		gOutTail = (gOutTail + 1) % kOutSlots;
		gAclDropped++;
	}
	if (gOutHead == gOutTail) return;
	InitPB(&gAclOutPB, gAclOut);
	gAclOutPB.usbCompletion = (USBCompletion)AclSent;
	gAclOutPB.usbBuffer = gOut[gOutTail];
	gAclOutPB.usbReqCount = gOutLen[gOutTail];
	gOutBusy = 1;
	gAclCredits--;
	gAclSentN++;
	d->inFlight++;
	__asm__ volatile ("mftb %0" : "=r"(gWrT0));
	if (USBBulkWrite(&gAclOutPB) < 0) { gOutBusy = 0; gOutTail = (gOutTail + 1) % kOutSlots; gAclCredits++; Log("ACL write refused"); }
}

static uint32_t AclRoom(void) { return (gOutTail + kOutSlots - gOutHead - 1) % kOutSlots; }

static uint16_t AclFrag(void);
static int AclSend(uint16_t handle, uint16_t cid, const uint8_t *p, uint16_t n) {
	uint16_t max = AclFrag();
	uint32_t total = n + 4u, done = 0, frags = (total + max - 1) / max;
	if (frags > AclRoom()) { Log("ACL out full: dropped"); return 0; }
	while (done < total) {
		uint8_t *b = gOut[gOutHead];
		uint32_t len = total - done, k;
		if (len > max) len = max;
		put16(b, (uint16_t)(handle | (done ? 0x1000 : 0x2000)));   /* continuation / start */
		put16(b + 2, (uint16_t)len);
		for (k = 0; k < len; k++) {
			uint32_t at = done + k;      /* the L2CAP header (length, channel), then the payload */
			b[4 + k] = at == 0 ? (uint8_t)n : at == 1 ? (uint8_t)(n >> 8) : at == 2 ? (uint8_t)cid :
			           at == 3 ? (uint8_t)(cid >> 8) : p[at - 4];
		}
		gOutLen[gOutHead] = (uint16_t)(len + 4);
		gOutHead = (gOutHead + 1) % kOutSlots;
		done += len;
	}
	AclPump();
	return 1;
}

static const char *AddrStr(const uint8_t *a) {
	static char s[4][18];
	static int k;
	k = (k + 1) & 3;
	snprintf(s[k], 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
	return s[k];
}

/* ----------------------------------------------------------------- HID */

/* ---- keyboards: HID boot reports to Mac key codes, Mac OS's key map and
 * key events, as a keyboard driver gives them. Runs in the completion. */
static const uint8_t kUsageToMac[0x68] = {
	/* 00 */ 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25,
	/* 10 */ 0x2E, 0x2D, 0x1F, 0x23, 0x0C, 0x0F, 0x01, 0x11, 0x20, 0x09, 0x0D, 0x07, 0x10, 0x06, 0x12, 0x13,
	/* 20 */ 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D, 0x24, 0x35, 0x33, 0x30, 0x31, 0x1B, 0x18, 0x21,
	/* 30 */ 0x1E, 0x2A, 0x2A, 0x29, 0x27, 0x32, 0x2B, 0x2F, 0x2C, 0x39, 0x7A, 0x78, 0x63, 0x76, 0x60, 0x61,
	/* 40 */ 0x62, 0x64, 0x65, 0x6D, 0x67, 0x6F, 0x69, 0x6B, 0x71, 0x72, 0x73, 0x74, 0x75, 0x77, 0x79, 0x7C,
	/* 50 */ 0x7B, 0x7D, 0x7E, 0x47, 0x4B, 0x43, 0x4E, 0x45, 0x4C, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
	/* 60 */ 0x5B, 0x5C, 0x52, 0x41, 0x0A, 0xFF, 0xFF, 0x51
};
/* Report modifier bits 0-7: left control, shift, option, command, then right. */
static const uint8_t kModKey[8] = { 0x3B, 0x38, 0x3A, 0x37, 0x3E, 0x3C, 0x3D, 0x37 };
static const uint16_t kModBit[8] = { controlKey, shiftKey, optionKey, cmdKey, controlKey, shiftKey, optionKey, cmdKey };
static Ptr gKCHR;                   /* the keyboard layout, looked up at task time */
static uint32_t gKbState;
static int gCapsLock;

static void KeyMapSet(uint8_t k, int down) {
	volatile uint8_t *km = (volatile uint8_t *)0x174;   /* KeyMap */
	if (down) km[k >> 3] |= (uint8_t)(1 << (k & 7));
	else km[k >> 3] &= (uint8_t)~(1 << (k & 7));
}

static uint16_t KbModifiers(uint8_t mods) {
	uint16_t m = 0;
	int i;
	for (i = 0; i < 8; i++) if (mods & (1 << i)) m |= kModBit[i];
	if (gCapsLock) m |= alphaLock;
	return m;
}

static void KeyEvent(uint8_t k, int down, uint8_t mods) {
	uint16_t m = KbModifiers(mods);
	uint32_t ch = 0, msg;
	EvQElPtr q = NULL;
	KeyMapSet(k, down);
	if (gKCHR) ch = KeyTranslate(gKCHR, (uint16_t)(k | (down ? 0 : 0x80) | (m & 0xFF00)), &gKbState) & 0xFF;
	msg = ((uint32_t)k << 8) | ch;
	if (PPostEvent(down ? keyDown : keyUp, (long)msg, &q) == noErr && q) q->evtQModifiers = m;
	/* Auto-repeat, which the Event Manager does for any keyboard from
	 * KeyLast (a word: key code << 8 | character), KeyTime, KeyRepTime. */
	if (down) {
		*(volatile uint16_t *)0x184 = (uint16_t)msg;     /* KeyLast */
		*(volatile uint32_t *)0x186 = TickCount();       /* KeyTime */
		*(volatile uint32_t *)0x18A = TickCount();       /* KeyRepTime */
	} else if ((*(volatile uint16_t *)0x184 >> 8 & 0x7F) == k) *(volatile uint16_t *)0x184 = 0;
}

static void KeyboardReport(Dev *d, const uint8_t *r) {
	d->isKeyboard = 1;
	uint8_t mods = r[0];
	const uint8_t *keys = r + 2;
	int i, j;
	for (i = 0; i < 8; i++) {                         /* modifiers */
		uint8_t bit = (uint8_t)(1 << i);
		if ((mods ^ d->kbMods) & bit) KeyMapSet(kModKey[i], (mods & bit) != 0);
	}
	if (keys[0] == 1) return;                         /* phantom: too many keys down */
	for (i = 0; i < 6; i++) {                         /* released */
		uint8_t u = d->kbKeys[i];
		if (u < 4 || u >= sizeof(kUsageToMac) || kUsageToMac[u] == 0xFF) continue;
		for (j = 0; j < 6 && keys[j] != u; j++) ;
		if (j == 6 && u != 0x39) KeyEvent(kUsageToMac[u], 0, mods);
	}
	for (i = 0; i < 6; i++) {                         /* pressed */
		uint8_t u = keys[i];
		if (u < 4 || u >= sizeof(kUsageToMac) || kUsageToMac[u] == 0xFF) continue;
		for (j = 0; j < 6 && d->kbKeys[j] != u; j++) ;
		if (j < 6) continue;
		if (u == 0x39) {                              /* caps lock latches, as on a Mac keyboard */
			gCapsLock = !gCapsLock;
			KeyMapSet(0x39, gCapsLock);
			continue;
		}
		KeyEvent(kUsageToMac[u], 1, mods);
	}
	d->kbMods = mods;
	memcpy(d->kbKeys, keys, 6);
}

static void KeyboardGone(Dev *d) {
	int i;
	for (i = 0; i < 8; i++) if (d->kbMods & (1 << i)) KeyMapSet(kModKey[i], 0);
	for (i = 0; i < 6; i++) {
		uint8_t u = d->kbKeys[i];
		if (u >= 4 && u < sizeof(kUsageToMac) && kUsageToMac[u] != 0xFF && u != 0x39) KeyMapSet(kUsageToMac[u], 0);
	}
	*(volatile uint16_t *)0x184 = 0;                  /* KeyLast: no repeat */
	d->kbMods = 0;
	memset(d->kbKeys, 0, 6);
}

/* From the ACL completion (deferred task time): a report on an interrupt channel. */
static void HidReport(Dev *d, const uint8_t *p, uint16_t n) {
	d->reports++;
	if (n < 2 || p[0] != 0xA1) return;
	if (p[1] == 0x01 && n >= 10) { KeyboardReport(d, p + 2); return; }   /* boot keyboard */
	/* A keyboard with one report and no report id sends this before the
	 * boot protocol we ask for takes hold: the key that woke it. */
	if (n == 9 && (d->isKeyboard || ((d->cod[1] & 0x1F) == 0x05 && (d->cod[0] & 0x40)))) { KeyboardReport(d, p + 1); return; }
	if (p[1] == 0x02) d->isMouse = 1;
	if (p[1] == 0x02 && n >= 5 && d->cdm) {            /* boot mouse: id 2, buttons, dx, dy */
		uint8_t b = p[2] & 7;
		if ((int8_t)p[3] || (int8_t)p[4]) CursorDeviceMove(d->cdm, (int8_t)p[3], (int8_t)p[4]);
		if (b && !d->buttons) CursorDeviceButtonDown(d->cdm);
		else if (!b && d->buttons) CursorDeviceButtonUp(d->cdm);
		d->buttons = b;
	}
}

static void PairResult(Dev *d, int ok);
static OSStatus SihQuiet(void *a, void *b);
static int gQuietOn;
static void HidStart(Dev *d) {
	uint8_t setBoot = 0x70;          /* SET_PROTOCOL, boot */
	d->hidReady = 1;
	if (d->pairing) { d->pairing = 0; PairResult(d, 1); }
	AclSend(d->handle, d->ctlRemote, &setBoot, 1);
	Log("%s: HID channels open, boot protocol asked", AddrStr(d->addr));
	if (gQuietOn) (void)SihQuiet((void *)1, NULL);    /* connected during a sound or network traffic */
}

/* ------------------------------------------------------------ L2CAP */

static void Sig(Dev *d, uint8_t code, uint8_t id, const uint8_t *p, uint16_t n) {
	uint8_t b[64];
	if (n + 4 > sizeof(b)) return;
	b[0] = code; b[1] = id; put16(b + 2, n);
	memcpy(b + 4, p, n);
	AclSend(d->handle, 1, b, n + 4u);
}

static void ConfigReq(Dev *d, uint16_t remoteCid) {
	uint8_t p[8];
	put16(p, remoteCid); put16(p + 2, 0);       /* flags 0, no options */
	if (d->panRemote && remoteCid == d->panRemote) {
		p[4] = 1; p[5] = 2; put16(p + 6, 1691); /* MTU: BNEP's minimum, a whole Ethernet frame */
		Sig(d, 0x04, gSigId++, p, 8);
	} else if (d->rfRemote && remoteCid == d->rfRemote) {
		p[4] = 1; p[5] = 2; put16(p + 6, 1013); /* MTU: RFCOMM frames of up to 990 bytes */
		Sig(d, 0x04, gSigId++, p, 8);
	} else Sig(d, 0x04, gSigId++, p, 4);
}

static void L2Connect(Dev *d, uint16_t psm) {
	uint8_t p[4];
	uint16_t cid = gNextCid++;
	if (psm == 0x11) d->ctlLocal = cid;
	else if (psm == 0x13) d->intLocal = cid;
	else if (psm == 0x0F) d->panLocal = cid;
	else if (psm == 0x01) { d->sdpLocal = cid; d->sdpClient = 1; d->sdpAsked = 0; }
	else if (psm == 0x03) { d->rfLocal = cid; d->rfInit = 1; d->rfTxMtu = 672; d->rfMux = 0; d->rfSabm0 = 0; }
	else if (psm == 0x17) d->avcLocal = cid;
	else if (!d->avSigLocal) d->avSigLocal = cid;           /* AVDTP: signalling first, */
	else d->avMedLocal = cid;                                /* then the media channel */
	put16(p, psm); put16(p + 2, cid);
	Sig(d, 0x02, gSigId++, p, 4);
	Log("%s: L2CAP connect PSM %u (cid %04x)", AddrStr(d->addr), psm, cid);
}

static void AvChannelUp(Dev *d);
static void AvSignal(Dev *d, const uint8_t *p, uint16_t n);
static void AvcRx(Dev *d, const uint8_t *p, uint16_t n);
static uint16_t RemoteFor(Dev *d, uint16_t local) {
	return local == d->ctlLocal ? d->ctlRemote : local == d->intLocal ? d->intRemote :
	       local == d->avSigLocal ? d->avSigRemote : local == d->avMedLocal ? d->avMedRemote :
	       local == d->panLocal ? d->panRemote : local == d->rfLocal ? d->rfRemote :
	       local == d->sdpLocal ? d->sdpRemote : local == d->avcLocal ? d->avcRemote : 0;
}
static void CfgBit(Dev *d, uint16_t local, uint8_t bit) {
	if (!local) return;
	if (local == d->ctlLocal) d->ctlCfg |= bit;
	else if (local == d->intLocal) d->intCfg |= bit;
	else if (local == d->avSigLocal) d->avSigCfg |= bit;
	else if (local == d->avMedLocal) d->avMedCfg |= bit;
	else if (local == d->panLocal) d->panCfg |= bit;
	else if (local == d->rfLocal) d->rfCfg |= bit;
	else if (local == d->sdpLocal) d->sdpCfg |= bit;
	else if (local == d->avcLocal) d->avcCfg |= bit;
}

static void PanChannelUp(Dev *d);
static void RfChannelUp(Dev *d);
static void ChannelUp(Dev *d) {
	RfChannelUp(d);
	AvChannelUp(d);
	PanChannelUp(d);
	/* Only on links we made: a device that called us opens both channels itself. */
	if (d->ctlCfg == 3 && !d->intRemote && d->weInitiated == 1 && !d->intLocal) L2Connect(d, 0x13);
	if (d->ctlCfg == 3 && d->intCfg == 3 && !d->hidReady) HidStart(d);
}

/* ---- A2DP source: AVDTP signalling (PSM 25) and the media channel.
 * We find the headphones' SBC sink, configure it for 44.1 kHz stereo,
 * 16 blocks, 8 subbands, SNR allocation, open it, open the media channel,
 * start it; then the main loop sends RTP packets of SBC frames. We also
 * answer as a source for sinks that drive the setup themselves. */
enum { kAvIdle, kAvConnecting, kAvDiscover, kAvCaps, kAvConfig, kAvOpen, kAvMedia, kAvStart,
       kAvStreaming, kAvFailed,
       kAvReady };                 /* appended: a stream set up and open, not started (the headphones' own, or suspended) */
static volatile int gAvState;
static volatile int gAvSource;            /* 1 the test tone, 2 the Sound Manager */
static volatile int gSbcFresh = 1;        /* start the encoder afresh: a new stream */
static Dev *volatile gAvDev;
static uint8_t gAvSeid, gAvLabel, gAvMaxBp = 53;
static uint8_t gAvSinks[8], gAvSinkN, gAvSinkI;   /* the free audio sinks DISCOVER listed: asked in turn for SBC */
static void AvGone(Dev *d);
static void PanDown(Dev *d, const char *why);
static void PanPump(void);
/* The most data in one ACL packet to the module: its own limit, or less if
 * the control block asks (measuring what goes over the air best). */
static uint16_t AclFrag(void) {
	uint16_t m = gAclMax;
	if (gCtl && gCtl->devFrag >= 27 && gCtl->devFrag < m) m = (uint16_t)gCtl->devFrag;
	return m;
}
static int gPagingBusy, gReady;
static void PageNext(void);

static void AvSend(Dev *d, uint8_t type, uint8_t label, uint8_t sig, const uint8_t *p, uint16_t n) {
	uint8_t b[40];
	if (n + 2u > sizeof(b) || !d->avSigRemote) return;
	b[0] = (uint8_t)((label & 15) << 4 | type); b[1] = sig;
	if (n) memcpy(b + 2, p, n);
	AclSend(d->handle, d->avSigRemote, b, n + 2u);
}
static void AvCmd(Dev *d, uint8_t sig, const uint8_t *p, uint16_t n) { AvSend(d, 0, gAvLabel++, sig, p, n); }
/* Mice and keyboards are kept out of sniff while audio streams or the
 * network is busy (see SihQuiet); either reason is enough. Event or secondary
 * interrupt time. */
static int gQuietAudio, gQuietPan;
static void QuietUpdate(void) {
	int want = gQuietAudio || gQuietPan;
	if (want != gQuietOn) { gQuietOn = want; (void)SihQuiet((void *)(uint32_t)want, NULL); }
}
static OSStatus SihQuietPan(void *a, void *b) { (void)b; gQuietPan = (int)(uint32_t)a; QuietUpdate(); return noErr; }
static void AvSet(int st) {      /* event or secondary interrupt time */
	gAvState = st;
	if (gCtl) gCtl->avState = (uint32_t)st;
	gQuietAudio = st == kAvStreaming;
	QuietUpdate();
}

/* The headphones: the device that last played sound, kept in Preferences
 * ("os9lives Bluetooth Audio") and in the control block (avAddr) so that
 * opening the sound output brings them. */
static volatile int gAudioDirty;
static void SetAudioDev(Dev *d) {
	uint8_t be[6];
	int k;
	if (d->temp) return;                        /* a test key for this run: not remembered */
	for (k = 0; k < 6; k++) be[k] = d->addr[5 - k];
	if (gCtl && memcmp(gCtl->avAddr, be, 6)) { memcpy(gCtl->avAddr, be, 6); gAudioDirty = 1; }
}

static void AvChannelUp(Dev *d) {
	if (d != gAvDev) return;
	if (d->avSigCfg == 3 && gAvState == kAvConnecting && d->weInitiated == 1) {
		AvSet(kAvDiscover);
		AvCmd(d, 0x01, NULL, 0);                       /* DISCOVER */
	}
	if (d->avMedCfg == 3 && d->avTheirs == 2 && (gAvState == kAvIdle || gAvState == kAvFailed)) {
		d->avTheirs = 3;
		AvSet(kAvReady);
		SetAudioDev(d);
		Log("%s: their stream is set up (MTU %u); started when there is sound", AddrStr(d->addr), d->avMtu);
	}
	if (d->avMedCfg == 3 && gAvState == kAvMedia) {
		uint8_t s = (uint8_t)(gAvSeid << 2);
		Log("%s: media channel open (MTU %u); starting", AddrStr(d->addr), d->avMtu);
		AvSet(kAvStart);
		AvCmd(d, 0x07, &s, 1);                         /* START */
	}
}

static void AvGone(Dev *d) {
	if (d != gAvDev) return;
	d->avSigLocal = d->avSigRemote = d->avMedLocal = d->avMedRemote = 0;
	d->avSigCfg = d->avMedCfg = 0;
	d->wantAudio = 0;
	d->avTheirs = 0;
	if (gAvState != kAvFailed) AvSet(kAvIdle);
	Log("%s: audio closed", AddrStr(d->addr));
}

/* The headphones could not be reached (page timeout, the module refused the
 * page, or they refused the audio channel): give up this try, so the next
 * sound (or the pump's retry) calls them again instead of waiting forever. */
static void AvFail(Dev *d, const char *why) {
	if (!d || d != gAvDev || gAvState == kAvIdle || gAvState == kAvFailed || gAvState == kAvStreaming) return;
	/* Close what was opened, or the next try opens a second signalling
	 * channel, which headphones refuse. */
	if (d->avMedRemote) { uint8_t q[4]; put16(q, d->avMedRemote); put16(q + 2, d->avMedLocal); Sig(d, 0x06, gSigId++, q, 4); }
	if (d->avSigRemote) { uint8_t q[4]; put16(q, d->avSigRemote); put16(q + 2, d->avSigLocal); Sig(d, 0x06, gSigId++, q, 4); }
	d->avTheirs = 0;
	d->avSigLocal = d->avSigRemote = d->avMedLocal = d->avMedRemote = 0;
	d->avSigCfg = d->avMedCfg = 0;
	d->wantAudio = 0;
	AvSet(kAvFailed);
	Log("%s: audio: %s", AddrStr(d->addr), why);
}

static void AvSignal(Dev *d, const uint8_t *p, uint16_t n) {
	uint8_t type, label, sig, r[16];
	uint16_t i;
	if (n < 2) return;
	type = p[0] & 3; label = p[0] >> 4; sig = p[1] & 0x3F;
	if (type == 0) {                                    /* their command: we are a source */
		static const uint8_t caps[10] = { 1, 0, 7, 6, 0, 0, 0x22, 0x16, 2, 53 };    /* 44.1 kHz stereo, 16 blocks, 8 subbands, SNR */
		gAvDev = d;
		switch (sig) {
		case 0x01: r[0] = 1 << 2; r[1] = 0 << 4 | 0 << 3; AvSend(d, 2, label, sig, r, 2); break;
		case 0x02: case 0x0C: AvSend(d, 2, label, sig, caps, 10); break;
		case 0x03:                                  /* SET_CONFIGURATION: their sink, our source */
			AvSend(d, 2, label, sig, NULL, 0);
			if (n >= 4) gAvSeid = p[3] >> 2;           /* their endpoint: what START names */
			for (i = 4; i + 1 < n; i += 2u + p[i + 1])
				if (p[i] == 7 && p[i + 1] >= 6 && i + 7 < n) gAvMaxBp = p[i + 7] < 53 ? p[i + 7] : 53;
			d->avTheirs = 1;
			Log("%s: they configured the stream (their endpoint %u, bitpool up to %u)", AddrStr(d->addr), gAvSeid, gAvMaxBp);
			break;
		case 0x06: AvSend(d, 2, label, sig, NULL, 0); if (d->avTheirs) d->avTheirs = 2; break;   /* OPEN: their media channel next */
		case 0x07: AvSend(d, 2, label, sig, NULL, 0); gSbcFresh = 1; AvSet(kAvStreaming); SetAudioDev(d); Log("%s: they started the stream", AddrStr(d->addr)); break;
		case 0x09: AvSend(d, 2, label, sig, NULL, 0); AvSet(d->avMedRemote ? kAvReady : kAvIdle); if (d->avMedRemote) d->avTheirs = 3; Log("%s: they suspended the stream", AddrStr(d->addr)); break;
		case 0x08: case 0x0A: AvSend(d, 2, label, sig, NULL, 0); d->avTheirs = 0; AvSet(kAvIdle); break;
		default:   AvSend(d, 2, label, sig, NULL, 0); break;    /* set config, open, delay report...: yes */
		}
		LogHex("AVDTP their command:", p, n);
		return;
	}
	if (type == 3 || type == 1) {
		LogHex("AVDTP refused:", p, n);
		/* Close the channels: that ends whatever stream was set up on
		 * them, or the next try finds the headphones' endpoint in use. */
		if (gAvState != kAvStreaming && gAvState != kAvIdle && gAvState != kAvFailed) AvFail(d, "they refused a step; channels closed");
		else if (gAvState != kAvStreaming) AvSet(kAvFailed);
		return;
	}
	switch (sig) {
	case 0x01:                                          /* DISCOVER: an audio sink not in use */
		/* Headphones often list other codecs (AAC, aptX...) before SBC:
		 * every free audio sink is asked in turn. */
		gAvSeid = 0; gAvSinkN = gAvSinkI = 0;
		for (i = 2; i + 1 < n && gAvSinkN < sizeof(gAvSinks); i += 2)
			if (!(p[i] & 2) && (p[i + 1] >> 4) == 0 && (p[i + 1] & 8)) gAvSinks[gAvSinkN++] = p[i] >> 2;
		if (d->pairing) { d->pairing = 0; PairResult(d, 1); SetAudioDev(d); }
		if (!gAvSinkN) { LogHex("AVDTP: no free audio sink:", p, n); AvSet(kAvFailed); break; }
		AvSet(kAvCaps);
		gAvSeid = gAvSinks[0];
		r[0] = (uint8_t)(gAvSeid << 2);
		AvCmd(d, 0x02, r, 1);
		break;
	case 0x02: {                                        /* GET_CAPABILITIES: SBC limits */
		int sbc = 0;
		for (i = 2; i + 1 < n; i += 2u + p[i + 1])
			if (p[i] == 7 && p[i + 1] >= 6 && p[i + 3] == 0) {
				const uint8_t *c = p + i + 4;
				sbc = 1;
				if (!(c[0] & 0x20) || !(c[0] & 0x02) || !(c[1] & 0x10) || !(c[1] & 0x04) || !(c[1] & 0x02)) {
					LogHex("AVDTP: sink lacks 44.1 kHz stereo 16/8 SNR:", c, 4); sbc = 0;
				}
				gAvMaxBp = c[3] < 53 ? c[3] : 53;
			}
		if (!sbc && ++gAvSinkI < gAvSinkN) {          /* another codec: the next sink */
			gAvSeid = gAvSinks[gAvSinkI];
			r[0] = (uint8_t)(gAvSeid << 2);
			AvCmd(d, 0x02, r, 1);
			break;
		}
		if (!sbc) { LogHex("AVDTP: no SBC sink; the last answer:", p, n); AvSet(kAvFailed); break; }
		AvSet(kAvConfig);
		r[0] = (uint8_t)(gAvSeid << 2); r[1] = 1 << 2;
		r[2] = 1; r[3] = 0;                             /* media transport */
		r[4] = 7; r[5] = 6; r[6] = 0; r[7] = 0;         /* SBC: */
		r[8] = 0x22; r[9] = 0x16; r[10] = 2; r[11] = gAvMaxBp;   /* SNR allocation, as the encoder makes */
		AvCmd(d, 0x03, r, 12);
		Log("%s: SBC sink %u, bitpool %u", AddrStr(d->addr), gAvSeid, gAvMaxBp);
		break;
	}
	case 0x03:                                          /* SET_CONFIGURATION */
		AvSet(kAvOpen);
		r[0] = (uint8_t)(gAvSeid << 2);
		AvCmd(d, 0x06, r, 1);
		break;
	case 0x06:                                          /* OPEN: now the media channel */
		AvSet(kAvMedia);
		L2Connect(d, 0x19);
		break;
	case 0x07:
		gSbcFresh = 1;
		AvSet(kAvStreaming);
		SetAudioDev(d);
		Log("%s: streaming", AddrStr(d->addr));
		break;
	default:
		LogHex("AVDTP answer:", p, n);
	}
}

static OSStatus SihAvClose(void *a, void *b) {
	Dev *d = gAvDev;
	uint8_t s = (uint8_t)(gAvSeid << 2);
	(void)a; (void)b;
	if (d && gAvState == kAvStreaming && d->avTheirs) { AvCmd(d, 0x09, &s, 1); AvSet(kAvReady); }   /* SUSPEND: their setup stays */
	else if (d && gAvState == kAvStreaming) { AvCmd(d, 0x08, &s, 1); AvSet(kAvIdle); }    /* CLOSE */
	return noErr;
}

static volatile int gKeysDirty;
static OSStatus SihForget(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	/* Not the network access point or the serial port's device any more
	 * (the main loop saves the change), known here or not. */
	if (gCtl && !memcmp(gCtl->panAddr, a, 6)) memset(gCtl->panAddr, 0, 6);
	if (gCtl && !memcmp(gCtl->serAddr, a, 6)) memset(gCtl->serAddr, 0, 6);
	if (gCtl && !memcmp(gCtl->voiceAddr, a, 6)) memset(gCtl->voiceAddr, 0, 6);
	if ((d = DevByAddr(le, 0)) == NULL) { Log("%s: forget: not known", AddrStr(le)); return noErr; }
	if (d->state != kIdle && d->handle) { uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3); }
	if (d == gAvDev) gAvDev = NULL;
	if (gCtl && !memcmp(gCtl->avAddr, a, 6)) { memset(gCtl->avAddr, 0, 6); gAudioDirty = 1; }
	Log("%s: forgotten", AddrStr(le));
	/* The slot stays (completions may hold it); it is hidden and unpaired. */
	d->haveKey = 0; d->temp = 0; d->weInitiated = 3; d->forgotten = 1; d->wantAudio = 0;
	memset(d->name, 0, sizeof(d->name));
	gKeysDirty = 1;
	return noErr;
}

/* The Sound Manager opened our output: bring the headphones (the device
 * last asked for in the control block) if they are not here. */
static OSStatus SihAudio(void *a, void *b);
static OSStatus SihSdevConnect(void *a, void *b) {
	static uint8_t addr[6];
	(void)a; (void)b;
	gAvSource = 2;
	if (!gCtl || gAvState == kAvStreaming || (gAvState != kAvIdle && gAvState != kAvFailed && gAvState != kAvReady)) return noErr;
	memcpy(addr, gCtl->avAddr, 6);
	if (!(addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5])) return noErr;
	return SihAudio(addr, NULL);
}

/* At task time, through Serial: one media packet. */
static OSStatus SihMedia(void *a, void *b) {
	Dev *d = gAvDev;
	if (d && d->avMedRemote && gAvState == kAvStreaming) AclSend(d->handle, d->avMedRemote, (uint8_t *)a, (uint16_t)(uint32_t)b);
	return noErr;
}

/* Connect to a device as its audio source: page it, or on a link already up
 * open AVDTP. */
static OSStatus SihAudio(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if ((d = DevByAddr(le, 0)) == NULL || !d->haveKey) { Log("%s: audio: not paired", AddrStr(le)); AvSet(kAvFailed); return noErr; }
	if (!gPower) { Log("%s: audio: Bluetooth is off", AddrStr(le)); AvSet(kAvFailed); return noErr; }
	if (gAvState == kAvReady && gAvDev == d && d->avSigRemote && d->avMedRemote) {
		uint8_t s = (uint8_t)(gAvSeid << 2);
		AvSet(kAvStart);
		AvCmd(d, 0x07, &s, 1);                         /* START the stream that is set up */
		Log("%s: starting the stream that is set up", AddrStr(le));
		return noErr;
	}
	gAvDev = d;
	d->wantAudio = 1;
	AvSet(kAvConnecting);
	if (d->state != kIdle && d->state != kPaging && d->avSigCfg == 3) {
		/* Signalling already open (they opened it, or a try left it):
		 * set the stream up on it rather than open another. */
		d->weInitiated = 1;
		AvSet(kAvDiscover);
		AvCmd(d, 0x01, NULL, 0);
		Log("%s: setting audio up on the open signalling channel", AddrStr(le));
		return noErr;
	}
	if (d->state == kIdle) {
		/* In turn with any other paging, and not before the module is set
		 * up: a page sent before its reset is lost, and one sent while
		 * another is under way is refused. */
		d->weInitiated = 0;
		Log("%s: connecting for audio%s", AddrStr(le), gReady && !gPagingBusy ? "" : " (after the module's other paging)");
		PageNext();
	} else if (d->state == kPaging) {
		Log("%s: audio: already being paged", AddrStr(le));
	} else {
		d->weInitiated = 1;
		L2Connect(d, 0x19);
		Log("%s: opening audio on the link", AddrStr(le));
	}
	return noErr;
}

/* At task time: one signalling packet (CID 1). */
/* ---- Bluetooth PAN: BNEP (PSM 15) as a PAN user to a network access point,
 * the frames handed to and from the "Bluetooth" Open Transport port through
 * the handoff (Gestalt btPn, src/btpan). Received frames are staged at the
 * level they arrive at, the ACL completion, and the port's deferred task is
 * told; frames to send come from that deferred task into gPanTx, and go out
 * from a secondary interrupt handler, or when the module has room again. */
static BcmHandoff *gPan;                  /* the handoff, made at startup */
static Dev *volatile gPanDev;             /* the access point, once BNEP is set up */
static volatile int gPanUp;
enum { kPanTxSlots = 16 };
static uint8_t gPanTx[kPanTxSlots][1514];
static uint16_t gPanTxLen[kPanTxSlots];
static volatile uint32_t gPanTxHead, gPanTxTail;    /* head: OT's deferred task; tail: ours */
static uint32_t gPanRx, gPanTxN;
static volatile unsigned long gPanBusyT;  /* TickCount of the last frame either way */

static void PanTell(void) {               /* the port's deferred task: link state, frames */
	if (gPan && gPan->notify) gPan->notify(gPan->notifyCtx);
}
static void PanState(uint32_t st) { if (gCtl) gCtl->panState = st; }
static void PanAddrBE(const Dev *d, uint8_t *be) { int k; for (k = 0; k < 6; k++) be[k] = d->addr[5 - k]; }

static void PanChannelUp(Dev *d) {
	static const uint8_t setup[7] = { 0x01, 0x01, 0x02, 0x11, 0x16, 0x11, 0x15 };  /* control: setup, NAP <- PANU */
	if (!d->panLocal || d->panCfg != 3 || d->panSetup) return;
	d->panSetup = 1;
	AclSend(d->handle, d->panRemote, setup, sizeof(setup));
	Log("%s: network channel open; BNEP setup asked", AddrStr(d->addr));
}

static void PanDown(Dev *d, const char *why) {
	int was = gPanDev == d && gPanUp;
	d->panLocal = d->panRemote = 0; d->panCfg = 0; d->panSetup = 0;
	d->wantPan = 0;
	if (gPanDev == d) {
		gPanDev = NULL; gPanUp = 0;
		gPanTxTail = gPanTxHead;              /* unsent frames: gone with the link */
		if (gPan) gPan->linkUp = 0;
		PanTell();
	}
	PanState(was ? kPanOff : kPanFailed);
	Log("%s: network %s: %s", AddrStr(d->addr), was ? "down" : "not connected", why);
}

/* TCP/IP stopped using the Bluetooth port: hang up. The whole link if
 * nothing else uses it, else just the network channel. Secondary interrupt. */
static OSStatus SihPanHangup(void *a, void *b) {
	Dev *d = gPanDev;
	(void)a; (void)b;
	if (!d || !gPanUp) return noErr;
	if (!d->ctlLocal && !d->intLocal && !d->avSigLocal && !d->avMedLocal && d->handle) {
		uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3);
	} else if (d->panRemote) {
		uint8_t p[4]; put16(p, d->panRemote); put16(p + 2, d->panLocal);
		Sig(d, 0x06, gSigId++, p, 4);
	}
	PanDown(d, "TCP/IP no longer uses it");
	return noErr;
}

static void PanControl(Dev *d, const uint8_t *q, uint16_t n) {
	uint8_t r[4];
	if (n < 1) return;
	r[0] = 0x01;
	switch (q[0]) {
	case 0x02:                                      /* setup connection response */
		if (n >= 3 && get16be(q + 1) == 0) {
			gPanDev = d; gPanUp = 1;
			if (gPan) {
				if (gCtl) memcpy(gPan->macAddress, gCtl->localAddr, 6);
				gPan->haveAddress = 1;
				gPan->linkUp = 1;
			}
			PanState(kPanUp);
			PanTell();
			Log("%s: network up (BNEP)", AddrStr(d->addr));
		} else PanDown(d, "BNEP setup refused");
		return;
	case 0x01: r[1] = 0x02; break;                  /* their setup request: yes */
	case 0x03: r[1] = 0x04; break;                  /* filter: network types: yes (we take all) */
	case 0x05: r[1] = 0x06; break;                  /* filter: multicast addresses: yes */
	case 0x00: LogHex("BNEP: they did not understand:", q, n); return;
	default:   r[1] = 0x00; r[2] = q[0]; AclSend(d->handle, d->panRemote, r, 3); return;
	}
	r[2] = 0; r[3] = 0;
	AclSend(d->handle, d->panRemote, r, 4);
}

static void PanRx(Dev *d, const uint8_t *p, uint16_t n) {
	static uint8_t eth[1600];
	const uint8_t *dst, *src, *pr, *pl;
	uint8_t me[6], them[6];
	int type, ext;
	if (n < 1) return;
	type = p[0] & 0x7F; ext = p[0] & 0x80;
	p++; n--;
	if (type == 1) { PanControl(d, p, n); return; }
	if (gCtl) memcpy(me, gCtl->localAddr, 6); else memset(me, 0, 6);
	PanAddrBE(d, them);
	switch (type) {
	case 0: if (n < 14) return; dst = p; src = p + 6; pr = p + 12; pl = p + 14; break;      /* general */
	case 2: if (n < 2) return; dst = me; src = them; pr = p; pl = p + 2; break;            /* compressed */
	case 3: if (n < 8) return; dst = me; src = p; pr = p + 6; pl = p + 8; break;           /* source only */
	case 4: if (n < 8) return; dst = p; src = them; pr = p + 6; pl = p + 8; break;         /* destination only */
	default: return;
	}
	while (ext && pl + 2 <= p + n) {                /* extension headers: none we use */
		ext = pl[0] & 0x80;
		pl += 2 + pl[1];
	}
	if (pl > p + n || !gPan || gPanDev != d) return;
	n = (uint16_t)(p + n - pl);
	if (n + 14u > sizeof(eth)) return;
	memcpy(eth, dst, 6); memcpy(eth + 6, src, 6); memcpy(eth + 12, pr, 2);
	memcpy(eth + 14, pl, n);
	if (BcmHandoffStage(gPan, eth, n + 14u)) gPanRx++;
	gPanBusyT = TickCount();
	PanTell();
}

/* Frames to the access point, oldest first, as long as the module has room. */
static void PanPump(void) {
	static uint8_t b[1520];
	Dev *d = gPanDev;
	int sent = 0;
	while (gPanTxTail != gPanTxHead && gPanUp && d && d->panRemote) {
		const uint8_t *e = gPanTx[gPanTxTail];
		uint16_t len = gPanTxLen[gPanTxTail], bl, max = AclFrag();
		uint8_t them[6];
		PanAddrBE(d, them);
		if (gCtl && !memcmp(e + 6, gCtl->localAddr, 6) && !memcmp(e, them, 6)) {
			b[0] = 0x02; memcpy(b + 1, e + 12, len - 12u); bl = (uint16_t)(len - 11);      /* compressed */
		} else {
			b[0] = 0x00; memcpy(b + 1, e, len); bl = (uint16_t)(len + 1);                   /* general */
		}
		if ((bl + 4u + max - 1) / max > AclRoom()) break;
		if (!AclSend(d->handle, d->panRemote, b, bl)) break;
		gPanTxTail = (gPanTxTail + 1) % kPanTxSlots;
		gPanTxN++; sent = 1;
	}
	if (sent && gPan && gPan->txWaiting) PanTell();     /* the port held frames back: room now */
}
static OSStatus SihPanTx(void *a, void *b) { (void)a; (void)b; PanPump(); return noErr; }

/* Called by the port's module at Open Transport's deferred task level. */
/* Dial the access point if TCP/IP uses the port, one is chosen and the last
 * try was 15 s ago. Any level. Called from the send path as well as the main
 * loop: an app that connects synchronously (most OS 9 apps) holds every
 * program while TCP/IP asks DHCP, so a dial left to our main loop waited for
 * DHCP to give up, and DHCP waited for the dial (2026-12-17 20:08, the Mac
 * stopped for 4 minutes). */
static volatile unsigned long gPanTry;
static volatile int gPanTryArmed;
static uint8_t gPanDial[6];
static OSStatus SihPan(void *a, void *b);
static OSStatus Serial(SecondaryInterruptHandler2 fn, void *p1, void *p2);
static void PanMaybeDial(int interrupt) {
	int k, any = 0;
	if (gPanUp || !gPan || !gPan->ipBound || !gCtl || !gPower) return;
	for (k = 0; k < 6; k++) any |= gCtl->panAddr[k];
	if (!any) return;
	if (gPanTryArmed && TickCount() - gPanTry < 15 * 60) return;
	gPanTryArmed = 1;
	gPanTry = TickCount();
	memcpy(gPanDial, gCtl->panAddr, 6);
	if (interrupt) (void)QueueSecondaryInterruptHandler(SihPan, NULL, gPanDial, NULL);
	else (void)Serial(SihPan, gPanDial, NULL);
}

static int PanTransmit(void *ctx, const uint8_t *eth, uint32_t len) {
	uint32_t next = (gPanTxHead + 1) % kPanTxSlots;
	(void)ctx;
	if (!gPanUp) { PanMaybeDial(1); return 0; }    /* no network yet: dropped; DHCP sends again */
	if (len < 14 || len > 1514) return 0;
	if (next == gPanTxTail) return kBcmTxBusy;
	memcpy(gPanTx[gPanTxHead], eth, len);
	gPanTxLen[gPanTxHead] = (uint16_t)len;
	gPanTxHead = next;
	gPanBusyT = TickCount();
	(void)QueueSecondaryInterruptHandler(SihPanTx, NULL, NULL, NULL);
	return 1;
}

/* Task time, at startup: find the port's handoff or make it (the port's
 * module may not have been opened yet), and say we are here. */
static void PanAttach(void) {
	long v = 0;
	BcmHandoff *h = NULL;
	if (Gestalt(kPanHandoffSelector, &v) == noErr && v) h = (BcmHandoff *)v;
	else if ((h = (BcmHandoff *)NewPtrSysClear(sizeof(BcmHandoff))) != NULL) {
		BcmHandoffInit(h);
		if (NewGestaltValue(kPanHandoffSelector, (long)h) != noErr) { DisposePtr((Ptr)h); h = NULL; }
	}
	if (!h || h->magic != kBcmHandoffMagic || h->version != kBcmHandoffVersion) { Log("network port: no handoff"); return; }
	h->linkUp = 0;
	h->transmitCtx = NULL;
	if (gMeSaved[0] | gMeSaved[1] | gMeSaved[2] | gMeSaved[3] | gMeSaved[4] | gMeSaved[5]) {
		memcpy(h->macAddress, gMeSaved, 6);
		h->haveAddress = 1;
	}
	h->transmit = PanTransmit;
	gPan = h;
	Log("network port: handoff at %08lx", (unsigned long)h);
}
static void PanDetach(void) {
	if (!gPan) return;
	gPan->transmit = NULL;
	gPan->linkUp = 0;
	gPanUp = 0;
	PanTell();
	gPan = NULL;
}

/* Connect to the access point: page it, or on a link already up open BNEP. */
static OSStatus SihPan(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if ((d = DevByAddr(le, 0)) == NULL || !d->haveKey) { Log("%s: network: not paired", AddrStr(le)); PanState(kPanFailed); return noErr; }
	if (!gPower || d->panLocal || d->state == kPaging) return noErr;
	d->wantPan = 1;
	PanState(kPanConnecting);
	if (d->state == kIdle) {
		d->weInitiated = 0;
		Log("%s: connecting for the network", AddrStr(le));
		PageNext();
	} else {
		d->weInitiated = 1;
		L2Connect(d, 0x0F);
	}
	return noErr;
}

static void RfDown(Dev *d, const char *why);
/* An unpaired device asked for RFCOMM (File Exchange, the serial port):
 * refused, like Mac OS X's "Require pairing"; the main loop says so. */
static Dev *volatile gStranger;
static void SerStep(Dev *d);
static void SerFail(Dev *d, const char *why);
#include "rfcomm.inc"

static void Signal(Dev *d, const uint8_t *p, uint16_t n) {
	while (n >= 4) {
		uint8_t code = p[0], id = p[1];
		uint16_t len = get16(p + 2);
		const uint8_t *q = p + 4;
		uint8_t r[16];
		if (len + 4u > n) break;
		switch (code) {
		case 0x02: {                                    /* connection request */
			uint16_t psm = get16(q), scid = get16(q + 2), cid = gNextCid++;
			if (psm == 0x11) { d->ctlLocal = cid; d->ctlRemote = scid; }
			else if (psm == 0x13) { d->intLocal = cid; d->intRemote = scid; }
			else if (psm == 0x19 && !d->avSigLocal) { d->avSigLocal = cid; d->avSigRemote = scid; }
			else if (psm == 0x19) { d->avMedLocal = cid; d->avMedRemote = scid; }
			else if (psm == 0x03 && !d->haveKey) { if (!gStranger) gStranger = d; }
			else if (psm == 0x03 && !d->rfLocal) { d->rfLocal = cid; d->rfRemote = scid; d->rfInit = 0; d->rfTxMtu = 672; }
			else if (psm == 0x01 && !d->sdpLocal) { d->sdpLocal = cid; d->sdpRemote = scid; }
			else if (psm == 0x17 && d->haveKey && (!d->avcLocal || !d->avcRemote)) {
				if (d->avcLocal) Log("%s: their remote control channel crossed ours; theirs taken", AddrStr(d->addr));
				d->avcLocal = cid; d->avcRemote = scid;
			}
			{
				int ok = psm == 0x11 || psm == 0x13 || psm == 0x19 || (psm == 0x03 && d->rfLocal == cid) ||
				         (psm == 0x01 && d->sdpLocal == cid) || (psm == 0x17 && d->avcLocal == cid);
				put16(r, cid); put16(r + 2, scid);
				put16(r + 4, ok ? 0 : psm == 0x03 && !d->haveKey ? 3 : 2);   /* 3: security block, 2: PSM not supported */
				put16(r + 6, 0);
				Sig(d, 0x03, id, r, 8);
				Log("%s: their L2CAP connect PSM %u -> cid %04x%s", AddrStr(d->addr), psm, cid,
				    ok ? "" : psm == 0x03 && !d->haveKey ? " (refused: not paired)" : " (refused)");
				if (ok) ConfigReq(d, scid);
			}
			break;
		}
		case 0x03: {                                    /* connection response */
			uint16_t dcid = get16(q), scid = get16(q + 2), res = get16(q + 4);
			Log("%s: L2CAP connect response cid %04x result %u", AddrStr(d->addr), scid, res);
			if (res == 0) {
				if (scid == d->ctlLocal) d->ctlRemote = dcid;
				else if (scid == d->intLocal) d->intRemote = dcid;
				else if (scid == d->avSigLocal) d->avSigRemote = dcid;
				else if (scid == d->avMedLocal) d->avMedRemote = dcid;
				else if (scid == d->avcLocal) d->avcRemote = dcid;
				else if (scid == d->panLocal) d->panRemote = dcid;
				else if (scid == d->sdpLocal) d->sdpRemote = dcid;
				else if (scid == d->rfLocal) d->rfRemote = dcid;
				else {                          /* one we no longer want (theirs crossed it): close it */
					uint8_t c[4];
					put16(c, dcid); put16(c + 2, scid); Sig(d, 0x06, gSigId++, c, 4);
					Log("%s: channel %04x not needed now; closed", AddrStr(d->addr), scid);
					break;
				}
				ConfigReq(d, dcid);
			} else if (res >= 2 && scid == d->avcLocal) {
				d->avcLocal = 0;                /* theirs crossed ours (BlueZ opens it too): theirs will do */
				Log("%s: they refused our remote control channel", AddrStr(d->addr));
			} else if (res >= 2 && (scid == d->avSigLocal || scid == d->avMedLocal)) {
				AvFail(d, "they refused the audio channel");
			} else if (res >= 2 && (scid == d->sdpLocal || scid == d->rfLocal) && d->wantSer) {
				if (scid == d->sdpLocal) { d->sdpLocal = 0; d->sdpClient = 0; } else d->rfLocal = 0;
				SerFail(d, d->dialSend ? "it does not take files" : "they refused the channel");
			} else if (res >= 2 && scid == d->panLocal) {
				d->panLocal = 0;
				PanDown(d, "they refused the network channel (no network access point)");
			}
			break;
		}
		case 0x04: {                                    /* configuration request */
			uint16_t dcid = get16(q), o = 4;
			put16(r, RemoteFor(d, dcid)); put16(r + 2, 0); put16(r + 4, 0);     /* success */
			Sig(d, 0x05, id, r, 6);
			if (dcid == d->rfLocal) {           /* their MTU: how big our RFCOMM frames may be */
				while (o + 2u <= len) {
					if ((q[o] & 0x7F) == 1 && q[o + 1] == 2) d->rfTxMtu = get16(q + o + 2);
					o += 2u + q[o + 1];
				}
				o = 4;
			}
			if (dcid == d->avMedLocal) {        /* their MTU: how big our media packets may be */
				d->avMtu = 672;
				while (o + 2u <= len) {
					if ((q[o] & 0x7F) == 1 && q[o + 1] == 2) d->avMtu = get16(q + o + 2);
					o += 2u + q[o + 1];
				}
			}
			CfgBit(d, dcid, 1);
			ChannelUp(d);
			break;
		}
		case 0x05: {                                    /* configuration response */
			uint16_t scid = get16(q), res = get16(q + 4);
			if (res) Log("%s: our configuration refused (%u)", AddrStr(d->addr), res);
			CfgBit(d, scid, 2);
			ChannelUp(d);
			break;
		}
		case 0x06:                                      /* disconnection request */
			memcpy(r, q, 4);
			Sig(d, 0x07, id, r, 4);
			if (get16(q) == d->intLocal) { d->intLocal = d->intRemote = 0; d->intCfg = 0; d->hidReady = 0; }
			if (get16(q) == d->ctlLocal) { d->ctlLocal = d->ctlRemote = 0; d->ctlCfg = 0; d->hidReady = 0; }
			if (get16(q) == d->avMedLocal) { d->avMedLocal = d->avMedRemote = 0; d->avMedCfg = 0; AvGone(d); }
			if (get16(q) == d->avSigLocal) { d->avSigLocal = d->avSigRemote = 0; d->avSigCfg = 0; AvGone(d); }
			if (get16(q) == d->panLocal) PanDown(d, "they closed the network channel");
			if (get16(q) == d->rfLocal) RfDown(d, "they closed RFCOMM");
			if (get16(q) == d->sdpLocal) { d->sdpLocal = d->sdpRemote = 0; d->sdpCfg = 0; }
			if (get16(q) == d->avcLocal) { d->avcLocal = d->avcRemote = 0; d->avcCfg = 0; }
			Log("%s: they closed channel %04x", AddrStr(d->addr), get16(q));
			break;
		case 0x08:                                      /* echo */
			Sig(d, 0x09, id, NULL, 0);
			break;
		case 0x0A:                                      /* information request */
			memcpy(r, q, 2); put16(r + 2, 1);           /* not supported */
			Sig(d, 0x0B, id, r, 4);
			break;
		case 0x01:
			LogHex("L2CAP command reject:", q, len);
			break;
		}
		p += 4 + len; n -= 4 + len;
	}
}

/* ---- ACL in: a bulk read always queued. HID reports are handled in the
 * completion; everything else is copied for the main loop. */
enum { kAclMax = 700 };
static uint8_t gAclBuf[kAclMax];
static USBPB gAclPB;
static volatile int gAclDead;

static void PanRx(Dev *d, const uint8_t *p, uint16_t n);
/* One whole L2CAP packet's payload. */
static void AclDispatch(Dev *d, uint16_t cid, const uint8_t *p, uint16_t n) {
	if (d->hidReady && cid == d->intLocal) HidReport(d, p, n);
	else if (cid == 1) Signal(d, p, n);
	else if (cid == d->ctlLocal) LogHex("HID control:", p, n);
	else if (cid && cid == d->avSigLocal) AvSignal(d, p, n);
	else if (cid && cid == d->avMedLocal) ;
	else if (cid && cid == d->panLocal) PanRx(d, p, n);
	else if (cid && cid == d->rfLocal) RfRx(d, p, n);
	else if (cid && cid == d->sdpLocal) SdpRx(d, p, n);
	else if (cid && cid == d->avcLocal) AvcRx(d, p, n);
	else { LogHex("ACL other channel:", p, n > 16 ? 16 : n); }
}

static void AclRead(void);
static void AclDone(USBPB *pb) {
	if (pb->usbStatus == noErr && pb->usbActCount >= 4) {
		/* HCI: handle and flags, length; then the start of an L2CAP packet
		 * (length, channel) or, flags 01, more of the last one. BNEP's
		 * Ethernet frames come in several. */
		uint16_t hf = get16(gAclBuf), h = hf & 0x0FFF, dlen = get16(gAclBuf + 2);
		const uint8_t *q = gAclBuf + 4;
		Dev *d = DevByHandle(h);
		if (dlen + 4u > pb->usbActCount) dlen = (uint16_t)(pb->usbActCount - 4);
		if (!d) Log("ACL for unknown handle %03x", h);
		else if ((hf & 0x3000) == 0x1000) {                 /* continuation */
			if (d->rxWant) {
				uint16_t k = dlen;
				if (d->rxLen + k > d->rxWant) k = (uint16_t)(d->rxWant - d->rxLen);
				memcpy(d->rx + d->rxLen, q, k);
				d->rxLen += k;
				if (d->rxLen >= d->rxWant) { d->rxWant = 0; AclDispatch(d, d->rxCid, d->rx + 4, (uint16_t)(d->rxLen - 4)); }
			}
		} else if (dlen >= 4) {                             /* start */
			uint16_t l2 = get16(q), cid = get16(q + 2);
			d->rxWant = 0;
			if (dlen >= l2 + 4u) AclDispatch(d, cid, q + 4, l2);
			else if (l2 + 4u <= sizeof(d->rx)) {
				memcpy(d->rx, q, dlen);
				d->rxLen = dlen; d->rxWant = (uint16_t)(l2 + 4); d->rxCid = cid;
			} else Log("L2CAP packet of %u bytes on %04x: too long, dropped", l2, cid);
		}
	}
	if (gQuitting) return;
	if (pb->usbStatus == noErr || pb->usbStatus == kUSBOverRunErr) AclRead();
	else gAclDead = 1;
}
static void AclRead(void) {
	InitPB(&gAclPB, gAclIn);
	gAclPB.usbCompletion = (USBCompletion)AclDone;
	gAclPB.usbBuffer = gAclBuf;
	gAclPB.usbReqCount = kAclMax;
	if (USBBulkRead(&gAclPB) < 0) gAclDead = 1;
}

/* ------------------------------------------------------------- HCI events */

static int gPagingBusy;
static int gReady;                  /* the module is set up (keys read): paging may start */
static volatile int gKeysDirty;
static volatile int gNotify;              /* 1 paired, 2 not, 3 wrong PIN: the main loop tells the user */
static Dev *volatile gNotifyDev;
static uint32_t gNameNext;

/* ---- pairing: search, names, the result */
static void FoundAdd(const uint8_t *a, const uint8_t *cod) {
	uint32_t i;
	int k;
	Dev *d = DevByAddr(a, 0);
	if (!gCtl || gCtl->nFound >= 8 || (d && d->haveKey && !d->temp)) return;   /* already paired */
	for (i = 0; i < gCtl->nFound; i++) {
		for (k = 0; k < 6 && gCtl->found[i].addr[k] == a[5 - k]; k++) ;
		if (k == 6) return;
	}
	for (k = 0; k < 6; k++) gCtl->found[gCtl->nFound].addr[k] = a[5 - k];
	memcpy(gCtl->found[gCtl->nFound].cod, cod, 3);
	gCtl->found[gCtl->nFound].named = 0;
	gCtl->found[gCtl->nFound].name[0] = 0;
	gCtl->nFound++;
}

static void NameNext(void) {
	uint8_t r[10];
	int k;
	if (!gCtl) return;
	while (gNameNext < gCtl->nFound && gCtl->found[gNameNext].named) gNameNext++;
	if (gNameNext >= gCtl->nFound) {
		if (gCtl->pairState == kPairSearching) gCtl->pairState = kPairFound;
		return;
	}
	for (k = 0; k < 6; k++) r[k] = gCtl->found[gNameNext].addr[5 - k];
	r[6] = 1; r[7] = 0; r[8] = 0; r[9] = 0;      /* R1, clock offset unknown */
	gCtl->found[gNameNext].named = 2;            /* asked */
	gNameNext++;
	Cmd(0x0419, r, 10);
}

static void PairResult(Dev *d, int ok) {
	if (gCtl) { gCtl->pairState = ok > 0 ? kPairDone : kPairFailed; memset(gCtl->pin, 0, sizeof(gCtl->pin)); }
	gNotifyDev = d;
	if (ok <= 0 && !d->haveKey) {
		/* Not paired after all: hang up and leave it out of the list, as
		 * before the attempt, so a retry starts from a search. */
		if (d->state != kIdle && d->handle) { uint8_t r[3]; put16(r, d->handle); r[2] = 0x05; Cmd(0x0406, r, 3); }
		if (d == gAvDev) { gAvDev = NULL; AvSet(kAvFailed); }
		d->forgotten = 1; d->temp = 0; d->weInitiated = 3; d->wantAudio = 0;
		gKeysDirty = 1;
	}
	gNotify = ok > 0 ? 1 : ok < 0 ? 3 : 2;
	Log("%s: pairing %s", AddrStr(d->addr), ok > 0 ? "done" : ok < 0 ? "FAILED: the PIN typed on it did not match" : "FAILED");
}
static uint32_t gRawSeen, gKeySeen, gPairSeen, gPickSeen;
static uint16_t gRawOp;

static void PageNext(void) {
	int i;
	if (gPagingBusy || !gPower || !gReady) return;
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		if (d->state == kIdle && d->haveKey && d->weInitiated == 0) {
			uint8_t p[13];
			memcpy(p, d->addr, 6);
			put16(p + 6, 0xCC18);       /* DM1..DH5 */
			p[8] = 1; p[9] = 0; put16(p + 10, 0); p[12] = 1;
			d->state = kPaging; d->weInitiated = 1; gPagingBusy = 1;
			Cmd(0x0405, p, 13);
			Log("%s: paging", AddrStr(d->addr));
			return;
		}
	}
}

/* What a device is, for the panel's icon: its class of device if seen,
 * else what it has done. */
static int DevKind(Dev *d) {
	uint8_t major = d->cod[1] & 0x1F;
	if (major == 0x05) return (d->cod[0] & 0xC0) == 0x80 ? kKindMouse : kKindKeyboard;  /* peripheral: pointing, else keyboard/combo */
	if (major == 0x04) return ((d->cod[0] >> 2) & 0x3F) == 1 || ((d->cod[0] >> 2) & 0x3F) == 2 ? kKindHeadset : kKindAudio;   /* minor 1, 2: wearable headset, hands-free */
	if (major == 0x02) return kKindPhone;
	if (major == 0x01) return kKindComputer;
	if (d->isMouse) return kKindMouse;
	if (d->isKeyboard) return kKindKeyboard;
	if (d->wantAudio || d == gAvDev) return kKindAudio;
	if (gCtl) {                         /* the headphones the Sound control panel chose */
		int k;
		for (k = 0; k < 6 && gCtl->avAddr[k] == d->addr[5 - k]; k++) ;
		if (k == 6) return kKindAudio;
	}
	return kKindOther;
}

static void Publish(void) {
	int i, j, k;
	if (!gCtl) return;
	for (i = j = 0; i < gNDev && j < kCtlDevs; i++) {
		if (gDevs[i].forgotten) continue;
		for (k = 0; k < 6; k++) gCtl->dev[j].addr[k] = gDevs[i].addr[5 - k];
		gCtl->dev[j].state = (uint8_t)gDevs[i].state;
		gCtl->dev[j].hid = (uint8_t)gDevs[i].hidReady;
		memcpy(gCtl->devName[j], gDevs[i].name, 32);
		gCtl->devKind[j] = (uint8_t)DevKind(&gDevs[i]);
		j++;
	}
	gCtl->nDev = (uint32_t)j;
	gCtl->aclCredits = gAclCredits;
	gCtl->aclQueued = (gOutHead + kOutSlots - gOutTail) % kOutSlots;
	gCtl->aclBusy = (uint32_t)gOutBusy;
	gCtl->aclSent = gAclSentN; gCtl->aclDone = gAclDoneN;
	{                               /* packets waiting and none written for 2 s: say so once */
		static unsigned long since;
		static uint32_t lastSent;
		static int told;
		if (!gCtl->aclQueued || gAclSentN != lastSent) { lastSent = gAclSentN; since = TickCount(); told = 0; }
		else if (!told && TickCount() - since > 120) {
			told = 1;
			Log("ACL out stuck: %ld credits, %lu queued, busy %d, sent %lu, done %lu", (long)gAclCredits,
			    (unsigned long)gCtl->aclQueued, gOutBusy, (unsigned long)gAclSentN, (unsigned long)gAclDoneN);
		}
	}
}

/* Page every paired device not connected (startup, and the strip's Connect). */
static void ConnectAll(void) {
	int i;
	for (i = 0; i < gNDev; i++)
		if (gDevs[i].state == kIdle && DevKind(&gDevs[i]) != kKindAudio) gDevs[i].weInitiated = 0;   /* headphones: when there is sound */
	PageNext();
}

static void Event(const uint8_t *e, uint32_t n) {
	const uint8_t *p = e + 2;
	Dev *d;
	if (gRawOp && ((e[0] == 0x0E && get16(p + 1) == gRawOp) || (e[0] == 0x0F && get16(p + 2) == gRawOp))) {
		LogHex("raw answer:", e, n);
		gRawOp = 0;
	}
	switch (e[0]) {
	case 0x0E:                                      /* command complete */
		gCmdBusy = 0;
		CmdPump();
		if (get16(p + 1) == 0x0C03) { Log("HCI reset done"); }
		else if (get16(p + 1) == 0x1005) {
			if (!p[3] && get16(p + 4) >= 64) {
				gAclMax = get16(p + 4); gAclCredits = get16(p + 7);
				if (gAclMax > kOutMax - 4) gAclMax = kOutMax - 4;
			}
			Log("module buffers: status %u, %u ACL packets of %u bytes, %u voice packets of %u bytes", p[3], get16(p + 7), get16(p + 4), get16(p + 9), p[6]);
		}
		else if (get16(p + 1) == 0x1009) {
			int k;
			if (gCtl && !p[3]) {
				for (k = 0; k < 6; k++) gCtl->localAddr[k] = p[4 + 5 - k];
				if (memcmp(gMeSaved, gCtl->localAddr, 6)) { memcpy(gMeSaved, gCtl->localAddr, 6); gSettingsDirty = 1; }
				if (gPan && !gPan->haveAddress) { memcpy(gPan->macAddress, gCtl->localAddr, 6); gPan->haveAddress = 1; }
			}
			Log("module address %s", AddrStr(p + 4));
		}
		else if (get16(p + 1) == 0x0C0D) { Log("stored link keys read: status %u, %u keys", p[3], n > 6 ? get16(p + 6) : 0); gReady = 1; PageNext(); }
		else if (p[3]) Log("command %04x failed: %u", get16(p + 1), p[3]);
		break;
	case 0x0F:                                      /* command status */
		gCmdBusy = 0;
		CmdPump();
		if (p[0]) {
			Log("command %04x status %u", get16(p + 2), p[0]);
			if (get16(p + 2) == 0x0428 || get16(p + 2) == 0x0407) VoiceScoFailed(p[0]);
			if (get16(p + 2) == 0x0405) {
				gPagingBusy = 0;
				if (gAvDev && gAvDev->state == kPaging && gAvDev->wantAudio) {
					gAvDev->state = kIdle;
					AvFail(gAvDev, "the module would not page them");
				}
			}
		}
		break;
	case 0x2C:                                      /* synchronous (voice) connection complete */
		VoiceScoComplete(p);
		break;
	case 0x15: {                                    /* return link keys */
		int i, k = p[0];
		for (i = 0; i < k && 1 + i * 22 + 22 <= (int)n - 2; i++) {
			d = DevByAddr(p + 1 + i * 22, 1);
			if (!d) break;
			d->moduleKey = 1;
			if (d->forgotten) { Log("%s: removed here; the module's key is not used", AddrStr(d->addr)); continue; }
			memcpy(d->key, p + 1 + i * 22 + 6, 16);
			d->haveKey = 1;
			Log("paired device %s (key stored in the module)", AddrStr(d->addr));
		}
		break;
	}
	case 0x04:                                      /* connection request */
		if (!gPower) {                              /* off: nothing connects */
			uint8_t r[7];
			memcpy(r, p, 6); r[6] = 0x0F;
			Cmd(0x040A, r, 7);
			Log("%s: connection request, refused (Bluetooth is off)", AddrStr(p));
			break;
		}
		if (n >= 10 && p[9] != 1) {                 /* a voice link: only the headset we called */
			if (gVc.d && !memcmp(gVc.d->addr, p, 6)) {
				uint8_t r[21];
				memcpy(r, p, 6);
				r[6] = 0x40; r[7] = 0x1F; r[8] = 0; r[9] = 0; r[10] = 0x40; r[11] = 0x1F; r[12] = 0; r[13] = 0;
				put16(r + 14, 0xFFFF); put16(r + 16, 0x0060); r[18] = 0xFF; put16(r + 19, 0x003F);
				Cmd(0x0429, r, 21);
				Log("%s: voice link asked for, accepting", AddrStr(p));
			} else {
				uint8_t r[7];
				memcpy(r, p, 6); r[6] = 0x0F;
				Cmd(0x042A, r, 7);
				Log("%s: voice link asked for, refused (no call)", AddrStr(p));
			}
			break;
		}
		d = DevByAddr(p, 1);
		if (d && (p[6] | p[7] | p[8]) && memcmp(d->cod, p + 6, 3)) { memcpy(d->cod, p + 6, 3); gSettingsDirty = 1; }
		if (d) {
			uint8_t r[7];
			memcpy(r, p, 6); r[6] = 0x00;           /* become master */
			Cmd(0x0409, r, 7);
			d->weInitiated = 0;
			Log("%s: connection request, accepting", AddrStr(p));
		}
		break;
	case 0x03:                                      /* connection complete */
		if (n >= 10 && p[9] == 0) { VoiceScoLegacy(p); break; }    /* a voice link (Add SCO Connection) */
		d = DevByAddr(p + 3, 1);
		if (d && d->state == kPaging) gPagingBusy = 0;
		if (!d) break;
		if (p[0]) {
			Log("%s: connection failed (%u)", AddrStr(p + 3), p[0]);
			if (d->pairing) { d->pairing = 0; PairResult(d, 0); }
			d->state = kIdle;
			d->weInitiated = 3;                     /* tried: wait for them, or for Connect */
			AvFail(d, "they did not answer");
		} else {
			d->handle = get16(p + 1);
			d->state = kConnected;
			d->ctlLocal = d->ctlRemote = d->intLocal = d->intRemote = 0;
			d->avcLocal = d->avcRemote = 0; d->avcCfg = 0;
			d->ctlCfg = d->intCfg = 0; d->hidReady = 0;
			Log("%s: connected, handle %03x", AddrStr(d->addr), d->handle);
			if (!d->name[0] && d->haveKey) {    /* paired elsewhere (Mac OS X): ask its name */
				uint8_t r[10];
				memcpy(r, d->addr, 6); r[6] = 1; r[7] = 0; r[8] = 0; r[9] = 0;
				Cmd(0x0419, r, 10);
			}
			if (d->weInitiated) { uint8_t h[2]; put16(h, d->handle); Cmd(0x0411, h, 2); }
		else d->weInitiated = 2;                    /* they called: not paged again until asked */
		}
		PageNext();
		break;
	case 0x06:                                      /* authentication complete */
		d = DevByHandle(get16(p + 1));
		Log("authentication: status %u", p[0]);
		if (d && !p[0]) { uint8_t r[3]; put16(r, d->handle); r[2] = 1; Cmd(0x0413, r, 3); }
		/* 0x05 with a PIN typed on the device: it typed a different one. */
		if (d && p[0] && d->pairing) { d->pairing = 0; PairResult(d, p[0] == 0x05 && strcmp(d->pin, "0000") ? -1 : 0); }
		break;
	case 0x08:                                      /* encryption change */
		d = DevByHandle(get16(p + 1));
		Log("encryption: status %u, on %u", p[0], p[3]);
		if (d && !p[0]) d->encrypted = p[3] != 0;
		if (d && !p[0] && p[3] && d->wantSer) SerStep(d);
		else if (d && !p[0] && d->weInitiated == 1 && d->wantPan && !d->panLocal) L2Connect(d, 0x0F);
		else if (d && !p[0] && d->weInitiated == 1 && d->wantAudio && !d->avSigLocal) L2Connect(d, 0x19);
		/* Mice and keyboards (or a class not known): their HID channel. Not
		 * headphones, whose encryption may come back on mid-link. */
		else if (d && !p[0] && p[3] && d->weInitiated == 1 && !d->ctlLocal &&
		         (d->isKeyboard || (d->cod[1] & 0x1F) == 0x05 || !(d->cod[0] | d->cod[1] | d->cod[2]))) L2Connect(d, 0x11);
		break;
	case 0x17:                                      /* link key request */
		d = DevByAddr(p, 0);
		if (d && d->haveKey) {
			uint8_t r[22];
			memcpy(r, d->addr, 6); memcpy(r + 6, d->key, 16);
			Cmd(0x040B, r, 22);
			Log("%s: link key given", AddrStr(p));
		} else { Cmd(0x040C, p, 6); Log("%s: no link key", AddrStr(p)); }
		break;
	case 0x16:                                      /* PIN code request */
		d = DevByAddr(p, 0);
		if (d && d->pairing) {
			uint8_t r[23];
			memset(r, 0, sizeof(r));
			size_t len = d->pin[0] ? strlen(d->pin) : 0;
			if (!len || len > 16) { strcpy(d->pin, "0000"); len = 4; }
			memcpy(r, p, 6); r[6] = (uint8_t)len; memcpy(r + 7, d->pin, len);
			Cmd(0x040D, r, 23);
			Log("%s: PIN asked, %s given", AddrStr(p), gCtl && gCtl->pin[0] ? "the one on screen" : "0000");
		} else {
			Cmd(0x040E, p, 6);
			Log("%s: PIN asked, refused (not pairing with it)", AddrStr(p));
		}
		break;
	case 0x18:                                      /* link key notification */
		d = DevByAddr(p, 1);
		if (d) { memcpy(d->key, p + 6, 16); d->haveKey = 1; gKeysDirty = 1; }
		Log("%s: new link key", AddrStr(p));
		break;
	case 0x02: {                                    /* inquiry result */
		int i, k = p[0];
		for (i = 0; i < k && 1 + i * 14 + 14 <= (int)n - 2; i++) FoundAdd(p + 1 + i * 14, p + 1 + i * 14 + 9);
		break;
	}
	case 0x22: {                                    /* inquiry result with RSSI */
		int i, k = p[0];
		for (i = 0; i < k && 1 + i * 14 + 14 <= (int)n - 2; i++) FoundAdd(p + 1 + i * 14, p + 1 + i * 14 + 8);
		break;
	}
	case 0x01:                                      /* inquiry complete */
		Log("search done: %lu found", gCtl ? (unsigned long)gCtl->nFound : 0UL);
		gNameNext = 0;
		NameNext();
		break;
	case 0x07:                                      /* remote name request complete */
		if (!p[0] && (d = DevByAddr(p + 1, 0)) != NULL && d->haveKey && !d->name[0]) {
			Utf8ToRoman(p + 7, 248, d->name, sizeof(d->name));
			gKeysDirty = 1;
			Log("%s: named \"%s\"", AddrStr(d->addr), d->name);
		}
		if (gCtl) {
			uint32_t i, k;
			int search = 0;                         /* an answer for the search: ask the next */
			for (i = 0; i < gCtl->nFound; i++) {
				for (k = 0; k < 6 && gCtl->found[i].addr[k] == p[6 - k]; k++) ;
				if (k == 6) {
					if (!p[0]) Utf8ToRoman(p + 7, 248, gCtl->found[i].name, sizeof(gCtl->found[i].name));
					gCtl->found[i].named = 1;
					search = 1;
					Log("found %s \"%s\"", AddrStr(p + 1), p[0] ? "?" : gCtl->found[i].name);
				}
			}
			if (search) NameNext();
		}
		break;
	case 0x05:                                      /* disconnection complete */
		if (!p[0] && VoiceGone(get16(p + 1), p[3])) break;
		d = DevByHandle(get16(p + 1));
		Log("handle %03x disconnected (%u)", get16(p + 1), p[3]);
		if (d) {
			if (d->cdm && d->buttons) CursorDeviceButtonUp(d->cdm);
			KeyboardGone(d);
			d->buttons = 0; d->hidReady = 0; d->state = kIdle; d->weInitiated = 3; d->encrypted = 0;
			gAclCredits += d->inFlight;                 /* the module dropped them */
			d->inFlight = 0;
			d->rxWant = 0;
			AvGone(d);
			if (d->panLocal || d->wantPan) PanDown(d, "the link went down");
			/* A dial whose link went before any channel opened (an idle
			 * link they were closing as we began): page once more. */
			if (d->wantSer && !d->dialRetried && !DlcOfDev(d)) {
				d->dialRetried = 1;
				d->sdpLocal = d->sdpRemote = 0; d->sdpCfg = 0; d->sdpClient = 0; d->sdpAsked = 0;
				RfDown(d, "the link went down");
				Log("%s: the link went while dialing; again", AddrStr(d->addr));
				DialGo(d);
			} else if (d->wantSer) SerFail(d, "the link went down");
			/* Gone while being paired: with a key it is paired (it connects
			 * when next used); without one, it failed. */
			if (d->pairing) { d->pairing = 0; PairResult(d, d->haveKey ? 1 : 0); }
			if (d->rfLocal) RfDown(d, "the link went down");
			d->sdpLocal = d->sdpRemote = 0; d->sdpCfg = 0;
		}
		AclPump();
		break;
	case 0x13: {                                    /* completed packets: buffers back */
		int i;
		for (i = 0; i < p[0] && 1 + i * 4 + 4 <= (int)n - 2; i++) {
			int k = get16(p + 1 + i * 4 + 2);
			gAclCredits += k;
			gAclDoneN += (uint32_t)k;
			d = DevByHandle(get16(p + 1 + i * 4) & 0x0FFF);
			if (d) d->inFlight = d->inFlight > k ? d->inFlight - k : 0;
		}
		AclPump();
		PanPump();
		RfPump();
		break;
	}
	case 0x12: Log("role change: status %u, role %u", p[0], p[7]); break;
	case 0x1D: Log("packet types: handle %03x status %u, %04x", get16(p + 1) & 0xFFF, p[0], get16(p + 3)); break;
	case 0x14:
		d = DevByHandle(get16(p + 1) & 0xFFF);
		if (d && !p[0]) d->sniff = p[3] == 2;
		Log("mode change: handle %03x status %u, mode %u, interval %u", get16(p + 1) & 0xFFF, p[0], p[3], get16(p + 4));
		break;
	default:
		LogHex("event:", e, n);
	}
}

/* ----------------------------------------------------------------- main */

static Boolean gQuit;
static pascal OSErr QuitHandler(const AppleEvent *e, AppleEvent *r, long refcon) {
	(void)e; (void)r; (void)refcon;
	gQuit = true;
	return noErr;
}

/* Run fn after any completion in progress, never during one. */
static OSStatus Serial(SecondaryInterruptHandler2 fn, void *p1, void *p2) {
	return CallSecondaryInterruptHandler2(fn, NULL, p1, p2);
}

static OSStatus SihConnect(void *a, void *b) { (void)a; (void)b; ConnectAll(); return noErr; }

/* While Bluetooth Audio plays, mice and keyboards are kept out of sniff and
 * polled every 20 ms at most. On this module a link in sniff leaves the
 * others single-slot packets: audio got a third of real time with a Magic
 * Mouse idle in sniff (2026-12-17), three quarters with it active and polled
 * as often as the module likes, nine tenths polled every 20 ms. Afterwards
 * sniff is allowed again and they go back into it themselves. */
static OSStatus SihQuiet(void *a, void *b) {
	int on = (int)(uint32_t)a, i;
	(void)b;
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		uint8_t r[20];
		if (d->state != kConnected || !d->hidReady) continue;
		put16(r, d->handle); put16(r + 2, on ? 0x0000 : 0x0004);
		Cmd(0x080D, r, 4);                      /* link policy: sniff or not */
		if (on) {
			if (d->sniff) Cmd(0x0804, r, 2);    /* exit sniff */
			put16(r, d->handle); r[2] = 0; r[3] = 1;    /* best effort */
			put32le(r + 4, 100); put32le(r + 8, 100);   /* token rate, peak: tiny */
			put32le(r + 12, 20000);                     /* latency, us: the poll interval */
			put32le(r + 16, 0xFFFFFFFFu);
			Cmd(0x0807, r, 20);
		}
	}
	Log(on ? "mice and keyboards kept out of sniff (audio or network)" : "mice and keyboards may sniff again");
	return noErr;
}

static OSStatus SihRaw(void *a, void *b) {
	(void)b;
	LogHex("raw command:", (uint8_t *)a, 3u + ((uint8_t *)a)[2]);
	gRawOp = get16((uint8_t *)a);
	Cmd(gRawOp, (uint8_t *)a + 3, ((uint8_t *)a)[2]);
	return noErr;
}

static OSStatus SihKey(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if ((d = DevByAddr(le, 1)) != NULL) {
		memcpy(d->key, (uint8_t *)a + 6, 16);
		d->haveKey = 1;
		d->weInitiated = 3;             /* not paged: it calls us */
		d->temp = 1;
		Log("%s: link key added for this run", AddrStr(le));
	}
	return noErr;
}

static OSStatus SihSearch(void *a, void *b) {
	static const uint8_t inq[5] = { 0x33, 0x8B, 0x9E, 0x08, 0x00 };    /* GIAC, 10 s, any number */
	(void)a; (void)b;
	if (!gCtl) return noErr;
	gCtl->nFound = 0;
	if (!gPower) { gCtl->pairState = kPairFailed; Log("search: Bluetooth is off"); return noErr; }
	gCtl->pairState = kPairSearching;
	gNameNext = 0;
	Cmd(0x0401, inq, 5);
	Log("searching for devices");
	return noErr;
}

/* The PIN for a device being paired. Mice and headphones have no keys and a
 * PIN fixed at 0000. A keyboard, a phone or a computer takes a typed one:
 * as Mac OS X does, make up six digits, show them in the pairing window,
 * and the person types them on the device (and Return, on a keyboard). */
static void PickPin(Dev *d) {
	uint8_t major = d->cod[1] & 0x1F;
	int pointing = major == 0x05 && (d->cod[0] & 0xC0) == 0x80;
	if (major == 0x04 || pointing || !d->cod[1]) strcpy(d->pin, "0000");
	else {
		UnsignedWide us;
		uint32_t x;
		int k;
		Microseconds(&us);
		x = us.lo ^ (us.hi << 7) ^ ((uint32_t)d->addr[0] << 24 | (uint32_t)d->addr[1] << 16 | d->addr[2] << 8 | d->addr[3]);
		for (k = 0; k < 6; k++) {
			x ^= x << 13; x ^= x >> 17; x ^= x << 5;
			d->pin[k] = (char)('0' + x % 10);
		}
		d->pin[6] = 0;
	}
	if (gCtl) {
		memset(gCtl->pin, 0, sizeof(gCtl->pin));
		if (strcmp(d->pin, "0000")) memcpy(gCtl->pin, d->pin, 7);
	}
}

static OSStatus SihPick(void *a, void *b) {
	uint32_t i = (uint32_t)a;
	uint8_t le[6], p[13];
	int k;
	Dev *d;
	(void)b;
	if (!gCtl || i >= gCtl->nFound) return noErr;
	for (k = 0; k < 6; k++) le[k] = gCtl->found[i].addr[5 - k];
	if ((d = DevByAddr(le, 1)) == NULL) return noErr;
	memcpy(d->name, gCtl->found[i].name, 32);
	memcpy(d->cod, gCtl->found[i].cod, 3);
	gSettingsDirty = 1;
	d->pairing = 1; d->haveKey = 0; d->temp = 0; d->forgotten = 0;
	d->state = kPaging; d->weInitiated = 1;
	PickPin(d);
	if ((gCtl->found[i].cod[1] & 0x1F) == 0x04) {      /* major class audio: headphones, speakers */
		d->wantAudio = 1;
		gAvDev = d; gAvSource = 2;
		AvSet(kAvConnecting);
		Log("%s: an audio device", AddrStr(le));
	}
	gCtl->pairState = kPairPairing;
	memcpy(p, le, 6);
	put16(p + 6, 0xCC18);
	p[8] = 1; p[9] = 0; put16(p + 10, 0); p[12] = 1;
	Cmd(0x0405, p, 13);
	Log("%s: pairing with \"%s\"", AddrStr(le), d->name);
	return noErr;
}

/* The panel's settings to the module: the name, and scan enable (page scan
 * when on, so paired devices can call; inquiry scan too when discoverable;
 * neither when off). Called at setup, and through SihSettings when they
 * change, with was = the power before. */
static void ApplySettings(int was) {
	static uint8_t name[248];
	uint8_t scan;
	int i;
	if (!gCtl) return;
	gPower = gCtl->power != 0;
	memset(name, 0, sizeof(name));
	RomanToUtf8(gCtl->localName, name, sizeof(name));
	Cmd(0x0C13, name, 248);
	scan = gPower ? (gCtl->discoverable ? 0x03 : 0x02) : 0x00;
	Cmd(0x0C1A, &scan, 1);
	if (was && !gPower) {                       /* switched off: close every link */
		for (i = 0; i < gNDev; i++) {
			Dev *d = &gDevs[i];
			if (d->state >= kConnected && d->handle) { uint8_t r[3]; put16(r, d->handle); r[2] = 0x15; Cmd(0x0406, r, 3); }
			if (d->state == kPaging) { Cmd(0x0408, d->addr, 6); d->state = kIdle; }   /* create connection cancel */
		}
		gPagingBusy = 0;
		if (gAvState != kAvIdle) AvSet(kAvIdle);
	} else if (!was && gPower) ConnectAll();    /* switched on: bring the paired devices back */
	Log("settings: Bluetooth %s, %sdiscoverable, name \"%s\"", gPower ? "on" : "off",
	    gCtl->discoverable ? "" : "not ", gCtl->localName);
}

static OSStatus SihSettings(void *a, void *b) {
	(void)b;
	ApplySettings((int)(uint32_t)a);
	return noErr;
}

/* Connect or disconnect one paired device (the panel). */
static OSStatus SihLink(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if ((d = DevByAddr(le, 0)) == NULL || d->forgotten) { Log("%s: link: not known", AddrStr(le)); return noErr; }
	if (b) {
		if (!gPower || d->state != kIdle) return noErr;
		if (gCtl && !memcmp(gCtl->avAddr, a, 6)) return SihAudio(a, NULL);    /* headphones: as audio */
		d->weInitiated = 0;
		Log("%s: connect asked", AddrStr(le));
		PageNext();
	} else if (d->state >= kConnected && d->handle) {
		uint8_t r[3];
		put16(r, d->handle); r[2] = 0x13;
		Cmd(0x0406, r, 3);
		d->weInitiated = 3;                     /* not paged again until asked */
		Log("%s: disconnect asked", AddrStr(le));
	}
	return noErr;
}

static OSStatus SihSetup(void *a, void *b) {
	static const uint8_t readAll[7] = { 0, 0, 0, 0, 0, 0, 1 };
	static const uint8_t cod[3] = { 0x04, 0x01, 0x00 };       /* computer, desktop */
	static const uint8_t pto[2] = { 0x00, 0x20 };              /* page timeout 5.1 s */
	(void)a; (void)b;
	Cmd(0x0C03, NULL, 0);           /* reset */
	/* The command right after the reset goes unanswered (read BD_ADDR,
	 * here until 2026-12-17, never once answered): a harmless one takes
	 * that place. */
	Cmd(0x1001, NULL, 0);           /* read local version */
	Cmd(0x0C24, cod, 3);
	Cmd(0x0C18, pto, 2);
	{       /* links may go into sniff (no role switch, hold or park): a
		 * Magic Mouse asks for it when idle, which saves its batteries */
		static const uint8_t pol[2] = { 0x04, 0x00 };
		Cmd(0x080F, pol, 2);
	}
	ApplySettings(0);
	Cmd(0x0C0D, readAll, 7);        /* stored link keys -> event 0x15, then paging */
	Cmd(0x1005, NULL, 0);           /* read buffer size: how we cut ACL packets */
	Cmd(0x1009, NULL, 0);           /* read BD_ADDR: this Mac's address, for the panel */
	return noErr;
}

/* The log text not yet in the file, taken whole. */
static OSStatus SihTakeLog(void *a, void *b) {
	uint32_t *len = (uint32_t *)b;
	*len = gPendLen;
	memcpy(a, gPend, gPendLen);
	gPendLen = 0;
	return noErr;
}

static void FlushLog(void) {
	static char buf[sizeof(gPend)];
	static short ref = 0;
	uint32_t len = 0;
	long n;
	if (ref == 0) {
		short v; long d; FSSpec spec; long eof = 0;
		if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d) != noErr) return;
		(void)FSMakeFSSpec(v, d, "\pos9lives Bluetooth Log", &spec);
		(void)FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
		if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) { ref = 0; return; }
		if (GetEOF(ref, &eof) == noErr && eof > 256 * 1024) (void)SetEOF(ref, 0);
		(void)SetFPos(ref, fsFromLEOF, 0);
		n = 2; (void)FSWrite(ref, &n, "\r\r");
	}
	(void)Serial(SihTakeLog, buf, &len);
	if (len == 0) return;
	{   /* Mac text: CR line ends */
		uint32_t i;
		for (i = 0; i < len; i++) if (buf[i] == '\n') buf[i] = '\r';
	}
	n = (long)len;
	(void)FSWrite(ref, &n, buf);
	(void)FlushVol(NULL, 0);
}

/* Pointer devices for HID devices that have none yet: made here, at task
 * time; the completions only use them. Kept across reconnects. A mouse is
 * one whose class says so, or that sent a mouse report: made as it
 * connects, not at its first movement (which was lost, and until then the
 * Mac had no pointer device at all if this was the only mouse). */
static void MakeCursorDevices(void) {
	int i;
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		CursorDevicePtr c = NULL;
		if (!d->hidReady || d->cdm || (!d->isMouse && DevKind(d) != kKindMouse)) continue;
		if (CursorDeviceNewDevice(&c) == noErr) {
			CursorDeviceSetButtons(c, 1);
			CursorDeviceSetAcceleration(c, 1L << 16);
			CursorDeviceUnitsPerInch(c, 400L << 16);
			d->cdm = c;
			Log("%s: pointer device made", AddrStr(d->addr));
		} else d->hidReady = 0, Log("%s: no pointer device", AddrStr(d->addr));
	}
}

static void Abort(USBPipeRef pipe) {
	if (pipe) (void)USBAbortPipeByReference(pipe);
}

static void VoiceQuit(void);              /* voice.inc */
/* Before the code goes away: nothing of ours may still be queued in USB. */
static void Stop(void) {
	int i;
	unsigned long t;
	VoiceQuit();
	gQuitting = 1;
	Abort(gEvPipe); Abort(gAclIn); Abort(gAclOut); Abort(gScoIn); Abort(gScoOut);
	for (t = TickCount() + 60; (gCtlBusy || gOutBusy) && (long)(TickCount() - t) < 0; ) Pause(1);
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		if (d->cdm) {
			if (d->buttons) CursorDeviceButtonUp(d->cdm);
			(void)CursorDeviceDisposeDevice(d->cdm);
			d->cdm = NULL;
		}
	}
	Pause(30);                       /* aborted completions run */
}

/* ---- sleep. After a real sleep the module comes back with a new device
 * reference and reads queued before it never complete, and the Cursor
 * Device Manager ignores moves from a pointer device made before it (see
 * src/usbmouse). So: everything stopped before sleep, started afresh after.
 * The Power Manager calls this at task level. */
static volatile int gSlept, gWoke;
static USBPB gWakePB;

static long SleepProc(long message, SleepQRecPtr q) {
	int i;
	(void)q;
	if ((message == kSleepDemand || message == kSleepNow) && !gSlept) {
		gSlept = 1;
		Log("going to sleep");
		/* Remote wakeup: off. With it on, a device calling the sleeping Mac
		 * makes the module signal a USB resume; when that did not wake the
		 * Mac at once, the next wake hung it, power light on (2026-12-16,
		 * twice). Off, a caller just gets no answer, as from a Mac that is
		 * off; keyboard, power button, alarm and Wake-on-LAN still wake it. */
		if (gCtl && gCtl->remoteWake && gDev && !gEvDead) {
			/* As Mac OS X does: every link closed and every page stopped
			 * before the module may wake the Mac, so the only thing that
			 * can make it signal a resume is a device paging us. With the
			 * Magic Mouse still linked, the module signalled while the bus
			 * was suspended and the next wake hung in the display's handler
			 * (2026-12-16 22:41, with only remote wake on). Bounded by the
			 * timebase, not ticks, in case interrupts are off. */
			uint32_t t0, t;
			int n = 0, left;
			for (i = 0; i < gNDev; i++) {
				Dev *d = &gDevs[i];
				if (d->state == kPaging) { Cmd(0x0408, d->addr, 6); n++; }
				else if (d->state != kIdle && d->handle) {
					uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3); n++;
				}
			}
			__asm__ volatile ("mftb %0" : "=r"(t0));
			do {
				for (left = 0, i = 0; i < gNDev; i++) if (gDevs[i].state != kIdle) left++;
				if (!left && !gCmdN && !gCmdBusy) break;
				__asm__ volatile ("mftb %0" : "=r"(t));
			} while (t - t0 < 100000000u);
			__asm__ volatile ("mftb %0" : "=r"(t));
			Log("links closed for sleep: %d asked, %d still open, %lu ms", n, left,
			    (unsigned long)((t - t0) / 41667u));   /* timebase: bus / 4 */
			/* Each request waited for (it was left in flight as the bus
			 * suspended); remoteWake 2 clears it again at once, to tell the
			 * request itself from the module sleeping with it on. */
			for (n = 0; n < (gCtl->remoteWake == 2 ? 2 : 1); n++) {
				OSStatus e;
				InitPB(&gWakePB, gDev);
				gWakePB.usb.cntl.BMRequestType = 0x00;     /* standard, device */
				gWakePB.usb.cntl.BRequest = n ? 1 : 3;      /* CLEAR_FEATURE / SET_FEATURE */
				gWakePB.usb.cntl.WValue = 1;                /* DEVICE_REMOTE_WAKEUP */
				e = USBDeviceRequest(&gWakePB);
				__asm__ volatile ("mftb %0" : "=r"(t0));
				do __asm__ volatile ("mftb %0" : "=r"(t));
				while (e >= 0 && !gWakePB.usbRefcon && t - t0 < 42000000u);
				Log("remote wakeup %s: call %ld, done %ld, status %ld, %lu ms", n ? "cleared" : "asked",
				    (long)e, (long)gWakePB.usbRefcon, (long)gWakePB.usbStatus,
				    (unsigned long)((t - t0) / 41667u));
			}
		}
		gQuitting = 1;
		if (gEvPipe) (void)USBAbortPipeByReference(gEvPipe);
		if (gAclIn) (void)USBAbortPipeByReference(gAclIn);
		if (gAclOut) (void)USBAbortPipeByReference(gAclOut);
		gEvPipe = gAclIn = gAclOut = 0;
		for (i = 0; i < gNDev; i++) {
			Dev *d = &gDevs[i];
			if (d->cdm && d->buttons) CursorDeviceButtonUp(d->cdm);
			KeyboardGone(d);
			d->buttons = 0; d->hidReady = 0;
		}
	} else if (message == kSleepWakeUp && gSlept) {
		gSlept = 0;
		gWoke = 1;
	}
	return 0;
}
static RoutineDescriptor gSleepRD = BUILD_ROUTINE_DESCRIPTOR(uppSleepQProcInfo, SleepProc);
static SleepQRec gSleepQ;

/* ---- devices paired here: "os9lives Bluetooth Devices" in the Preferences
 * folder, one record each (address as HCI has it, link key, name). The
 * module's own key store is never written. */
typedef struct { uint8_t addr[6]; uint8_t key[16]; char name[32]; } KeyRec;

static OSErr KeysSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, "\pos9lives Bluetooth Devices", spec);
	return err;
}

static void LoadKeys(void) {
	FSSpec spec;
	short ref;
	KeyRec r;
	long n;
	if (KeysSpec(&spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
	for (;;) {
		Dev *d;
		n = sizeof(r);
		if (FSRead(ref, &n, &r) != noErr || n != sizeof(r)) break;
		if ((d = DevByAddr(r.addr, 1)) == NULL) break;
		{       /* an all-zero key: removed here, though the module still has a key for it */
			static const uint8_t z[16];
			if (!memcmp(r.key, z, 16)) {
				d->forgotten = 1; d->haveKey = 0; d->weInitiated = 3;
				Log("removed device %s: the module's key for it is not used", AddrStr(d->addr));
				continue;
			}
		}
		memcpy(d->key, r.key, 16); d->haveKey = 1;
		memcpy(d->name, r.name, 32); d->name[31] = 0;
		Log("paired device %s \"%s\" (key in our file)", AddrStr(d->addr), d->name);
	}
	(void)FSClose(ref);
}

static OSErr AudioSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, "\pos9lives Bluetooth Audio", spec);
	return err;
}
static void LoadAudio(void) {
	FSSpec spec;
	short ref;
	uint8_t be[6], le[6];
	long n = 6;
	int k;
	Dev *d;
	if (!gCtl || AudioSpec(&spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
	if (FSRead(ref, &n, be) == noErr && n == 6) {
		memcpy(gCtl->avAddr, be, 6);
		for (k = 0; k < 6; k++) le[k] = be[5 - k];
		if ((d = DevByAddr(le, 0)) != NULL) d->weInitiated = 3;    /* not paged at startup: it plays when asked */
		Log("headphones %s", AddrStr(le));
	}
	(void)FSClose(ref);
}
static void SaveAudio(void) {
	FSSpec spec;
	short ref;
	long n = 6;
	OSErr err = AudioSpec(&spec);
	if (!gCtl) return;
	if (err == fnfErr) err = FSpCreate(&spec, 'o9bt', 'pref', smSystemScript);
	if (err != noErr && err != dupFNErr) return;
	if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) return;
	(void)SetEOF(ref, 0);
	(void)FSWrite(ref, &n, gCtl->avAddr);
	(void)FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

static void SaveKeys(void) {
	FSSpec spec;
	short ref;
	int i;
	OSErr err = KeysSpec(&spec);
	if (err == fnfErr) err = FSpCreate(&spec, 'o9bt', 'pref', smSystemScript);
	if (err != noErr && err != dupFNErr) return;
	if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) return;
	(void)SetEOF(ref, 0);
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		KeyRec r;
		long n = sizeof(r);
		if (d->forgotten && d->moduleKey) {    /* removed, but the module keeps a key: remember not to use it */
			memset(&r, 0, sizeof(r)); memcpy(r.addr, d->addr, 6);
			(void)FSWrite(ref, &n, &r);
			continue;
		}
		if (!d->haveKey || d->temp) continue;
		memcpy(r.addr, d->addr, 6); memcpy(r.key, d->key, 16); memcpy(r.name, d->name, 32);
		(void)FSWrite(ref, &n, &r);
	}
	(void)FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

/* The panel's settings and what kind each device is, in "os9lives
 * Bluetooth Settings": a header, then one record per device whose class is
 * known. With no file: on, not discoverable, named as File Sharing names
 * this Mac. */
/* The file's layout, and why the module's address is in it: btsettings.h. */
static OSErr SettingsSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, kBtSettingsName, spec);
	return err;
}
static void LoadSettings(void) {
	FSSpec spec;
	short ref;
	SetHead h;
	long n = sizeof(h);
	uint32_t i;
	if (!gCtl) return;
	gCtl->power = 1; gCtl->discoverable = 0;
	{
		StringHandle sh = GetString(-16413);    /* Sharing Setup's computer name */
		if (sh && (*sh)[0]) { int len = (*sh)[0] > 63 ? 63 : (*sh)[0]; memcpy(gCtl->localName, *sh + 1, len); gCtl->localName[len] = 0; }
		else strcpy(gCtl->localName, "Mac mini");
	}
	if (SettingsSpec(&spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
	if (FSRead(ref, &n, &h) == noErr && n == sizeof(h) && h.magic == 'o9bs' && h.version == 1) {
		gCtl->power = h.power != 0;
		gCtl->discoverable = h.discoverable != 0;
		if (h.name[0]) { memcpy(gCtl->localName, h.name, 64); gCtl->localName[63] = 0; }
		for (i = 0; i < h.nDev && i < 64; i++) {
			SetDev r;
			Dev *d;
			n = sizeof(r);
			if (FSRead(ref, &n, &r) != noErr || n != sizeof(r)) break;
			if ((d = DevByAddr(r.addr, 0)) != NULL) memcpy(d->cod, r.cod, 3);
		}
		{       /* after the devices: the network access point, if one was chosen */
			SetPan t;
			n = sizeof(t);
			if (FSRead(ref, &n, &t) == noErr && n == sizeof(t) && t.magic == 'o9bn') {
				memcpy(gCtl->panAddr, t.addr, 6); memcpy(gPanSaved, t.addr, 6); memcpy(gMeSaved, t.me, 6);
				{
					SetSer r;
					n = sizeof(r);
					if (FSRead(ref, &n, &r) == noErr && n == sizeof(r) && r.magic == 'o9bR') {
						memcpy(gCtl->serAddr, r.addr, 6); memcpy(gSerSaved, r.addr, 6);
						{
							SetVoice v;
							n = sizeof(v);
							if (FSRead(ref, &n, &v) == noErr && n == sizeof(v) && v.magic == 'o9bV') {
								memcpy(gCtl->voiceAddr, v.addr, 6); memcpy(gVoiceSaved, v.addr, 6);
							}
						}
					}
				}
			}
		}
	}
	(void)FSClose(ref);
	gPower = gCtl->power != 0;
	Log("settings: Bluetooth %s, %sdiscoverable, name \"%s\"", gPower ? "on" : "off", gCtl->discoverable ? "" : "not ", gCtl->localName);
}
static void SaveSettings(void) {
	FSSpec spec;
	short ref;
	SetHead h;
	long n;
	int i;
	OSErr err = SettingsSpec(&spec);
	if (!gCtl) return;
	if (err == fnfErr) err = FSpCreate(&spec, 'o9bt', 'pref', smSystemScript);
	if (err != noErr && err != dupFNErr) return;
	if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) return;
	(void)SetEOF(ref, 0);
	memset(&h, 0, sizeof(h));
	h.magic = 'o9bs'; h.version = 1;
	h.power = gCtl->power; h.discoverable = gCtl->discoverable;
	memcpy(h.name, gCtl->localName, 63);
	for (i = 0; i < gNDev; i++) if (gDevs[i].cod[0] | gDevs[i].cod[1] | gDevs[i].cod[2]) h.nDev++;
	n = sizeof(h);
	(void)FSWrite(ref, &n, &h);
	for (i = 0; i < gNDev; i++) {
		SetDev r;
		if (!(gDevs[i].cod[0] | gDevs[i].cod[1] | gDevs[i].cod[2])) continue;
		memset(&r, 0, sizeof(r));
		memcpy(r.addr, gDevs[i].addr, 6); memcpy(r.cod, gDevs[i].cod, 3);
		n = sizeof(r);
		(void)FSWrite(ref, &n, &r);
	}
	{
		SetPan t;
		memset(&t, 0, sizeof(t));
		t.magic = 'o9bn'; memcpy(t.addr, gCtl->panAddr, 6); memcpy(t.me, gCtl->localAddr, 6);
		n = sizeof(t);
		(void)FSWrite(ref, &n, &t);
	}
	{
		SetSer r;
		memset(&r, 0, sizeof(r));
		r.magic = 'o9bR'; memcpy(r.addr, gCtl->serAddr, 6);
		n = sizeof(r);
		(void)FSWrite(ref, &n, &r);
	}
	{
		SetVoice v;
		memset(&v, 0, sizeof(v));
		v.magic = 'o9bV'; memcpy(v.addr, gCtl->voiceAddr, 6);
		n = sizeof(v);
		(void)FSWrite(ref, &n, &v);
	}
	(void)FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

/* A note on screen (Notification Manager) when pairing ends. */
static void Notify(int how, Dev *d) {
	static NMRec nm;
	static Str255 msg;
	const char *name = d && d->name[0] ? d->name : "the device";
	msg[0] = (unsigned char)snprintf((char *)msg + 1, 254, how == 1 ?
	    "Bluetooth: \"%s\" is paired and connected." : how == 3 ?
	    "Bluetooth: \"%s\" could not be paired: the number typed on it was not the one shown. Try again, and type the new number." :
	    "Bluetooth: \"%s\" could not be paired. Make sure it is on and discoverable, then try again.", name);
	(void)NMRemove(&nm);
	memset(&nm, 0, sizeof(nm));
	nm.qType = nmType;
	nm.nmMark = 0;
	nm.nmSound = (Handle)-1;
	nm.nmStr = msg;
	nm.nmResp = NULL;
	(void)NMInstall(&nm);
}

/* A note when an unpaired device tried to send a file or use the serial
 * port. At most one every 30 seconds: a phone retrying makes one note. */
static void NotifyStranger(Dev *d) {
	static NMRec nm;
	static Str255 msg;
	static unsigned long last;
	if (last && TickCount() - last < 30 * 60) return;
	last = TickCount();
	msg[0] = (unsigned char)snprintf((char *)msg + 1, 254,
	    "Bluetooth: \"%s\" tried to send something, but it is not paired with this computer. "
	    "To accept files from it, pair it in the Bluetooth control panel.",
	    d->name[0] ? d->name : AddrStr(d->addr));
	(void)NMRemove(&nm);
	memset(&nm, 0, sizeof(nm));
	nm.qType = nmType;
	nm.nmSound = (Handle)-1;
	nm.nmStr = msg;
	(void)NMInstall(&nm);
}

static OSStatus Start(void);

/* ---- media packets: RTP header, SBC payload header, as many SBC frames
 * as the sink's MTU takes (5 at the usual 672). */
#include <math.h>
static SbcEnc gSbc;
static uint32_t gAvSeq;
static double Now(void) {
	UnsignedWide u;
	Microseconds(&u);
	return (double)u.hi * 4294967296.0 + (double)u.lo;
}
static int AvPerPkt(void) {
	Dev *d = gAvDev;
	int fb, per;
	if (gSbcFresh) { gSbcFresh = 0; SbcInit(&gSbc, gAvMaxBp); }
	fb = SbcFrameBytes(&gSbc);
	per = ((d && d->avMtu ? d->avMtu : 672) - 13) / fb;
	if (per > 8) per = 8;
	if (gCtl && gCtl->devPer && (int)gCtl->devPer < per) per = (int)gCtl->devPer;
	if (per < 1) per = 1;
	return per;
}
/* pcm: per * 128 stereo frames; ts: RTP timestamp. Returns the length. */
static int AvBuild(uint8_t *pkt, const int16_t *pcm, int per, uint32_t ts) {
	uint8_t *q = pkt + 13;
	int done = 0, n = per * kSbcFrameSamples, made, fb = SbcFrameBytes(&gSbc);
	pkt[0] = 0x80; pkt[1] = 96;                         /* RTP v2, dynamic payload type */
	put16be(pkt + 2, (uint16_t)gAvSeq++);
	put32be(pkt + 4, ts);
	put32be(pkt + 8, 1);                                /* SSRC */
	pkt[12] = 0;
	while (done < n) {
		done += SbcEncode(&gSbc, pcm + 2 * done, n - done, q, &made);
		if (made) { q += fb; pkt[12]++; }
	}
	return (int)(q - pkt);
}

/* ---- the test tone: 440 Hz left, 1 kHz right, sent in step with the
 * clock a tenth of a second ahead (the sink buffers). Task time. */
static double gAvT0;
static uint32_t gAvSent, gAvStop;
static void AvFeed(void) {
	static uint8_t pkt[1100];
	static int16_t pcm[2 * 8 * kSbcFrameSamples];
	Dev *d = gAvDev;
	int per, i, k;
	double due;
	if (!d || !d->avMedRemote) return;
	per = AvPerPkt();
	if (!gAvT0) {
		gAvT0 = Now(); gAvSent = 0;
		gAvStop = (gCtl && gCtl->avSeconds ? gCtl->avSeconds : 5) * 44100u;
	}
	due = (Now() - gAvT0) * 44100.0 / 1e6 + 44100 * 0.1;
	while (gAvSent < gAvStop && gAvSent + per * kSbcFrameSamples <= due && AclRoom() >= 6) {
		for (i = 0; i < per * kSbcFrameSamples; i++) {
			double t = (double)(gAvSent + i) / 44100.0;
			pcm[2 * i] = (int16_t)(12000.0 * sin(2 * 3.14159265358979 * 440.0 * t));
			pcm[2 * i + 1] = (int16_t)(12000.0 * sin(2 * 3.14159265358979 * 1000.0 * t));
		}
		k = AvBuild(pkt, pcm, per, gAvSent);
		gAvSent += (uint32_t)(per * kSbcFrameSamples);
		(void)Serial(SihMedia, pkt, (void *)(uint32_t)k);
		if (gCtl) gCtl->avPackets++;
	}
	if (gAvSent >= gAvStop) {
		Log("test tone done: %lu samples, %lu packets", (unsigned long)gAvSent, (unsigned long)gAvSeq);
		(void)Serial(SihAvClose, NULL, NULL);
		gAvT0 = 0;
	}
}

/* ---- the Sound Manager's output device ('sdev' 'o9bt'): "Bluetooth Audio".
 * Registered by this application for every application. The Apple Mixer
 * does the mixing and conversion to 44.1 kHz 16-bit stereo; a Time Manager
 * task every 10 ms queues a secondary interrupt handler that takes the
 * mixer's output in step with the clock, applies the volume, and sends it
 * to the headphones (or throws it away at the same pace while they are
 * not there, so sounds still finish). */
static Component gSdev;
static ComponentInstance gMixer;
static volatile int gSdevOpen;
static volatile int gHsOpen;              /* the earpiece output (hsout.inc) */
static uint32_t gHwVol = 0x01000100;
static int gHwMute;
static TMTask gSdevTM;
static int gSdevTMOn;
static double gSdT0, gSdOpenT;
static uint32_t gSdSent, gSdPackets, gSdPulls;
enum { kFifo = 4096 };
static int16_t gFifo[2 * kFifo];
static int gFifoN;
static int gFifoReal;                     /* the fifo holds sound from the mixer, not padding */
static double gSdRetryT;

static uint32_t gSdFull, gSdJumps, gSdGap, gSdPumps;   /* for the log: stops for room, catch-ups, longest gap (us) */
static double gSdLast;
/* The bitpool follows the link, as each SBC frame carries its own (the sink
 * took any from 2 to gAvMaxBp). This module carries about 310 kbit/s to a
 * sink with nothing else connected, 53 needs 328 (2026-12-17): sound that
 * waits more than 60 ms for the radio, and waits longer than 0.3 s before,
 * lowers the bitpool, and 1.5 s with
 * the module's buffers never full raises it again. Not in the stream's
 * first second (its lead goes out in a burst, mice leave sniff), never
 * below 19 (about 130 kbit/s). */
static int gSdBp, gSdBpLow, gSdBpLast;     /* gSdBpLast: where the last stream ended, where the next starts */
static double gSdBpT, gSdFullT, gSdBehind;
static uint32_t gSdBpDowns;
static void AvAdapt(double now) {
	double behind = (now - gSdT0) * 44100.0 / 1e6 - gSdSent;     /* samples owed, past the 0.1 s lead */
	int bp = gSdBp ? gSdBp : gSdBpLast && gSdBpLast + 4 < gAvMaxBp ? gSdBpLast + 4 : gAvMaxBp;
	if (gSbcFresh) { gSbcFresh = 0; SbcInit(&gSbc, bp); }     /* a new stream: start at bp */
	else if (!gSdBp) gSbc.bitpool = bp;
	gSdBp = bp;
	if (!gSdT0 || now - gSdT0 < 1e6) return;
	if (behind > -4410 + 2646 && bp > 19 && now - gSdBpT > 300e3) {
		if (behind > gSdBehind) {           /* still falling behind: once draining, leave it */
			int step = 3 + (int)((behind + 4410 - 2646) / 2205);    /* 3, and 1 more for each 50 ms more */
			if (step > 12) step = 12;
			bp = bp - step < 19 ? 19 : bp - step;
			gSdBpDowns++;
		}
		gSdBpT = now; gSdBehind = behind;
	} else if (now - gSdFullT > 1.5e6 && now - gSdBpT > 1.5e6 && bp < gAvMaxBp) {
		bp += 2;
		if (bp > gAvMaxBp) bp = gAvMaxBp;
		gSdBpT = now;
	}
	gSbc.bitpool = bp;
	gSdBp = gSdBpLast = bp;
	if (bp < gSdBpLow || !gSdBpLow) gSdBpLow = bp;
}
static int gSdPeak;                       /* loudest sample from the mixer since the output opened (sampled) */
static void FifoFill(int want) {
	while (gFifoN < want) {
		SoundComponentDataPtr sd = NULL;
		long n;
		OSErr e = gMixer ? SoundComponentGetSourceData(gMixer, &sd) : -1;
		if (e != noErr || !sd || sd->sampleCount <= 0 || !sd->buffer) {
			memset(gFifo + 2 * gFifoN, 0, (size_t)(want - gFifoN) * 4);       /* nothing playing */
			gFifoN = want;
			return;
		}
		gFifoReal = 1;
		if (!gSdPulls++) Log("mixer gives '%.4s' %d ch %d bit, %ld frames", (char *)&sd->format, sd->numChannels, sd->sampleSize, sd->sampleCount);
		n = sd->sampleCount;
		if (n > kFifo - gFifoN) n = kFifo - gFifoN;
		if (sd->numChannels == 2 && sd->sampleSize == 16) {
			const int16_t *q = (const int16_t *)sd->buffer;
			long k;
			memcpy(gFifo + 2 * gFifoN, q, (size_t)n * 4);
			for (k = 0; k < 2 * n; k += 7) { int v = q[k] < 0 ? -q[k] : q[k]; if (v > gSdPeak) gSdPeak = v; }   /* for the log */
		} else memset(gFifo + 2 * gFifoN, 0, (size_t)n * 4);
		gFifoN += (int)n;
	}
}

static OSStatus SihSdevPump(void *a, void *b) {
	static uint8_t pkt[1100];
	Dev *d = gAvDev;
	int streaming, per, need, i;
	double now, due;
	(void)a; (void)b;
	if (!gSdevOpen) return noErr;
	streaming = gAvSource == 2 && gAvState == kAvStreaming && d && d->avMedRemote;
	/* Headphones on their way (paging takes up to a few seconds): hold the
	 * sound rather than lose its start; give up waiting after 6 s. */
	if (!streaming && gAvState >= kAvConnecting && gAvState < kAvStreaming && Now() - gSdOpenT < 10e6) {
		gSdT0 = 0;
		return noErr;
	}
	now = Now();
	if (streaming) AvAdapt(now);
	per = AvPerPkt();
	need = per * kSbcFrameSamples;
	if (streaming) {
		gSdPumps++;
		if (gSdLast && now - gSdLast > gSdGap) gSdGap = (uint32_t)(now - gSdLast);
		gSdLast = now;
	}
	if (!gSdT0) { gSdT0 = now; gSdSent = 0; }
	due = (now - gSdT0) * 44100.0 / 1e6 + (streaming ? 4410 : 0);
	if (streaming && gCtl && (gCtl->devFlags & 4)) due = gSdSent + 8.0 * need;    /* developer: as fast as the link takes it */
	if (due - gSdSent > 22050) { gSdSent = (uint32_t)due - (uint32_t)need; gSdJumps++; }     /* fell behind: catch up */
	while (gSdSent + need <= due) {
		if (streaming && AclRoom() < 6) { gSdFull++; gSdFullT = now; break; }
		FifoFill(need);
		/* A sound and no headphones (switched off and on, out of range):
		 * call them again, and hold the sound while they come. */
		if (!streaming && gFifoReal && gAvSource == 2 && (gAvState == kAvIdle || gAvState == kAvFailed || gAvState == kAvReady) &&
		    now - gSdRetryT > 10e6) {
			gSdRetryT = now;
			Log("a sound and no headphones: calling them");
			(void)SihSdevConnect(NULL, NULL);
			if (gAvState == kAvConnecting) { gSdOpenT = now; gSdT0 = 0; break; }
		}
		if (gHwMute) memset(gFifo, 0, (size_t)need * 4);
		else if (gHwVol != 0x01000100) {
			long l = (long)(gHwVol >> 16), r = (long)(gHwVol & 0xFFFF);
			for (i = 0; i < need; i++) {
				gFifo[2 * i] = (int16_t)(gFifo[2 * i] * l >> 8);
				gFifo[2 * i + 1] = (int16_t)(gFifo[2 * i + 1] * r >> 8);
			}
		}
		if (streaming) {
			/* RTP time: the frames sent on this stream, never restarted
			 * by the output closing and opening again (sinks drop
			 * packets that go back in time). */
			static uint32_t rtpTs;
			int k = AvBuild(pkt, gFifo, per, rtpTs);
			rtpTs += (uint32_t)pkt[12] * kSbcFrameSamples;
			AclSend(d->handle, d->avMedRemote, pkt, (uint16_t)k);
			gSdPackets++;
			if (gCtl) gCtl->avPackets++;
		}
		gFifoN -= need;
		if (gFifoN <= 0) gFifoReal = 0;
		if (gFifoN > 0) memmove(gFifo, gFifo + 2 * need, (size_t)gFifoN * 4);
		gSdSent += (uint32_t)need;
	}
	return noErr;
}

static pascal void SdevTimer(TMTaskPtr t) {
	(void)QueueSecondaryInterruptHandler(SihSdevPump, NULL, NULL, NULL);
	if (gSdevOpen) PrimeTime((QElemPtr)t, 10);
}

static void SdevClockStart(void) {
	static TimerUPP upp;
	if (gSdevTMOn) return;
	if (!upp) upp = NewTimerUPP(SdevTimer);
	memset(&gSdevTM, 0, sizeof(gSdevTM));
	gSdevTM.tmAddr = upp;
	InsXTime((QElemPtr)&gSdevTM);
	gSdevTMOn = 1;
	gSdT0 = 0; gFifoN = 0;
	PrimeTime((QElemPtr)&gSdevTM, 10);
}
static void SdevClockStop(void) {
	if (!gSdevTMOn) return;
	RmvTime((QElemPtr)&gSdevTM);
	gSdevTMOn = 0;
}

static OSStatus SihSdevConnect(void *a, void *b);

static ComponentResult InfoList(void *infoPtr, const void *items, int size, int count) {
	SoundInfoList *l = (SoundInfoList *)infoPtr;
	Handle h = NewHandle(size * count);
	if (!h) return MemError();
	memcpy(*h, items, (size_t)(size * count));
	l->count = (short)count;
	l->infoHandle = h;
	return noErr;
}

/* The built-in output's mute silences every output, Bluetooth Audio too
 * (the Sound Manager applies it; our mixer knows nothing of it): with the
 * speaker muted, as Startup Chime Volume keeps it for a silent chime,
 * Bluetooth Audio was silent (2026-12-17). Nothing plays through the speaker
 * while we are the output, so while our output is open the built-in mute is
 * lifted, and put back when it closes or we quit. Called from the output's
 * own open and close (task time, in the Sound Manager's call: a synchronous
 * sound, an alert, lets no other application run meanwhile). */
static Component Speaker(void) {
	static Component c;
	static int looked;
	if (!looked) {
		ComponentDescription cd, info;
		Component k = NULL;
		looked = 1;
		memset(&cd, 0, sizeof(cd));
		memset(&info, 0, sizeof(info));
		cd.componentType = kSoundOutputDeviceType;
		while ((k = FindNextComponent(k, &cd)) != NULL) {
			if (GetComponentInfo(k, &info, NULL, NULL, NULL) != noErr || info.componentManufacturer == 'o9lv') continue;
			c = k;
			break;
		}
		Log(c ? "built-in output '%.4s'" : "no built-in output", (char *)&info.componentSubType);
	}
	return c;
}
static void SpeakerMute(int force) {
	static int wasOpen;
	int open = (gSdevOpen || gHsOpen) && !force;
	if (!gCtl || (open == wasOpen && !force)) return;
	wasOpen = open;
	if (open && !gCtl->speakerMuteHeld && Speaker()) {
		short m = 0;
		if (GetSoundOutputInfo(Speaker(), siHardwareMute, &m) == noErr && m) {
			gCtl->speakerMuteHeld = 1;
			(void)SetSoundOutputInfo(Speaker(), siHardwareMute, (void *)0);
			Log("built-in output's mute lifted while a Bluetooth output plays (it silences ours too)");
		}
	} else if (!open && gCtl->speakerMuteHeld) {
		(void)SetSoundOutputInfo(Speaker(), siHardwareMute, (void *)1);
		gCtl->speakerMuteHeld = 0;
		Log("built-in output muted again");
	}
}

static volatile int gAskedVol;
static int gWasLevel = -1;
enum { kUsers = 8 };
static ComponentInstance gUsers[kUsers];  /* instances that set the output up: the last to close ends it */
static pascal ComponentResult SdevDispatch(ComponentParameters *params, Handle storage) {
	long *P = params->params;
	switch (params->what) {
	case kComponentOpenSelect:     /* storage: the instance itself, to tell instances apart */
		SetComponentInstanceStorage((ComponentInstance)P[0], (Handle)P[0]);
		return noErr;
	case kComponentCloseSelect:
		/* The Sound control panel opens and closes instances just to ask
		 * about the device: only the one that set up the output takes it down. */
		{
			int i, k = -1;
			for (i = 0; i < kUsers; i++) if (gUsers[i] && gUsers[i] == (ComponentInstance)storage) k = i;
			if (k < 0) return noErr;
			gUsers[k] = NULL;
			for (i = 0; i < kUsers; i++) if (gUsers[i]) return noErr;      /* others still playing */
		}
		gSdevOpen = 0;
		SdevClockStop();
		SpeakerMute(0);
		if (gWasLevel >= 0) { LMSetSdVolume((UInt8)((LMGetSdVolume() & ~7) | gWasLevel)); gWasLevel = -1; }
		if (gMixer) { CloseMixerSoundComponent(gMixer); gMixer = NULL; }
		Log("sound output closed: %lu packets, %lu mixer buffers, peak %d; %lu pumps, longest gap %lu ms, %lu stops for room, %lu catch-ups",
		    (unsigned long)gSdPackets, (unsigned long)gSdPulls, gSdPeak, (unsigned long)gSdPumps, (unsigned long)(gSdGap / 1000),
		    (unsigned long)gSdFull, (unsigned long)gSdJumps);
		if (gSdBpLow) Log("bitpool: lowest %d, last %d, %lu steps down", gSdBpLow, gSdBp, (unsigned long)gSdBpDowns);
		Log("ACL writes: %lu, average %lu us, longest %lu us; %lu dropped (link gone)", (unsigned long)gWrN,
		    gWrN ? (unsigned long)(gWrSum / gWrN * 6 / 250) : 0ul, (unsigned long)(gWrMax * 6 / 250), (unsigned long)gAclDropped);
		return noErr;
	case kComponentVersionSelect:  return 0x00010000;
	case kComponentRegisterSelect: return noErr;
	case kComponentCanDoSelect: {
		short w = *(short *)P;
		return (w >= -5 && w <= -1) || (w >= 1 && w <= 5) || (w >= 0x101 && w <= 0x108);
	}
	case kSoundComponentInitOutputDeviceSelect: {
		SoundComponentData out;
		OSErr e;
		memset(&out, 0, sizeof(out));
		out.format = k16BitBigEndianFormat;
		out.numChannels = 2;
		out.sampleSize = 16;
		out.sampleRate = rate44khz;
		out.sampleCount = 512;
		if (!gMixer && (e = OpenMixerSoundComponent(&out, 0, &gMixer)) != noErr) { Log("sound output: no mixer (%d)", e); return e; }
		{
			int i, k = -1;
			for (i = 0; i < kUsers; i++) if (gUsers[i] == (ComponentInstance)storage) k = i;
			for (i = 0; i < kUsers && k < 0; i++) if (!gUsers[i]) k = i;
			if (k >= 0) gUsers[k] = (ComponentInstance)storage;
		}
		if (gSdevOpen) return noErr;            /* already playing: one more user */
		gSdevOpen = 1;
		gSdPackets = gSdPulls = 0; gSdPeak = 0;
		gSdFull = gSdJumps = gSdGap = gSdPumps = 0; gSdLast = 0;
		gSdBp = gSdBpLow = 0; gSdBpT = 0; gSdBpDowns = 0; gSdBehind = -1e9;
		gWrSum = gWrMax = gWrN = 0;
		gSdOpenT = Now();
		/* The default output? Then the Sound Manager's question about the
		 * default volume comes to us. As the default, our volume is the
		 * one that counts: the Apple Mixer also scales everything by the
		 * global sound level (SdVolume), which the built-in output left as
		 * it was, so that goes to full while we play and back after. */
		{
			long v;
			gAskedVol = 0;
			(void)GetDefaultOutputVolume(&v);
			gWasLevel = -1;
			if (gAskedVol) {
				gWasLevel = LMGetSdVolume() & 7;
				LMSetSdVolume((UInt8)(LMGetSdVolume() | 7));
				Log("the default output (global level was %d)", gWasLevel);
			}
		}
		SpeakerMute(0);
		SdevClockStart();
		Log("sound output opened (volume %08lx%s)", (unsigned long)gHwVol, gHwMute ? ", muted" : "");
		(void)Serial(SihSdevConnect, NULL, NULL);
		return noErr;
	}
	case kSoundComponentGetSourceSelect:
		*(ComponentInstance *)P[0] = gMixer;
		return noErr;
	case kSoundComponentSetSourceSelect:
	case kSoundComponentSetOutputSelect:
		return noErr;
	case kSoundComponentGetInfoSelect: {
		OSType sel = (OSType)P[1];
		void *info = (void *)P[0];
		static const UnsignedFixed rates[1] = { rate44khz };
		static const short sizes[1] = { 16 }, chans[1] = { 2 };
		switch (sel) {
		case siSampleRate:          *(UnsignedFixed *)info = rate44khz; return noErr;
		case siSampleSize:          *(short *)info = 16; return noErr;
		case siNumberChannels:      *(short *)info = 2; return noErr;
		case siHardwareVolume:      *(long *)info = (long)gHwVol; gAskedVol = 1; return noErr;
		case siHardwareMute:        *(short *)info = (short)gHwMute; return noErr;
		case siSampleRateAvailable: return InfoList(info, rates, 4, 1);
		case siSampleSizeAvailable: return InfoList(info, sizes, 2, 1);
		case siChannelAvailable:    return InfoList(info, chans, 2, 1);
		}
		break;
	}
	case kSoundComponentSetInfoSelect: {
		OSType sel = (OSType)P[1];
		if (sel == siVolume) Log("sdev SetInfo volume %08lx (to the mixer)", (unsigned long)P[0]);
		if (sel != siHardwareVolume && sel != siVolume) Log("sdev SetInfo '%.4s' %08lx source %08lx", (char *)&sel, (unsigned long)P[0], (unsigned long)P[2]);
		switch (sel) {
		case siHardwareVolume: if (gHwVol != (uint32_t)P[0]) Log("sound output volume %08lx", (unsigned long)P[0]); gHwVol = (uint32_t)P[0]; return noErr;
		case siHardwareMute:   gHwMute = P[0] != 0; Log("sound output mute %d", gHwMute); return noErr;
		case siSampleRate: case siSampleSize: case siNumberChannels: return noErr;
		}
		break;
	}
	}
	if (params->what >= 0x101 && gMixer) return DelegateComponentCall(params, gMixer);
	return badComponentSelector;
}

static void SdevRegister(void) {
	static const unsigned char name[] = "\pBluetooth Audio";
	ComponentDescription cd;
	Handle nh = NewHandle(name[0] + 1);
	memset(&cd, 0, sizeof(cd));
	cd.componentType = kSoundOutputDeviceType;
	cd.componentSubType = 'o9bt';
	cd.componentManufacturer = 'o9lv';
	cd.componentFlags = (1L << 10) | (1L << 11);       /* k16BitOut | kStereoOut */
	if (nh) memcpy(*nh, name, name[0] + 1u);
	gSdev = RegisterComponent(&cd, NewComponentRoutineUPP(SdevDispatch), registerComponentGlobal, nh, NULL, NULL);
	Log("sound output device %s", gSdev ? "registered" : "NOT registered");
}

#include "hsout.inc"
#include "avrcp.inc"

int main(void) {
	EventRecord ev;
	unsigned long flushAt = 0;
	static uint32_t seen, gAvSeen, gForgetSeen, gSetSeen, gLinkSeen;

	LogInit();
	Log("os9lives Bluetooth starting");
	(void)AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, NewAEEventHandlerUPP(QuitHandler), 0, false);
	CtlInit();
	LoadKeys();
	LoadAudio();
	LoadSettings();
	gSleepQ.sleepQType = sleepQType;
	gSleepQ.sleepQProc = (SleepQUPP)&gSleepRD;
	SleepQInstall(&gSleepQ);
	SdevRegister();
	if (gCtl) seen = gCtl->connectRequests, gRawSeen = gCtl->rawSeq, gKeySeen = gCtl->keySeq,
	          gPairSeen = gCtl->pairSeq, gPickSeen = gCtl->pickSeq, gCtl->pairState = kPairIdle,
	          gAvSeen = gCtl->avSeq, gForgetSeen = gCtl->forgetSeq,
	          gSetSeen = gCtl->settingsSeq, gLinkSeen = gCtl->linkSeq;
	PanAttach();
	RfStart();
	while (!gQuit && Start() != noErr) { HsOutTask(); Pause(10 * 60); }     /* no module yet: try again */
	while (!gQuit) {
		if (WaitNextEvent(highLevelEventMask, &ev, gAvState == kAvStreaming && gAvSource == 1 ? 0 : 6, NULL) && ev.what == kHighLevelEvent)
			(void)AEProcessAppleEvent(&ev);
		if ((long)(TickCount() - gCancelUntil) < 0) CancelLocatorQuestion();
		MakeCursorDevices();
		gKCHR = (Ptr)GetScriptManagerVariable(smKCHRCache);
		if (gCtl && gCtl->connectRequests != seen) { seen = gCtl->connectRequests; Log("Connect asked"); (void)Serial(SihConnect, NULL, NULL); }
		if (gCtl && gCtl->rawSeq != gRawSeen) { static uint8_t raw[260]; gRawSeen = gCtl->rawSeq; memcpy(raw, gCtl->raw, sizeof(raw)); (void)Serial(SihRaw, raw, NULL); }
		if (gCtl && gCtl->keySeq != gKeySeen) {
			static uint8_t k[22];
			gKeySeen = gCtl->keySeq;
			memcpy(k, gCtl->keyAddr, 6); memcpy(k + 6, gCtl->key, 16);
			(void)Serial(SihKey, k, NULL);
		}
		if (gCtl && gCtl->forgetSeq != gForgetSeen) {
			static uint8_t f[6];
			gForgetSeen = gCtl->forgetSeq;
			memcpy(f, gCtl->forgetAddr, 6);
			(void)Serial(SihForget, f, NULL);
		}
		if (gCtl && gCtl->settingsSeq != gSetSeen) {
			gSetSeen = gCtl->settingsSeq;
			gCtl->localName[sizeof(gCtl->localName) - 1] = 0;
			(void)Serial(SihSettings, (void *)(uint32_t)gPower, NULL);
			gSettingsDirty = 1;
		}
		if (gCtl && gCtl->linkSeq != gLinkSeen) {
			static uint8_t l[6];
			gLinkSeen = gCtl->linkSeq;
			memcpy(l, gCtl->linkAddr, 6);
			(void)Serial(SihLink, l, (void *)(uint32_t)gCtl->linkWant);
		}
		if (gCtl && gCtl->pairSeq != gPairSeen) { gPairSeen = gCtl->pairSeq; (void)Serial(SihSearch, NULL, NULL); }
		if (gCtl && gCtl->pickSeq != gPickSeen) { gPickSeen = gCtl->pickSeq; (void)Serial(SihPick, (void *)gCtl->pairPick, NULL); }
		if (gCtl && gCtl->avSeq != gAvSeen) {
			static uint8_t a[6];
			gAvSeen = gCtl->avSeq;
			memcpy(a, gCtl->avAddr, 6);
			gAvT0 = 0; gCtl->avPackets = 0;
			gAvSource = gCtl->avSeconds ? 1 : 2;
			(void)Serial(SihAudio, a, NULL);
		}
		if (gAvState == kAvStreaming && gAvSource == 1) AvFeed();
		{       /* network traffic: mice and keyboards out of sniff; 5 s without, back in */
			static int busy;
			int now = gPanUp && TickCount() - gPanBusyT < 5 * 60;
			if (now != busy) { busy = now; (void)Serial(SihQuietPan, (void *)(uint32_t)now, NULL); }
		}
		{       /* TCP/IP uses the Bluetooth port: connect to the access point, every 15 s while not */
			static int bound;
			if (gCtl && memcmp(gSerSaved, gCtl->serAddr, 6)) {   /* a new serial device: kept too */
				memcpy(gSerSaved, gCtl->serAddr, 6);
				gSettingsDirty = 1;
				{ uint8_t le[6]; int k; for (k = 0; k < 6; k++) le[k] = gSerSaved[5 - k]; Log("serial port device: %s", AddrStr(le)); }
			}
			if (gCtl && memcmp(gVoiceSaved, gCtl->voiceAddr, 6)) {   /* a new sound input headset: kept too */
				memcpy(gVoiceSaved, gCtl->voiceAddr, 6);
				gSettingsDirty = 1;
				{ uint8_t le[6]; int k; for (k = 0; k < 6; k++) le[k] = gVoiceSaved[5 - k]; Log("sound input headset: %s", AddrStr(le)); }
			}
			if (gCtl && memcmp(gPanSaved, gCtl->panAddr, 6)) {   /* a new access point: kept for next time */
				memcpy(gPanSaved, gCtl->panAddr, 6);
				gSettingsDirty = 1;
				{ uint8_t le[6]; int k; for (k = 0; k < 6; k++) le[k] = gPanSaved[5 - k]; Log("network access point: %s", AddrStr(le)); }
			}
			static unsigned long leftAt;
			if (gPan && gPan->ipBound != (uint32_t)bound) {
				bound = (int)gPan->ipBound;
				Log("network port: TCP/IP %s", bound ? "uses it" : "left it");
				leftAt = TickCount();
			}
			/* Hang up 10 s after TCP/IP leaves: it leaves and comes back
			 * while it asks DHCP, and when its control panel is saved. */
			if (gPan && !bound && gPanUp && TickCount() - leftAt > 10 * 60) (void)Serial(SihPanHangup, NULL, NULL);
			PanMaybeDial(0);
		}
		if (gKeysDirty) { gKeysDirty = 0; SaveKeys(); }
		if (gSettingsDirty) { gSettingsDirty = 0; SaveSettings(); }
		if (gAudioDirty) { gAudioDirty = 0; SaveAudio(); }
		RfTask();
		HsOutTask();
		AvcTask();
		if (gNotify) { int how = gNotify; gNotify = 0; Notify(how, gNotifyDev); }
		if (gStranger) { Dev *sd = gStranger; Log("%s: not paired: RFCOMM refused", AddrStr(sd->addr)); NotifyStranger(sd); gStranger = NULL; }
		Publish();
		if ((long)(TickCount() - flushAt) >= 0) { flushAt = TickCount() + 5 * 60; FlushLog(); }
		if (gWoke) {
			int i;
			gWoke = 0;
			/* Each step is on disk before the next: a freeze here leaves the
			 * step it died in (2026-12-16: device wakes froze with this
			 * running, never without it). */
			Log("awake: starting again");
			FlushLog();
			Pause(3 * 60);              /* USB comes back first */
			Log("wake: disposing pointer devices");
			FlushLog();
			for (i = 0; i < gNDev; i++)
				if (gDevs[i].cdm) { (void)CursorDeviceDisposeDevice(gDevs[i].cdm); gDevs[i].cdm = NULL; }
			Log("wake: opening the module");
			FlushLog();
			while (!gQuit && Start() != noErr) Pause(5 * 60);
			Log("wake: module open");
			/* Remote wakeup off again until the next sleep asks for it: with
			 * it left on through a wake, the next sleep's wake hung in the
			 * display's handler, every time (2026-12-16, 3 of 3; the first
			 * sleep with it on always woke). */
			if (gCtl && gCtl->remoteWake && gDev) {
				USBPB pb;
				OSStatus e;
				InitPB(&pb, gDev);
				pb.usb.cntl.BMRequestType = 0x00;   /* standard, device */
				pb.usb.cntl.BRequest = 1;           /* CLEAR_FEATURE */
				pb.usb.cntl.WValue = 1;             /* DEVICE_REMOTE_WAKEUP */
				e = Run(USBDeviceRequest, &pb, 120);
				Log("wake: remote wakeup cleared: %ld, status %ld", (long)e, (long)pb.usbStatus);
			}
			FlushLog();
			gEvDead = gAclDead = 0;
		}
		if (gSlept) continue;
		if (gEvDead || gAclDead) {
			/* The module went away (restarted, or switched back to proxy
			 * mode by something else): open it again and reconnect. */
			Log("lost the module (%s pipe): starting again", gEvDead ? "event" : "ACL");
			while (!gQuit && Start() != noErr) Pause(5 * 60);
		}
	}
	Log("quitting");
	PanDetach();
	RfQuit();
	SleepQRemove(&gSleepQ);
	gSdevOpen = 0;
	SpeakerMute(1);
	SdevClockStop();
	if (gWasLevel >= 0) LMSetSdVolume((UInt8)((LMGetSdVolume() & ~7) | gWasLevel));
	if (gSdev) (void)UnregisterComponent(gSdev);
	HsOutQuit();
	Stop();
	if (gCtl) gCtl->running = 0;
	FlushLog();
	return 0;
}

static OSStatus Start(void) {
	int i;
	OSStatus err;
	gQuitting = 1;                  /* old completions, if any, end quietly */
	Abort(gEvPipe); Abort(gAclIn); Abort(gAclOut); Abort(gScoIn); Abort(gScoOut);
	Pause(10);
	gCmdN = 0; gCmdBusy = gCtlBusy = 0; gPagingBusy = 0; gReady = 0;
	gOutHead = gOutTail = 0; gOutBusy = 0;
	gEvHead = gEvTail = 0;
	gEvDead = gAclDead = 0;
	gEvPipe = gAclIn = gAclOut = 0;
	for (i = 0; i < gNDev; i++) {
		Dev *d = &gDevs[i];
		if (d->cdm && d->buttons) CursorDeviceButtonUp(d->cdm);
		d->buttons = 0; d->hidReady = 0; d->state = kIdle;
		d->weInitiated = DevKind(d) == kKindAudio ? 3 : 0;    /* headphones: called when there is sound, not at startup */
	}
	if ((err = OpenHci()) != noErr) return err;
	gQuitting = 0;
	if (gCtl) gCtl->running = 2;
	EvRead();
	AclRead();
	return Serial(SihSetup, NULL, NULL);
}
