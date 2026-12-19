/*
 * os9lives -- Bluetooth control strip module.
 *
 * The Control Strip side of os9lives Bluetooth (src/btd, the HID host): the
 * Bluetooth mark, the paired devices and whether each is connected, and
 * "Connect Devices", which asks the host to call every paired device that is
 * not connected. They talk through the host's control block (Gestalt
 * 'btCt').
 *
 * A native module: a code fragment whose main entry point Control Strip calls
 * with each message (the cfrg in btstrip.r; the entry is StripMain), as
 * src/airportstrip. The icon is drawn, not read from a file.
 */
#include <string.h>
#include <ControlStrip.h>
#include <Files.h>
#include <Folders.h>
#include <Menus.h>
#include <MixedMode.h>
#include <Processes.h>
#include <QuickDraw.h>
#include <Traps.h>
#include <Gestalt.h>
#include "btlogo.h"
#include <stdio.h>
#include <Sound.h>

static UniversalProcPtr csTrap(void) { return GetToolTrapAddress(_ControlStripDispatch); }

static short trackPopup(const Rect *r, MenuHandle m) {
	return (short)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(short))) |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))),
		0x0408, r, m);
}

static void showHelp(const Rect *r, StringPtr s) {
	(void)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(short))) |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))),
		0x040A, r, s);
}

/* The mark, then the popup arrow every module with a menu shows (Apple
 * draws it into its modules' pictures): 4 by 8, black, its right edge 4
 * pixels in from the module's. */
enum { kWidth = 31, kLogoX = 4, kArrowW = 4, kArrowH = 8, kArrowRight = 4 };

/* The host's control block (src/btd/btd.c BtCtl). */
typedef struct {
	UInt32 magic, version, connectRequests, running, nDev;
	struct { UInt8 addr[6]; UInt8 state; UInt8 hid; } dev[8];
	UInt32 rawSeq;
	UInt8  raw[260];
	UInt32 keySeq;
	UInt8  keyAddr[6];
	UInt8  key[16];
	UInt32 pairSeq, pairState, nFound;
	struct { UInt8 addr[6]; UInt8 cod[3]; UInt8 named; char name[32]; } found[8];
	UInt32 pairPick, pickSeq;
	char   devName[8][32];
} BtCtl;
enum { kPairIdle, kPairSearching, kPairFound, kPairPairing, kPairDone, kPairFailed };

static BtCtl *ctl(void) {
	long v;
	if (Gestalt('btCt', &v) != noErr || v == 0) return NULL;
	return ((BtCtl *)v)->magic == 'btCt' ? (BtCtl *)v : NULL;
}

/* The Bluetooth mark (btlogo.h, from scripts/btlogo.py): each pixel is the
 * strip's own background, then the blue badge, then the white rune, by how
 * much of the pixel each covers. */
static void draw(const Rect *status, GrafPtr port) {
	static const RGBColor blue = { 0x0000, 0x7A7A, 0xD9D9 };
	GrafPtr saved;
	short x0, y0, i, j;
	GetPort(&saved);
	if (port) SetPort(port);
	x0 = status->left + kLogoX;
	y0 = status->top + ((status->bottom - status->top) - kLogoH) / 2;
	for (j = 0; j < kLogoH; j++)
		for (i = 0; i < kLogoW; i++) {
			unsigned a = kLogoBadge[j * kLogoW + i], t = kLogoRune[j * kLogoW + i];
			RGBColor c;
			if (a == 0) continue;
			GetCPixel(x0 + i, y0 + j, &c);
			c.red   = (unsigned short)((c.red   * (255 - a) + blue.red   * a) / 255);
			c.green = (unsigned short)((c.green * (255 - a) + blue.green * a) / 255);
			c.blue  = (unsigned short)((c.blue  * (255 - a) + blue.blue  * a) / 255);
			if (t) {
				unsigned w = t * a / 255;
				c.red   = (unsigned short)((c.red   * (255 - w) + 0xFFFFu * w) / 255);
				c.green = (unsigned short)((c.green * (255 - w) + 0xFFFFu * w) / 255);
				c.blue  = (unsigned short)((c.blue  * (255 - w) + 0xFFFFu * w) / 255);
			}
			SetCPixel(x0 + i, y0 + j, &c);
		}
	{
		static const RGBColor black = { 0, 0, 0 };
		RGBColor was;
		short ax = status->right - kArrowRight - kArrowW, ay = status->top + ((status->bottom - status->top) - kArrowH) / 2;
		GetForeColor(&was);
		RGBForeColor(&black);
		PenNormal();
		for (j = 0; j < kArrowH; j++) {
			short len = j < kArrowH / 2 ? j + 1 : kArrowH - j;
			MoveTo(ax, ay + j);
			LineTo(ax + len - 1, ay + j);
		}
		RGBForeColor(&was);
	}
	SetPort(saved);
}

