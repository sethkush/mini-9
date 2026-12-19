/* hsout.inc: the headset's earpiece as a sound output ('sdev' 'o9hs'),
 * included after the Bluetooth Audio output (btd.c).
 *
 * It is listed in the Sound control panel under the headset's name while
 * that headset is the sound input (the panel's "Use for sound input"), and
 * goes when the choice is cleared (once nothing has it open). The Apple
 * Mixer gives 8 kHz 16-bit mono; a Time Manager task every 10 ms queues a
 * secondary interrupt handler that keeps the earpiece ring (voice.inc) about
 * 80 ms ahead of the voice link, which takes it at the headset's own pace.
 * A sound with no call up calls the headset and is held (up to 6 s) while it
 * answers; 10 s after the last sound the call ends (VoiceTask), unless the
 * microphone is still wanted.
 *
 * Developer: btCt devFlags 8 registers it as "Test Headset" with a pretend
 * voice link that takes the ring at 8 kHz (for QEMU, which has no radio). */

static Component gHs;
static unsigned char gHsName[32];
static ComponentInstance gHsMixer;
static volatile int gHsGone;
static uint32_t gHsVol = 0x01000100;
static int gHsMute;
static TMTask gHsTM;
static int gHsTMOn;
static double gHsT0, gHsHoldT, gHsDialT, gHsRealT, gHsTestT;
static uint32_t gHsSent;
static int gHsLive;
enum { kHsFifo = 2048, kHsLead = 640, kHsTick = 80, kHsRate = 8000 };
static int16_t gHsFifo[kHsFifo];
static int gHsFifoN, gHsReal;
static uint32_t gHsPulls, gHsToEar, gHsUnder, gHsHolds, gHsTestTaken;
static int gHsPeak, gHsTestPeak;
static int gHsAskedVol, gHsWasLevel = -1;
static ComponentInstance gHsUsers[kUsers];
static uint8_t gHsDialAddr[6];

static int HsTest(void) { return gCtl && (gCtl->devFlags & 8); }

/* Samples from the mixer into the fifo, as mono 16-bit (silence when
 * nothing plays). */
static void HsFill(int want) {
	while (gHsFifoN < want) {
		SoundComponentDataPtr sd = NULL;
		long n, k;
		OSErr e = gHsMixer ? SoundComponentGetSourceData(gHsMixer, &sd) : -1;
		int16_t *o = gHsFifo + gHsFifoN;
		if (e != noErr || !sd || sd->sampleCount <= 0 || !sd->buffer) {
			memset(o, 0, (size_t)(want - gHsFifoN) * 2);
			gHsFifoN = want;
			return;
		}
		if (!gHsPulls++) Log("earpiece: mixer gives '%.4s' %d ch %d bit, %ld frames, rate %08lx",
		                     (char *)&sd->format, sd->numChannels, sd->sampleSize, sd->sampleCount, (unsigned long)sd->sampleRate);
		n = sd->sampleCount;
		if (n > kHsFifo - gHsFifoN) n = kHsFifo - gHsFifoN;
		if (sd->sampleSize == 16) {
			const int16_t *q = (const int16_t *)sd->buffer;
			if (sd->numChannels == 2) for (k = 0; k < n; k++) o[k] = (int16_t)((q[2 * k] + q[2 * k + 1]) >> 1);
			else memcpy(o, q, (size_t)n * 2);
		} else if (sd->sampleSize == 8) {
			const uint8_t *q = (const uint8_t *)sd->buffer;
			int st = sd->numChannels == 2 ? 2 : 1;
			for (k = 0; k < n; k++) o[k] = (int16_t)((q[st * k] - 128) << 8);
		} else memset(o, 0, (size_t)n * 2);
		for (k = 0; k < n; k++) {
			int v = o[k] < 0 ? -o[k] : o[k];
			if (v > gHsPeak) gHsPeak = v;
			if (v > 64) gHsReal = 1;
		}
		gHsFifoN += (int)n;
	}
}

/* The next n samples out of the fifo, at the output's volume: to the
 * earpiece ring, or thrown away. */
