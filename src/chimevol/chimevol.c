/* os9lives -- Startup Chime Volume: a background-only application in the
 * Extensions folder.
 *
 * The startup chime is played by the boot ROM at the speaker volume in
 * parameter RAM byte 8 (low three bits, 0-7). Mac OS X writes its own volume
 * there; Mac OS 9 on the mini never does, so the chime keeps whatever Tiger
 * last left and OS 9's volume setting has no effect on it. This keeps byte 8
 * in step with OS 9's output volume: whenever the volume changes, and once
 * more when the Mac shuts down or restarts if it changed. Starting up never
 * writes it, so a chime turned off elsewhere stays off.
 *
 * Mac OS 9 on the mini also starts every time at full volume: nothing saves
 * the output volume. So this saves it too, in "Startup Chime Volume Prefs" in
 * the Preferences folder (a couple of seconds after it last changed), and
 * sets it back at startup. The chime then follows the restored volume.
 *
 * Mute counts as volume 0: a muted Mac starts up silently. The mute state
 * is saved and set back at startup along with the volume (2026-12-16: the
 * chime came back after every restart because only the slider was followed,
 * and the slider stays up when the sound is muted).
 *
 * Writes go through _WriteXPRam and only when the value differs (NVRAM is
 * flash). What it read and wrote is published as Gestalt 'cVol':
 * muted << 31 | mute readable << 30 |
 * output volume (0-0x100) << 16 | byte 8 last written << 8 | writes.
 */
#include <string.h>
#include <AppleEvents.h>
#include <Events.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <MixedMode.h>
#include <Processes.h>
#include <Sound.h>
#include <Components.h>
#include <Files.h>
#include <Folders.h>
#include <CodeFragments.h>
#include <Power.h>
#include "../btd/btctl.h"

enum {
	kXPRamProcInfo = kCStackBased | RESULT_SIZE(SIZE_CODE(2)) |
	                 STACK_ROUTINE_PARAMETER(1, SIZE_CODE(4)) |
	                 STACK_ROUTINE_PARAMETER(2, SIZE_CODE(4))
};

/* _ReadXPRam / _WriteXPRam need the trap dispatcher: run them from a tiny 68k
 * routine (as the harness does). A0 = buffer, D0 = count << 16 | address. */
static OSErr xpram(int write, uint8_t addr, uint16_t count, uint8_t *buf) {
	static UniversalProcPtr upp[2];
	if (upp[write] == NULL) {
		const uint16_t code[8] = {
			0x206F, 0x0004,           /* move.l 4(sp),a0 */
			0x202F, 0x0008,           /* move.l 8(sp),d0 */
			(uint16_t)(write ? 0xA052 : 0xA051),
			0x4E75, 0x4E71, 0x4E71    /* rts */
		};
		Ptr m = NewPtrSys(sizeof(code));
		if (m == NULL) return memFullErr;
		BlockMove(code, m, sizeof(code));
		(void)FlushCodeCacheRange(m, sizeof(code));
		upp[write] = NewRoutineDescriptor((ProcPtr)m, kXPRamProcInfo, kM68kISA);
		if (upp[write] == NULL) return memFullErr;
	}
	return (OSErr)CallUniversalProc(upp[write], kXPRamProcInfo, buf, ((UInt32)count << 16) | addr);
}

static long gVol = -1;          /* OS 9's output volume last seen, 0-0x100 */
static int gMute = -1;          /* last seen: 1 muted, 0 not, -1 unknown */
static uint8_t gWritten;
static long gWrites;
static Boolean gQuit;

static void Publish(void) {
	long v = ((gVol < 0 ? 0 : gVol) << 16) | ((long)gWritten << 8) | (gWrites & 0xff);
	if (gMute >= 0) v |= 0x40000000 | ((long)gMute << 31);
	if (ReplaceGestaltValue('cVol', v) != noErr) (void)NewGestaltValue('cVol', v);
}

/* The built-in output: the chime is the built-in speaker, so its volume and
 * mute are the ones followed, whatever the Sound control panel chose as the
 * output (2026-12-17: with Bluetooth headphones chosen, the speaker's mute was
 * put on the headphones at startup, and their slider would have set the
 * chime). The first sound output device that is not os9lives Bluetooth's;
 * NULL (the default output) if there is none. */
