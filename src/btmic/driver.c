/* os9lives -- the Bluetooth headset microphone: the sound input driver .BtMic
 *
 * A sound input device for the Sound Input Manager (Inside Macintosh: Sound,
 * "Writing a Sound Input Device Driver"), so it is listed in the Sound
 * control panel's Input and any application that records (SPBRecord,
 * SndRecord) can use it.
 *
 * A native driver ('ndrv' model, like Bluetooth Serial's .BtIn/.BtOut), put
 * in the unit table and opened by btd at startup. btd signs it in with the
 * Sound Input Manager, under the headset's name (the block's name), only
 * while a headset is chosen for sound input, and out when there is none. The Sound Input Manager
 * talks to it with Status and Control (csCode 2: a selector in csParam's
 * first four bytes, the value after it) and Read; KillIO stops a recording.
 *
 * The samples come from the headset at 8 kHz, 16-bit mono, through a ring
 * btd fills (btmic.h). A DriverServices interrupt timer every 20 ms (it runs
 * at secondary interrupt level, where completing I/O is allowed) takes what
 * has come, converts it to the rate, size and channels asked for (linear
 * interpolation), calls the Sound Input Manager's interrupt routine and
 * copies it into the application's buffer. While the headset is not
 * connected (being called, or none) it records silence at the real rate, so
 * a recording never waits forever.
 *
 * Opening the device for recording (the Sound Input Manager's 'init') sets
 * the block's want, and btd calls the headset; 'clos' clears it. */

#include <string.h>
#include <Devices.h>
#include <DriverServices.h>
#include <DriverSynchronization.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <Sound.h>

#include "btmic.h"

#define kOurVersion { 0x01, 0x00, 0x20, 0x01 }   /* 1.0d1 */

OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents contents, IOCommandCode code,
                    IOCommandKind kind);

DriverDescription TheDriverDescription = {
	kTheDescriptionSignature,
	kInitialDriverDescriptor,
	{ "\x0F" "bluetooth-micro", kOurVersion },
	{ 0, "\p.BtMic", { 0 } },
	{ 1, { { kServiceCategoryNdrvDriver, kNdrvTypeIsGeneric, kOurVersion } } }
};

/* The device's icon for the Sound control panel: an ICN# (icon, mask). */
static const uint32_t kIcon[64] = {
	0x00000000, 0x00000000, 0x001FF800, 0x00700E00, 0x01800180, 0x02000040, 0x043C3C20, 0x0843C210,
	0x08800110, 0x11000088, 0x12000048, 0x3E00007C, 0x22000044, 0x42000042, 0x42000042, 0x42000042,
	0x42000042, 0x42000042, 0x42000042, 0x22000044, 0x3E00007C, 0x08000000, 0x08000000, 0x08000000,
	0x04000000, 0x02000000, 0x01800000, 0x00707800, 0x000F8400, 0x00004200, 0x00007E00, 0x00000000,
	0x00000000, 0x00000000, 0x001FF800, 0x007FFE00, 0x01FFFF80, 0x03FFFFC0, 0x07FFFFE0, 0x0FC3C3F0,
	0x0F8001F0, 0x1F0000F8, 0x1E000078, 0x3E00007C, 0x3E00007C, 0x7E00007E, 0x7E00007E, 0x7E00007E,
	0x7E00007E, 0x7E00007E, 0x7E00007E, 0x3E00007C, 0x3E00007C, 0x08000000, 0x08000000, 0x08000000,
	0x04000000, 0x02000000, 0x01800000, 0x00707800, 0x000FFC00, 0x00007E00, 0x00007E00, 0x00000000
};


enum { kChunk = 512, kTickMs = 20, kInRate = 8000 };

static BtMic *gM;

/* The settings the Sound Input Manager makes (defaults per IM: 22 kHz,
 * 8-bit, mono, no compression). */
static UnsignedFixed gRate;
static short gSize, gChannels, gTwos, gContinuous, gPaused, gMeter, gLevel;
static Fixed gGain = 0x10000;           /* 0.5 to 1.5; kept while the driver is (not reset by 'init') */
static OSType gQuality;
static SIInterruptUPP gUser;