static void HsTake(int n, int toEar) {
	long v = ((long)(gHsVol >> 16) + (long)(gHsVol & 0xFFFF)) >> 1;
	int i;
	HsFill(n);
	for (i = 0; i < n; i++) {
		int16_t s = gHsMute ? 0 : v == 0x100 ? gHsFifo[i] : (int16_t)(gHsFifo[i] * v >> 8);
		if (toEar) { gVc.ear[gVc.earHead % kVcRing] = s; gVc.earHead++; }
	}
	if (toEar) gHsToEar += (uint32_t)n;
	gHsFifoN -= n;
	if (gHsFifoN > 0) memmove(gHsFifo, gHsFifo + n, (size_t)gHsFifoN * 2);
}

static OSStatus SihHsPump(void *a, void *b) {
	double now, due;
	int test = HsTest(), live;
	(void)a; (void)b;
	if (!gHsOpen) return noErr;
	now = Now();
	if (test) {             /* the pretend voice link: takes the ring at 8 kHz */
		uint32_t k = gHsTestT ? (uint32_t)((now - gHsTestT) * kHsRate / 1e6) : 0;
		if (!gHsTestT || k > 0) {
			gHsTestT = gHsTestT ? gHsTestT + k * 1e6 / kHsRate : now;
			while (k-- && gVc.earHead != gVc.earTail) {
				int16_t s = gVc.ear[gVc.earTail % kVcRing];
				int v = s < 0 ? -s : s;
				if (v > gHsTestPeak) gHsTestPeak = v;
				gVc.earTail++; gHsTestTaken++;
			}
		}
	}
	if (gHsReal) { gHsRealT = now; gHsReal = 0; }
	gEarWant = !gHsGone && !test && now - gHsRealT < 3e6;
	if (gEarWant) gEarWantT = TickCount();
	live = (gVc.streaming || test) && !gHsGone;
	if (live) {
		gHsHoldT = 0; gHsT0 = 0;
		if (!gHsLive) { gHsLive = 1; gVc.earTail = gVc.earHead; }
		else if (gVc.earHead == gVc.earTail) gHsUnder++;
		while (gVc.earHead - gVc.earTail < kHsLead) HsTake(kHsTick, 1);
		return noErr;
	}
	gHsLive = 0;
	/* The headset on its way: hold the sound rather than lose its start. */
	if (!gHsGone && gVc.phase != kVcIdle && gVc.phase != kVcReady) {
		if (!gHsHoldT) { gHsHoldT = now; gHsHolds++; }
		if (now - gHsHoldT < 6e6) { gHsT0 = 0; return noErr; }
	} else gHsHoldT = 0;
	/* No call: the sound goes nowhere, at its own pace (so it still ends);
	 * a real sound calls the headset (again at most every 10 s). */
	if (!gHsT0) { gHsT0 = now; gHsSent = 0; }
	due = (now - gHsT0) * kHsRate / 1e6;
	if (due - gHsSent > kHsRate) gHsSent = (uint32_t)due - kHsTick;
	while (gHsSent + kHsTick <= due) {
		HsFill(kHsTick);
		if (gHsReal && !gHsGone && !test && (gVc.phase == kVcIdle || gVc.phase == kVcReady) && now - gHsDialT > 10e6 && gCtl &&
		    (gCtl->voiceAddr[0] | gCtl->voiceAddr[1] | gCtl->voiceAddr[2] | gCtl->voiceAddr[3] | gCtl->voiceAddr[4] | gCtl->voiceAddr[5])) {
			gHsDialT = now;
			memcpy(gHsDialAddr, gCtl->voiceAddr, 6);
			Log("earpiece: a sound: calling the headset");
			(void)SihVoiceDial(gHsDialAddr, NULL);
			if (gVc.phase != kVcIdle && gVc.phase != kVcReady) { gVcOurs = 1; gHsHoldT = now; gHsHolds++; gHsT0 = 0; return noErr; }
		}
		HsTake(kHsTick, 0);
		gHsSent += kHsTick;
	}
	return noErr;
}

