/*
 * os9lives -- Scroll Wheel, a 68k system extension (INIT).
 *
 * The USB mouse driver (src/usbmouse) only counts wheel notches, in its status
 * record (Gestalt 'GtMs'): scrolling has to happen inside the application in
 * front, and OS 9's classic applications have no wheel event. So, as the OS 9
 * mouse drivers of the day did, this turns each notch into clicks on the
 * scroll bar arrows of the front window under the pointer.
 *
 * It installs a GetNextEvent filter (jGNEFilter, $29A), which runs inside
 * whatever application is fetching events. When a null event comes through
 * the front process with clicks owed, and the pointer is over the front
 * window's content, the filter finds that window's vertical scroll bar (the
 * one beside the pointer, or the tallest), finds its up or down arrow with
 * TestControl, and turns the null event into a mouse-down there.
 *
 * Each click is short and complete: the button reads down for kClickMs, long
 * enough for the application's TrackControl to scroll one step, then up. One
 * notch owes kLinesPerNotch clicks, always on the arrows (page jumps felt
 * wrong). Nothing is ever held, and nothing fights the system: the
 * button and pointer are set once per click and never re-asserted.
 *
 * Version 2 held the arrow down while the wheel turned and re-asserted the
 * button and pointer every 2 ms. On the mini that left the pointer stuck on
 * the scroll bar. So a press now ends three independent ways, whichever is
 * first: the Time Manager task after kClickMs; the same task unconditionally
 * after kPressMaxMs; and the event filter, on any event call, once a press is
 * older than kPressMaxTicks.
 *
 * During a click the mouse globals (MTemp, RawMouse, Mouse) point at the
 * arrow; afterwards they go back, unless the real mouse moved meanwhile (then
 * the real position stands). Nothing happens with a button held, outside the
 * front window, or without a scroll bar: owed clicks are then dropped.
 *
 * Loaded into the system heap (the resource is sysHeap, locked) and detached,
 * so the code and its globals stay after startup.
 */
#include <Events.h>
#include <Gestalt.h>
#include <LowMem.h>
#include <MacWindows.h>
#include <Controls.h>
#include <Processes.h>
#include <Quickdraw.h>
#include <Resources.h>
#include <OSUtils.h>
#include <Timer.h>
#include "Retro68Runtime.h"

/* The feel. */
#define kLinesPerNotch  3       /* arrow clicks owed per notch */
#define kMaxOwed        15      /* never owe more clicks than this */
#define kClickMs        25      /* the button reads down this long */
#define kPressMaxMs     100     /* the timer ends any press by then, whatever */
#define kPressMaxTicks  12      /* the event filter ends a press older than this (200 ms) */
#define kTaskMs         5       /* the press task's period */
#define kUpArrowPart    20      /* inUpButton / kControlUpButtonPart */
#define kDownArrowPart  21

/* The prefix of the USB mouse driver's status record that matters here. */
typedef struct {
	long version, state, loads, reports, errors, lastError, lastErrorStage, ctrlClicks;
	long wheel;             /* sum of notches, up positive */
} MouseStatus;

/* Our own status, at Gestalt 'GtSw', for the harness. */
typedef struct {
	long version;           /* 3 */
	long filterCalls;
	long clicks;            /* mouse-downs made on the scroll bar */
	long dropped;           /* clicks owed with nowhere to go, or over the cap */
	long noBar;             /* times no scroll bar was found */
	long lastPart;          /* the part used last */
	long installed;
	long pages;             /* 0: page clicks are gone (kept for the layout) */
	long notches;           /* notches taken from the driver */
	long endedByTimer;      /* presses ended after kClickMs (the normal way) */
	long endedByCap;        /* ... by the timer's hard cap */
	long endedByFilter;     /* ... by the event filter's safety check */
	long ptrKept;           /* the real mouse moved during a click: not put back */
	long pressOn;           /* 1 while a press of ours is on */
} WheelStatus;

long gOldFilter;              /* read by the stub: not static */
static MouseStatus *gMs;
static long gConsumed;          /* notches taken from gMs->wheel */
static int gOwed;               /* clicks owed; sign = direction, up positive */
static WheelStatus gSt;
static TMTask gTm;
static volatile int gBtnOurs;   /* a press of ours is on */
static volatile long gPressMs;  /* how long it has been on */
static unsigned long gPressTick;
static Point gAt;               /* where the press is */
static Point gSaved[3];         /* MTemp, RawMouse, Mouse before it */

