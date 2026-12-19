/* os9lives -- headphone buttons: AVRCP 1.0 target over AVCTP (PSM 23).
 *
 * Headphones (the controller) open AVCTP once audio is set up, or we open
 * it 2 s after the stream is up if they have not (some wait for the
 * source). They ask UNIT INFO and SUBUNIT INFO, then send PASS THROUGH for
 * each button press and release; every command is answered, unsupported
 * ones NOT IMPLEMENTED. Answers go out in the ACL completion; what a button
 * does is done in the main loop (AvcTask), at task time:
 *   volume up / down   the default output's volume, 1/16 a step, when the
 *                      default output is a Bluetooth one (never Built-in:
 *                      its mute and the chime are left alone)
 *   mute               that output's mute, toggled
 *   play, pause, play/pause, stop, next, previous
 *                      iTunes, if running, by Apple Event ('hook' PlPs,
 *                      Stop, Next, Back); else the space bar to QuickTime
 *                      Player if it is in front; else nothing
 * Included in btd.c after hsout.inc. */

enum { kAvcQ = 16 };
static volatile uint8_t gAvcQ[kAvcQ];
static volatile uint32_t gAvcHead, gAvcTail;     /* head: the completion; tail: the main loop */
static uint32_t gAvcPresses;

static void AvcSend(Dev *d, uint8_t label, const uint8_t *frame, uint16_t n, int ipid) {
	uint8_t b[24];
	if (!d->avcRemote || n + 3u > sizeof(b)) return;
	b[0] = (uint8_t)((label << 4) | (1 << 1) | (ipid ? 1 : 0));   /* single packet, response */
	b[1] = 0x11; b[2] = 0x0E;                                        /* AV remote control */
	if (n) memcpy(b + 3, frame, n);
	AclSend(d->handle, d->avcRemote, b, n + 3u);
}

/* One AVCTP message from the controller. ACL completion. */
static void AvcRx(Dev *d, const uint8_t *p, uint16_t n) {
	uint8_t label, r[16];
	if (n < 3) return;
	label = p[0] >> 4;
	if ((p[0] >> 2 & 3) != 0 || (p[0] & 2)) { LogHex("AVCTP: not a single command:", p, n); return; }
	if (p[1] != 0x11 || p[2] != 0x0E) { AvcSend(d, label, NULL, 0, 1); return; }    /* another profile: invalid PID */
	p += 3; n -= 3;
	if (n < 3 || n > sizeof(r)) { LogHex("AVCTP: odd frame:", p, n); return; }
	memcpy(r, p, n);
	switch (p[2]) {
	case 0x30:                                          /* UNIT INFO */
		r[0] = 0x0C; r[3] = 0x07; r[4] = 0x48; r[5] = r[6] = r[7] = 0xFF;   /* stable: a panel, unit 0, no company */
		AvcSend(d, label, r, 8, 0);
		break;
	case 0x31:                                          /* SUBUNIT INFO */
		r[0] = 0x0C; r[3] = 0x07; r[4] = 0x48; r[5] = r[6] = r[7] = 0xFF;   /* page 0: one panel subunit */
		AvcSend(d, label, r, 8, 0);
		break;
	case 0x7C: {                                        /* PASS THROUGH */
		uint8_t op = n > 3 ? (uint8_t)(p[3] & 0x7F) : 0;
		int known = op >= 0x41 && op <= 0x46 ? 1 : op == 0x4B || op == 0x4C;
		r[0] = known ? 0x09 : 0x08;                        /* accepted, not implemented */
		AvcSend(d, label, r, n, 0);
		if (known && !(p[3] & 0x80) && gAvcHead - gAvcTail < kAvcQ) {   /* on the press */
			gAvcQ[gAvcHead % kAvcQ] = op;
			gAvcHead++;
		}
		break;
	}
	default:                                            /* vendor dependent (AVRCP 1.3+) and the rest */
		r[0] = 0x08;
		AvcSend(d, label, r, n, 0);
		LogHex("AVRCP: not implemented:", p, n);
	}
}

