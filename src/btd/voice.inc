/* voice.inc: headsets (Hands-Free 1.5 and Headset profiles, audio gateway
 * side), included by rfcomm.inc.
 *
 * We dial the headset's Hands-Free (else Headset) service, answer its AT
 * commands until the service level connection is up, then open a voice
 * (SCO) link. Voice is CVSD on the air; the module turns it into 16-bit
 * linear PCM at 8 kHz, carried over USB in interface 1's isochronous pipes
 * (alternate 2: 17 bytes every 1 ms frame). HCI SCO packets (handle, length,
 * 48 bytes = 24 samples = 3 ms) are cut across those frames.
 *
 * The microphone's samples go to a ring (big-endian 16-bit) for the sound
 * input device; what goes to the earpiece comes from another ring (silence
 * when it is empty). */

enum { kVcIdle, kVcDial, kVcSlc, kVcSco, kVcOpen,
       kVcReady };                        /* the headset called us: connected, no voice link until one is wanted */
enum { kMicTest = 16000 };                 /* the test record: 2 s */
enum { kVcFrames = 8, kVcFrameBytes = 17, kVcReads = 3, kVcWrites = 3,
       kVcPayload = 48, kVcPktFrames = 3, kVcRing = 32768 };

static struct {
	int      phase;
	int      hsp;                    /* the Headset profile (no AT dialogue to wait for) */
	Dev     *d;
	Dlc     *dlc;
	uint16_t sco;                    /* the voice link's handle; 0: none */
	char     line[128];              /* an AT command being received */
	int      lineLen;
	/* USB: reads and writes queued in a rotation, each kVcFrames frames */
	USBPB    rd[kVcReads], wr[kVcWrites];
	USBIsocFrame rdFr[kVcReads][kVcFrames], wrFr[kVcWrites][kVcFrames + 1];
	uint8_t  rdBuf[kVcReads][kVcFrames * kVcFrameBytes];
	uint8_t  wrBuf[kVcWrites][kVcFrames * kVcFrameBytes];
	UInt32   nextRd, nextWr;         /* the frame each next request starts at */
	volatile int streaming, pending;
	/* SCO packets cut across frames: put back together */
	uint8_t  pkt[3 + 64];
	int      pktHave;
	/* the out stream: SCO packets made as frames are filled */
	uint8_t  outPkt[3 + kVcPayload];
	int      outPos;
	/* the earpiece ring (the microphone's is the shared block's, btmic.h) */
	int16_t  ear[kVcRing];
	volatile uint32_t earHead, earTail;
	uint32_t in, out, bad, tone;
	int      try_;                   /* which way of opening the voice link */
	int      incoming;               /* the headset called us: when sound is done, the voice link goes, not the call */
	uint16_t scoGoing;               /* a voice link we are closing (incoming: the call stays) */
} gVc;
static volatile int gEarWant;            /* the earpiece output has had a sound in the last 3 s (hsout.inc) */
static int gVcOurs;                      /* we opened the call (or its voice link) for the microphone or earpiece: we end it */
static volatile unsigned long gEarWantT; /* TickCount when the earpiece last had a sound (set at interrupt time: a
                                          * synchronous sound keeps the main loop from running while it plays) */

static void VcState(uint32_t st) { if (gCtl) gCtl->voiceState = st; }
static void VcMsg(const char *m) { if (gCtl) { strncpy(gCtl->voiceMsg, m, sizeof(gCtl->voiceMsg) - 1); gCtl->voiceMsg[sizeof(gCtl->voiceMsg) - 1] = 0; } }

/* ------------------------------------------------------------ USB stream */
static void VcRdDone(USBPB *pb);
static void VcWrDone(USBPB *pb);

/* The microphone's samples: into the ring the sound input driver reads
 * (it skips ahead when it falls behind; we never wait). */
static BtMic *gMic;
static short gMicRef;                    /* .BtMic's refnum, 0 if not installed */
static int gMicSigned;                   /* signed in with the Sound Input Manager */
static void VcMicSample(int16_t s) {
	uint32_t h;
	if (!gMic) return;
	h = gMic->head;
	gMic->ring[h % kBtMicRing] = s;
	gMic->head = h + 1;
}

/* The voice bytes as a stream: 16-bit little-endian samples, but the
 * stream can start on either byte of a sample (it differs from call to
 * call; measured: the same tone came out clean read one way in one call,
 * the other way in the next). Both readings are kept and the smoother one
 * wins, judged again every quarter second. */