static pascal void HsTimer(TMTaskPtr t) {
	(void)QueueSecondaryInterruptHandler(SihHsPump, NULL, NULL, NULL);
	if (gHsOpen) PrimeTime((QElemPtr)t, 10);
}
static void HsClockStart(void) {
	static TimerUPP upp;
	if (gHsTMOn) return;
	if (!upp) upp = NewTimerUPP(HsTimer);
	memset(&gHsTM, 0, sizeof(gHsTM));
	gHsTM.tmAddr = upp;
	InsXTime((QElemPtr)&gHsTM);
	gHsTMOn = 1;
	PrimeTime((QElemPtr)&gHsTM, 10);
}
static void HsClockStop(void) {
	if (!gHsTMOn) return;
	RmvTime((QElemPtr)&gHsTM);
	gHsTMOn = 0;
}

static pascal ComponentResult HsDispatch(ComponentParameters *params, Handle storage) {
	long *P = params->params;
	switch (params->what) {
	case kComponentOpenSelect:
		SetComponentInstanceStorage((ComponentInstance)P[0], (Handle)P[0]);
		return noErr;
	case kComponentCloseSelect: {
		int i, k = -1;
		for (i = 0; i < kUsers; i++) if (gHsUsers[i] && gHsUsers[i] == (ComponentInstance)storage) k = i;
		if (k < 0) return noErr;
		gHsUsers[k] = NULL;
		for (i = 0; i < kUsers; i++) if (gHsUsers[i]) return noErr;
		gHsOpen = 0;
		gEarWant = 0;
		HsClockStop();
		SpeakerMute(0);
		if (gHsWasLevel >= 0) { LMSetSdVolume((UInt8)((LMGetSdVolume() & ~7) | gHsWasLevel)); gHsWasLevel = -1; }
		if (gHsMixer) { CloseMixerSoundComponent(gHsMixer); gHsMixer = NULL; }
		Log("earpiece output closed: %lu mixer buffers, peak %d, %lu samples to the earpiece, %lu runs dry, %lu holds",
		    (unsigned long)gHsPulls, gHsPeak, (unsigned long)gHsToEar, (unsigned long)gHsUnder, (unsigned long)gHsHolds);
		if (HsTest()) Log("earpiece test link: took %lu samples, peak %d", (unsigned long)gHsTestTaken, gHsTestPeak);
		return noErr;
	}
	case kComponentVersionSelect:  return 0x00010000;
	case kComponentRegisterSelect: return noErr;
	case kComponentCanDoSelect: {
		short w = *(short *)P;
		return (w >= -5 && w <= -1) || (w >= 1 && w <= 5) || (w >= 0x101 && w <= 0x108);
	}
	case kSoundComponentInitOutputDeviceSelect: {
		SoundComponentData out;
		OSErr e;
		int i, k = -1;
		memset(&out, 0, sizeof(out));
		out.format = k16BitBigEndianFormat;
		out.numChannels = 1;
		out.sampleSize = 16;
		out.sampleRate = (UnsignedFixed)kHsRate << 16;
		out.sampleCount = 160;
		if (!gHsMixer && (e = OpenMixerSoundComponent(&out, 0, &gHsMixer)) != noErr) { Log("earpiece: no mixer (%d)", e); return e; }
		for (i = 0; i < kUsers; i++) if (gHsUsers[i] == (ComponentInstance)storage) k = i;
		for (i = 0; i < kUsers && k < 0; i++) if (!gHsUsers[i]) k = i;
		if (k >= 0) gHsUsers[k] = (ComponentInstance)storage;
		if (gHsOpen) return noErr;
		gHsPulls = gHsToEar = gHsUnder = gHsHolds = gHsTestTaken = 0;
		gHsPeak = gHsTestPeak = 0;
		gHsFifoN = 0; gHsReal = 0; gHsLive = 0;
		gHsT0 = gHsHoldT = gHsTestT = 0; gHsRealT = -1e9;
		{       /* the default output: the global level to full meanwhile (see SdevDispatch) */
			long v;
			gHsAskedVol = 0;
			(void)GetDefaultOutputVolume(&v);
			gHsWasLevel = -1;
			if (gHsAskedVol) {
				gHsWasLevel = LMGetSdVolume() & 7;
				LMSetSdVolume((UInt8)(LMGetSdVolume() | 7));
			}
		}
		gHsOpen = 1;
		SpeakerMute(0);
		HsClockStart();
		Log("earpiece output opened (volume %08lx%s%s)", (unsigned long)gHsVol, gHsMute ? ", muted" : "",
		    gHsWasLevel >= 0 ? ", the default output" : "");
		return noErr;
	}
	case kSoundComponentGetSourceSelect:
		*(ComponentInstance *)P[0] = gHsMixer;
		return noErr;
	case kSoundComponentSetSourceSelect:
	case kSoundComponentSetOutputSelect:
		return noErr;
	case kSoundComponentGetInfoSelect: {
		OSType sel = (OSType)P[1];
		void *info = (void *)P[0];
		static const UnsignedFixed rates[1] = { (UnsignedFixed)kHsRate << 16 };
		static const short sizes[1] = { 16 }, chans[1] = { 1 };
		switch (sel) {
		case siSampleRate:          *(UnsignedFixed *)info = (UnsignedFixed)kHsRate << 16; return noErr;
		case siSampleSize:          *(short *)info = 16; return noErr;
		case siNumberChannels:      *(short *)info = 1; return noErr;
		case siHardwareVolume:      *(long *)info = (long)gHsVol; gHsAskedVol = 1; return noErr;
		case siHardwareMute:        *(short *)info = (short)gHsMute; return noErr;
		case siSampleRateAvailable: return InfoList(info, rates, 4, 1);
		case siSampleSizeAvailable: return InfoList(info, sizes, 2, 1);
		case siChannelAvailable:    return InfoList(info, chans, 2, 1);
		/* The speakers' positions ('hmap': the built-in output answers
		 * 'sbbl' 'sbbr'). The Sound control panel shows a Balance slider
		 * for an output that cannot answer; one earpiece has no balance,
		 * so: answered, with no positions. */
		case 'hmap':                return InfoList(info, chans, 4, 0);
		}
		break;
	}
	case kSoundComponentSetInfoSelect: {
		OSType sel = (OSType)P[1];
		switch (sel) {
		case siHardwareVolume: if (gHsVol != (uint32_t)P[0]) Log("earpiece volume %08lx", (unsigned long)P[0]); gHsVol = (uint32_t)P[0]; return noErr;
		case siHardwareMute:   gHsMute = P[0] != 0; return noErr;
		case siSampleRate: case siSampleSize: case siNumberChannels: return noErr;
		}
		break;
	}
	}
	if (params->what >= 0x101 && gHsMixer) return DelegateComponentCall(params, gHsMixer);
	return badComponentSelector;
}

