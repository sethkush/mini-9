/* Sending a file: an OBEX Object Push client, included by rfcomm.inc.
 *
 * The panel fills the control block's send fields (device, file) and bumps
 * sendSeq. At task level the file is opened and read a packet's worth at a
 * time; at secondary interrupt level the device is dialed (rfcomm.inc's
 * dial-out, asking SDP for Object Push, 0x1105) and the OBEX exchange runs:
 * CONNECT, PUT with the name and length, PUTs of body until the last, then
 * DISCONNECT. Each request waits for its response, so one packet is in
 * flight at a time and the file is read only as fast as it goes out. */

enum { kSnIdle, kSnDial, kSnConnect, kSnPut, kSnDisc, kSnAbort };
enum { kSnBody = kRfMaxFrame - 6 };

static struct {
	Dev     *d;
	Dlc     *c;
	int      phase;                 /* kSn* */
	uint16_t max;                   /* the largest packet either side takes */
	uint32_t total, sent;           /* body bytes */
	short    ref;                   /* the file (task level), 0: none */
	uint8_t  name16[2 * 64 + 2];    /* its name, UTF-16 big-endian with a 0 */
	uint16_t name16Len;
	int      nameSent;
	uint8_t  buf[kSnBody];          /* the next chunk, read at task level */
	volatile uint16_t have;         /* bytes in buf */
	volatile uint16_t want;         /* asked of the task: read this much */
	int      waiting;               /* the next packet waits for buf */
	uint8_t  pkt[kRfMaxFrame];      /* the packet waiting for a credit */
	uint16_t pktLen;
	volatile int finished;          /* 1 sent, 2 failed: the task tidies up */
	char     why[64];
	unsigned long heard;            /* TickCount of the last answer */
	uint8_t  addr[6];               /* big-endian, as asked */
} gSend;

/* OBEX is big-endian (put16/get16 are HCI's little-endian). */
static void Be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static uint16_t GetBe16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void SendSet(uint32_t st) { if (gCtl) gCtl->sendState = st; }

/* The channel's packet: now, or when a credit comes. */
static void SendPkt(const uint8_t *p, uint16_t n) {
	memcpy(gSend.pkt, p, n);
	gSend.pktLen = n;
	if (gSend.c && DlcSend(gSend.c, gSend.pkt, n)) gSend.pktLen = 0;
}
static void SendPump(Dlc *c) {
	if (c == gSend.c && gSend.pktLen && DlcSend(c, gSend.pkt, gSend.pktLen)) gSend.pktLen = 0;
}

/* Done, either way: close our channel, and the link if nothing else uses it. */
static void SendEnd(int ok, const char *why) {
	Dlc *c = gSend.c;
	Dev *d = gSend.d;
	if (gSend.phase == kSnIdle) return;
	gSend.phase = kSnIdle;
	gSend.c = NULL;
	gSend.pktLen = 0;
	if (c && c->state != kDlcFree) {
		(void)RfFrame(c->d, c->dlci, kRfDisc, 1, NULL, 0, -1);
		c->state = kDlcFree;
	}
	if (d) {
		d->wantSer = 0; d->dialSend = 0; d->serCh = 0;
		if (ok >= 0 && !d->ctlLocal && !d->intLocal && !d->avSigLocal && !d->avMedLocal && !d->panLocal &&
		    !DlcOfService(kRfChSerial) && d->handle && d->state != kIdle) {
			uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3);
		}
		Log("%s: send: %s%s%s", AddrStr(d->addr), ok > 0 ? "sent" : "not sent", why ? ": " : "", why ? why : "");
	}
	snprintf(gSend.why, sizeof(gSend.why), "%s", why ? why : "");
	gSend.d = NULL;
	gSend.finished = ok > 0 ? 1 : 2;
}
static void SendFail(const char *why) { SendEnd(0, why); }