static struct {
	uint8_t  prev;
	uint32_t n;
	int      phase;                  /* the byte index (mod 2) that is a sample's low byte */
	int32_t  s1[2], s2[2];
	uint32_t rough[2];
	uint32_t switches;
} gPcm;
static void VcPcmByte(uint8_t x) {
	int q = (int)((gPcm.n & 1) ^ 1);                 /* the phase for which x is a high byte */
	int16_t s = (int16_t)(gPcm.prev | x << 8);
	int32_t d = s - 2 * gPcm.s1[q] + gPcm.s2[q];
	gPcm.rough[q] += (uint32_t)(d < 0 ? -d : d) >> 4;
	gPcm.s2[q] = gPcm.s1[q]; gPcm.s1[q] = s;
	if (q == gPcm.phase) VcMicSample(s);
	gPcm.prev = x;
	if ((++gPcm.n & 4095) == 0) {
		int o = gPcm.phase ^ 1;
		if (gPcm.rough[o] * 2 < gPcm.rough[gPcm.phase]) { gPcm.phase = o; gPcm.switches++; }
		gPcm.rough[0] = gPcm.rough[1] = 0;
	}
}

/* Bytes of the in stream: SCO packets back together; their samples out. */
static void VcInBytes(const uint8_t *p, unsigned n) {
	while (n--) {
		gVc.pkt[gVc.pktHave++] = *p++;
		if (gVc.pktHave == 2 && (get16(gVc.pkt) & 0x0FFF) != (gVc.sco & 0x0FFF)) {   /* lost step: slide */
			gVc.pkt[0] = gVc.pkt[1]; gVc.pktHave = 1; gVc.bad++;
			continue;
		}
		if (gVc.pktHave == 3 && gVc.pkt[2] > 64) { gVc.pktHave = 0; gVc.bad++; continue; }
		if (gVc.pktHave >= 3 && gVc.pktHave == 3 + gVc.pkt[2]) {
			int i;
			for (i = 0; i < gVc.pkt[2]; i++) VcPcmByte(gVc.pkt[3 + i]);
			gVc.in += gVc.pkt[2];
			gVc.pktHave = 0;
		}
	}
}

/* A request missed its frames (we were late): start again a little ahead. */
static void VcResync(void) {
	USBPB pb;
	InitPB(&pb, gDev);
	if (USBGetFrameNumberImmediate(&pb) != noErr) return;
	if ((long)(gVc.nextRd - pb.usbFrame) < 2) { gVc.nextRd = pb.usbFrame + 10; gVc.bad += 1000; }
	if ((long)(gVc.nextWr - pb.usbFrame) < 2) { gVc.nextWr = pb.usbFrame + 10; gVc.bad += 1000; }
}

static void VcQueueRead(int i) {
	USBPB *pb = &gVc.rd[i];
	int k;
	InitPB(pb, gScoIn);
	pb->pbVersion = kUSBIsocPBVersion;
	pb->usbCompletion = VcRdDone;
	pb->usbRefcon = (UInt32)i;
	pb->usbBuffer = gVc.rdBuf[i];
	pb->usbReqCount = sizeof(gVc.rdBuf[i]);
	for (k = 0; k < kVcFrames; k++) { gVc.rdFr[i][k].frReqCount = kVcFrameBytes; gVc.rdFr[i][k].frActCount = 0; gVc.rdFr[i][k].frStatus = 0; }
	pb->usb.isoc.FrameList = gVc.rdFr[i];
	pb->usb.isoc.NumFrames = kVcFrames;
	pb->usbFrame = gVc.nextRd;
	gVc.nextRd += kVcFrames;
	gVc.pending++;
	if (USBIsocRead(pb) < 0) gVc.pending--;
}

static void VcRdDone(USBPB *pb) {
	int i = (int)pb->usbRefcon, k;
	gVc.pending--;
	if (gQuitting || !gVc.streaming) return;
	if (pb->usbStatus != noErr && pb->usbStatus != kUSBUnderRunErr) VcResync();
	for (k = 0; k < kVcFrames; k++)
		if (gVc.rdFr[i][k].frActCount) VcInBytes(gVc.rdBuf[i] + k * kVcFrameBytes, gVc.rdFr[i][k].frActCount);
	VcQueueRead(i);
}

/* The next byte of the out stream: SCO packets of 24 samples from the
 * earpiece ring, or a quiet tone-free silence when it is empty. */
