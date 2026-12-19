/*
 * os9lives -- the Bluetooth control panel.
 *
 * A control panel the way Mac OS 9's own are made (Sound, Energy Saver,
 * Appearance): an application of type 'APPC' in the Control Panels folder,
 * one window of Appearance controls, quitting when the window closes.
 * Laid out after Sound: tabs, a framed list with a header and small icons,
 * a group box for the selected item, and a bar along the bottom for the
 * setting that is always there (Sound's volume; here Bluetooth On/Off and
 * Pair New Device).
 *
 *   Devices    the paired devices: icon, name, kind, connected or not;
 *              Connect/Disconnect and Remove for the one selected.
 *   Settings   this computer's Bluetooth name and address; Discoverable.
 *
 * It talks to the host (src/btd, "os9lives Bluetooth" in Extensions)
 * through the control block, Gestalt 'btCt' (src/btd/btctl.h): it reads
 * what the host publishes a few times a second and asks for things by
 * filling fields and bumping their sequence numbers.
 */
#include <string.h>
#include <stdio.h>
#include <AppleEvents.h>
#include <Appearance.h>
#include <ControlDefinitions.h>
#include <Controls.h>
#include <Devices.h>
#include <Dialogs.h>
#include <Events.h>
#include <Fonts.h>
#include <Gestalt.h>
#include <Icons.h>
#include <LowMem.h>
#include <MacWindows.h>
#include <Menus.h>
#include <Processes.h>
#include <QuickDraw.h>
#include <Resources.h>
#include <TextEdit.h>
#include <TextUtils.h>
#include <ToolUtils.h>
#include <Scrap.h>
#include <Sound.h>
#include <StandardFile.h>
#include "../btd/btctl.h"

/* ------------------------------------------------------------ the host */

static BtCtl *Ctl(void) {
	long v;
	BtCtl *b;
	if (Gestalt('btCt', &v) != noErr || v == 0) return NULL;
	b = (BtCtl *)v;
	if (b->magic != 'btCt' || b->version < 2 || b->running == 0) return NULL;
	return b;
}

/* What the window shows, copied from the control block; redrawn when it
 * changes. */
typedef struct {
	int      up;                    /* the host runs, version 2 or later */
	int      ready;                 /* ...and has the module open */
	int      power, discoverable;
	char     name[64];
	uint8_t  addr[6];
	int      n;
	struct { uint8_t addr[6]; int state, hid, kind; char name[32]; } dev[kCtlDevs];
	int      avState;
	uint8_t  avAddr[6];
	uint8_t  panAddr[6];            /* the device TCP/IP's "Bluetooth" port connects to */
	uint8_t  serAddr[6];            /* the device the Bluetooth Serial port dials */
	uint8_t  voiceAddr[6];          /* the headset used for sound input */
	int      panState;
	int      v6;                    /* the host knows headsets */
} Snap;
static Snap gSnap;

static void TakeSnap(Snap *s) {
	BtCtl *b = Ctl();
	int i;
	memset(s, 0, sizeof(*s));
	if (!b) return;
	s->up = 1;
	s->ready = b->running == 2;
	s->power = b->power != 0;
	s->discoverable = b->discoverable != 0;
	memcpy(s->name, b->localName, sizeof(s->name) - 1);
	memcpy(s->addr, b->localAddr, 6);
	s->n = b->nDev > kCtlDevs ? kCtlDevs : (int)b->nDev;
	for (i = 0; i < s->n; i++) {
		memcpy(s->dev[i].addr, b->dev[i].addr, 6);
		s->dev[i].state = b->dev[i].state;
		s->dev[i].hid = b->dev[i].hid;
		s->dev[i].kind = b->devKind[i];
		memcpy(s->dev[i].name, b->devName[i], 31);
	}
	s->avState = (int)b->avState;
	memcpy(s->avAddr, b->avAddr, 6);
	if (b->version >= 3) { memcpy(s->panAddr, b->panAddr, 6); s->panState = (int)b->panState; memcpy(s->serAddr, b->serAddr, 6); }
	if (b->version >= 6) { memcpy(s->voiceAddr, b->voiceAddr, 6); s->v6 = 1; }
}