static Component Speaker(void) {
	static Component c;
	static Boolean looked;
	if (!looked) {
		ComponentDescription cd, info;
		Component k = NULL;
		looked = true;
		memset(&cd, 0, sizeof(cd));
		cd.componentType = kSoundOutputDeviceType;
		while ((k = FindNextComponent(k, &cd)) != NULL) {
			if (GetComponentInfo(k, &info, NULL, NULL, NULL) == noErr && info.componentManufacturer == 'o9lv') continue;
			c = k;
			break;
		}
	}
	return c;
}

static OSErr GetVolume(long *lr) {
	return Speaker() ? GetSoundOutputInfo(Speaker(), siHardwareVolume, lr) : GetDefaultOutputVolume(lr);
}
static OSErr SetVolume(long lr) {
	return Speaker() ? SetSoundOutputInfo(Speaker(), siHardwareVolume, (void *)lr) : SetDefaultOutputVolume(lr);
}

/* The built-in output's volume, the louder side, 0-0x100. */
static long OutputVolume(void) {
	long lr = 0, l, r;
	if (GetVolume(&lr) != noErr) return -1;
	l = (lr >> 16) & 0xffff; r = lr & 0xffff;
	return l > r ? l : r;
}

/* The hardware mute: 1 muted, 0 not, -1 if the output can't say. A sound
 * channel is opened only for the question and closed at once: an open one
 * counts as activity, and kept the Mac from ever going to sleep on its own
 * (2026-12-17: Energy Saver's idle sleep never came until this quit). */
static int Muted(void) {
	SndChannelPtr chan = NULL;
	short m = 0;
	int r = -1;
	{       /* os9lives Bluetooth lifts the speaker's mute while Bluetooth Audio
		 * plays (the mute silences that too): it is still muted for us */
		long v;
		if (Gestalt('btCt', &v) == noErr && v) {
			const BtCtl *b = (const BtCtl *)v;
			if (b->magic == 'btCt' && b->version >= 3 && b->speakerMuteHeld) return 1;
		}
	}
	if (GetSoundOutputInfo(Speaker(), siHardwareMute, &m) == noErr) return m != 0;
	if (SndNewChannel(&chan, sampledSynth, 0, NULL) != noErr) return -1;
	if (SndGetInfo(chan, siHardwareMute, &m) == noErr) r = m != 0;
	(void)SndDisposeChannel(chan, true);
	return r;
}

/* Ticks since the user last touched a key or the mouse, or 0 if the Power
 * Manager can't say. Asking the Sound Manager anything counts as activity
 * (each call reached the disk), so it is only asked while someone is there. */
typedef OSErr (*LastActFn)(ActivityInfo *);
static unsigned long SinceUser(void) {
	static LastActFn fn;
	static int looked;
	ActivityInfo ai;
	if (!looked) {
		static const char *const libs[2] = { "\pPowerMgrLib", "\pInterfaceLib" };
		int i;
		looked = 1;
		for (i = 0; i < 2 && !fn; i++) {
			CFragConnectionID c; Ptr m, a; Str255 e; CFragSymbolClass k;
			if (GetSharedLibrary((ConstStr255Param)libs[i], kPowerPCCFragArch, kReferenceCFrag, &c, &m, e) == noErr &&
			    FindSymbol(c, "\pGetLastActivity", &a, &k) == noErr)
				fn = (LastActFn)(void *)a;
		}
	}
	if (!fn) return 0;
	ai.ActivityType = UsrActivity; ai.ActivityTime = 0;
	if (fn(&ai) != noErr) return 0;
	return TickCount() - ai.ActivityTime;
}

/* SetSoundOutputInfo takes a short or long setting as the value itself in
 * infoPtr, not a pointer to it (the Sound control panel passes 0 or 1). A
 * pointer reads as non-zero: muted, whatever was saved. */
static void SetMuted(int on) {
	if (on < 0) return;
	(void)SetSoundOutputInfo(Speaker(), siHardwareMute, (void *)(long)(on != 0));
}

/* The level the chime should play at, 0 when muted. */
static long ChimeVolume(void) {
	long v = OutputVolume();
	gMute = Muted();
	return gMute == 1 && v >= 0 ? 0 : v;
}