static uint8_t VcOutByte(void) {
	uint8_t b;
	if (gVc.outPos == 0) {
		int i;
		put16(gVc.outPkt, gVc.sco & 0x0FFF);
		gVc.outPkt[2] = kVcPayload;
		for (i = 0; i < kVcPayload / 2; i++) {
			int16_t s = 0;
			if (gVc.earHead != gVc.earTail) { s = gVc.ear[gVc.earTail % kVcRing]; gVc.earTail++; }
			gVc.outPkt[3 + 2 * i] = (uint8_t)s; gVc.outPkt[4 + 2 * i] = (uint8_t)((uint16_t)s >> 8);
		}
		gVc.out += kVcPayload;
	}
	b = gVc.outPkt[gVc.outPos++];
	if (gVc.outPos == 3 + kVcPayload) gVc.outPos = 0;
	return b;
}

static void VcQueueWrite(int i) {
	USBPB *pb = &gVc.wr[i];
	int k, j;
	/* kVcFrames frames of 17 bytes: 136 bytes, 2 2/3 SCO packets; the cut
	 * carries on into the next request. */
	for (k = 0; k < kVcFrames; k++) {
		for (j = 0; j < kVcFrameBytes; j++) gVc.wrBuf[i][k * kVcFrameBytes + j] = VcOutByte();
		gVc.wrFr[i][k].frReqCount = kVcFrameBytes; gVc.wrFr[i][k].frActCount = 0; gVc.wrFr[i][k].frStatus = 0;
	}
	InitPB(pb, gScoOut);
	pb->pbVersion = kUSBIsocPBVersion;
	pb->usbCompletion = VcWrDone;
	pb->usbRefcon = (UInt32)i;
	pb->usbBuffer = gVc.wrBuf[i];
	pb->usbReqCount = kVcFrames * kVcFrameBytes;
	pb->usb.isoc.FrameList = gVc.wrFr[i];
	pb->usb.isoc.NumFrames = kVcFrames;
	pb->usbFrame = gVc.nextWr;
	gVc.nextWr += kVcFrames;
	gVc.pending++;
	if (USBIsocWrite(pb) < 0) gVc.pending--;
}

static void VcWrDone(USBPB *pb) {
	gVc.pending--;
	if (gQuitting || !gVc.streaming) return;
	if (pb->usbStatus != noErr && pb->usbStatus != kUSBUnderRunErr) VcResync();
	VcQueueWrite((int)pb->usbRefcon);
}

static void VcStreamStart(void) {
	static USBPB pb;
	int i;
	if (!gScoIn || !gScoOut || gVc.streaming) return;
	gVc.pktHave = 0; gVc.outPos = 0; gVc.in = gVc.out = gVc.bad = 0;
	memset(&gPcm, 0, sizeof(gPcm));
	InitPB(&pb, gDev);
	(void)USBGetFrameNumberImmediate(&pb);
	gVc.nextRd = gVc.nextWr = pb.usbFrame + 20;
	gVc.streaming = 1;
	for (i = 0; i < kVcReads; i++) VcQueueRead(i);
	for (i = 0; i < kVcWrites; i++) VcQueueWrite(i);
	if (gMic) { gMic->calls++; gMic->up = 1; }
	Log("voice: streaming from frame %lu", (unsigned long)gVc.nextRd - kVcReads * kVcFrames);
}

static void VcStreamStop(void) {
	if (!gVc.streaming) return;
	gVc.streaming = 0;                               /* completions stop requeueing */
	if (gMic) gMic->up = 0;
	Log("voice: stopped: %lu bytes in, %lu out, %lu bytes resynced; microphone byte phase %d, changed %lu times",
	    (unsigned long)gVc.in, (unsigned long)gVc.out, (unsigned long)gVc.bad, gPcm.phase, (unsigned long)gPcm.switches);
}

/* ------------------------------------------------------------ the call */
static void VcSco(void) {
	uint8_t p[17];
	Dev *d = gVc.d;
	if (!d || gVc.sco || (gVc.phase == kVcSco && !gVc.try_)) return;
	gVc.phase = kVcSco;
	put16(p, d->handle);
	if (gVc.try_ == 2) {                                /* Bluetooth 1.1: Add SCO Connection, HV1-3 */
		put16(p + 2, 0x00E0);
		Cmd(0x0407, p, 4);
		Log("%s: voice: opening the voice link (SCO, the older way)", AddrStr(d->addr));
		return;
	}
	p[2] = 0x40; p[3] = 0x1F; p[4] = 0; p[5] = 0;       /* transmit 8000 bytes/s */
	p[6] = 0x40; p[7] = 0x1F; p[8] = 0; p[9] = 0;       /* receive 8000 bytes/s */
	put16(p + 10, 0xFFFF);                              /* latency: any */
	put16(p + 12, 0x0060);                              /* CVSD, 16-bit linear */
	p[14] = 0xFF;                                       /* retransmission: any */
	put16(p + 15, gVc.try_ ? 0x0007 : 0x003F);          /* HV1-3, EV3-5; then HV1-3 only */
	Cmd(0x0428, p, 17);
	Log("%s: voice: opening the voice link%s", AddrStr(d->addr), gVc.try_ ? " (SCO packets only)" : "");
}

