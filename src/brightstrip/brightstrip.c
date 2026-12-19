/*
 * os9lives -- Brightness control strip module, for the Apple Cinema HD
 * Display (src/cinemadisp, the USB driver that sets it).
 *
 * As OS 9's own Sound Volume module: a click pops up a slider over the
 * module, over the whole range (1-255), setting the display live as it moves.
 * Press-drag-release sets and closes; click-release leaves it open until a
 * click elsewhere, Escape, or 10 s untouched.
 *
 * The picture is a sun whose rays are a gauge and whose middle is as light
 * as the display is bright. The display's own touch buttons send nothing
 * over USB (its interrupt pipe stays silent), so the module asks the driver
 * to read the brightness back every 1/3 s, and 20 times a second for 2 s
 * after it sees a change, so picture and slider follow the buttons smoothly.
 *
 * The level is kept in Control Strip's preferences ("Brightness") and set
 * again when the display comes back: at startup, or after a USB reset, the
 * display has forgotten what a computer set.
 *
 * Driver and module share the driver's control block (Gestalt 'o9Dp').
 */
#include <string.h>
#include <stdio.h>
#include <ControlStrip.h>
#include <Gestalt.h>
#include <Menus.h>
#include <MixedMode.h>
#include <QuickDraw.h>
#include <Traps.h>
#include <Resources.h>
#include <MacMemory.h>
#include <Appearance.h>
#include <Controls.h>
#include <ControlDefinitions.h>
#include <Windows.h>
#include <Events.h>
#include "sunlogo.h"

/* src/cinemadisp/cinemadisp.c DispCtl */
typedef struct DispCtl {
	UInt32 magic, version, present, generation, known, brightness, changes;
	UInt32 sets, gets, inputs, errors;
	SInt32 lastError;
	UInt8  lastInput[8];
	UInt32 lastInputLen;
	OSStatus (*setBrightness)(UInt32 v);
	OSStatus (*refresh)(void);
} DispCtl;

enum { kWidth = 31, kSunX = 4, kArrowW = 4, kArrowH = 8, kArrowRight = 4,
       kPollTicks = 20,                  /* 1/3 s: the display's buttons say nothing, so we ask */
       kFastTicks = 3, kFastFor = 120,   /* after a change: 20 a second, until 2 s without one */
       kPanelW = 20, kPanelH = 64,      /* as the Sound Volume module's slider */
        kIdleClose = 600 };

static UniversalProcPtr csTrap(void) { return GetToolTrapAddress(_ControlStripDispatch); }

#define CS2(sel, a, b) CallUniversalProc(csTrap(), \
	kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(short))) | \
	DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) | \
	DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) | \
	DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))), (sel), (a), (b))

static short trackPopup(const Rect *r, MenuHandle m) { return (short)CS2(0x0408, r, m); }
static void showHelp(const Rect *r, StringPtr s) { (void)CS2(0x040A, r, s); }
static OSErr loadPrefs(ConstStr255Param n, Handle *h) { return (OSErr)CS2(0x0404, n, h); }
static OSErr savePrefs(ConstStr255Param n, Handle h) { return (OSErr)CS2(0x0405, n, h); }

static const unsigned char kPrefName[] = "\pBrightness";

typedef struct { UInt32 version, level; } Prefs;    /* level 0..255 */

static struct {
	UInt32 saved;           /* the level to keep, 0..255 */
	int    haveSaved;
	int    dirty;           /* changed since the last save */
	UInt32 gen, changes;    /* the driver's, as last seen */
	int    drawnLevel;      /* -1: drawn as no display */
	UInt32 lastPoll;
	UInt32 fastUntil;       /* poll quickly until then: the buttons are being touched */
} g = { 0, 0, 0, 0, 0, -2, 0, 0 };

static DispCtl *ctl(void) {
	long v;
	if (Gestalt('o9Dp', &v) != noErr || v == 0) return NULL;
	return ((DispCtl *)v)->magic == 'o9Dp' ? (DispCtl *)v : NULL;
}

/* how often to ask the display now */
static UInt32 pollEvery(void) { return TickCount() < g.fastUntil ? kFastTicks : kPollTicks; }

static int live(DispCtl *d) { return d && d->present && d->setBrightness && d->refresh; }