static void Save(long vol) {
	uint8_t b = 0, nb, level;
	if (vol < 0) return;
	level = (uint8_t)((vol * 7 + 0x80) / 0x100);
	if (level > 7) level = 7;
	if (xpram(0, 8, 1, &b) != noErr) return;
	nb = (uint8_t)((b & 0xF8) | level);
	if (nb != b && xpram(1, 8, 1, &nb) == noErr) { gWritten = nb; gWrites++; }
	else gWritten = b;
}

/* The whole output volume (left << 16 | right), in a file of its own. */
static OSErr PrefsSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err != noErr) return err;
	err = FSMakeFSSpec(v, d, "\pStartup Chime Volume Prefs", spec);
	return err == fnfErr ? noErr : err;
}

static long gSavedLR = -1, gSavedMute = -1;

static void SaveVolume(void) {
	FSSpec spec;
	short ref;
	long rec[2], n = 8;
	int m = Muted();
	if (GetVolume(&rec[0]) != noErr || PrefsSpec(&spec) != noErr) return;
	rec[1] = m < 0 ? 0 : m;
	if (rec[0] == gSavedLR && rec[1] == gSavedMute) return;
	(void)FSpCreate(&spec, 'cVol', 'pref', smSystemScript);
	if (FSpOpenDF(&spec, fsWrPerm, &ref) != noErr) return;
	if (FSWrite(ref, &n, rec) == noErr) { gSavedLR = rec[0]; gSavedMute = rec[1]; }
	(void)SetEOF(ref, 8);
	(void)FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

static void RestoreVolume(void) {
	FSSpec spec;
	short ref;
	long rec[2] = { 0, 0 }, n = 8;
	uint8_t b;
	if (PrefsSpec(&spec) == noErr && FSpOpenDF(&spec, fsRdPerm, &ref) == noErr) {
		OSErr e = FSRead(ref, &n, rec);         /* older files have no mute: 4 bytes */
		if ((e == noErr || e == eofErr) && n >= 4 && SetVolume(rec[0]) == noErr) gSavedLR = rec[0];
		if ((e == noErr || e == eofErr) && n == 8) { SetMuted(rec[1] != 0); gSavedMute = rec[1]; }
		(void)FSClose(ref);
		return;
	}
	/* Nothing saved yet: start from the chime's own level, so the two agree. */
	if (xpram(0, 8, 1, &b) == noErr) {
		long v = ((b & 7) * 0x100L + 3) / 7;
		(void)SetVolume(v << 16 | v);
	}
}

static pascal OSErr QuitHandler(const AppleEvent *e, AppleEvent *r, long refcon) {
	(void)e; (void)r; (void)refcon;
	gQuit = true;
	return noErr;
}

int main(void) {
	EventRecord ev;
	(void)AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
	                            NewAEEventHandlerUPP(QuitHandler), 0, false);
	RestoreVolume();
	gVol = ChimeVolume();
	/* Byte 8 is left alone until the volume or mute is changed here: the
	 * chime may have been turned off some other way (Tiger, the harness), and
	 * starting up must never turn it back on. */
	{ uint8_t b; if (xpram(0, 8, 1, &b) == noErr) gWritten = b; }
	Publish();
	{
		unsigned long saveAt = 0;
		Boolean changed = false;
		/* Every second only the volume is read. The mute is asked only when
		 * the volume changes and at shutdown: asking needs a sound channel,
		 * and opening one every second counted as activity, so Energy
		 * Saver's idle sleep never came (2026-12-17). */
		long out = OutputVolume();
		int startMute = gMute;
		while (!gQuit) {
			long o, v;
			if (WaitNextEvent(highLevelEventMask, &ev, 60, NULL) && ev.what == kHighLevelEvent)
				(void)AEProcessAppleEvent(&ev);
			if (SinceUser() > 30 * 60) goto next;   /* nobody there: nothing can change it */
			o = OutputVolume();
			if (o < 0 || o == out) goto next;
			out = o;
			v = ChimeVolume();
			if (v >= 0 && v != gVol) { gVol = v; Save(v); Publish(); saveAt = TickCount() + 120; changed = true; }
		next:
			if (saveAt && (long)(TickCount() - saveAt) >= 0) { saveAt = 0; SaveVolume(); }
		}
		{   /* shutting down or restarting: a mute changed with no volume change shows here */
			long v = ChimeVolume();
			if (changed || (gMute >= 0 && gMute != startMute)) Save(v);
		}
	}
	SaveVolume();
	return 0;
}