static void VcEnd(const char *why) {
	Dev *d = gVc.d;
	int was = gVc.phase;
	if (was == kVcIdle) return;
	gVc.phase = kVcIdle;                             /* closing the channel below calls back here */
	VcStreamStop();
	if (gVc.sco) { uint8_t r[3]; put16(r, gVc.sco); r[2] = 0x13; Cmd(0x0406, r, 3); gVc.sco = 0; }
	if (gVc.dlc && gVc.dlc->state == kDlcOpen) { (void)RfFrame(gVc.dlc->d, gVc.dlc->dlci, kRfDisc, 1, NULL, 0, -1); DlcClosed(gVc.dlc, why); }
	gVc.dlc = NULL;
	if (d) {
		d->wantSer = 0; d->serCh = 0; d->dialVoice = 0;
		Log("%s: voice: ended: %s", AddrStr(d->addr), why);
		if (d->handle && d->state >= kConnected && !d->ctlLocal && !d->intLocal && !d->avSigLocal && !d->avMedLocal && !d->panLocal && !DlcOfDev(d)) {
			uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3);
		}
	}
	VcMsg(why);
	VcState(was == kVcOpen || was == kVcReady || gVc.incoming ? kVoiceOff : kVoiceFailed);
	gVc.d = NULL;
	gVc.incoming = 0;
	gVc.scoGoing = 0;
}

/* Sound is wanted from or to the headset chosen for it, and this is it. */
static int VcAudioWanted(void) {
	uint8_t le[6];
	int k;
	if (!gVc.d || !gCtl || !(gEarWant || (gMic && gMic->want))) return 0;
	for (k = 0; k < 6; k++) le[k] = gCtl->voiceAddr[5 - k];
	return !memcmp(le, gVc.d->addr, 6);
}
/* A headset that called us has set up the call: wait for sound to be wanted. */
static void VcReady(void) {
	gVc.phase = kVcReady;
	gVc.try_ = 0;
	VcState(kVoiceOff);
	Log("%s: voice: the headset is connected; the voice link opens when sound is wanted", AddrStr(gVc.d->addr));
}
/* The call stays (the headset called us), the voice link goes. */
static void VcAudioOff(const char *why) {
	if (gVc.phase != kVcOpen && gVc.phase != kVcSco) return;
	VcStreamStop();
	if (gVc.sco) { uint8_t r[3]; put16(r, gVc.sco); r[2] = 0x13; Cmd(0x0406, r, 3); gVc.scoGoing = gVc.sco; gVc.sco = 0; }
	Log("voice: voice link closed (%s); the headset stays connected", why);
	VcReady();
}
static void VoiceFail(const char *why) { VcEnd(why); }

static void VcSend(const char *s) {
	uint8_t b[160];
	int n = (int)strlen(s);
	if (!gVc.dlc || n + 4 > (int)sizeof(b)) return;
	b[0] = '\r'; b[1] = '\n'; memcpy(b + 2, s, (size_t)n); b[n + 2] = '\r'; b[n + 3] = '\n';
	if (!DlcSend(gVc.dlc, b, (uint16_t)(n + 4))) Log("voice: reply lost (link full)");
}