static void readPrefs(void) {
	Handle h = NULL;
	if (loadPrefs(kPrefName, &h) == noErr && h && GetHandleSize(h) >= (long)sizeof(Prefs)) {
		Prefs *p = (Prefs *)*h;
		if (p->version == 1 && p->level <= 255) { g.saved = p->level; g.haveSaved = 1; }
	}
	if (h) DisposeHandle(h);
}

static void writePrefs(void) {
	Handle h = NewHandleClear(sizeof(Prefs));
	if (!h) return;
	((Prefs *)*h)->version = 1;
	((Prefs *)*h)->level = g.saved;
	if (savePrefs(kPrefName, h) == noErr) g.dirty = 0;
	DisposeHandle(h);
}

/* ---- drawing ---- */

/* The sun (sunlogo.h, from scripts/sunlogo.py), blended over the strip's own
 * background pixel by pixel: rays, then the disc, its highlight, its ring.
 * A gauge: the rays light clockwise from the top, an eighth of the
 * brightness each, so a few touches of the display's own buttons show; the
 * disc goes from dull ochre (dim) to bright yellow. No display: grey. */
static unsigned short mix16(unsigned short c, unsigned short o, unsigned a) {
	return (unsigned short)((c * (255u - a) + o * a) / 255u);
}
static void mixColor(RGBColor *c, const RGBColor *o, unsigned a) {
	c->red = mix16(c->red, o->red, a);
	c->green = mix16(c->green, o->green, a);
	c->blue = mix16(c->blue, o->blue, a);
}

/* The sun at x0, y0 in the current port: liveD false = grey (no display);
 * known false = all rays, a neutral middle. */
static void drawSun(short x0, short y0, int liveD, int known, UInt32 v) {
	static const RGBColor amber = { 0xF0F0, 0x9C9C, 0x0000 }, unlit = { 0xA8A8, 0xA8A8, 0xA8A8 },
	    ringC = { 0x5A5A, 0x3A3A, 0x0000 }, white = { 0xFFFF, 0xFFFF, 0xFFFF },
	    dim = { 0xB0B0, 0x8C8C, 0x3030 }, bright = { 0xFFFF, 0xD8D8, 0x2020 },
	    offFill = { 0xD0D0, 0xD0D0, 0xD0D0 }, offRing = { 0x8080, 0x8080, 0x8080 };
	int lit = !liveD ? 0 : known ? (int)((v * 8 + 254) / 255) : 8;
	RGBColor fill = dim;
	short i, j;
	if (!known) v = 0xFF;
	mixColor(&fill, &bright, (unsigned)v);
	if (!liveD) fill = offFill;
	for (j = 0; j < kSunH; j++)
		for (i = 0; i < kSunW; i++) {
			int p = j * kSunW + i;
			RGBColor c, f;
			if (!kSunRay[p] && !kSunDisc[p] && !kSunRing[p]) continue;
			GetCPixel(x0 + i, y0 + j, &c);
			if (kSunRay[p]) mixColor(&c, liveD && kSunRayId[p] < lit ? &amber : &unlit, kSunRay[p]);
			if (kSunDisc[p]) {
				f = fill;
				if (liveD) mixColor(&f, &white, kSunShine[p] * 110u / 255u);
				mixColor(&c, &f, kSunDisc[p]);
			}
			if (kSunRing[p]) mixColor(&c, liveD ? &ringC : &offRing, kSunRing[p]);
			SetCPixel(x0 + i, y0 + j, &c);
		}
}