/* iTunes, if running: one of its events, no reply. */
static int ItunesEvent(OSType id) {
	ProcessSerialNumber psn = { 0, kNoProcess };
	ProcessInfoRec info;
	AEAddressDesc to;
	AppleEvent ae, reply;
	OSType sig = 'hook';
	int found = 0;
	while (GetNextProcess(&psn) == noErr) {
		memset(&info, 0, sizeof(info)); info.processInfoLength = sizeof(info);
		if (GetProcessInformation(&psn, &info) == noErr && info.processSignature == 'hook') { found = 1; break; }
	}
	if (!found) return 0;
	if (AECreateDesc(typeApplSignature, &sig, sizeof(sig), &to) != noErr) return 0;
	if (AECreateAppleEvent('hook', id, &to, kAutoGenerateReturnID, kAnyTransactionID, &ae) == noErr) {
		(void)AESend(&ae, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
		AEDisposeDesc(&ae);
	}
	AEDisposeDesc(&to);
	return 1;
}

/* The space bar to the front process, if it is QuickTime Player. */
static int PlayerSpace(void) {
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	EvQElPtr q = NULL;
	memset(&info, 0, sizeof(info)); info.processInfoLength = sizeof(info);
	if (GetFrontProcess(&psn) != noErr || GetProcessInformation(&psn, &info) != noErr || info.processSignature != 'TVOD') return 0;
	if (PPostEvent(keyDown, (0x31UL << 8) | ' ', &q) == noErr && q) q->evtQModifiers = 0;
	if (PPostEvent(keyUp, (0x31UL << 8) | ' ', &q) == noErr && q) q->evtQModifiers = 0;
	return 1;
}

static void AvcButton(uint8_t op) {
	typedef OSErr (*GetDefFn)(Component *);
	static GetDefFn getDef;
	Component def = NULL;
	static const char *const name[] = { "volume up", "volume down", "mute", "play", "stop", "pause" };
	gAvcPresses++;
	if (op >= 0x41 && op <= 0x43) {
		long v;
		if (!getDef && SoundLibCall("GetDefaultSoundOutput", (Ptr *)&getDef) != noErr) getDef = NULL;
		if (!getDef || getDef(&def) != noErr || !def || def == Speaker()) {
			Log("button: %s: the default output is not Bluetooth; left alone", name[op - 0x41]);
			return;
		}
		if (op == 0x43) {
			long m = 0;
			(void)GetSoundOutputInfo(def, siHardwareMute, &m);
			(void)SetSoundOutputInfo(def, siHardwareMute, (void *)(m ? 0 : 1));
			Log("button: mute %s", m ? "off" : "on");
			return;
		}
		if (GetDefaultOutputVolume(&v) == noErr) {
			long l = (v >> 16) & 0xFFFF, r = v & 0xFFFF, step = op == 0x41 ? 0x10 : -0x10;
			l += step; r += step;
			if (l < 0) l = 0;
			if (r < 0) r = 0;
			if (l > 0x100) l = 0x100;
			if (r > 0x100) r = 0x100;
			(void)SetDefaultOutputVolume((l << 16) | r);
			Log("button: %s: volume %08lx -> %08lx", name[op - 0x41], (unsigned long)v, (unsigned long)((l << 16) | r));
		}
		return;
	}
	{
		OSType ev = op == 0x45 ? 'Stop' : op == 0x4B ? 'Next' : op == 0x4C ? 'Back' : 'PlPs';
		const char *what = op == 0x4B ? "next" : op == 0x4C ? "previous" : op <= 0x46 ? name[op - 0x41] : "?";
		if (ItunesEvent(ev)) Log("button: %s: to iTunes", what);
		else if ((op == 0x44 || op == 0x46) && PlayerSpace()) Log("button: %s: space to QuickTime Player", what);
		else Log("button: %s: no player to tell", what);
	}
}

static OSStatus SihAvcOpen(void *a, void *b) {
	Dev *d = (Dev *)a;
	(void)b;
	if (d->state >= kConnected && !d->avcLocal) L2Connect(d, 0x17);
	return noErr;
}

/* Main loop: the buttons pressed; open AVCTP ourselves if the headphones
 * have not, 4 s after their audio is up (BlueZ opens it at 2 s: not to cross). */
static void AvcTask(void) {
	static unsigned long upT;
	static Dev *tried;
	Dev *d = gAvDev;
	while (gAvcTail != gAvcHead) { uint8_t op = gAvcQ[gAvcTail % kAvcQ]; gAvcTail++; AvcButton(op); }
	if (!d || (gAvState != kAvStreaming && gAvState != kAvReady) || d->state < kConnected) { upT = 0; tried = NULL; return; }
	if (d->avcLocal) { tried = d; return; }
	if (!upT) { upT = TickCount(); return; }
	if (tried != d && TickCount() - upT > 240) {
		tried = d;
		Log("%s: opening the remote control channel (AVCTP)", AddrStr(d->addr));
		(void)Serial(SihAvcOpen, d, NULL);
	}
}