#define kMTemp    ((Point *)0x828)
#define kRawMouse ((Point *)0x82C)
#define kMouse    ((Point *)0x830)
#define kMBState  (*(volatile unsigned char *)0x172)

static void SetMouseGlobals(Point a, Point b, Point c) {
	*kMTemp = a; *kRawMouse = b; *kMouse = c;
}

static Boolean SamePt(Point a, Point b) { return a.h == b.h && a.v == b.v; }

/* Ends a press: the button up, the pointer back where it was -- unless the
 * real mouse moved it meanwhile. Safe at interrupt level, and to call twice. */
static void EndPress(long *why) {
	if (!gBtnOurs) return;
	gBtnOurs = 0;
	gSt.pressOn = 0;
	kMBState = 0x80;                /* up */
	if (SamePt(*kRawMouse, gAt) && SamePt(*kMTemp, gAt))
		SetMouseGlobals(gSaved[0], gSaved[1], gSaved[2]);
	else
		gSt.ptrKept++;
	(*why)++;
}

/* Time Manager task (interrupt level), every kTaskMs while a press is on. */
static void PressTick(void) {
	if (!gBtnOurs) return;
	gPressMs += kTaskMs;
	if (gPressMs >= kPressMaxMs) { EndPress(&gSt.endedByCap); return; }
	if (gPressMs >= kClickMs) { EndPress(&gSt.endedByTimer); return; }
	PrimeTime((QElemPtr)&gTm, kTaskMs);
}

static Boolean InFront(void) {
	ProcessSerialNumber cur, front;
	Boolean same = false;
	if (GetCurrentProcess(&cur) != noErr || GetFrontProcess(&front) != noErr) return false;
	if (SameProcess(&cur, &front, &same) != noErr) return false;
	return same;
}

/* The vertical scroll bar beside the pointer (local coordinates), or else the
 * tallest one, among the window's visible, active scroll-bar-shaped controls. */
static ControlHandle FindBar(WindowPtr w, Point local) {
	ControlHandle c = (ControlHandle)((WindowPeek)w)->controlList, best = NULL, beside = NULL;
	short bestH = 0;
	for (; c; c = (*c)->nextControl) {
		Rect r = (*c)->contrlRect;
		short wd = r.right - r.left, ht = r.bottom - r.top;
		if (!(*c)->contrlVis || (*c)->contrlHilite == 255) continue;
		if (wd < 11 || wd > 20 || ht < 3 * wd) continue;        /* tall and narrow */
		if ((*c)->contrlMax <= (*c)->contrlMin) continue;
		if (local.v >= r.top && local.v < r.bottom && (!beside || r.left > local.h)) beside = c;
		if (ht > bestH) { bestH = ht; best = c; }
	}
	return beside ? beside : best;
}

/* A point on the bar's centre line that TestControl calls `part`. */
static Boolean FindPart(ControlHandle c, short part, Point *at) {
	Rect r = (*c)->contrlRect;
	Point p;
	short v;
	p.h = (short)((r.left + r.right) / 2);
	if (part == kUpArrowPart)
		for (v = r.top + 2; v < r.bottom - 2; v += 2) { p.v = v; if (TestControl(c, p) == part) { *at = p; return true; } }
	else
		for (v = r.bottom - 3; v > r.top + 1; v -= 2) { p.v = v; if (TestControl(c, p) == part) { *at = p; return true; } }
	return false;
}

static void Drop(void) {
	gSt.dropped += gOwed < 0 ? -gOwed : gOwed;
	gOwed = 0;
}

