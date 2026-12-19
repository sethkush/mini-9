/* os9lives -- Mouse Fix, a background-only application ('appe').
 *
 * Some USB mice describe 16-bit (or 12-bit) movement in their HID report
 * descriptor, and Mac OS 9's USB mouse support reads every report as the
 * fixed boot-protocol layout -- buttons, X, Y, wheel, one byte each. The Gtech
 * "Lenovo Eos" receiver (1a81:1021) is one: read that way, Y comes out of X's
 * high byte and the pointer will not move vertically.
 *
 * Every HID boot mouse also has to understand the boot protocol, and asked
 * for it (SET_PROTOCOL 0), such a mouse sends exactly the layout OS 9
 * expects. So this asks the receivers known to need it (only the Gtech, for
 * now -- other mice are left alone) for it, once per interface, rechecking every few seconds so that a mouse plugged in later,
 * or reset by sleep, is caught too.
 *
 * Each request is made with Preferences:os9lives-mousefix-busy present. If
 * that file is there at launch, a request crashed the Mac last time (MacsBug
 * restarts it), so this run does nothing and deletes it: a fault costs one
 * restart, never a loop.
 *
 * What it did goes to Preferences:os9lives-mousefix.log. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <AppleEvents.h>
#include <Events.h>
#include <Files.h>
#include <Folders.h>
#include <Script.h>
#include <USB.h>

#define kMaxSeen 32

static short gLogRef;
static USBReference gSeen[kMaxSeen];
static int gSeenCount;

static void logLine(const char *fmt, ...) {
	char b[160];
	long n;
	va_list ap;
	if (gLogRef == 0) return;
	n = snprintf(b, sizeof(b), "%5lus ", TickCount() / 60);
	va_start(ap, fmt);
	n += vsnprintf(b + n, sizeof(b) - (size_t)n, fmt, ap);
	va_end(ap);
	if (n > (long)sizeof(b) - 2) n = (long)sizeof(b) - 2;
	b[n++] = '\r';
	(void)FSWrite(gLogRef, &n, b);
	(void)FlushVol(NULL, 0);
}

static FSSpec gBusy;

static void busy(int on) {
	short ref;
	if (on) {
		(void)FSpCreate(&gBusy, 'OS9L', 'TEXT', smSystemScript);
		if (FSpOpenDF(&gBusy, fsWrPerm, &ref) == noErr) FSClose(ref);
	} else (void)FSpDelete(&gBusy);
	(void)FlushVol(NULL, gBusy.vRefNum);
}

static void logOpen(void) {
	short v; long d;
	FSSpec spec;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, "\pos9lives-mousefix.log", &spec);
	if (err != noErr && err != fnfErr) return;
	(void)FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
	if (FSpOpenDF(&spec, fsRdWrPerm, &gLogRef) != noErr) { gLogRef = 0; return; }
	(void)SetEOF(gLogRef, 0);
}

static int seen(USBReference r) {
	int i;
	for (i = 0; i < gSeenCount; i++) if (gSeen[i] == r) return 1;
	return 0;
}

static void remember(USBReference r) {
	if (gSeenCount < kMaxSeen) gSeen[gSeenCount++] = r;
	else { memmove(gSeen, gSeen + 1, sizeof(gSeen[0]) * (kMaxSeen - 1)); gSeen[kMaxSeen - 1] = r; }
}

static void done(USBPB *pb) { pb->usbRefcon = 1; }

static OSStatus setBootProtocol(USBReference ref, UInt8 iface) {
	static USBPB pb;
	EventRecord ev;
	unsigned long end;
	OSStatus err;

	memset(&pb, 0, sizeof(pb));
	pb.pbLength = sizeof(pb);
	pb.pbVersion = kUSBCurrentPBVersion;
	pb.usbReference = ref;
	pb.usbCompletion = done;
	pb.usb.cntl.BMRequestType = 0x21;      /* host to device, class, interface */
	pb.usb.cntl.BRequest = 0x0B;           /* SET_PROTOCOL */
	pb.usb.cntl.WValue = 0;                /* boot */
	pb.usb.cntl.WIndex = iface;
	err = USBDeviceRequest(&pb);
	if (err < 0) return err;            /* positive: queued, completion pending */
	end = TickCount() + 120;
	while (pb.usbRefcon == 0 && (long)(TickCount() - end) < 0)
		(void)WaitNextEvent(0, &ev, 1, NULL);
	return pb.usbRefcon ? pb.usbStatus : -1;
}

static void sweep(void) {
	USBReference ref = 0;
	CFragConnectionID conn;
	int n = 0;

	while (USBGetNextDeviceByClass(&ref, &conn, kUSBHIDClass, 1 /* boot */,
	                               kUSBMouseInterfaceProtocol) == noErr && n++ < 16) {
		USBInterfaceDescriptor id;
		USBDeviceDescriptor dd;
		USBInterfaceRef r = ref;
		OSStatus err;
		uint16_t vid, pid;
		if (seen(ref)) continue;
		remember(ref);
		/* Asked of an interface, the USB Manager answers with its device. */
		memset(&dd, 0, sizeof(dd));
		if (USBGetDeviceDescriptor(&r, &dd, sizeof(dd)) != noErr) continue;
		vid = (uint16_t)((dd.vendor >> 8) | (dd.vendor << 8));      /* USB is little-endian */
		pid = (uint16_t)((dd.product >> 8) | (dd.product << 8));
		if (!(vid == 0x1A81 && pid == 0x1021)) {
			logLine("%08lx: mouse %04x:%04x left alone", (unsigned long)ref, vid, pid);
			continue;
		}
		r = ref;
		memset(&id, 0, sizeof(id));
		if (USBGetInterfaceDescriptor(&r, &id, sizeof(id)) != noErr) {
			logLine("%08lx: no interface descriptor; skipped", (unsigned long)ref);
			continue;
		}
		busy(1);
		err = setBootProtocol(ref, id.interfaceNumber);
		busy(0);
		logLine("%08lx: mouse interface %u -> boot protocol: %ld", (unsigned long)ref,
		        (unsigned)id.interfaceNumber, (long)err);
	}
}

int main(void) {
	EventRecord ev;
	unsigned long next = 0;

	short v; long d;

	logOpen();
	logLine("Mouse Fix");
	if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d) != noErr)
		return 0;
	if (FSMakeFSSpec(v, d, "\pos9lives-mousefix-busy", &gBusy) == noErr) {
		logLine("a request crashed the Mac last time; off for this boot");
		busy(0);
		if (gLogRef) FSClose(gLogRef);
		return 0;
	}
	for (;;) {
		if ((long)(TickCount() - next) >= 0) {
			sweep();
			next = TickCount() + 3 * 60;
		}
		if (WaitNextEvent(highLevelEventMask, &ev, 60, NULL) &&
		    ev.what == kHighLevelEvent) {
			/* A quit Apple event (at shutdown) is the only thing it
			 * listens for, and the only way it ends. */
			if (ev.message == kCoreEventClass) break;
		}
	}
	logLine("quit");
	if (gLogRef) FSClose(gLogRef);
	return 0;
}