/* The Sound Manager keeps the chosen output in Sound Preferences ('odev'
 * "Output Device": a long, the component's description, its name); one
 * that is not registered leaves the Sound control panel with no output
 * chosen and sounds going nowhere. So when the earpiece stops being an
 * output while it is the chosen one, the choice goes back to the built-in
 * output, as the panel itself would write it. */
static OSErr SoundLibCall(const char *name, Ptr *fn) {
	CFragConnectionID conn;
	Ptr main;
	Str255 err, s;
	CFragSymbolClass cls;
	OSErr e = GetSharedLibrary("\pSoundLib", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err);
	if (e != noErr) return e;
	s[0] = (unsigned char)strlen(name); memcpy(s + 1, name, s[0]);
	return FindSymbol(conn, s, fn, &cls);
}
static void HsDefaultBack(void) {
	Handle h = NewHandle(0), nm = NewHandle(0);
	ComponentDescription info;
	OSErr e = -1;
	Component sp = Speaker();
	{       /* now (SoundLib's, as the Sound control panel does it; not in our headers) */
		typedef OSErr (*GetFn)(Component *);
		typedef OSErr (*SetFn)(Component);
		GetFn get; SetFn set;
		Component def = NULL;
		if (sp && gHs && SoundLibCall("GetDefaultSoundOutput", (Ptr *)&get) == noErr &&
		    SoundLibCall("SetDefaultSoundOutput", (Ptr *)&set) == noErr && get(&def) == noErr && def == gHs)
			Log("earpiece: the default output back to the built-in one: %d", set(sp));
	}
	/* and for the next startup */
	if (h && nm && sp && GetSoundPreference('odev', "\pOutput Device", h) == noErr && GetHandleSize(h) >= 4 + 20 + 64 &&
	    !memcmp(*h + 8, "o9hs", 4) && !memcmp(*h + 12, "o9lv", 4) &&
	    GetComponentInfo(sp, &info, nm, NULL, NULL) == noErr) {
		long n = GetHandleSize(nm);
		memcpy(*h + 4, &info, sizeof(info));
		memset(*h + 24, 0, (size_t)(GetHandleSize(h) - 24 > 256 ? 256 : GetHandleSize(h) - 24));
		if (n > 0) memcpy(*h + 24, *nm, (size_t)((unsigned char)**nm + 1 > 64 ? 64 : (unsigned char)**nm + 1));
		e = SetSoundPreference('odev', "\pOutput Device", h);
		Log("earpiece: the chosen output back to \"%.*s\": %d", n > 0 ? (unsigned char)**nm : 0, n > 0 ? *nm + 1 : "", e);
	}
	if (h) DisposeHandle(h);
	if (nm) DisposeHandle(nm);
}