/* One AT command from the headset: the audio gateway's answer. */
static void VcAt(const char *c) {
	Log("voice: headset: %s", c);
	if (!strncmp(c, "AT+BRSF", 7)) { VcSend("+BRSF: 0"); VcSend("OK"); }
	else if (!strcmp(c, "AT+CIND=?")) {
		VcSend("+CIND: (\"service\",(0,1)),(\"call\",(0,1)),(\"callsetup\",(0-3)),(\"callheld\",(0-2)),(\"signal\",(0-5)),(\"roam\",(0,1)),(\"battchg\",(0-5))");
		VcSend("OK");
	}
	else if (!strcmp(c, "AT+CIND?")) { VcSend("+CIND: 1,0,0,0,5,0,5"); VcSend("OK"); }
	else if (!strncmp(c, "AT+CMER", 7)) { VcSend("OK"); if (gVc.phase == kVcSlc) { if (gVc.incoming && !VcAudioWanted()) VcReady(); else VcSco(); } }
	else if (!strcmp(c, "AT+CHLD=?")) { VcSend("+CHLD: (0,1,2,3)"); VcSend("OK"); if (gVc.phase == kVcSlc) { if (gVc.incoming && !VcAudioWanted()) VcReady(); else VcSco(); } }
	else if (!strcmp(c, "AT+COPS?")) { VcSend("+COPS: 0,0,\"Mac OS\""); VcSend("OK"); }
	else if (!strncmp(c, "AT+CHUP", 7)) { VcSend("OK"); VcEnd("the headset hung up"); }
	else if (!strncmp(c, "AT+CKPD", 7)) {        /* the button: a call we made starts its voice link; one the
	                                              * headset made drops it (nothing on the Mac answers a button) */
		VcSend("OK");
		if (gVc.incoming) { if (gVc.sco) VcAudioOff("the headset's button"); }
		else if (!gVc.sco) VcSco();
	}
	else if (!strncmp(c, "AT+VGS", 6) || !strncmp(c, "AT+VGM", 6) || !strncmp(c, "AT+NREC", 7) || !strncmp(c, "AT+CLIP", 7) ||
	         !strncmp(c, "AT+CCWA", 7) || !strncmp(c, "AT+CMEE", 7) || !strncmp(c, "AT+BIA", 6) || !strncmp(c, "AT+BTRH", 7) ||
	         !strncmp(c, "AT+CNUM", 7) || !strncmp(c, "AT+COPS", 7) || !strncmp(c, "AT+XAPL", 7) || !strncmp(c, "AT+IPHONEACCEV", 14) ||
	         !strncmp(c, "AT+XEVENT", 9) || !strcmp(c, "ATA")) VcSend("OK");
	else VcSend("ERROR");
}

static void VoiceOpened(Dlc *c) {
	gVc.dlc = c;
	gVc.lineLen = 0;
	gVc.hsp = gVcHspAsked;
	VcState(kVoiceConnecting);
	if (gVc.hsp) { if (gVc.incoming && !VcAudioWanted()) VcReady(); else VcSco(); }   /* the Headset profile: no dialogue first */
	else gVc.phase = kVcSlc;
}
/* A paired headset calls us (rfcomm.inc, before the channel opens): 1 to take it. */
static int VoiceAccept(Dev *d, int hsp) {
	if (gVc.phase != kVcIdle || !d->haveKey || d->forgotten) {
		Log("%s: voice: the headset called, but %s", AddrStr(d->addr), gVc.phase != kVcIdle ? "a call is under way" : "it is not paired");
		return 0;
	}
	memset(&gVc.line, 0, sizeof(gVc.line));
	gVc.d = d; gVc.dlc = NULL; gVc.sco = 0; gVc.scoGoing = 0; gVc.try_ = 0;
	gVc.phase = kVcDial; gVc.incoming = 1;
	gVcHspAsked = hsp;
	Log("%s: voice: the headset called us (%s)", AddrStr(d->addr), hsp ? "Headset" : "Hands-Free");
	return 1;
}
static void VoiceClosed(Dlc *c, const char *why) {
	(void)c;
	gVc.dlc = NULL;
	VcEnd(why);
}
static void VoiceRx(Dlc *c, const uint8_t *p, uint16_t n) {
	(void)c;
	while (n--) {
		char ch = (char)*p++;
		if (ch == '\r' || ch == '\n') {
			if (gVc.lineLen) { gVc.line[gVc.lineLen] = 0; gVc.lineLen = 0; VcAt(gVc.line); }
		} else if (gVc.lineLen < (int)sizeof(gVc.line) - 1) gVc.line[gVc.lineLen++] = ch;
	}
}

/* HCI: the voice link came up, or did not. */
static void VoiceScoComplete(const uint8_t *p) {
	if (!gVc.d || memcmp(p + 3, gVc.d->addr, 6)) return;
	if (p[0] && gVc.try_ < 2 && gVc.dlc) {
		Log("voice: the voice link was refused (%u); another way", p[0]);
		gVc.try_++;
		VcSco();
		return;
	}
	if (p[0]) {
		char m[48];
		snprintf(m, sizeof(m), "the voice link was refused (%u)", p[0]);
		VcEnd(m);
		return;
	}
	gVc.sco = get16(p + 1);
	gVc.phase = kVcOpen;
	Log("%s: voice: link open, handle %03x, %s, packets %u/%u bytes, air mode %u", AddrStr(gVc.d->addr), gVc.sco,
	    p[9] == 2 ? "eSCO" : "SCO", get16(p + 12), get16(p + 14), p[16]);
	VcState(kVoiceUp);
	VcMsg("");
	VcStreamStart();
}
/* The older way's answer (a connection complete event, link type SCO) and
 * a command that failed at once: both as a synchronous connection complete. */