/* The Read under way (one at a time: the Device Manager queues for us). */
static ParmBlkPtr volatile gReadPB;
static IOCommandID gReadID;

/* The timer. */
static TimerID gTimer;
static volatile UInt32 gTimerOn;

/* Rate conversion: 16.16 position between gPrev and gCur. */
static UInt32 gPos, gStep;
static SInt32 gPrev, gCur;
static UInt32 gCallsSeen;

static SInt16 gOut[kChunk];
static UInt8  gFmt[kChunk * 4];

static void Defaults(void) {
	gRate = rate22050hz; gSize = 8; gChannels = 1; gTwos = 0; gContinuous = 0;
	gPaused = 0; gMeter = 0; gLevel = 0; gQuality = siBestQuality;
}

static void SetStep(void) {
	UInt32 r = gRate ? gRate : rate22050hz;
	gStep = (UInt32)(((unsigned long long)kInRate << 32) / r);   /* input samples per output sample, 16.16 */
}

static BtMic *FindShared(void) {
	long v = 0;
	if (gM) return gM;
	if (Gestalt(kBtMicMagic, &v) == noErr && v && ((BtMic *)v)->magic == kBtMicMagic) gM = (BtMic *)v;
	return gM;
}

/* ------------------------------------------------------------ the pump */
static void TimerStart(void);

/* The next input sample: the headset's, or silence while it is not
 * connected; 0 when there is none yet. */
static int NextIn(SInt32 *s, UInt32 *silence) {
	if (gM && gM->up && !gM->gone) {
		UInt32 h = gM->head, t = gM->tail;
		if (h - t > kBtMicRing) t = h - kBtMicRing / 4;          /* fell behind: skip */
		if (h == t) { gM->tail = t; return 0; }
		*s = gM->ring[t % kBtMicRing];
		gM->tail = t + 1;
		return 1;
	}
	if (!*silence) return 0;
	(*silence)--;
	*s = 0;
	return 1;
}