static void addItem(MenuHandle m, const char *text, Boolean enabled) {
	unsigned char t[80];
	short n;
	t[0] = (unsigned char)snprintf((char *)t + 1, sizeof(t) - 1, "%s", text);
	AppendMenu(m, "\p ");                  /* text set below: no metacharacters */
	n = CountMenuItems(m);
	SetMenuItemText(m, n, t);
	if (!enabled) DisableMenuItem(m, n);
}

static void click(const Rect *status) {
	static const char *const kState[] = { "Not connected", "Connecting", "Connected", "Connected" };
	BtCtl *b = ctl();
	MenuHandle m = NewMenu(31378, "\p");
	short hit, connectItem = 0, pairItem = 0, firstFound = 0;
	UInt32 i;
	char line[80];
	if (m == NULL) return;
	if (b == NULL || b->running == 0) {
		addItem(m, "Bluetooth is off", false);
	} else {
		for (i = 0; i < b->nDev && i < 8; i++) {
			const UInt8 *a = b->dev[i].addr;
			const char *st = b->dev[i].hid ? "Connected" : kState[b->dev[i].state & 3];
			if (b->devName[i][0]) snprintf(line, sizeof(line), "%.31s: %s", b->devName[i], st);
			else snprintf(line, sizeof(line), "%02X:%02X:%02X:%02X:%02X:%02X: %s", a[0], a[1], a[2], a[3], a[4], a[5], st);
			addItem(m, line, false);
		}
		if (b->nDev) AppendMenu(m, "\p(-");
		addItem(m, "Connect Devices", b->running == 2);
		connectItem = CountMenuItems(m);
		AppendMenu(m, "\p(-");
		switch (b->pairState) {
		case kPairSearching: addItem(m, "Searching for Devices\311", false); break;
		case kPairPairing:   addItem(m, "Pairing\311", false); break;
		case kPairFound:
			if (b->nFound == 0) addItem(m, "No Devices Found", false);
			for (i = 0; i < b->nFound && i < 8; i++) {
				const UInt8 *a = b->found[i].addr;
				if (b->found[i].name[0]) snprintf(line, sizeof(line), "Pair with \322%.31s\323", b->found[i].name);
				else snprintf(line, sizeof(line), "Pair with %02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
				addItem(m, line, true);
				if (i == 0) firstFound = CountMenuItems(m);
			}
			/* and search again */
			__attribute__((fallthrough));
		default:
			addItem(m, "Pair New Device\311", b->running == 2);
			pairItem = CountMenuItems(m);
		}
	}
	hit = trackPopup(status, m);
	DisposeMenu(m);
	if (!b || hit <= 0) return;
	if (hit == connectItem) b->connectRequests++;
	else if (hit == pairItem) b->pairSeq++;
	else if (firstFound && hit >= firstFound && hit < firstFound + (short)b->nFound) {
		b->pairPick = (UInt32)(hit - firstFound);
		b->pickSeq++;
	}
}

long StripMain(long message, long params, Rect *status, GrafPtr port);
long StripMain(long message, long params, Rect *status, GrafPtr port) {
	(void)params;
	switch (message) {
	case sdevInitModule:
		return 0;
	case sdevFeatures:
		return (1L << sdevWantMouseClicks) | (1L << sdevDontAutoTrack) | (1L << sdevHasCustomHelp);
	case sdevGetDisplayWidth:
		return kWidth;
	case sdevDrawStatus:
		if (status) draw(status, port);
		return 0;
	case sdevMouseClick:
		if (status) click(status);
		return 0;
	case sdevShowBalloonHelp:
		if (status) showHelp(status, "\pBluetooth. Shows your paired Bluetooth devices. Connect Devices "
		                     "connects any that are on but not connected; Pair New Device "
		                     "looks for a new mouse to use with this computer.");
		return 0;
	}
	return 0;
}