static void VoiceScoLegacy(const uint8_t *p) {
	uint8_t q[17];
	memset(q, 0, sizeof(q));
	memcpy(q, p, 9);                                    /* status, handle, address */
	q[9] = 0;
	put16(q + 12, kVcPayload); put16(q + 14, kVcPayload);
	VoiceScoComplete(q);
}
static void VoiceScoFailed(uint8_t status) {
	uint8_t q[17];
	if (!gVc.d) return;
	memset(q, 0, sizeof(q));
	q[0] = status ? status : 0x1F;
	memcpy(q + 3, gVc.d->addr, 6);
	VoiceScoComplete(q);
}

/* HCI: a handle went; 1 if it was the voice link. */
static int VoiceGone(uint16_t h, uint8_t reason) {
	if (gVc.scoGoing && (h & 0x0FFF) == (gVc.scoGoing & 0x0FFF)) { gVc.scoGoing = 0; return 1; }
	if (gVc.incoming && gVc.sco && (h & 0x0FFF) == (gVc.sco & 0x0FFF)) {      /* they closed the voice link, not the call */
		Log("voice: link closed by the headset (%u)", reason);
		gVc.sco = 0;
		VcStreamStop();
		VcReady();
		return 1;
	}
	if (!gVc.sco || (h & 0x0FFF) != (gVc.sco & 0x0FFF)) return 0;
	Log("voice: link closed (%u)", reason);
	gVc.sco = 0;
	VcStreamStop();
	VcEnd("the headset closed the voice link");
	return 1;
}

/* Secondary interrupt: call the headset (big-endian address). */
static OSStatus SihVoiceDial(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if (gVc.phase == kVcReady && gVc.d && !memcmp(gVc.d->addr, le, 6)) {      /* connected already: just the voice link */
		Log("%s: voice: opening the voice link for sound", AddrStr(le));
		VcState(kVoiceConnecting);
		VcSco();
		return noErr;
	}
	if (gVc.phase != kVcIdle) { VcMsg("the headset is already connecting"); VcState(kVoiceFailed); return noErr; }
	if ((d = DevByAddr(le, 0)) == NULL || !d->haveKey || d->forgotten) { VcMsg("it is not paired"); VcState(kVoiceFailed); return noErr; }
	if (!gPower) { VcMsg("Bluetooth is off"); VcState(kVoiceFailed); return noErr; }
	if (d->wantSer || gSerDev) { VcMsg("the serial port is connecting"); VcState(kVoiceFailed); return noErr; }
	memset(&gVc.line, 0, sizeof(gVc.line));
	gVc.d = d; gVc.hsp = 0; gVc.phase = kVcDial; gVc.sco = 0; gVc.dlc = NULL; gVc.try_ = 0;
	d->wantSer = 1; d->serCh = 0; d->dialRetried = 0; d->dialVoice = 1;
	VcState(kVoiceConnecting); VcMsg("");
	Log("%s: voice: calling the headset", AddrStr(le));
	DialGo(d);
	return noErr;
}
static OSStatus SihVoiceHangup(void *a, void *b) {
	(void)a; (void)b;
	if (gVc.incoming) { VcAudioOff("no sound for 10 s"); return noErr; }
	VcEnd("hung up");
	return noErr;
}

/* Main loop: dial or hang up when the control block asks; test record. */
/* The sound input device is listed (signed in with the Sound Input
 * Manager) while a paired headset is chosen for sound input, under its
 * name; out when the choice is cleared or the headset forgotten, and again
 * under the new name when it changes. A recording under way ends first. */