static void AddrText(const uint8_t *a, char *out) {
	sprintf(out, "%02X-%02X-%02X-%02X-%02X-%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static const char *KindText(int k) {
	static const char *const t[] = { "Device", "Mouse", "Keyboard", "Headphones", "Phone", "Computer", "Headset" };
	return k >= 0 && k < 7 ? t[k] : t[0];
}
/* The kind's icon (a headset has the headphones' icon). */
static SInt16 KindIcon(int k) {
	return (SInt16)(200 + (k == 6 ? 3 : k >= 0 && k < 6 ? k : 0));
}

static int Connected(int i) {
	return gSnap.dev[i].hid || gSnap.dev[i].state >= 2;
}

static const char *StatusText(int i) {
	if (Connected(i)) return "Connected";
	if (gSnap.dev[i].state == 1) return "Connecting\311";
	return "Not Connected";
}

static void DevName(int i, char *out, int n) {
	if (gSnap.dev[i].name[0]) snprintf(out, n, "%s", gSnap.dev[i].name);
	else { char a[20]; AddrText(gSnap.dev[i].addr, a); snprintf(out, n, "%s %s", KindText(gSnap.dev[i].kind), a); }
}

/* ------------------------------------------------------------- the UI */

enum { kWinW = 420, kWinH = 372, kBarH = 46 };
enum { kRowH = 18, kHeadH = 17, kRows = 5 };
enum { mApple = 128, mFile, mEdit };
enum { iAbout = 1, iSendFile = 1, iClose = 3, iQuit = 5, iUndo = 1, iCut = 3, iCopy, iPaste, iClear };

static WindowRef gWin;
static ControlRef gRoot, gTabs, gPaneDev, gPaneSet;
static ControlRef gDevLabel, gList, gSelBox, gSelText, gConnBtn, gRemoveBtn, gNetCheck, gSerCheck, gMicCheck;
static ControlRef gSetBox, gNameLabel, gNameEdit, gAddrLabel, gAddrText, gDiscCheck, gDiscNote;
static ControlRef gBar, gPowerLabel, gOnRadio, gOffRadio, gPairBtn;
static int gSel = -1;                   /* selected row, or -1 */
static uint8_t gSelAddr[6];
static Boolean gQuit, gActive = true;
static int gTab = 1;
static char gNameShown[64];             /* the name in the field when last set from the host */

static void SetText(ControlRef c, const char *s) {
	(void)SetControlData(c, kControlEntireControl, kControlStaticTextTextTag, (Size)strlen(s), (Ptr)s);
}

static void SmallFont(ControlRef c) {
	ControlFontStyleRec fs;
	memset(&fs, 0, sizeof(fs));
	fs.flags = kControlUseFontMask;
	fs.font = kControlFontSmallSystemFont;
	(void)SetControlFontStyle(c, &fs);
}

static ControlRef Make(Rect r, ConstStr255Param title, SInt16 value, SInt16 min, SInt16 max, SInt16 proc, ControlRef in) {
	ControlRef c = NewControl(gWin, &r, title, true, value, min, max, proc, 0);
	if (c && in) (void)EmbedControl(c, in);
	return c;
}

static Rect R(short l, short t, short r, short b) { Rect x; SetRect(&x, l, t, r, b); return x; }
static void GetControlBounds(ControlRef c, Rect *r) { *r = (**c).contrlRect; }
static void UpdateAll(WindowRef w) { UpdateControls(w, ((GrafPtr)GetWindowPort(w))->visRgn); }

/* ---- the device list: a user pane drawn like Sound's list */

static void ListRects(Rect *frame, Rect *head, Rect *body) {
	GetControlBounds(gList, frame);
	*head = *frame;
	InsetRect(head, 1, 1);
	head->bottom = head->top + kHeadH;
	*body = *frame;
	InsetRect(body, 1, 1);
	body->top = head->bottom;
}

static void Column(short x, short y, const char *s, short maxw) {
	Str255 p;
	short n = (short)strlen(s);
	if (n > 250) n = 250;
	p[0] = (unsigned char)n;
	memcpy(p + 1, s, n);
	(void)TruncString(maxw, p, truncEnd);
	MoveTo(x, y);
	DrawString(p);
}

static pascal void ListDraw(ControlRef c, SInt16 part) {
	Rect frame, head, body, row, ir;
	ThemeButtonDrawInfo info;
	RgnHandle clip;
	RGBColor white = { 0xFFFF, 0xFFFF, 0xFFFF }, sep = { 0xDDDD, 0xDDDD, 0xDDDD }, black = { 0, 0, 0 };
	RGBColor gray = { 0x7777, 0x7777, 0x7777 }, hil;
	short w, xKind, xStat, i;
	Boolean active = gActive && IsControlActive(c);
	(void)part;
	if (!IsControlVisible(c)) return;
	ListRects(&frame, &head, &body);
	w = frame.right - frame.left;
	xKind = frame.left + (short)(w * 52 / 100);
	xStat = frame.left + (short)(w * 74 / 100);
	(void)DrawThemeListBoxFrame(&frame, active ? kThemeStateActive : kThemeStateInactive);
	clip = NewRgn();
	GetClip(clip);
	ClipRect(&frame);
	RGBForeColor(&white);
	PaintRect(&body);
	info.state = active ? kThemeStateActive : kThemeStateInactive;
	info.value = kThemeButtonOff;
	info.adornment = kThemeAdornmentNone;
	(void)DrawThemeButton(&head, kThemeListHeaderButton, &info, NULL, NULL, NULL, 0);
	(void)UseThemeFont(kThemeSmallSystemFont, smSystemScript);
	RGBForeColor(active ? &black : &gray);
	TextMode(srcOr);
	Column(head.left + 26, head.bottom - 4, "Name", xKind - head.left - 30);
	Column(xKind + 4, head.bottom - 4, "Kind", xStat - xKind - 8);
	Column(xStat + 4, head.bottom - 4, "Status", head.right - xStat - 8);
	(void)UseThemeFont(kThemeViewsFont, smSystemScript);
	if (!gSnap.up || !gSnap.n) {
		const char *msg = !gSnap.up ? "Bluetooth is not available." :
		                  !gSnap.power ? "Bluetooth is off." : "No devices. Click Pair New Device to add one.";
		short tw;
		Str255 p;
		p[0] = (unsigned char)strlen(msg);
		memcpy(p + 1, msg, p[0]);
		tw = StringWidth(p);
		RGBForeColor(&gray);
		MoveTo((short)((body.left + body.right - tw) / 2), (short)((body.top + body.bottom) / 2 + 4));
		DrawString(p);
	}
	for (i = 0; i < gSnap.n; i++) {
		char nm[64];
		Str255 p;
		short nameRight;
		row = body;
		row.top = body.top + i * kRowH;
		row.bottom = row.top + kRowH;
		if (row.top >= body.bottom) break;
		DevName(i, nm, sizeof(nm));
		p[0] = (unsigned char)strlen(nm);
		memcpy(p + 1, nm, p[0]);
		(void)TruncString(xKind - row.left - 32, p, truncEnd);
		nameRight = (short)(row.left + 26 + StringWidth(p) + 3);
		if (i == gSel) {                        /* the name, highlighted, as Sound does */
			Rect h = R(row.left + 23, row.top + 2, nameRight, row.bottom - 2);
			if (active) { LMGetHiliteRGB(&hil); RGBForeColor(&hil); PaintRect(&h); }
			else { RGBForeColor(&gray); FrameRect(&h); }
		}
		ir = R(row.left + 4, row.top + 1, row.left + 20, row.top + 17);
		(void)PlotIconID(&ir, kAlignNone, active ? kTransformNone : kTransformDisabled, KindIcon(gSnap.dev[i].kind));
		RGBForeColor(active ? &black : &gray);
		MoveTo(row.left + 26, row.bottom - 5);
		DrawString(p);
		Column(xKind + 4, row.bottom - 5, KindText(gSnap.dev[i].kind), xStat - xKind - 8);
		Column(xStat + 4, row.bottom - 5, StatusText(i), row.right - xStat - 8);
		RGBForeColor(&sep);
		MoveTo(row.left, row.bottom - 1);
		LineTo(row.right - 1, row.bottom - 1);
	}
	RGBForeColor(&black);
	SetClip(clip);
	DisposeRgn(clip);
	(void)UseThemeFont(kThemeSystemFont, smSystemScript);
}

static ControlUserPaneDrawUPP gListDrawUPP;

/* ---- what the controls show, from the snapshot */

static void Enable(ControlRef c, Boolean on) {
	if (on) (void)ActivateControl(c); else (void)DeactivateControl(c);
}

static void ShowSelection(void) {
	char t[200], a[20], nm[64];
	if (gSel >= gSnap.n) gSel = -1;
	if (gSel < 0) {
		SetText(gSelText, gSnap.up && gSnap.n ? "Select a device to connect, disconnect or remove it." : "");
		SetControlTitle(gConnBtn, "\pConnect");
		Enable(gConnBtn, false);
		Enable(gRemoveBtn, false);
		SetControlValue(gNetCheck, 0);
		Enable(gNetCheck, false);
		SetControlValue(gSerCheck, 0);
		Enable(gSerCheck, false);
		SetControlValue(gMicCheck, 0);
		Enable(gMicCheck, false);
	} else {
		DevName(gSel, nm, sizeof(nm));
		AddrText(gSnap.dev[gSel].addr, a);
		snprintf(t, sizeof(t), "%s\r%s, %s\rAddress: %s", nm, KindText(gSnap.dev[gSel].kind), StatusText(gSel), a);
		SetText(gSelText, t);
		SetControlTitle(gConnBtn, Connected(gSel) ? "\pDisconnect" : "\pConnect");
		Enable(gConnBtn, gSnap.ready && gSnap.power && gSnap.dev[gSel].state != 1);
		Enable(gRemoveBtn, gSnap.ready);
		SetControlValue(gNetCheck, !memcmp(gSnap.panAddr, gSnap.dev[gSel].addr, 6));
		Enable(gNetCheck, gSnap.up);
		SetControlValue(gSerCheck, !memcmp(gSnap.serAddr, gSnap.dev[gSel].addr, 6));
		Enable(gSerCheck, gSnap.up);
		SetControlValue(gMicCheck, !memcmp(gSnap.voiceAddr, gSnap.dev[gSel].addr, 6));
		Enable(gMicCheck, gSnap.up && gSnap.v6);
	}
	if (IsControlVisible(gPaneDev)) { Draw1Control(gSelText); Draw1Control(gConnBtn); Draw1Control(gRemoveBtn); Draw1Control(gNetCheck); Draw1Control(gSerCheck); Draw1Control(gMicCheck); }
}

static void ShowAll(Boolean fieldsToo) {
	char a[20];
	int i;
	gSel = -1;
	for (i = 0; i < gSnap.n; i++) if (!memcmp(gSnap.dev[i].addr, gSelAddr, 6)) gSel = i;
	SetControlValue(gOnRadio, gSnap.power);
	SetControlValue(gOffRadio, gSnap.up && !gSnap.power);
	Enable(gOnRadio, gSnap.ready);
	Enable(gOffRadio, gSnap.ready);
	Enable(gPairBtn, gSnap.ready && gSnap.power);
	SetControlValue(gDiscCheck, gSnap.discoverable);
	Enable(gDiscCheck, gSnap.ready && gSnap.power);
	Enable(gNameEdit, gSnap.up);
	if (gSnap.up && (gSnap.addr[0] | gSnap.addr[1] | gSnap.addr[2] | gSnap.addr[3] | gSnap.addr[4] | gSnap.addr[5]))
		AddrText(gSnap.addr, a);
	else strcpy(a, gSnap.up ? "\321" : "Bluetooth is not available");
	SetText(gAddrText, a);
	if (fieldsToo || strcmp(gNameShown, gSnap.name)) {
		strcpy(gNameShown, gSnap.name);
		(void)SetControlData(gNameEdit, kControlEntireControl, kControlEditTextTextTag, (Size)strlen(gSnap.name), gSnap.name);
	}
	ShowSelection();
	Draw1Control(gList);
	if (IsControlVisible(gPaneSet)) { Draw1Control(gNameEdit); Draw1Control(gAddrText); Draw1Control(gDiscCheck); }
	Draw1Control(gBar);
}

static void Refresh(Boolean force) {
	Snap s;
	TakeSnap(&s);
	if (!force && !memcmp(&s, &gSnap, sizeof(s))) return;
	gSnap = s;
	ShowAll(false);
}

/* ---- asking the host */

static void AskSettings(int power, int disc, const char *name) {
	BtCtl *b = Ctl();
	if (!b) return;
	if (power >= 0) b->power = (uint32_t)power;
	if (disc >= 0) b->discoverable = (uint32_t)disc;
	if (name) { memset(b->localName, 0, sizeof(b->localName)); memcpy(b->localName, name, strlen(name) > 63 ? 63 : strlen(name)); }
	b->settingsSeq++;
}

/* The name field, to the host, if it was changed. */
static void CommitName(void) {
	char t[64];
	Size len = 0;
	if (!gNameEdit || !gSnap.up) return;
	if (GetControlData(gNameEdit, kControlEntireControl, kControlEditTextTextTag, sizeof(t) - 1, t, &len) != noErr) return;
	if (len > 63) len = 63;
	t[len] = 0;
	while (len && t[len - 1] == ' ') t[--len] = 0;
	if (!len) {                             /* empty: put back what it was */
		(void)SetControlData(gNameEdit, kControlEntireControl, kControlEditTextTextTag, (Size)strlen(gSnap.name), gSnap.name);
		Draw1Control(gNameEdit);
		return;
	}
	if (strcmp(t, gSnap.name)) { AskSettings(-1, -1, t); strcpy(gNameShown, t); }
}

static void AskLink(int i, int want) {
	BtCtl *b = Ctl();
	if (!b || i < 0 || i >= gSnap.n) return;
	memcpy(b->linkAddr, gSnap.dev[i].addr, 6);
	b->linkWant = (uint8_t)want;
	b->linkSeq++;
}

static void Remove(int i) {
	char nm[64];
	Str255 msg;
	AlertStdAlertParamRec p;
	SInt16 hit = 0;
	BtCtl *b;
	if (i < 0 || i >= gSnap.n) return;
	DevName(i, nm, sizeof(nm));
	msg[0] = (unsigned char)snprintf((char *)msg + 1, 250, "Remove \322%s\323?", nm);
	memset(&p, 0, sizeof(p));
	p.movable = true;
	p.defaultText = "\pRemove";
	p.cancelText = (StringPtr)kAlertDefaultCancelText;
	p.defaultButton = kAlertStdAlertOKButton;
	p.cancelButton = kAlertStdAlertCancelButton;
	p.position = kWindowDefaultPosition;
	(void)StandardAlert(kAlertCautionAlert, msg,
	    "\pThis computer forgets the device. To use it again, you will need to pair it again.", &p, &hit);
	if (hit != kAlertStdAlertOKButton || (b = Ctl()) == NULL) return;
	memcpy(b->forgetAddr, gSnap.dev[i].addr, 6);
	b->forgetSeq++;
	memset(gSelAddr, 0, 6);
}

/* ---- tabs */

static void ShowTab(int t) {
	if (t == gTab && IsControlVisible(t == 1 ? gPaneDev : gPaneSet)) return;
	if (gTab == 2 && t != 2) CommitName();
	gTab = t;
	(void)SetControlVisibility(gPaneDev, t == 1, false);
	(void)SetControlVisibility(gPaneSet, t == 2, false);
	if (t == 2) (void)SetKeyboardFocus(gWin, gNameEdit, kControlFocusNextPart);
	else (void)ClearKeyboardFocus(gWin);
	Draw1Control(gTabs);
}

/* ---- the window */

static void MakeWindow(void) {
	Rect r, cr;
	short l, t, rr, b, y;
	ControlRef c;
	GDHandle gd = GetMainDevice();
	Rect sb = (**gd).gdRect;
	r.left = (short)((sb.left + sb.right - kWinW) / 2);
	r.top = (short)(sb.top + 80);
	r.right = (short)(r.left + kWinW);
	r.bottom = (short)(r.top + kWinH);
	if (CreateNewWindow(kDocumentWindowClass, kWindowCloseBoxAttribute | kWindowCollapseBoxAttribute, &r, &gWin) != noErr) return;
	SetWTitle(gWin, "\pBluetooth");
	SetPortWindowPort(gWin);
	(void)SetThemeWindowBackground(gWin, kThemeBrushDialogBackgroundActive, false);
	(void)CreateRootControl(gWin, &gRoot);

	gTabs = Make(R(10, 10, kWinW - 10, kWinH - kBarH - 10), "\p", 128, 0, 0, kControlTabLargeProc, gRoot);
	(void)GetControlData(gTabs, kControlEntireControl, kControlTabContentRectTag, sizeof(cr), &cr, NULL);
	l = cr.left; t = cr.top; rr = cr.right; b = cr.bottom;

	/* Devices */
	gPaneDev = Make(cr, "\p", kControlSupportsEmbedding, 0, 0, kControlUserPaneProc, gTabs);
	gDevLabel = Make(R(l + 10, t + 10, rr - 10, t + 26), "\p", 0, 0, 0, kControlStaticTextProc, gPaneDev);
	SetText(gDevLabel, "Bluetooth devices this computer knows:");
	y = t + 30;
	gList = Make(R(l + 12, y, rr - 12, y + 2 + kHeadH + kRows * kRowH), "\p", 0, 0, 0, kControlUserPaneProc, gPaneDev);
	gListDrawUPP = NewControlUserPaneDrawUPP(ListDraw);
	(void)SetControlData(gList, kControlEntireControl, kControlUserPaneDrawProcTag, sizeof(gListDrawUPP), &gListDrawUPP);
	y = (short)(y + 2 + kHeadH + kRows * kRowH + 10);
	gSelBox = Make(R(l + 10, y, rr - 10, b - 10), "\pSelected Device", 0, 0, 0, kControlGroupBoxTextTitleProc, gPaneDev);
	gSelText = Make(R(l + 22, y + 22, rr - 130, b - 58), "\p", 0, 0, 0, kControlStaticTextProc, gSelBox);
	SmallFont(gSelText);
	gConnBtn = Make(R(rr - 120, y + 20, rr - 22, y + 40), "\pConnect", 0, 0, 1, kControlPushButtonProc, gSelBox);
	gRemoveBtn = Make(R(rr - 120, y + 48, rr - 22, y + 68), "\pRemove\311", 0, 0, 1, kControlPushButtonProc, gSelBox);
	/* TCP/IP's "Bluetooth" port connects through the device ticked here (a
	 * computer or phone sharing its network: Bluetooth PAN). */
	gNetCheck = Make(R(l + 20, b - 54, rr - 230, b - 36), "\pUse for TCP/IP", 0, 0, 1, kControlCheckBoxProc, gSelBox);
	/* An application opening the "Bluetooth Serial" port dials the device
	 * ticked here (its serial port, or dial-up networking). */
	gSerCheck = Make(R(rr - 226, b - 54, rr - 22, b - 36), "\pUse for Bluetooth Serial", 0, 0, 1, kControlCheckBoxProc, gSelBox);
	/* The headset ticked here is a sound input ("Sound" control panel,
	 * Input; any application that records), called while it is used. */
	gMicCheck = Make(R(l + 20, b - 34, rr - 230, b - 16), "\pUse for sound input", 0, 0, 1, kControlCheckBoxProc, gSelBox);

	/* Settings */
	gPaneSet = Make(cr, "\p", kControlSupportsEmbedding, 0, 0, kControlUserPaneProc, gTabs);
	gSetBox = Make(R(l + 10, t + 10, rr - 10, t + 150), "\pThis Computer", 0, 0, 0, kControlGroupBoxTextTitleProc, gPaneSet);
	gNameLabel = Make(R(l + 24, t + 38, l + 88, t + 54), "\p", 0, 0, 0, kControlStaticTextProc, gSetBox);
	SetText(gNameLabel, "Name:");
	gNameEdit = Make(R(l + 92, t + 38, rr - 26, t + 54), "\p", 0, 0, 0, kControlEditTextProc, gSetBox);
	gAddrLabel = Make(R(l + 24, t + 66, l + 88, t + 82), "\p", 0, 0, 0, kControlStaticTextProc, gSetBox);
	SetText(gAddrLabel, "Address:");
	gAddrText = Make(R(l + 92, t + 66, rr - 26, t + 82), "\p", 0, 0, 0, kControlStaticTextProc, gSetBox);
	gDiscCheck = Make(R(l + 24, t + 94, rr - 26, t + 112), "\pDiscoverable", 0, 0, 1, kControlCheckBoxProc, gSetBox);
	gDiscNote = Make(R(l + 42, t + 114, rr - 26, t + 142), "\p", 0, 0, 0, kControlStaticTextProc, gSetBox);
	SmallFont(gDiscNote);
	SetText(gDiscNote, "Other Bluetooth devices can find this computer and ask to connect to it.");
	c = Make(R(l + 10, t + 160, rr - 10, b - 10), "\p", 0, 0, 0, kControlStaticTextProc, gPaneSet);
	SmallFont(c);
	SetText(c, "Other devices see this computer by its name. Paired devices can connect "
	           "to it whenever Bluetooth is on, discoverable or not.");

	/* the bar along the bottom */
	gBar = Make(R(-1, kWinH - kBarH, kWinW + 1, kWinH + 1), "\p", 0, 0, 0, kControlPlacardProc, gRoot);
	y = kWinH - kBarH + 14;
	gPowerLabel = Make(R(16, y + 1, 92, y + 17), "\p", 0, 0, 0, kControlStaticTextProc, gBar);
	SetText(gPowerLabel, "Bluetooth:");
	gOnRadio = Make(R(94, y, 140, y + 18), "\pOn", 0, 0, 1, kControlRadioButtonProc, gBar);
	gOffRadio = Make(R(146, y, 196, y + 18), "\pOff", 0, 0, 1, kControlRadioButtonProc, gBar);
	gPairBtn = Make(R(kWinW - 160, y - 1, kWinW - 16, y + 19), "\pPair New Device\311", 0, 0, 1, kControlPushButtonProc, gBar);

	(void)SetControlVisibility(gPaneSet, false, false);
	TakeSnap(&gSnap);
	ShowAll(true);
	ShowWindow(gWin);
}

/* ------------------------------------------------------------ pairing */

/* A movable modal window: search, choose, pair; through the control
 * block's pairing fields, as the Control Strip module does. */
static int gFoundSel = -1;
static WindowRef gPairWin;
static ControlRef gPairText, gPairArrows, gFoundList, gPairOK, gPairCancel;
static ControlUserPaneDrawUPP gFoundDrawUPP;

static pascal void FoundDraw(ControlRef c, SInt16 part) {
	BtCtl *b = Ctl();
	Rect frame, body, row, ir;
	RgnHandle clip;
	RGBColor white = { 0xFFFF, 0xFFFF, 0xFFFF }, black = { 0, 0, 0 }, gray = { 0x7777, 0x7777, 0x7777 }, hil;
	uint32_t i, n = b ? (b->nFound > 8 ? 8 : b->nFound) : 0;
	(void)part;
	GetControlBounds(c, &frame);
	(void)DrawThemeListBoxFrame(&frame, kThemeStateActive);
	body = frame;
	InsetRect(&body, 1, 1);
	clip = NewRgn();
	GetClip(clip);
	ClipRect(&body);
	RGBForeColor(&white);
	PaintRect(&body);
	(void)UseThemeFont(kThemeViewsFont, smSystemScript);
	if (b && b->version >= 4 && b->pairState == kPairPairing && b->pin[0]) {
		/* A device that takes a typed PIN: the PIN, big, and what to do. */
		uint32_t k = b->pairPick < 8 ? b->pairPick : 0;
		int kbd = (b->found[k].cod[1] & 0x1F) == 5;
		const char *l1 = kbd ? "On the keyboard, type this number," : "On the device, enter this number";
		const char *l2 = kbd ? "then press Return:" : "when it asks for a passkey or PIN:";
		Str255 s;
		RGBForeColor(&black);
		s[0] = (unsigned char)strlen(l1); memcpy(s + 1, l1, s[0]);
		MoveTo((short)((body.left + body.right - StringWidth(s)) / 2), body.top + 22); DrawString(s);
		s[0] = (unsigned char)strlen(l2); memcpy(s + 1, l2, s[0]);
		MoveTo((short)((body.left + body.right - StringWidth(s)) / 2), body.top + 38); DrawString(s);
		TextFont(kFontIDGeneva); TextSize(24); TextFace(bold);
		s[0] = (unsigned char)strlen(b->pin); memcpy(s + 1, b->pin, s[0]);
		MoveTo((short)((body.left + body.right - StringWidth(s)) / 2), body.top + 78); DrawString(s);
		TextFont(0); TextSize(0); TextFace(0);
		SetClip(clip);
		DisposeRgn(clip);
		(void)UseThemeFont(kThemeSystemFont, smSystemScript);
		return;
	}
	for (i = 0; i < n; i++) {
		char nm[64];
		Str255 p;
		uint8_t major = b->found[i].cod[1] & 0x1F;
		int minor = (b->found[i].cod[0] >> 2) & 0x3F;
		int kind = major == 5 ? ((b->found[i].cod[0] & 0xC0) == 0x80 ? 1 : 2) : major == 4 ? (minor == 1 || minor == 2 ? 6 : 3) : major == 2 ? 4 : major == 1 ? 5 : 0;
		row = body;
		row.top = (short)(body.top + i * kRowH);
		row.bottom = (short)(row.top + kRowH);
		if (b->found[i].name[0]) snprintf(nm, sizeof(nm), "%s", b->found[i].name);
		else { char a[20]; AddrText(b->found[i].addr, a); snprintf(nm, sizeof(nm), b->found[i].named == 1 ? "%s %s" : "%s %s (asking its name\311)", KindText(kind), a); }
		p[0] = (unsigned char)strlen(nm);
		memcpy(p + 1, nm, p[0]);
		(void)TruncString(row.right - row.left - 34, p, truncEnd);
		if ((int)i == gFoundSel) {
			Rect h = R(row.left + 23, row.top + 2, (short)(row.left + 26 + StringWidth(p) + 3), row.bottom - 2);
			LMGetHiliteRGB(&hil); RGBForeColor(&hil); PaintRect(&h);
		}
		ir = R(row.left + 4, row.top + 1, row.left + 20, row.top + 17);
		(void)PlotIconID(&ir, kAlignNone, kTransformNone, KindIcon(kind));
		RGBForeColor(&black);
		MoveTo(row.left + 26, row.bottom - 5);
		DrawString(p);
	}
	if (!n) {
		const char *msg = b && b->pairState == kPairSearching ? "" : "No devices found.";
		Str255 p;
		p[0] = (unsigned char)strlen(msg);
		memcpy(p + 1, msg, p[0]);
		RGBForeColor(&gray);
		MoveTo((short)((body.left + body.right - StringWidth(p)) / 2), (short)((body.top + body.bottom) / 2 + 4));
		DrawString(p);
	}
	RGBForeColor(&black);
	SetClip(clip);
	DisposeRgn(clip);
	(void)UseThemeFont(kThemeSystemFont, smSystemScript);
}

static void SetDefault(ControlRef c, Boolean on) {
	Boolean v = on;
	(void)SetControlData(c, kControlEntireControl, kControlPushButtonDefaultTag, sizeof(v), &v);
}

static void PairDialog(void) {
	enum { W = 380, H = 258 };
	BtCtl *b = Ctl();
	Rect r;
	ControlRef root, c;
	(void)root;
	GrafPtr saved;
	uint32_t lastState = 0xFFFF, lastFound = 0xFFFF, lastNamed = 0xFFFF;
	char lastPin = 0;
	int done = 0, picked = -1;
	char who[64] = "";
	if (!b) return;
	GetPort(&saved);
	SetRect(&r, 0, 0, W, H);
	OffsetRect(&r, (short)((qd.screenBits.bounds.right - W) / 2), 110);
	if (CreateNewWindow(kMovableModalWindowClass, kWindowNoAttributes, &r, &gPairWin) != noErr) return;
	SetWTitle(gPairWin, "\pPair New Device");
	SetPortWindowPort(gPairWin);
	(void)SetThemeWindowBackground(gPairWin, kThemeBrushMovableModalBackground, false);
	(void)CreateRootControl(gPairWin, &root);
	c = NewControl(gPairWin, &(Rect){ 16, 20, 34, 364 }, "\p", true, 0, 0, 0, kControlStaticTextProc, 0);
	gPairText = c;
	gPairArrows = NewControl(gPairWin, &(Rect){ 16, 344, 32, 360 }, "\p", true, 0, 0, 0, kControlChasingArrowsProc, 0);
	gFoundList = NewControl(gPairWin, &(Rect){ 44, 20, 44 + 2 + 6 * kRowH, 360 }, "\p", true, 0, 0, 0, kControlUserPaneProc, 0);
	gFoundDrawUPP = NewControlUserPaneDrawUPP(FoundDraw);
	(void)SetControlData(gFoundList, kControlEntireControl, kControlUserPaneDrawProcTag, sizeof(gFoundDrawUPP), &gFoundDrawUPP);
	c = NewControl(gPairWin, &(Rect){ 164, 20, 196, 360 }, "\p", true, 0, 0, 0, kControlStaticTextProc, 0);
	SmallFont(c);
	SetText(c, "Make sure the device is switched on and ready to pair. A mouse or keyboard "
	           "usually has a button for this; see its instructions.");
	gPairCancel = NewControl(gPairWin, &(Rect){ 216, 176, 236, 246 }, "\pCancel", true, 0, 0, 1, kControlPushButtonProc, 0);
	gPairOK = NewControl(gPairWin, &(Rect){ 216, 260, 236, 360 }, "\pPair", true, 0, 0, 1, kControlPushButtonProc, 0);
	SetDefault(gPairOK, true);
	(void)DeactivateControl(gPairOK);
	gFoundSel = -1;
	b->pairState = kPairIdle;               /* not the last pairing's result: this search's */
	b->pairSeq++;                           /* search */
	ShowWindow(gPairWin);
	SelectWindow(gPairWin);

	while (!done) {
		EventRecord ev;
		b = Ctl();
		if (!b) { SetText(gPairText, "Bluetooth stopped."); Draw1Control(gPairText); }
		else if (b->pairState != lastState || b->nFound != lastFound || (b->version >= 4 && b->pin[0] != lastPin)) {
			uint32_t named = 0, i;
			for (i = 0; i < b->nFound && i < 8; i++) named += b->found[i].named;
			if (b->pairState != lastState || b->nFound != lastFound || named != lastNamed ||
			    (b->version >= 4 && b->pin[0] != lastPin)) {
				char t[120];
				Boolean spin = b->pairState == kPairSearching || b->pairState == kPairPairing;
				lastState = b->pairState; lastFound = b->nFound; lastNamed = named;
				if (b->version >= 4) lastPin = b->pin[0];
				switch (b->pairState) {
				case kPairSearching:
					snprintf(t, sizeof(t), "Searching for Bluetooth devices\311");
					SetControlTitle(gPairOK, "\pPair");
					(void)ActivateControl(gPairCancel);
					break;
				case kPairFound:     snprintf(t, sizeof(t), b->nFound ? "Choose a device to pair with:" : "No devices found."); break;
				case kPairPairing:   snprintf(t, sizeof(t), "Pairing with \322%s\323\311", who); break;
				case kPairDone:      snprintf(t, sizeof(t), "\322%s\323 is paired with this computer.", who); break;
				case kPairFailed:    snprintf(t, sizeof(t), picked >= 0 ? "\322%s\323 could not be paired." : "The search did not work.", who); break;
				default:             t[0] = 0;
				}
				SetText(gPairText, t);
				(void)SetControlVisibility(gPairArrows, spin, false);
				Draw1Control(gPairText);
				EraseRect(&(Rect){ 16, 344, 32, 360 });
				if (spin) Draw1Control(gPairArrows);
				Draw1Control(gFoundList);
				if (b->pairState == kPairDone) {
					SetControlTitle(gPairOK, "\pDone");
					(void)ActivateControl(gPairOK);
					(void)DeactivateControl(gPairCancel);
				} else if (b->pairState == kPairFailed) {
					SetControlTitle(gPairOK, "\pSearch Again");
					(void)ActivateControl(gPairOK);
				} else if (b->pairState == kPairPairing) (void)DeactivateControl(gPairOK);
				else if (gFoundSel < 0) (void)DeactivateControl(gPairOK);
			}
		}
		if (!WaitNextEvent(everyEvent, &ev, 6, NULL)) { IdleControls(gPairWin); continue; }
		switch (ev.what) {
		case mouseDown: {
			WindowRef w;
			short part = FindWindow(ev.where, &w);
			if (w != gPairWin) { if (part != inMenuBar) SysBeep(1); break; }
			if (part == inDrag) { DragWindow(w, ev.where, &qd.screenBits.bounds); break; }
			if (part == inContent) {
				Point pt = ev.where;
				ControlPartCode cp;
				ControlRef hit;
				SetPortWindowPort(gPairWin);
				GlobalToLocal(&pt);
				hit = FindControlUnderMouse(pt, gPairWin, &cp);
				if (hit == gFoundList && b && (b->pairState == kPairFound || b->pairState == kPairSearching)) {
					Rect fr;
					int row;
					GetControlBounds(gFoundList, &fr);
					row = (pt.v - fr.top - 1) / kRowH;
					gFoundSel = row >= 0 && row < (int)b->nFound ? row : -1;
					Draw1Control(gFoundList);
					if (gFoundSel >= 0) (void)ActivateControl(gPairOK); else (void)DeactivateControl(gPairOK);
					if (gFoundSel >= 0) {                       /* double-click: pair */
						static UInt32 lastClick; static int lastRow = -2;
						if (ev.when - lastClick < GetDblTime() && lastRow == gFoundSel) { lastClick = 0; goto pair; }
						lastClick = ev.when; lastRow = gFoundSel;
					}
				} else if (hit && HandleControlClick(hit, pt, ev.modifiers, NULL)) {
					if (hit == gPairCancel) done = 1;
					else if (hit == gPairOK) goto pair;
				}
			}
			break;
		pair:
			if (!b) break;
			if (b->pairState == kPairDone) { done = 1; break; }
			if (b->pairState == kPairFailed) {
				picked = -1; gFoundSel = -1; SetControlTitle(gPairOK, "\pPair");
				(void)ActivateControl(gPairCancel);
				b->pairSeq++;
				break;
			}
			if (gFoundSel >= 0 && gFoundSel < (int)b->nFound) {
				picked = gFoundSel;
				if (b->found[picked].name[0]) snprintf(who, sizeof(who), "%s", b->found[picked].name);
				else snprintf(who, sizeof(who), "the device");
				b->pairPick = (uint32_t)picked;
				b->pickSeq++;
			}
			break;
		}
		case keyDown: {
			char ch = (char)(ev.message & charCodeMask);
			if (ch == 27 || (ch == '.' && (ev.modifiers & cmdKey))) { if (IsControlActive(gPairCancel)) done = 1; }
			else if ((ch == 13 || ch == 3) && IsControlActive(gPairOK)) {
				unsigned long t;
				HiliteControl(gPairOK, kControlButtonPart); Delay(8, &t); HiliteControl(gPairOK, 0);
				ev.what = nullEvent;
				if (b && b->pairState == kPairDone) done = 1;
				else if (b && b->pairState == kPairFailed) { picked = -1; gFoundSel = -1; SetControlTitle(gPairOK, "\pPair"); b->pairSeq++; }
				else if (b && gFoundSel >= 0) {
					picked = gFoundSel;
					snprintf(who, sizeof(who), "%s", b->found[picked].name[0] ? b->found[picked].name : "the device");
					b->pairPick = (uint32_t)picked; b->pickSeq++;
				}
			}
			break;
		}
		case updateEvt: {
			WindowRef w = (WindowRef)ev.message;
			GrafPtr p;
			GetPort(&p);
			SetPortWindowPort(w);
			BeginUpdate(w);
			if (w == gPairWin || w == gWin) UpdateAll(w);
			EndUpdate(w);
			SetPort(p);
			break;
		}
		case kHighLevelEvent:
			(void)AEProcessAppleEvent(&ev);
			break;
		}
		IdleControls(gPairWin);
	}
	DisposeWindow(gPairWin);
	gPairWin = NULL;
	SetPort(saved);
	Refresh(true);
}

/* --------------------------------------------------------------- menus */

static void MakeMenus(void) {
	MenuHandle m;
	m = NewMenu(mApple, "\p\024");
	AppendMenu(m, "\pAbout Bluetooth\311;(-");
	AppendResMenu(m, 'DRVR');
	InsertMenu(m, 0);
	m = NewMenu(mFile, "\pFile");
	AppendMenu(m, "\pSend File\311/O;(-;Close/W;(-;Quit/Q");
	InsertMenu(m, 0);
	m = NewMenu(mEdit, "\pEdit");
	AppendMenu(m, "\pUndo/Z;(-;Cut/X;Copy/C;Paste/V;Clear");
	InsertMenu(m, 0);
	DrawMenuBar();
}

static void About(void) {
	SInt16 hit;
	AlertStdAlertParamRec p;
	memset(&p, 0, sizeof(p));
	p.movable = true;
	p.defaultText = (StringPtr)kAlertDefaultOKText;
	p.defaultButton = kAlertStdAlertOKButton;
	p.position = kWindowDefaultPosition;
	(void)StandardAlert(kAlertNoteAlert, "\pBluetooth 1.0",
	    "\pThe Bluetooth control panel, part of os9lives. Bluetooth for this Mac mini under Mac OS 9.", &p, &hit);
}

static void EditCommand(short item) {
	TEHandle te = NULL;
	Size len;
	if (gTab != 2 || GetControlData(gNameEdit, kControlEntireControl, kControlEditTextTEHandleTag, sizeof(te), &te, &len) != noErr || !te) return;
	switch (item) {
	case iCut:   TECut(te); (void)TEToScrap(); break;
	case iCopy:  TECopy(te); (void)ZeroScrap(); (void)TEToScrap(); break;
	case iPaste: (void)TEFromScrap(); TEPaste(te); break;
	case iClear: TEDelete(te); break;
	}
	Draw1Control(gNameEdit);
}

static void SendFile(void);
static void Update(WindowRef w);
/* Send File needs a selected device and Bluetooth on. */
static void UpdateMenus(void) {
	MenuHandle m = GetMenuHandle(mFile);
	BtCtl *b = Ctl();
	if (!m) return;
	if (gSel >= 0 && gSnap.power && b && b->version >= 5) EnableMenuItem(m, iSendFile);
	else DisableMenuItem(m, iSendFile);
}

static void DoMenu(long mr) {
	short menu = (short)(mr >> 16), item = (short)(mr & 0xFFFF);
	if (menu == mApple) {
		if (item == iAbout) About();
		else { Str255 name; GetMenuItemText(GetMenuHandle(mApple), item, name); (void)OpenDeskAcc(name); }
	} else if (menu == mFile) {
		if (item == iClose || item == iQuit) gQuit = true;
		else if (item == iSendFile) { HiliteMenu(0); SendFile(); }
	} else if (menu == mEdit) EditCommand(item);
	HiliteMenu(0);
}

/* ----------------------------------------------------------- send file */

/* Send a file to the selected device (OBEX Object Push, by the host): pick
 * it, then a window shows how it goes, with Stop, as Mac OS X's Bluetooth
 * File Exchange does. */
static void SendFile(void) {
	StandardFileReply reply;
	BtCtl *b = Ctl();
	WindowRef w;
	ControlRef root, text, bar, status, btn;
	Rect r;
	GrafPtr saved;
	char who[40], t[200], fname[64];
	uint32_t lastState = 0xFFFF, lastDone = 0xFFFFFFFF, startSeq;
	int done = 0, finished = 0;
	if (!b || b->version < 5 || gSel < 0) { SysBeep(1); return; }
	StandardGetFile(NULL, -1, NULL, &reply);
	if (!reply.sfGood) return;
	b = Ctl();
	if (!b || gSel < 0) return;
	snprintf(who, sizeof(who), "%s", gSnap.dev[gSel].name[0] ? gSnap.dev[gSel].name : "the device");
	snprintf(fname, sizeof(fname), "%.*s", reply.sfFile.name[0], reply.sfFile.name + 1);
	memcpy(b->sendAddr, gSnap.dev[gSel].addr, 6);
	b->sendVRef = reply.sfFile.vRefNum;
	b->sendDir = reply.sfFile.parID;
	memset(b->sendName, 0, sizeof(b->sendName));
	memcpy(b->sendName, reply.sfFile.name, reply.sfFile.name[0] + 1 > 63 ? 63 : reply.sfFile.name[0] + 1);
	b->sendState = kSendConnecting;
	b->sendDone = 0; b->sendTotal = 0;
	startSeq = ++b->sendSeq;
	(void)startSeq;

	GetPort(&saved);
	SetRect(&r, 0, 0, 400, 132);
	OffsetRect(&r, (short)((qd.screenBits.bounds.right - 400) / 2), 140);
	if (CreateNewWindow(kMovableModalWindowClass, kWindowNoAttributes, &r, &w) != noErr) return;
	SetWTitle(w, "\pSend File");
	SetPortWindowPort(w);
	(void)SetThemeWindowBackground(w, kThemeBrushMovableModalBackground, false);
	(void)CreateRootControl(w, &root);
	text = NewControl(w, &(Rect){ 14, 20, 46, 380 }, "\p", true, 0, 0, 0, kControlStaticTextProc, 0);
	bar = NewControl(w, &(Rect){ 52, 20, 64, 380 }, "\p", true, 0, 0, 1000, kControlProgressBarProc, 0);
	status = NewControl(w, &(Rect){ 70, 20, 86, 380 }, "\p", true, 0, 0, 0, kControlStaticTextProc, 0);
	SmallFont(status);
	btn = NewControl(w, &(Rect){ 98, 300, 118, 380 }, "\pStop", true, 0, 0, 1, kControlPushButtonProc, 0);
	snprintf(t, sizeof(t), "Sending \322%s\323 to \322%s\323\311", fname, who);
	SetText(text, t);
	ShowWindow(w);
	SelectWindow(w);
	while (!done) {
		EventRecord ev;
		b = Ctl();
		if (!b) { if (!finished) { SetText(text, "Bluetooth stopped."); Draw1Control(text); SetControlTitle(btn, "\pOK"); finished = 1; } }
		else if (!finished && (b->sendState != lastState || b->sendDone != lastDone)) {
			lastState = b->sendState; lastDone = b->sendDone;
			if (b->sendTotal) SetControlValue(bar, (SInt16)((double)b->sendDone * 1000.0 / b->sendTotal));
			switch (b->sendState) {
			case kSendConnecting: snprintf(t, sizeof(t), "Connecting to \322%s\323\311", who); break;
			case kSendSending:
				if (b->sendTotal >= 10240) snprintf(t, sizeof(t), "%lu K of %lu K", (unsigned long)(b->sendDone / 1024), (unsigned long)(b->sendTotal / 1024));
				else snprintf(t, sizeof(t), "%lu of %lu bytes", (unsigned long)b->sendDone, (unsigned long)b->sendTotal);
				break;
			case kSendDone:
				snprintf(t, sizeof(t), "\322%s\323 was sent to \322%s\323.", fname, who);
				SetText(text, t); Draw1Control(text);
				SetControlValue(bar, 1000);
				t[0] = 0;
				SetControlTitle(btn, "\pOK");
				finished = 1;
				break;
			case kSendFailed:
				if (!strcmp(b->sendMsg, "stopped"))
					snprintf(t, sizeof(t), "Sending \322%s\323 was stopped.", fname);
				else if (!strncmp(b->sendMsg, "it ", 3))      /* "it declined it", "it does not take files" */
					snprintf(t, sizeof(t), "\322%s\323 could not be sent: \322%s\323 %s.", fname, who, b->sendMsg + 3);
				else
					snprintf(t, sizeof(t), "\322%s\323 could not be sent%s%s.", fname, b->sendMsg[0] ? ": " : "", b->sendMsg);
				SetText(text, t); Draw1Control(text);
				t[0] = 0;
				SetControlTitle(btn, "\pOK");
				finished = 1;
				break;
			default: t[0] = 0;
			}
			SetText(status, t);
			Draw1Control(status);
			Draw1Control(bar);
		}
		if (!WaitNextEvent(everyEvent, &ev, 6, NULL)) { IdleControls(w); continue; }
		switch (ev.what) {
		case mouseDown: {
			WindowRef fw;
			short part = FindWindow(ev.where, &fw);
			if (fw != w) { if (part != inMenuBar) SysBeep(1); break; }
			if (part == inDrag) { DragWindow(w, ev.where, &qd.screenBits.bounds); break; }
			if (part == inContent) {
				Point pt = ev.where;
				ControlPartCode cp;
				ControlRef hit;
				SetPortWindowPort(w);
				GlobalToLocal(&pt);
				hit = FindControlUnderMouse(pt, w, &cp);
				if (hit == btn && HandleControlClick(hit, pt, ev.modifiers, NULL)) {
					if (finished) done = 1;
					else if ((b = Ctl()) != NULL) b->stopSeq++;
				}
			}
			break;
		}
		case keyDown: {
			char ch = (char)(ev.message & charCodeMask);
			if (finished && (ch == 13 || ch == 3 || ch == 27)) done = 1;
			else if (!finished && (ch == 27 || (ch == '.' && (ev.modifiers & cmdKey))) && (b = Ctl()) != NULL) b->stopSeq++;
			break;
		}
		case updateEvt:
			if ((WindowRef)ev.message == w) { SetPortWindowPort(w); BeginUpdate(w); DrawControls(w); EndUpdate(w); }
			else { GrafPtr p; GetPort(&p); Update((WindowRef)ev.message); SetPort(p); }
			break;
		}
	}
	DisposeWindow(w);
	SetPort(saved);
}

/* ------------------------------------------------------------- events */

static void Click(EventRecord *ev) {
	Point pt = ev->where;
	ControlPartCode part;
	ControlRef c;
	SetPortWindowPort(gWin);
	GlobalToLocal(&pt);
	c = FindControlUnderMouse(pt, gWin, &part);
	if (!c) return;
	if (c == gList) {
		Rect frame, head, body;
		int row;
		ListRects(&frame, &head, &body);
		row = PtInRect(pt, &body) ? (pt.v - body.top) / kRowH : -1;
		if (row >= gSnap.n) row = -1;
		gSel = row;
		if (row >= 0) memcpy(gSelAddr, gSnap.dev[row].addr, 6); else memset(gSelAddr, 0, 6);
		Draw1Control(gList);
		ShowSelection();
		{                                       /* double-click: connect or disconnect */
			static UInt32 last; static int lastRow = -2;
			if (row >= 0 && row == lastRow && ev->when - last < GetDblTime() && IsControlActive(gConnBtn)) {
				AskLink(row, !Connected(row)); last = 0;
			} else { last = ev->when; lastRow = row; }
		}
		return;
	}
	if (c == gNameEdit) { (void)SetKeyboardFocus(gWin, gNameEdit, kControlFocusNextPart); }
	if (HandleControlClick(c, pt, ev->modifiers, (ControlActionUPP)-1) == kControlNoPart && c != gTabs) return;
	if (c == gTabs) ShowTab(GetControlValue(gTabs));
	else if (c == gOnRadio && !gSnap.power) AskSettings(1, -1, NULL);
	else if (c == gOffRadio && gSnap.power) AskSettings(0, -1, NULL);
	else if (c == gDiscCheck) { SetControlValue(gDiscCheck, !gSnap.discoverable); AskSettings(-1, !gSnap.discoverable, NULL); }
	else if (c == gPairBtn) PairDialog();
	else if (c == gConnBtn && gSel >= 0) AskLink(gSel, !Connected(gSel));
	else if (c == gRemoveBtn && gSel >= 0) Remove(gSel);
	else if (c == gSerCheck && gSel >= 0) {
		BtCtl *bc = Ctl();
		if (bc && bc->version >= 3) {
			if (memcmp(gSnap.serAddr, gSnap.dev[gSel].addr, 6)) memcpy(bc->serAddr, gSnap.dev[gSel].addr, 6);
			else memset(bc->serAddr, 0, 6);
		}
	}
	else if (c == gMicCheck && gSel >= 0) {
		BtCtl *bc = Ctl();
		if (bc && bc->version >= 6) {
			if (memcmp(gSnap.voiceAddr, gSnap.dev[gSel].addr, 6)) memcpy(bc->voiceAddr, gSnap.dev[gSel].addr, 6);
			else memset(bc->voiceAddr, 0, 6);
		}
	}
	else if (c == gNetCheck && gSel >= 0) {
		BtCtl *bc = Ctl();
		if (bc && bc->version >= 3) {
			if (memcmp(gSnap.panAddr, gSnap.dev[gSel].addr, 6)) memcpy(bc->panAddr, gSnap.dev[gSel].addr, 6);
			else memset(bc->panAddr, 0, 6);
		}
	}
	Refresh(false);
}

static void Key(EventRecord *ev) {
	char ch = (char)(ev->message & charCodeMask);
	if (ev->modifiers & cmdKey) { UpdateMenus(); DoMenu(MenuKey(ch)); return; }
	if (gTab == 2) {
		if (ch == 13 || ch == 3) { CommitName(); return; }
		if (ch == 9) return;
		(void)HandleControlKey(gNameEdit, (SInt16)((ev->message & keyCodeMask) >> 8), ch, ev->modifiers);
		return;
	}
	if (gTab == 1 && gSnap.n && (ch == 30 || ch == 31)) {       /* up, down arrows move the selection */
		int s = gSel < 0 ? (ch == 31 ? 0 : gSnap.n - 1) : gSel + (ch == 31 ? 1 : -1);
		if (s < 0) s = 0;
		if (s >= gSnap.n) s = gSnap.n - 1;
		gSel = s;
		memcpy(gSelAddr, gSnap.dev[s].addr, 6);
		Draw1Control(gList);
		ShowSelection();
	}
}

static void Update(WindowRef w) {
	SetPortWindowPort(w);
	BeginUpdate(w);
	UpdateAll(w);
	EndUpdate(w);
}

static void Activate(Boolean on) {
	gActive = on;
	if (on) (void)ActivateControl(gRoot); else { CommitName(); (void)DeactivateControl(gRoot); }
	ShowAll(false);
}

static pascal OSErr AEQuit(const AppleEvent *e, AppleEvent *r, long refcon) { (void)e; (void)r; (void)refcon; gQuit = true; return noErr; }
static pascal OSErr AENothing(const AppleEvent *e, AppleEvent *r, long refcon) { (void)e; (void)r; (void)refcon; return noErr; }

int main(void) {
	EventRecord ev;
	unsigned long nextPoll = 0;
	MaxApplZone();
	InitGraf(&qd.thePort); InitFonts(); InitWindows(); InitMenus();
	TEInit(); InitDialogs(NULL); InitCursor();
	(void)RegisterAppearanceClient();
	(void)AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, NewAEEventHandlerUPP(AEQuit), 0, false);
	(void)AEInstallEventHandler(kCoreEventClass, kAEOpenApplication, NewAEEventHandlerUPP(AENothing), 0, false);
	(void)AEInstallEventHandler(kCoreEventClass, kAEReopenApplication, NewAEEventHandlerUPP(AENothing), 0, false);
	(void)AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments, NewAEEventHandlerUPP(AENothing), 0, false);
	MakeMenus();
	MakeWindow();
	if (!gWin) return 1;
	while (!gQuit) {
		if ((long)(TickCount() - nextPoll) >= 0) { nextPoll = TickCount() + 20; SetPortWindowPort(gWin); Refresh(false); }
		if (!WaitNextEvent(everyEvent, &ev, 10, NULL)) { SetPortWindowPort(gWin); IdleControls(gWin); continue; }
		switch (ev.what) {
		case mouseDown: {
			WindowRef w;
			short part = FindWindow(ev.where, &w);
			switch (part) {
			case inMenuBar: UpdateMenus(); DoMenu(MenuSelect(ev.where)); break;
			case inSysWindow: SystemClick(&ev, w); break;
			case inDrag: DragWindow(w, ev.where, &qd.screenBits.bounds); break;
			case inGoAway: if (TrackGoAway(w, ev.where)) gQuit = true; break;
			case inCollapseBox: if (TrackBox(w, ev.where, part)) (void)CollapseWindow(w, !IsWindowCollapsed(w)); break;
			case inContent: if (w != FrontWindow()) SelectWindow(w); else Click(&ev); break;
			}
			break;
		}
		case keyDown: case autoKey: Key(&ev); break;
		case updateEvt: Update((WindowRef)ev.message); break;
		case activateEvt: if ((WindowRef)ev.message == gWin) Activate((ev.modifiers & activeFlag) != 0); break;
		case osEvt:
			if (((ev.message >> 24) & 0xFF) == suspendResumeMessage) Activate((ev.message & resumeFlag) != 0);
			break;
		case kHighLevelEvent: (void)AEProcessAppleEvent(&ev); break;
		}
	}
	CommitName();
	DisposeWindow(gWin);
	return 0;
}