static void draw(const Rect *status, GrafPtr port) {
	static const RGBColor black = { 0, 0, 0 };
	DispCtl *d = ctl();
	int on = live(d) && d->known;
	GrafPtr saved;
	RGBColor was;
	short j;
	GetPort(&saved);
	if (port) SetPort(port);
	drawSun(status->left + kSunX, status->top + ((status->bottom - status->top) - kSunH) / 2,
	        live(d), on, on ? d->brightness : 0);
	{       /* the popup arrow every module with a menu shows */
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
	g.drawnLevel = on ? (int)d->brightness : -1;
}

/* ---- keeping up with the display ---- */

/* Returns true when the picture should be drawn again. */
static int tickle(void) {
	DispCtl *d = ctl();
	int redraw = 0;
	if (!live(d)) {
		if (g.drawnLevel != -1) redraw = 1;
		return redraw;
	}
	if (d->generation != g.gen) {          /* new display, or it was reset */
		g.gen = d->generation;
		if (g.haveSaved) d->setBrightness(g.saved);
		else d->refresh();
		g.changes = d->changes;
		redraw = 1;
	}
	if (TickCount() - g.lastPoll >= pollEvery()) {
		g.lastPoll = TickCount();
		d->refresh();
	}
	if (d->changes != g.changes) {
		g.changes = d->changes;
		g.fastUntil = TickCount() + kFastFor;
		if (d->known && (!g.haveSaved || g.saved != d->brightness)) {
			g.saved = d->brightness;      /* the display's buttons, or us: keep it */
			g.haveSaved = 1;
			g.dirty = 1;
		}
		redraw = 1;
	}
	if (live(d) && d->known && g.drawnLevel != (int)d->brightness) redraw = 1;
	return redraw;
}

static void addItem(MenuHandle m, const char *text, Boolean enabled, Boolean checked) {
	unsigned char t[64];
	short n;
	t[0] = (unsigned char)snprintf((char *)t + 1, sizeof(t) - 1, "%s", text);
	AppendMenu(m, "\p ");
	n = CountMenuItems(m);
	SetMenuItemText(m, n, t);
	if (!enabled) DisableMenuItem(m, n);
	if (checked) SetItemMark(m, n, sdevMenuItemMark);
}

/* ---- the slider panel ----
 * A click opens a small panel above the module: the sun at the top (live,
 * as in the strip) and an Appearance slider over the whole range. As OS 9's
 * menus: press, drag onto the slider and let go to set it and close; or
 * click and let go on the module and the panel stays open (until a click
 * outside it, Escape, or 10 s untouched), the slider live under the mouse.
 * While it is open it keeps asking the display, so the display's own
 * buttons move the slider too. */

static void setLevel(DispCtl *d, UInt32 v) {
	if (v > 255) v = 255;
	if (v < 1) v = 1;           /* 0 would read as "never set" */
	g.saved = v;
	g.haveSaved = 1;
	g.dirty = 1;
	d->setBrightness(v);
}

static int escapeDown(void) {
	KeyMap k;
	GetKeys(k);
	return (((unsigned char *)k)[0x35 >> 3] >> (0x35 & 7)) & 1;
}

static void click(const Rect *status, GrafPtr port) {
	DispCtl *d = ctl();
	WindowPtr w;
	ControlHandle sl;
	GrafPtr saved;
	Rect wr, sr, gStatus;
	Point pt;
	UInt32 shown, lastPoll = 0, lastUse;
	short trackTop, trackBot;
	int sticky = 0, done = 0;
	if (!live(d)) {
		MenuHandle m = NewMenu(31379, "\p");
		if (!m) return;
		addItem(m, "No Cinema HD Display", false, false);
		(void)trackPopup(status, m);
		DisposeMenu(m);
		return;
	}
	GetPort(&saved);
	{       /* the module's rectangle on the screen: by where the mouse is in
		 * the strip's port and on the screen */
		Point lm, gm;
		GrafPtr wm;
		SetPort(port ? port : saved);
		GetMouse(&lm);
		GetWMgrPort(&wm);
		SetPort(wm);
		GetMouse(&gm);
		SetPort(saved);
		gStatus = *status;
		OffsetRect(&gStatus, (short)(gm.h - lm.h), (short)(gm.v - lm.v));
	}
	/* on the strip, over the module, as Apple's sliders sit (the window's
	 * frame is a pixel outside this) */
	wr.left = (short)((gStatus.left + gStatus.right) / 2 - kPanelW / 2);
	wr.right = wr.left + kPanelW;
	wr.bottom = gStatus.top - 1;
	wr.top = wr.bottom - kPanelH;
	{
		Rect sb = (**GetMainDevice()).gdRect;      /* not qd.screenBits: a module's own QuickDraw globals are never set up */
		if (wr.right > sb.right - 2) OffsetRect(&wr, (short)(sb.right - 2 - wr.right), 0);
		if (wr.left < sb.left + 2) OffsetRect(&wr, (short)(sb.left + 2 - wr.left), 0);
		if (wr.top < sb.top + 22) OffsetRect(&wr, 0, (short)(sb.top + 22 - wr.top));
	}
	w = NewCWindow(NULL, &wr, "\p", true, plainDBox, (WindowPtr)-1, false, 0);
	if (!w) { SetPort(saved); return; }
	SetPort(w);
	SetThemeWindowBackground(w, kThemeBrushDialogBackgroundActive, true);
	EraseRect(&w->portRect);
	SetRect(&sr, 2, 2, kPanelW - 2, kPanelH - 2);
	shown = d->known ? d->brightness : 128;
	sl = NewControl(w, &sr, "\p", true, (short)shown, 1, 255,
	                kControlSliderProc + kControlSliderLiveFeedback + kControlSliderNonDirectional, 0);
	if (!sl) { DisposeWindow(w); SetPort(saved); return; }
	DrawControls(w);
	/* where the thumb's middle can go: the slider less a thumb at each end */
	trackTop = sr.top + 5;
	trackBot = sr.bottom - 5;
	lastUse = TickCount();
	while (!done) {
		int down = Button();
		GetMouse(&pt);
		if (down && PtInRect(pt, &sr)) {
			/* on the slider: the level under the mouse, live */
			long y = pt.v < trackTop ? trackTop : pt.v > trackBot ? trackBot : pt.v;
			UInt32 v = (UInt32)(1 + (trackBot - y) * 254 / (trackBot - trackTop));
			if (v != shown) {
				shown = v;
				setLevel(d, v);
				SetControlValue(sl, (short)v);
				SetPort(saved); draw(status, port); SetPort(w);
			}
			lastUse = TickCount();
			while (Button()) {          /* follow the drag */
				GetMouse(&pt);
				y = pt.v < trackTop ? trackTop : pt.v > trackBot ? trackBot : pt.v;
				v = (UInt32)(1 + (trackBot - y) * 254 / (trackBot - trackTop));
				if (v != shown) {
					shown = v;
					setLevel(d, v);
					SetControlValue(sl, (short)v);
						SetPort(saved); draw(status, port); SetPort(w);
				}
			}
			if (!sticky) done = 1;      /* press-drag-release: set and close */
			lastUse = TickCount();
			continue;
		}
		if (!sticky && !down) {
			/* let go off the slider: a click on the module keeps it open */
			Point g2 = pt;
			LocalToGlobal(&g2);
			if (PtInRect(g2, &gStatus)) { sticky = 1; lastUse = TickCount(); }
			else done = 1;
			continue;
		}
		if (sticky && down) {               /* a click outside the slider closes */
			while (Button()) ;
			done = 1;
			continue;
		}
		if (escapeDown() || TickCount() - lastUse > kIdleClose) done = 1;
		/* the display's own buttons */
		if (TickCount() - lastPoll >= pollEvery()) {
			lastPoll = TickCount();
			if (!live(d)) { done = 1; continue; }
			d->refresh();
		}
		if (live(d) && d->known && d->brightness != shown) {
			shown = d->brightness;
			SetControlValue(sl, (short)shown);
			SetPort(saved); draw(status, port); SetPort(w);
			if (!g.haveSaved || g.saved != shown) { g.saved = shown; g.haveSaved = 1; g.dirty = 1; }
			g.changes = d->changes;
			g.fastUntil = TickCount() + kFastFor;
		}
	}
	DisposeWindow(w);
	SetPort(saved);
	FlushEvents(mDownMask | mUpMask | keyDownMask, 0);
}

long StripMain(long message, long params, Rect *status, GrafPtr port);
long StripMain(long message, long params, Rect *status, GrafPtr port) {
	(void)params;
	switch (message) {
	case sdevInitModule:
		readPrefs();
		g.gen = 0;          /* so the first tickle sets the saved level */
		return 0;
	case sdevCloseModule:
		if (g.dirty) writePrefs();
		return 0;
	case sdevFeatures:
		return (1L << sdevWantMouseClicks) | (1L << sdevDontAutoTrack) | (1L << sdevHasCustomHelp);
	case sdevGetDisplayWidth:
		return kWidth;
	case sdevPeriodicTickle:
		if (tickle() && status) draw(status, port);
		return g.dirty ? (1L << sdevNeedToSave) : 0;
	case sdevDrawStatus:
		if (status) draw(status, port);
		return 0;
	case sdevMouseClick:
		if (status) { click(status, port); (void)tickle(); draw(status, port); }
		return g.dirty ? (1L << sdevNeedToSave) : 0;
	case sdevSaveSettings:
		if (g.dirty) writePrefs();
		return 0;
	case sdevShowBalloonHelp:
		if (status) showHelp(status, "\pBrightness. Sets how bright the Apple Cinema HD Display is. "
		                     "The display's own brightness buttons work too.");
		return 0;
	}
	return 0;
}