static void MicSign(void) {
	unsigned char want[32];
	uint8_t le[6];
	Dev *d = NULL;
	int k;
	OSErr err;
	if (!gMic || !gMicRef) return;
	want[0] = 0;
	for (k = 0; k < 6; k++) le[k] = gCtl->voiceAddr[5 - k];
	if ((le[0] | le[1] | le[2] | le[3] | le[4] | le[5]) && (d = DevByAddr(le, 0)) != NULL && !d->forgotten && d->haveKey) {
		const char *n = d->name[0] ? d->name : "Bluetooth Headset";
		size_t len = strlen(n);
		if (len > 31) len = 31;
		want[0] = (unsigned char)len;
		memcpy(want + 1, n, len);
	}
	static unsigned char refused[32];        /* a name the Sound Input Manager refused: not again */
	if (gMicSigned && !memcmp(want, gMic->name, (size_t)want[0] + 1)) {
		if (gMic->gone) { gMic->gone = 0; Log("microphone: \"%.*s\" chosen again", want[0], (char *)want + 1); }
		return;
	}
	if (!gMicSigned && (!want[0] || !memcmp(want, refused, (size_t)want[0] + 1))) return;
	if (gMicSigned) {
		/* Open (the Sound control panel metering, an application): the
		 * Sound Input Manager will not let it go. Until it is closed it is
		 * "not connected" and records silence; tried again each second. */
		static unsigned long triedAt;
		if (gMic->gone && TickCount() - triedAt < 60) return;
		triedAt = TickCount();
		(void)KillIO(gMicRef);
		gMic->want = 0;
		err = SPBSignOutDevice(gMicRef);
		if (err == siDeviceBusyErr) {
			if (!gMic->gone) { gMic->gone = 1; Log("microphone: \"%.*s\" in use; no longer a sound input once closed", gMic->name[0], (char *)gMic->name + 1); }
			return;
		}
		gMicSigned = 0;
		gMic->gone = 0;
		Log("microphone: \"%.*s\" no longer a sound input: %d", gMic->name[0], (char *)gMic->name + 1, err);
	}
	memcpy(gMic->name, want, (size_t)want[0] + 1);
	if (!want[0]) return;
	err = SPBSignInDevice(gMicRef, gMic->name);
	if (err == noErr) { gMicSigned = 1; refused[0] = 0; }
	else memcpy(refused, want, sizeof(refused));
	Log("microphone: \"%.*s\" is a sound input: %d", want[0], (char *)want + 1, err);
}

static void VoiceTask(void) {
	static uint32_t seenSeq, seenHang;
	static int started;
	if (!gCtl) return;
	if (!started) { started = 1; seenSeq = gCtl->voiceSeq; seenHang = gCtl->voiceHangSeq; }
	if (gCtl->voiceSeq != seenSeq) {
		static uint8_t a[6];
		seenSeq = gCtl->voiceSeq;
		memcpy(a, gCtl->voiceAddr, 6);
		(void)Serial(SihVoiceDial, a, NULL);
	}
	if (gCtl->voiceHangSeq != seenHang) { seenHang = gCtl->voiceHangSeq; (void)Serial(SihVoiceHangup, NULL, NULL); }
	gCtl->voiceIn = gVc.in; gCtl->voiceOut = gVc.out;
	/* Test: a 500 Hz tone to the earpiece, and the first 4 s of the
	 * microphone to a file in Preferences ("os9lives Mic Test"). */
	if (gVc.streaming && gCtl->voiceTone) {
		static const int16_t sine[16] = { 0, 3062, 5657, 7391, 8000, 7391, 5657, 3062, 0, -3062, -5657, -7391, -8000, -7391, -5657, -3062 };
		static uint32_t ph;
		while (gVc.earHead - gVc.earTail < 1600) { gVc.ear[gVc.earHead % kVcRing] = sine[ph++ & 15]; gVc.earHead++; }
	}
	if (gMic) {
		static int recording, done;
		static uint32_t from;
		if (gVc.streaming && !recording && !done && gCtl->voiceRecord) { recording = 1; from = gMic->head; }
		if (recording && gMic->head - from >= kMicTest) {
			short ref, vRef;
			long dir;
			FSSpec spec;
			recording = 0; done = 1;
			if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &vRef, &dir) == noErr) {
				(void)FSMakeFSSpec(vRef, dir, "\pos9lives Mic Test", &spec);
				(void)FSpCreate(&spec, 'o9BT', 'BINA', smSystemScript);
				if (FSpOpenDF(&spec, fsWrPerm, &ref) == noErr) {
					uint32_t at = from % kBtMicRing, first = kBtMicRing - at;
					long n;
					if (first > kMicTest) first = kMicTest;
					(void)SetEOF(ref, 0);
					n = (long)first * 2; (void)FSWrite(ref, &n, &gMic->ring[at]);
					n = (long)(kMicTest - first) * 2; if (n) (void)FSWrite(ref, &n, &gMic->ring[0]);
					FSClose(ref);
					Log("voice: 2 s of the microphone saved");
				}
			}
		}
		if (!gCtl->voiceRecord) done = 0;
	}
	MicSign();
	/* The sound input driver wants the microphone: call the headset (the
	 * one last called), again every 10 s while it is not there; hang up
	 * 10 s after it is done, if we called for it. */
	if (gMic) {
		static int wanted;
		static unsigned long goneAt, movedAt, dialAt;
		static uint32_t lastActivity;
		static uint8_t a[6];
		int want = gMic->want || gEarWant;
		if (gMic->activity != lastActivity || gEarWant) { lastActivity = gMic->activity; movedAt = TickCount(); }
		/* Wanted, but nothing read or metered for 5 s: the Sound Input
		 * Manager may never send 'clos' (an application that quit, say). */
		if (gMic->want && !gEarWant && wanted && TickCount() - movedAt > 5 * 60) { gMic->want = 0; Log("voice: the microphone has not been read for 5 s"); }
		want = gMic->want || gEarWant;
		if (want && !wanted) { wanted = 1; movedAt = TickCount(); dialAt = TickCount() - 10 * 60; Log(gEarWant ? "voice: the earpiece is wanted" : "voice: the microphone is wanted"); }
		if (wanted && (gVc.phase == kVcIdle || gVc.phase == kVcReady) && TickCount() - dialAt >= 10 * 60 &&
		    (gCtl->voiceAddr[0] | gCtl->voiceAddr[1] | gCtl->voiceAddr[2] | gCtl->voiceAddr[3] | gCtl->voiceAddr[4] | gCtl->voiceAddr[5])) {
			dialAt = TickCount();
			memcpy(a, gCtl->voiceAddr, 6);
			gVcOurs = 1;
			(void)Serial(SihVoiceDial, a, NULL);
		}
		if (!want && wanted) { wanted = 0; goneAt = TickCount(); }
		if (!wanted && gVcOurs && TickCount() - goneAt > 10 * 60 && TickCount() - gEarWantT > 10 * 60) {
			gVcOurs = 0;
			if (gVc.phase != kVcIdle && gVc.phase != kVcReady) { Log("voice: the headset is not wanted now"); (void)Serial(SihVoiceHangup, NULL, NULL); }
		}
	}
}