/* The next PUT: the name and length first, then body as the task reads it. */
static void SendNext(void) {
	uint8_t p[kRfMaxFrame];
	uint16_t n;
	if (!gSend.nameSent) {
		int last = gSend.total == 0;
		n = 3;
		p[n++] = 0x01; Be16(p + n, (uint16_t)(3 + gSend.name16Len)); n += 2;
		memcpy(p + n, gSend.name16, gSend.name16Len); n += gSend.name16Len;
		p[n++] = 0xC3; p[n++] = (uint8_t)(gSend.total >> 24); p[n++] = (uint8_t)(gSend.total >> 16);
		p[n++] = (uint8_t)(gSend.total >> 8); p[n++] = (uint8_t)gSend.total;
		if (last) { p[n++] = 0x49; p[n++] = 0; p[n++] = 3; }
		p[0] = last ? 0x82 : 0x02; Be16(p + 1, n);
		gSend.nameSent = 1;
		SendPkt(p, n);
		return;
	}
	if (!gSend.have) {                          /* the task reads it, then pumps */
		uint32_t left = gSend.total - gSend.sent, room = (uint32_t)gSend.max - 6;
		if (room > kSnBody) room = kSnBody;
		gSend.want = (uint16_t)(left < room ? left : room);
		gSend.waiting = 1;
		return;
	}
	gSend.waiting = 0;
	{
		uint16_t len = gSend.have;
		int last = gSend.sent + len >= gSend.total;
		p[0] = last ? 0x82 : 0x02;
		Be16(p + 1, (uint16_t)(6 + len));
		p[3] = last ? 0x49 : 0x48;
		Be16(p + 4, (uint16_t)(3 + len));
		memcpy(p + 6, gSend.buf, len);
		gSend.sent += len;
		gSend.have = 0;
		if (gCtl) gCtl->sendDone = gSend.sent;
		SendPkt(p, (uint16_t)(6 + len));
		if (!last) {                            /* read the next while this one goes */
			uint32_t left = gSend.total - gSend.sent, room = (uint32_t)gSend.max - 6;
			if (room > kSnBody) room = kSnBody;
			gSend.want = (uint16_t)(left < room ? left : room);
		}
	}
}

/* Our channel to their Object Push server is open: CONNECT. */
static void SendOpened(Dlc *c) {
	uint8_t p[7] = { 0x80, 0, 7, 0x10, 0, 0, 0 };
	gSend.c = c;
	gSend.phase = kSnConnect;
	gSend.heard = TickCount();
	Be16(p + 5, kRfMaxFrame);
	SendSet(kSendSending);
	SendPkt(p, 7);
}
static void SendClosed(Dlc *c, const char *why) {
	if (c == gSend.c && gSend.phase != kSnIdle) { gSend.c = NULL; SendFail(why); }
}

/* An answer from their server. */
static void SendRx(Dlc *c, const uint8_t *p, uint16_t n) {
	uint8_t code;
	if (c != gSend.c || n < 3) return;
	code = p[0];
	gSend.heard = TickCount();
	switch (gSend.phase) {
	case kSnConnect:
		if (code != 0xA0 || n < 7) { SendFail("it would not take files"); return; }
		gSend.max = GetBe16(p + 5);
		if (gSend.max > c->mtu) gSend.max = c->mtu;
		if (gSend.max < 255) gSend.max = 255;
		gSend.phase = kSnPut;
		gSend.nameSent = 0;
		SendNext();
		break;
	case kSnPut:
		if (code == 0x90) SendNext();
		else if (code == 0xA0) {
			uint8_t q[3] = { 0x81, 0, 3 };
			gSend.phase = kSnDisc;
			SendPkt(q, 3);
		} else if (code == 0xC1 || code == 0xC3) SendFail("it declined it");
		else if (code == 0xCD || code == 0xD7) SendFail("the file is too large for it");
		else { char m[48]; snprintf(m, sizeof(m), "it refused the file (0x%02X)", code); SendFail(m); }
		break;
	case kSnDisc:
		SendEnd(1, NULL);
		break;
	case kSnAbort:
		SendEnd(0, "stopped");
		break;
	}
}

/* Secondary interrupt: start dialing for the send. */
static OSStatus SihSendDial(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)a; (void)b;
	for (k = 0; k < 6; k++) le[k] = gSend.addr[5 - k];
	if ((d = DevByAddr(le, 0)) == NULL || !d->haveKey || d->forgotten) { gSend.phase = kSnDial; SendFail("it is not paired"); return noErr; }
	if (!gPower) { gSend.phase = kSnDial; SendFail("Bluetooth is off"); return noErr; }
	if (d->wantSer || gSerDev) { gSend.phase = kSnDial; SendFail("the serial port is connecting"); return noErr; }
	gSend.d = d;
	gSend.phase = kSnDial;
	gSend.heard = TickCount();
	d->wantSer = 1; d->dialSend = 1; d->serCh = 0; d->dialRetried = 0;
	Log("%s: send: dialing", AddrStr(le));
	DialGo(d);
	return noErr;
}
static OSStatus SihSendPump(void *a, void *b) {
	(void)a; (void)b;
	if (gSend.phase == kSnPut && gSend.waiting && gSend.have) SendNext();
	RfPump();
	return noErr;
}
/* Secondary interrupt: stop it (the panel's Stop, or no answer). */
static OSStatus SihSendStop(void *a, void *b) {
	const char *why = (const char *)a;
	(void)b;
	if (gSend.phase == kSnDial) { if (gSend.d) SerFail(gSend.d, why); else SendFail(why); }
	else if (gSend.phase == kSnConnect || gSend.phase == kSnPut) {
		uint8_t q[3] = { 0xFF, 0, 3 };          /* ABORT */
		gSend.phase = kSnAbort;
		gSend.pktLen = 0;
		SendPkt(q, 3);
		snprintf(gSend.why, sizeof(gSend.why), "%s", why);
	} else if (gSend.phase != kSnIdle) SendEnd(0, why);
	return noErr;
}