/* One tick: everything that has come, converted, to the application. */
static void Pump(void) {
	ParmBlkPtr pb = gReadPB;
	UInt32 silence = kInRate * kTickMs / 1000;
	int frameBytes = (gSize / 8) * gChannels;
	if (gM && gM->up && gM->calls != gCallsSeen) { gCallsSeen = gM->calls; gM->tail = gM->head; }
	if (gM && (pb || gMeter)) gM->activity++;
	for (;;) {
		int n = 0, i, max = kChunk, peak = 0;
		long bytes;
		if (pb && pb->ioParam.ioBuffer && !gPaused) {
			long room = (pb->ioParam.ioReqCount - pb->ioParam.ioActCount) / frameBytes;
			if (room < max) max = (int)room;
		}
		while (n < max) {
			SInt32 s;
			while (gPos >= 0x10000) {
				if (!NextIn(&s, &silence)) goto chunkDone;
				gPrev = gCur; gCur = s; gPos -= 0x10000;
			}
			{
				SInt32 v = gPrev + (((gCur - gPrev) * (SInt32)(gPos >> 2)) >> 14);   /* no overflow: 17 + 14 bits */
				v = (v * (gGain >> 4)) >> 12;                                       /* 16 + 13 bits */
				gOut[n++] = (SInt16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
			}
			gPos += gStep;
		}
	chunkDone:
		if (n == 0) break;
		for (i = 0; i < n; i++) { int a = gOut[i] < 0 ? -gOut[i] : gOut[i]; if (a > peak) peak = a; }
		gLevel = (short)(peak >> 7);
		if (!pb) continue;                                   /* no recording: just the meter */
		if (gSize == 16) {
			SInt16 *o = (SInt16 *)gFmt;
			for (i = 0; i < n; i++) { *o++ = gOut[i]; if (gChannels == 2) *o++ = gOut[i]; }
		} else {
			UInt8 *o = gFmt, x = gTwos ? 0 : 0x80;
			for (i = 0; i < n; i++) { UInt8 v = (UInt8)((gOut[i] >> 8) ^ x); *o++ = v; if (gChannels == 2) *o++ = v; }
			peak = gTwos ? (peak >> 8) : 0x80 + (peak >> 8);
		}
		bytes = (long)n * frameBytes;
		if (gUser && !gPaused) InvokeSIInterruptUPP((SPBPtr)pb->ioParam.ioMisc, (Ptr)gFmt, (short)peak, bytes, gUser);
		if (gPaused) continue;
		if (pb->ioParam.ioBuffer) BlockMoveData(gFmt, pb->ioParam.ioBuffer + pb->ioParam.ioActCount, bytes);
		pb->ioParam.ioActCount += bytes;
		if (pb->ioParam.ioBuffer && pb->ioParam.ioActCount >= pb->ioParam.ioReqCount) {
			if (gM) { gM->endHead = gM->head; gM->endTail = gM->tail; }
			if (CompareAndSwap((UInt32)pb, 0, (UInt32 *)&gReadPB)) (void)IOCommandIsComplete(gReadID, noErr);
			pb = NULL;
		}
	}
}

static OSStatus Tick(void *a, void *b) {
	(void)a; (void)b;
	Pump();
	if (gReadPB || gMeter || (gM && gM->want)) TimerStart();
	else gTimerOn = 0;
	return noErr;
}

static void TimerStart(void) {
	AbsoluteTime at = AddDurationToAbsolute(kTickMs * durationMillisecond, UpTime());
	gTimerOn = 1;
	if (SetInterruptTimer(&at, Tick, NULL, &gTimer) != noErr) gTimerOn = 0;
}

static void TimerKick(void) {
	if (CompareAndSwap(0, 1, (UInt32 *)&gTimerOn)) {
		AbsoluteTime at = AddDurationToAbsolute(kTickMs * durationMillisecond, UpTime());
		if (SetInterruptTimer(&at, Tick, NULL, &gTimer) != noErr) gTimerOn = 0;
	}
}

/* KillIO, or the device closing: the recording ends with what it has. */
static void StopRead(OSErr why) {
	ParmBlkPtr pb = gReadPB;
	if (pb && CompareAndSwap((UInt32)pb, 0, (UInt32 *)&gReadPB)) (void)IOCommandIsComplete(gReadID, why);
}

/* ------------------------------------------------------------ Control */
static OSErr DoControl(CntrlParam *pb) {
	char *p = (char *)pb->csParam;
	OSType sel;
	if (pb->csCode == killCode) { StopRead(abortErr); return noErr; }
	if (pb->csCode != 2) return controlErr;
	sel = *(OSType *)p;
	switch (sel) {
	case siInitializeDriver:
		Defaults(); SetStep();
		if (gM) { gM->want = 1; gM->inits++; }
		TimerKick();
		return noErr;
	case siCloseDriver:
		StopRead(abortErr);
		Defaults(); SetStep();
		if (gM) { gM->want = 0; gM->closes++; }
		return noErr;
	case siRecordingQuality: {
		OSType q = *(OSType *)(p + 4);
		if (q == siCDQuality) { gRate = rate44khz; gSize = 16; gChannels = 2; }
		else if (q == siBestQuality || q == siBetterQuality) { gRate = rate22050hz; gSize = 8; gChannels = 1; }
		else if (q == siGoodQuality) { gRate = rate11025hz; gSize = 8; gChannels = 1; }
		else return siUnknownQuality;
		gQuality = q; SetStep();
		return noErr;
	}
	case siSampleRate: {
		UnsignedFixed r = *(UnsignedFixed *)(p + 4);
		if (r < (4000UL << 16) || r > (48000UL << 16)) return siInvalidSampleRate;
		gRate = r; SetStep();
		return noErr;
	}
	case siSampleSize: {
		short s = *(short *)(p + 4);
		if (s != 8 && s != 16) return siInvalidSampleSize;
		gSize = s;
		return noErr;
	}
	case siNumberChannels: {
		short c = *(short *)(p + 4);
		if (c != 1 && c != 2) return paramErr;
		gChannels = c;
		return noErr;
	}
	case siTwosComplementOnOff: gTwos = *(short *)(p + 4) != 0; return noErr;
	case siContinuous: gContinuous = *(short *)(p + 4) != 0; return noErr;
	case siLevelMeterOnOff: gMeter = *(short *)(p + 4) != 0; if (gMeter) TimerKick(); return noErr;
	case siPauseRecording: gPaused = *(short *)(p + 4) != 0; return noErr;
	case siUserInterruptProc: gUser = *(SIInterruptUPP *)(p + 4); return noErr;
	case siCompressionType: return *(OSType *)(p + 4) == 'NONE' ? noErr : paramErr;
	case siInputGain: {
		Fixed g = *(Fixed *)(p + 4);
		if (g < 0x8000 || g > 0x18000) return paramErr;
		gGain = g;
		return noErr;
	}
	case siInputSource: return *(short *)(p + 4) == 1 ? noErr : paramErr;
	case siOSTypeInputSource: return *(OSType *)(p + 4) == kExtMicSource ? noErr : paramErr;
	case siActiveChannels: case siAGCOnOff:
		return noErr;                                  /* nothing to set: accepted */
	default:
		return siUnknownInfoType;
	}
}

/* ------------------------------------------------------------ Status */
static void Short(char *p, short v) { *(long *)p = 2; *(short *)(p + 4) = v; }
static void Long(char *p, long v) { *(long *)p = 4; *(long *)(p + 4) = v; }
static OSErr List(char *p, const void *items, short count, long itemSize) {
	Handle h = NewHandle((Size)(count * itemSize));
	if (!h) return MemError();
	BlockMoveData(items, *h, (Size)(count * itemSize));
	*(long *)p = 6;
	*(short *)(p + 4) = count;
	*(Handle *)(p + 6) = h;
	return noErr;
}

static OSErr DoStatus(CntrlParam *pb) {
	char *p = (char *)pb->csParam;
	OSType sel;
	if (pb->csCode != 2) return statusErr;
	sel = *(OSType *)p;
	switch (sel) {
	case siAsync: Short(p, 1); return noErr;
	case siChannelAvailable: Short(p, 2); return noErr;
	case siCompressionAvailable: { static const OSType none = 'NONE'; return List(p, &none, 1, 4); }
	case siCompressionFactor: Short(p, 1); return noErr;
	case siCompressionType: Long(p, 'NONE'); return noErr;
	case siContinuous: Short(p, gContinuous); return noErr;
	case siDeviceBufferInfo: Long(p, kChunk * (gSize / 8) * gChannels); return noErr;
	case siDeviceConnected: Short(p, gM && gM->gone ? siDeviceNotConnected : siDeviceIsConnected); return noErr;
	case siDeviceIcon: {
		Handle h = NewHandle(sizeof(kIcon));
		if (!h) return MemError();
		BlockMoveData(kIcon, *h, sizeof(kIcon));
		Long(p, (long)h);
		return noErr;
	}
	case siDeviceName:
		if (!gM || !gM->name[0] || gM->name[0] > 31) return siUnknownInfoType;
		BlockMoveData(gM->name, *(Ptr *)(p + 4), gM->name[0] + 1);
		*(long *)p = 0;
		return noErr;
	case siLevelMeterOnOff:
		*(long *)p = 4; *(short *)(p + 4) = gMeter; *(short *)(p + 6) = gLevel;
		return noErr;
	case siNumberChannels: Short(p, gChannels); return noErr;
	case siRecordingQuality: Long(p, (long)gQuality); return noErr;
	case siSampleRate: Long(p, (long)gRate); return noErr;
	case siSampleRateAvailable: {
		static const UnsignedFixed rates[] = { rate8khz, rate11025hz, rate22050hz, rate44khz };
		return List(p, rates, 4, sizeof(UnsignedFixed));
	}
	case siSampleSize: Short(p, gSize); return noErr;
	case siSampleSizeAvailable: { static const short sizes[] = { 8, 16 }; return List(p, sizes, 2, sizeof(short)); }
	case siTwosComplementOnOff: Short(p, gTwos); return noErr;
	case siPauseRecording: Short(p, gPaused); return noErr;
	case siActiveChannels: Long(p, gChannels == 2 ? 3 : 1); return noErr;
	case siAGCOnOff: Short(p, 0); return noErr;
	case siInputGain: Long(p, gGain); return noErr;
	case siInputSource: Short(p, 1); return noErr;
	case siOSTypeInputSource: Long(p, kExtMicSource); return noErr;
	case siOSTypeInputAvailable: { static const OSType src = kExtMicSource; return List(p, &src, 1, 4); }
	case siInputSourceNames: {
		/* One source; an 'STR#' in a handle the caller disposes of. */
		static const unsigned char names[] = "\x00\x01" "\x0A" "Microphone";
		Handle h = NewHandle(sizeof(names) - 1);
		if (!h) return MemError();
		BlockMoveData(names, *h, sizeof(names) - 1);
		Long(p, (long)h);
		return noErr;
	}
	/* siPlayThruOnOff: no play-through (unknown, so the Sound control panel
	 * dims its "Play sound through output device"). */
	case siOptionsDialog: Short(p, 0); return noErr;
	default:
		return siUnknownInfoType;
	}
}

/* ------------------------------------------------------------ the rest */
static void Trace(char kind, uint32_t sel, OSStatus err) {
	uint32_t i;
	if (!gM) return;
	i = gM->traceN++ % 32;
	gM->trace[i][0] = sel;
	gM->trace[i][1] = ((uint32_t)(uint8_t)kind << 24) | ((uint32_t)err & 0xFFFFFF);
}

OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents contents, IOCommandCode code,
                    IOCommandKind kind) {
	OSStatus err;
	(void)spaceID;
	switch (code) {
	case kReadCommand: {
		ParmBlkPtr pb = (ParmBlkPtr)contents.pb;
		if (!pb->ioParam.ioBuffer && !gContinuous) { err = paramErr; break; }
		pb->ioParam.ioActCount = 0;
		if (gM) { gM->want = 1; gM->reads++; gM->tail = gM->head; gM->readHead = gM->head; }
		gPrev = gCur = 0; gPos = 0x10000;   /* from now, not what waited */
		gReadID = cmdID;
		gReadPB = pb;
		TimerKick();
		return noErr;                                    /* completed by the timer */
	}
	case kWriteCommand: err = writErr; break;
	case kControlCommand: {
		CntrlParam *c = (CntrlParam *)contents.pb;
		uint32_t sel = c->csCode == 2 ? *(uint32_t *)c->csParam : (uint32_t)c->csCode;
		err = DoControl(c); Trace('C', sel, err); break;
	}
	case kStatusCommand: {
		CntrlParam *c = (CntrlParam *)contents.pb;
		uint32_t sel = c->csCode == 2 ? *(uint32_t *)c->csParam : (uint32_t)c->csCode;
		err = DoStatus(c); Trace('S', sel, err); break;
	}
	case kKillIOCommand: StopRead(abortErr); err = noErr; break;
	case kOpenCommand:
		/* Task level: btd opens us at startup and leaves us open. */
		Defaults(); SetStep(); gPos = 0x10000;
		if (!FindShared()) { err = openErr; break; }
		err = noErr;
		break;
	case kCloseCommand:
		StopRead(abortErr);
		if (gM) gM->want = 0;
		err = noErr;
		break;
	case kInitializeCommand:
	case kReplaceCommand:
		(void)FindShared();
		err = noErr;
		break;
	case kFinalizeCommand:
	case kSupersededCommand:
		StopRead(abortErr);
		if (gTimerOn) { (void)CancelTimer(gTimer, NULL); gTimerOn = 0; }
		err = noErr;
		break;
	default:
		err = paramErr;
		break;
	}
	if (kind & kImmediateIOCommandKind) return err;
	return IOCommandIsComplete(cmdID, (OSErr)err);
}