/* Called by the stub below with the event and GetNextEvent's result. */
void ScrollWheelFilter(EventRecord *ev, short *result);
void ScrollWheelFilter(EventRecord *ev, short *result) {
	WindowPtr w;
	ControlHandle bar;
	GrafPtr savedPort;
	Point local, at;
	short part;
	int up;

	gSt.filterCalls++;
	/* Safety: no press of ours outlives kPressMaxTicks, timer or not. */
	if (gBtnOurs && TickCount() - gPressTick > kPressMaxTicks) EndPress(&gSt.endedByFilter);
	if (gMs == NULL) {
		long v;
		if (Gestalt('GtMs', &v) != noErr || v == 0) return;
		gMs = (MouseStatus *)v;
		gConsumed = gMs->wheel;
	}
	{	/* take new notches as clicks owed; turning back cancels what is owed */
		long d = gMs->wheel - gConsumed;
		if (d != 0) {
			gConsumed += d;
			gSt.notches += d < 0 ? -d : d;
			if (gOwed != 0 && (d > 0) != (gOwed > 0)) gOwed = 0;
			gOwed += (int)(d * kLinesPerNotch);
			if (gOwed > kMaxOwed)  { gSt.dropped += gOwed - kMaxOwed; gOwed = kMaxOwed; }
			if (gOwed < -kMaxOwed) { gSt.dropped += -kMaxOwed - gOwed; gOwed = -kMaxOwed; }
		}
	}
	if (gOwed == 0 || gBtnOurs) return;                /* nothing owed, or a click still on */
	if (ev->what != nullEvent) return;
	if (!(kMBState & 0x80)) { Drop(); return; }        /* a real button is down */
	if (!InFront()) return;                            /* wait for the front app */
	if (FindWindow(ev->where, &w) != inContent || w != FrontWindow()) { Drop(); return; }

	up = gOwed > 0;
	part = up ? kUpArrowPart : kDownArrowPart;

	GetPort(&savedPort);
	SetPort(w);
	local = ev->where;
	GlobalToLocal(&local);
	bar = FindBar(w, local);
	if (bar == NULL || !FindPart(bar, part, &at)) {
		SetPort(savedPort);
		if (bar == NULL) gSt.noBar++;
		Drop();
		return;
	}
	LocalToGlobal(&at);
	SetPort(savedPort);

	gOwed += up ? -1 : 1;

	gSaved[0] = *kMTemp; gSaved[1] = *kRawMouse; gSaved[2] = *kMouse;
	SetMouseGlobals(at, at, at);
	gAt = at;
	gPressMs = 0;
	gPressTick = TickCount();
	gBtnOurs = 1;
	gSt.pressOn = 1;
	kMBState = 0x00;                    /* down */
	PrimeTime((QElemPtr)&gTm, kTaskMs);
	ev->what = mouseDown;
	ev->where = at;
	ev->message = 0;
	ev->modifiers &= ~btnState;         /* btnState set means "up" */
	*(unsigned char *)result = 1;       /* a Pascal Boolean: the word's high byte */
	gSt.clicks++;
	gSt.lastPart = part;
}

/* jGNEFilter entry: A1 = the event record, the function result (a word) at
 * 4(SP). Save what we use, call the C filter, then chain to the old one. */
__asm__(
	"	.text\n"
	"	.globl ScrollWheelStub\n"
	"ScrollWheelStub:\n"
	"	movem.l %d0-%d2/%a0-%a1, -(%sp)\n"      /* 20 bytes: result now at 24(SP) */
	"	pea 24(%sp)\n"
	"	move.l %a1, -(%sp)\n"
	"	jsr ScrollWheelFilter\n"
	"	addq.l #8, %sp\n"
	"	movem.l (%sp)+, %d0-%d2/%a0-%a1\n"
	"	move.l gOldFilter, -(%sp)\n"
	"	beq.s 1f\n"
	"	rts\n"                                  /* jump to the previous filter */
	"1:	addq.l #4, %sp\n"
	"	rts\n");
void ScrollWheelStub(void);

void _start(void) {
	Handle self;
	long v;
	RETRO68_RELOCATE();
	if (Gestalt('GtSw', &v) == noErr) return;      /* already in */
	self = Get1Resource('INIT', 128);
	if (self == NULL) return;
	DetachResource(self);                           /* stays after INIT 31 closes the file */
	gSt.version = 3;
	gTm.tmAddr = (TimerUPP)PressTick;
	InsTime((QElemPtr)&gTm);
	gOldFilter = (long)LMGetGNEFilter();
	LMSetGNEFilter((GetNextEventFilterUPP)ScrollWheelStub);
	gSt.installed = 1;
	NewGestaltValue('GtSw', (long)&gSt);
}