/* Task level, from RfTask: start a send, read its chunks, tidy up. */
static void SendTask(void) {
	static uint32_t seenSeq, seenStop;
	static int started;
	if (!gCtl) return;
	if (!started) { started = 1; seenSeq = gCtl->sendSeq; seenStop = gCtl->stopSeq; }
	if (gCtl->sendSeq != seenSeq) {
		FSSpec spec;
		Str255 nm;
		long eof = 0;
		OSErr e;
		int i, k;
		seenSeq = gCtl->sendSeq;
		if (gSend.phase != kSnIdle || gSend.ref) { snprintf(gCtl->sendMsg, sizeof(gCtl->sendMsg), "a file is being sent"); SendSet(kSendFailed); goto more; }
		memset(gCtl->sendMsg, 0, sizeof(gCtl->sendMsg));
		gCtl->sendDone = 0;
		memcpy(nm, gCtl->sendName, 64); if (nm[0] > 63) nm[0] = 63;
		e = FSMakeFSSpec(gCtl->sendVRef, gCtl->sendDir, nm, &spec);
		if (e == noErr) e = FSpOpenDF(&spec, fsRdPerm, &gSend.ref);
		if (e == noErr) e = GetEOF(gSend.ref, &eof);
		if (e != noErr) {
			if (gSend.ref) { FSClose(gSend.ref); gSend.ref = 0; }
			snprintf(gCtl->sendMsg, sizeof(gCtl->sendMsg), "the file could not be opened (%d)", e);
			SendSet(kSendFailed);
			goto more;
		}
		gSend.total = (uint32_t)eof; gSend.sent = 0;
		gSend.have = 0; gSend.want = 0; gSend.waiting = 0; gSend.finished = 0; gSend.why[0] = 0;
		gCtl->sendTotal = gSend.total;
		{ int s = 1;                                   /* the name: after any path */
		  for (i = 1; i <= nm[0]; i++) if (nm[i] == ':') s = i + 1;
		  i = s; }
		for (k = 0; i <= nm[0]; i++) {                 /* Mac OS Roman to UTF-16 */
			uint16_t u = nm[i] < 0x80 ? nm[i] : kRoman[nm[i] - 0x80];
			if (u == '/') u = '-';
			gSend.name16[k++] = (uint8_t)(u >> 8); gSend.name16[k++] = (uint8_t)u;
		}
		gSend.name16[k++] = 0; gSend.name16[k++] = 0;
		gSend.name16Len = (uint16_t)k;
		memcpy(gSend.addr, gCtl->sendAddr, 6);
		SendSet(kSendConnecting);
		{ char a[20]; uint8_t le[6]; for (k = 0; k < 6; k++) le[k] = gSend.addr[5 - k]; snprintf(a, sizeof(a), "%s", AddrStr(le));
		  Log("send: \"%.*s\" (%lu bytes) to %s", nm[0], nm + 1, (unsigned long)gSend.total, a); }
		(void)Serial(SihSendDial, NULL, NULL);
	}
more:
	if (gCtl->stopSeq != seenStop) {
		seenStop = gCtl->stopSeq;
		if (gSend.phase != kSnIdle) (void)Serial(SihSendStop, (void *)"stopped", NULL);
	}
	if (gSend.ref && gSend.want && !gSend.have && !gSend.finished) {
		long n = gSend.want;
		OSErr e = SetFPos(gSend.ref, fsFromStart, (long)gSend.sent);
		if (e == noErr) e = FSRead(gSend.ref, &n, gSend.buf);
		if (e == eofErr && n > 0) e = noErr;
		if (e != noErr || n <= 0) (void)Serial(SihSendStop, (void *)"the file could not be read", NULL);
		else { gSend.want = 0; gSend.have = (uint16_t)n; (void)Serial(SihSendPump, NULL, NULL); }
	}
	/* No answer for 30 seconds (60 while it connects): give up. */
	if (gSend.phase != kSnIdle && !gSend.finished && TickCount() - gSend.heard > (gSend.phase == kSnDial ? 60 * 60 : 30 * 60)) {
		gSend.heard = TickCount();
		(void)Serial(SihSendStop, (void *)(gSend.phase == kSnDial ? "it did not answer" : "it stopped answering"), NULL);
	}
	if (gSend.finished) {
		int ok = gSend.finished == 1;
		gSend.finished = 0;
		if (gSend.ref) { FSClose(gSend.ref); gSend.ref = 0; }
		snprintf(gCtl->sendMsg, sizeof(gCtl->sendMsg), "%s", gSend.why);
		SendSet(ok ? kSendDone : kSendFailed);
	}
}