/* Main loop: registered under the sound input's name while there is one;
 * gone when there is not (or renamed), once nothing has it open. */
static void HsOutTask(void) {
	static unsigned long triedAt;
	static ComponentRoutineUPP upp;
	unsigned char want[32];
	want[0] = 0;
	if (HsTest()) memcpy(want, "\pTest Headset", 13);
	else if (gMic && gMicSigned && !gMic->gone) memcpy(want, gMic->name, (size_t)gMic->name[0] + 1);
	if (gHs && !memcmp(want, gHsName, (size_t)want[0] + 1)) {
		if (gHsGone) { gHsGone = 0; Log("earpiece: \"%.*s\" chosen again", want[0], (char *)want + 1); }
		return;
	}
	if (gHs) {
		OSErr err;
		if (gHsGone && TickCount() - triedAt < 60) return;
		if (!gHsGone) HsDefaultBack();
		triedAt = TickCount();
		err = UnregisterComponent(gHs);
		if (err != noErr) {
			if (!gHsGone) { gHsGone = 1; Log("earpiece: \"%.*s\" in use (%d); no longer an output once closed", gHsName[0], (char *)gHsName + 1, err); }
			return;
		}
		gHs = NULL; gHsGone = 0;
		Log("earpiece: \"%.*s\" no longer a sound output", gHsName[0], (char *)gHsName + 1);
	}
	memcpy(gHsName, want, (size_t)want[0] + 1);
	if (!want[0]) return;
	{
		ComponentDescription cd;
		Handle nh = NewHandle(want[0] + 1);
		memset(&cd, 0, sizeof(cd));
		cd.componentType = kSoundOutputDeviceType;
		cd.componentSubType = 'o9hs';
		cd.componentManufacturer = 'o9lv';
		cd.componentFlags = 1L << 10;              /* k16BitOut (mono) */
		if (nh) memcpy(*nh, want, want[0] + 1u);
		if (!upp) upp = NewComponentRoutineUPP(HsDispatch);
		gHs = RegisterComponent(&cd, upp, registerComponentGlobal, nh, NULL, NULL);
		Log("earpiece: \"%.*s\" %s", want[0], (char *)want + 1, gHs ? "is a sound output" : "NOT registered");
		if (!gHs) gHsName[0] = 0;
	}
}

/* Quitting: closed and gone (the code goes with us). */
static void HsOutQuit(void) {
	gHsOpen = 0;
	gEarWant = 0;
	HsClockStop();
	if (gHsMixer) { CloseMixerSoundComponent(gHsMixer); gHsMixer = NULL; }
	if (gHs) { (void)UnregisterComponent(gHs); gHs = NULL; }
}