/* Quitting: not a sound input any more (the driver stays installed). */
static void VoiceQuit(void) {
	if (gMicSigned) { (void)KillIO(gMicRef); (void)SPBSignOutDevice(gMicRef); gMicSigned = 0; }
	if (gMic) { gMic->want = 0; gMic->up = 0; gMic->name[0] = 0; }
}

/* Startup (task level): the shared block, and the sound input driver put in
 * the unit table from our resource 'BtMc' 128 and opened (it signs itself in
 * with the Sound Input Manager). Left installed when we quit. */
static void VoiceStart(void) {
	long v = 0;
	short ref = 0;
	OSErr err;
	if (Gestalt(kBtMicMagic, &v) == noErr && v && ((BtMic *)v)->magic == kBtMicMagic) gMic = (BtMic *)v;
	else if ((gMic = (BtMic *)NewPtrSysClear(sizeof(BtMic))) != NULL) {
		gMic->magic = kBtMicMagic; gMic->version = kBtMicVersion;
		if (NewGestaltValue(kBtMicMagic, (long)gMic) != noErr) { DisposePtr((Ptr)gMic); gMic = NULL; }
	}
	if (!gMic) { Log("microphone: no shared block"); return; }
	gMic->up = 0;
	if (OpenDriver("\p.BtMic", &ref) == noErr) {
		gMicRef = ref;
		/* Still there from before btd quit: maybe signed in; start over. */
		(void)SPBSignOutDevice(ref);
		Log("microphone: .BtMic already there (unit %d)", ~ref);
		return;
	}
	{
		Handle h = Get1Resource('BtMc', 128);
		Ptr code;
		long size;
		RegEntryID root, entry;
		DriverRefNum dref = 0;
		if (!h) { Log("microphone: no driver resource"); return; }
		size = GetHandleSize(h);
		code = NewPtrSys(size);
		if (!code) { ReleaseResource(h); Log("microphone: no memory for the driver"); return; }
		BlockMoveData(*h, code, size);
		ReleaseResource(h);
		RegistryEntryIDInit(&root); RegistryEntryIDInit(&entry);
		err = RegistryCStrEntryLookup(NULL, "Devices", &root);
		if (err == noErr && RegistryCStrEntryLookup(&root, "bluetooth-microphone", &entry) != noErr)
			err = RegistryCStrEntryCreate(&root, "bluetooth-microphone", &entry);
		RegistryEntryIDDispose(&root);
		if (err == noErr) err = InstallDriverFromMemory(code, size, "\p.BtMic", &entry, 48, 255, &dref);
		RegistryEntryIDDispose(&entry);
		if (err != noErr) { DisposePtr(code); Log("microphone: driver not installed (%d)", err); return; }
		err = OpenDriver("\p.BtMic", &ref);
		if (err == noErr) gMicRef = ref;
		Log("microphone: .BtMic installed (unit %d), opened: %d", dref, err);
	}
}
