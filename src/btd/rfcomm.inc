/* os9lives -- RFCOMM (L2CAP PSM 3) and an SDP server (PSM 1), for the Bluetooth
 * host. Included into btd.c (it uses the host's devices, signalling and ACL
 * queue). Two services, each an RFCOMM server channel:
 *   1  Serial Port: the "Bluetooth Serial" port (src/btserial), .BtIn/.BtOut
 *   2  OBEX Object Push: Bluetooth File Exchange (src/btobex), files to the
 *      Desktop
 * Credit-based flow control (RFCOMM 1.1) when the other side asks for it in
 * PN, as everything current does.
 *
 * Levels: RfRx and SdpRx run where ACL data is handled (USB completion,
 * secondary interrupt); RfPump also from the ACL-sent completion and from a
 * secondary interrupt handler queued by the serial drivers' kick. All of it is
 * serialized the way the rest of the stack is. */

#include "../btobex/obex.h"
#include "../btobex/obexfile.h"
#include "../btserial/btd_side.h"

enum { kRfChSerial = 1, kRfChObex = 2, kRfChSend = 3, kRfChVoice = 4,     /* our services; kRfChSend: our client to theirs */
       kRfChAgHf = 5, kRfChAgHs = 6 };    /* the audio gateway, for headsets calling us (Hands-Free, Headset);
                                          * open, such a channel becomes kRfChVoice */
enum { kRfSabm = 0x2F, kRfUa = 0x63, kRfDm = 0x0F, kRfDisc = 0x43, kRfUih = 0xEF, kRfPF = 0x10 };
/* Multiplexer control message types (EA set, C/R clear). */
enum { kMuxPn = 0x81, kMuxMsc = 0xE1, kMuxRpn = 0x91, kMuxRls = 0x51, kMuxTest = 0x21,
       kMuxFcOn = 0xA1, kMuxFcOff = 0x61, kMuxNsc = 0x11 };
enum { kDlcFree, kDlcNegotiated, kDlcOpen };
enum { kRfOurCredits = 7, kRfMaxFrame = 990 };

typedef struct {
	Dev     *d;
	uint8_t  dlci, state, ch, cfc;
	uint8_t  out;                   /* we opened it: dialing their serial port */
	uint16_t mtu;                   /* N1: the most data in one frame, both ways */
	int      txCredits;             /* frames we may still send */
	int      rxCredits;             /* frames they may still send us */
	uint8_t  pend[64];              /* a short reply waiting for a credit */
	uint16_t pendLen;
} Dlc;
static Dlc gDlc[4];
/* Sending a file: obexsend.inc. */
static void SendOpened(Dlc *c);
static void SendClosed(Dlc *c, const char *why);
static void SendRx(Dlc *c, const uint8_t *p, uint16_t n);
static void SendPump(Dlc *c);
static void SendFail(const char *why);
/* Headsets: voice.inc. */
static void VoiceOpened(Dlc *c);
static void VoiceClosed(Dlc *c, const char *why);
static void VoiceRx(Dlc *c, const uint8_t *p, uint16_t n);
static void VoiceFail(const char *why);
static int VoiceAccept(Dev *d, int hsp);
static ObexServer gObex;
static uint8_t gCrc[256];
static int gSerialAttached;

static void RfCrcInit(void) {
	int i, k;
	for (i = 0; i < 256; i++) {
		uint8_t c = (uint8_t)i;
		for (k = 0; k < 8; k++) c = (c & 1) ? (uint8_t)((c >> 1) ^ 0xE0) : (uint8_t)(c >> 1);
		gCrc[i] = c;
	}
}
static uint8_t RfFcs(const uint8_t *p, int n) {
	uint8_t c = 0xFF;
	while (n--) c = gCrc[c ^ *p++];
	return (uint8_t)(0xFF - c);
}

/* One frame. cmd: a command (SABM, DISC, UIH) rather than a response (UA,
 * DM); the C/R bit follows from who started the session. credits: -1 for
 * none, else a credit byte (UIH only). */
static int RfFrame(Dev *d, uint8_t dlci, uint8_t ctl, int cmd, const uint8_t *p, uint16_t n, int credits) {
	uint8_t b[kRfMaxFrame + 8];
	uint16_t k = 0, hdr;
	int cr = cmd ? d->rfInit : !d->rfInit;
	if (!d->rfRemote || n > kRfMaxFrame) return 0;
	b[k++] = (uint8_t)((dlci << 2) | (cr << 1) | 1);
	b[k++] = (uint8_t)(ctl | (credits >= 0 || ctl != kRfUih ? kRfPF : 0));   /* P/F: SABM, DISC, UA, DM; credits */
	if (n <= 127) b[k++] = (uint8_t)((n << 1) | 1);
	else { b[k++] = (uint8_t)(n << 1); b[k++] = (uint8_t)(n >> 7); }
	hdr = k;
	if (credits >= 0) b[k++] = (uint8_t)credits;
	if (n) memcpy(b + k, p, n);
	k += n;
	b[k++] = RfFcs(b, ctl == kRfUih ? 2 : hdr);
	return AclSend(d->handle, d->rfRemote, b, k);
}
static void RfMux(Dev *d, uint8_t type, int cmd, const uint8_t *v, uint8_t n) {
	uint8_t b[16];
	b[0] = (uint8_t)(type | (cmd ? 2 : 0));
	b[1] = (uint8_t)((n << 1) | 1);
	memcpy(b + 2, v, n);
	(void)RfFrame(d, 0, kRfUih, 1, b, (uint16_t)(n + 2), -1);
}

static Dlc *DlcFind(Dev *d, uint8_t dlci) {
	int i;
	for (i = 0; i < 4; i++) if (gDlc[i].state != kDlcFree && gDlc[i].d == d && gDlc[i].dlci == dlci) return &gDlc[i];
	return NULL;
}
static Dlc *DlcNew(Dev *d, uint8_t dlci) {
	int i;
	Dlc *c = DlcFind(d, dlci);
	if (c) return c;
	for (i = 0; i < 4; i++) if (gDlc[i].state == kDlcFree) {
		c = &gDlc[i];
		memset(c, 0, sizeof(*c));
		c->d = d; c->dlci = dlci; c->ch = (uint8_t)(dlci >> 1);
		c->mtu = 127; c->state = kDlcNegotiated;
		return c;
	}
	return NULL;
}
static int DlcOfDev(Dev *d) {
	int i;
	for (i = 0; i < 4; i++) if (gDlc[i].state == kDlcOpen && gDlc[i].d == d) return 1;
	return 0;
}
static Dlc *DlcOfService(uint8_t ch) {
	int i;
	for (i = 0; i < 4; i++) if (gDlc[i].state == kDlcOpen && gDlc[i].ch == ch) return &gDlc[i];
	return NULL;
}

/* Data on an open channel: as much as credits and the ACL queue allow. */
static int DlcSend(Dlc *c, const uint8_t *p, uint16_t n) {
	if (c->cfc && c->txCredits <= 0) return 0;
	if (AclRoom() < 2u + n / AclFrag()) return 0;
	if (!RfFrame(c->d, c->dlci, kRfUih, 1, p, n, -1)) return 0;
	if (c->cfc) c->txCredits--;
	return 1;
}
/* Give back credits as data is taken (for the serial port: only while its
 * ring has room for what they could send). */
static void DlcCredit(Dlc *c) {
	int give;
	if (!c->cfc || c->rxCredits >= kRfOurCredits / 2 + 1) return;
	give = kRfOurCredits - c->rxCredits;
	if (c->ch == kRfChSerial) {
		uint32_t room = BtSerialRxRoom() / (c->mtu ? c->mtu : 127);
		if ((int)room - c->rxCredits < give) give = (int)room - c->rxCredits;
	}
	if (give <= 0) return;
	if (RfFrame(c->d, c->dlci, kRfUih, 1, NULL, 0, give)) c->rxCredits += give;
}

static void RfPump(void) {
	int i;
	for (i = 0; i < 4; i++) {
		Dlc *c = &gDlc[i];
		if (c->state != kDlcOpen) continue;
		if (c->pendLen && DlcSend(c, c->pend, c->pendLen)) c->pendLen = 0;
		if (c->ch == kRfChSend) SendPump(c);
		if (c->ch == kRfChSerial) {
			uint8_t b[kRfMaxFrame];
			while (!c->pendLen && BtSerialTxPending() && (!c->cfc || c->txCredits > 0) &&
			       AclRoom() >= 2u + c->mtu / AclFrag()) {
				uint32_t n = BtSerialTxTake(b, c->mtu);
				if (!n) break;
				if (!DlcSend(c, b, (uint16_t)n)) { Log("serial: %lu bytes lost (link full)", (unsigned long)n); break; }
			}
			DlcCredit(c);
		}
	}
}

static void DlcOpened(Dlc *c) {
	uint8_t v[2];
	c->state = kDlcOpen;
	v[0] = (uint8_t)((c->dlci << 2) | 2 | 1); v[1] = 0x8D;    /* RTC, RTR, DV: ready */
	RfMux(c->d, kMuxMsc, 1, v, 2);
	Log("%s: RFCOMM channel %u open (dlci %u%s, %s, frames %u, credits %s)", AddrStr(c->d->addr), c->ch, c->dlci,
	    c->d->rfInit ? ", we started the session" : "",
	    c->ch == kRfChSerial ? "serial port" : c->ch == kRfChSend ? "sending a file" : c->ch == kRfChVoice ? "headset" : "file exchange", c->mtu, c->cfc ? "yes" : "no");
	if (c->ch == kRfChObex) ObexConnected(&gObex);
	else if (c->ch == kRfChSend) SendOpened(c);
	else if (c->ch == kRfChVoice) VoiceOpened(c);
	else { BtSerialSetConnected(1); RfPump(); }    /* what the app wrote before: out now */
}
static void DlcClosed(Dlc *c, const char *why) {
	if (c->state == kDlcOpen) {
		Log("%s: RFCOMM channel %u closed: %s", AddrStr(c->d->addr), c->ch, why);
		if (c->ch == kRfChObex) ObexDisconnected(&gObex);
		else if (c->ch == kRfChSend) { c->state = kDlcFree; SendClosed(c, why); }
		else if (c->ch == kRfChVoice) { c->state = kDlcFree; VoiceClosed(c, why); }
		else BtSerialSetConnected(0);
	}
	c->state = kDlcFree;
}
/* The L2CAP channel or the whole link went. */
static void RfDown(Dev *d, const char *why) {
	int i;
	for (i = 0; i < 4; i++) if (gDlc[i].state != kDlcFree && gDlc[i].d == d) DlcClosed(&gDlc[i], why);
	d->rfLocal = d->rfRemote = 0; d->rfCfg = 0; d->rfInit = 0; d->rfMux = 0;
}

static void RfMuxRx(Dev *d, const uint8_t *p, uint16_t n) {
	while (n >= 2) {
		uint8_t t = p[0], type = (uint8_t)(t & ~2), cmd = (uint8_t)(t & 2);
		uint16_t len = (uint16_t)(p[1] >> 1), o = 2;
		const uint8_t *v;
		if (!(p[1] & 1)) { if (n < 3) return; len = (uint16_t)((p[1] >> 1) | (p[2] << 7)); o = 3; }
		if (o + len > n) return;
		v = p + o;
		switch (type) {
		case kMuxPn:
			if (!cmd && len >= 8) {             /* the answer to ours: open the channel */
				Dlc *c = DlcFind(d, (uint8_t)(v[0] & 0x3F));
				if (c && c->out && c->state == kDlcNegotiated) {
					uint16_t fs = (uint16_t)(v[4] | (v[5] << 8));
					c->mtu = fs < 23 ? 23 : fs > kRfMaxFrame ? kRfMaxFrame : fs;
					c->cfc = (v[1] >> 4) == 0xE;
					c->txCredits = v[7] & 7;
					c->rxCredits = c->cfc ? kRfOurCredits : 0;
					(void)RfFrame(d, c->dlci, kRfSabm, 1, NULL, 0, -1);
				}
			}
			if (cmd && len >= 8) {
				uint8_t r[8];
				uint8_t ch = (uint8_t)((v[0] & 0x3F) >> 1);
				Dlc *c = (ch == kRfChSerial || ch == kRfChObex || ch == kRfChAgHf || ch == kRfChAgHs) ? DlcNew(d, (uint8_t)(v[0] & 0x3F)) : NULL;
				uint16_t fs = (uint16_t)(v[4] | (v[5] << 8)), max = (uint16_t)(d->rfTxMtu > 6 ? d->rfTxMtu - 6 : 121);
				if (max > kRfMaxFrame) max = kRfMaxFrame;
				if (fs > max) fs = max;
				if (fs < 23) fs = 23;
				memcpy(r, v, 8);
				r[1] = (uint8_t)((v[1] >> 4) == 0xF ? 0xE0 : 0);
				r[3] = 0; r[4] = (uint8_t)fs; r[5] = (uint8_t)(fs >> 8); r[6] = 0;
				r[7] = (v[1] >> 4) == 0xF ? kRfOurCredits : 0;
				if (c && c->state != kDlcOpen) {
					c->mtu = fs; c->cfc = (v[1] >> 4) == 0xF;
					c->txCredits = v[7] & 7; c->rxCredits = c->cfc ? kRfOurCredits : 0;
				}
				RfMux(d, kMuxPn, 0, r, 8);
			}
			break;
		case kMuxMsc:
			if (cmd) RfMux(d, kMuxMsc, 0, v, (uint8_t)(len > 8 ? 8 : len));
			break;
		case kMuxRpn:
			if (cmd) {
				uint8_t r[8] = { 0, 0x07, 0x03, 0x00, 0x11, 0x13, 0x7F, 0x3F };   /* 115200 8N1 */
				r[0] = v[0];
				if (len >= 8) memcpy(r, v, 8);
				RfMux(d, kMuxRpn, 0, r, 8);
			}
			break;
		case kMuxRls: case kMuxTest: case kMuxFcOn: case kMuxFcOff:
			if (cmd) RfMux(d, type, 0, v, (uint8_t)(len > 12 ? 12 : len));
			break;
		case kMuxNsc:
			break;
		default:
			if (cmd) { uint8_t r = t; RfMux(d, kMuxNsc, 0, &r, 1); }
			break;
		}
		p += o + len; n = (uint16_t)(n - (o + len));
	}
}

static void RfRx(Dev *d, const uint8_t *p, uint16_t n) {
	uint8_t dlci, ctl, pf;
	uint16_t len, o;
	int credits = 0;
	Dlc *c;
	if (n < 4) return;
	dlci = (uint8_t)(p[0] >> 2);
	ctl = (uint8_t)(p[1] & ~kRfPF);
	pf = (uint8_t)(p[1] & kRfPF);
	if (p[2] & 1) { len = (uint16_t)(p[2] >> 1); o = 3; }
	else { if (n < 5) return; len = (uint16_t)((p[2] >> 1) | (p[3] << 7)); o = 4; }
	c = dlci ? DlcFind(d, dlci) : NULL;
	if (ctl == kRfUih && pf && dlci && c && c->cfc) { credits = p[o]; o++; }
	if (o + len > n) return;
	p += o;
	switch (ctl) {
	case kRfSabm:
		if (!dlci) {
			d->rfMux = 1;
			(void)RfFrame(d, 0, kRfUa, 0, NULL, 0, -1);
			Log("%s: RFCOMM session started", AddrStr(d->addr));
		} else {
			uint8_t ch = (uint8_t)(dlci >> 1);
			if ((ch == kRfChSerial || ch == kRfChObex) && !DlcOfService(ch) && (c = DlcNew(d, dlci)) != NULL) {
				(void)RfFrame(d, dlci, kRfUa, 0, NULL, 0, -1);
				DlcOpened(c);
			} else if ((ch == kRfChAgHf || ch == kRfChAgHs) && !DlcOfService(kRfChVoice) && (c = DlcNew(d, dlci)) != NULL &&
			           VoiceAccept(d, ch == kRfChAgHs)) {
				(void)RfFrame(d, dlci, kRfUa, 0, NULL, 0, -1);
				c->ch = kRfChVoice;
				DlcOpened(c);
			} else {
				if ((c = DlcFind(d, dlci)) != NULL && c->state != kDlcOpen) c->state = kDlcFree;   /* negotiated, now refused */
				(void)RfFrame(d, dlci, kRfDm, 0, NULL, 0, -1);
				Log("%s: RFCOMM channel %u refused", AddrStr(d->addr), ch);
			}
		}
		break;
	case kRfDisc:
		(void)RfFrame(d, dlci, kRfUa, 0, NULL, 0, -1);
		if (!dlci) RfDown(d, "they ended the session");
		else if (c) DlcClosed(c, "they closed it");
		break;
	case kRfUa:
		if (!dlci && d->rfInit && !d->rfMux) { d->rfMux = 1; SerStep(d); }
		else if (c && c->out && c->state == kDlcNegotiated) DlcOpened(c);
		break;
	case kRfDm:
		if (c && c->out) { c->state = kDlcFree; SerFail(d, d->dialSend ? "it refused the connection" : "their serial port refused"); }
		else if (c) DlcClosed(c, "refused");
		else if (!dlci && d->wantSer) SerFail(d, "they refused RFCOMM");
		break;
	case kRfUih:
		if (!dlci) { RfMuxRx(d, p, len); break; }
		if (!c || c->state != kDlcOpen) break;
		c->txCredits += credits;
		if (len) {
			if (c->cfc) c->rxCredits--;
			if (c->ch == kRfChObex) ObexRx(&gObex, p, len);
			else if (c->ch == kRfChSend) SendRx(c, p, len);
			else if (c->ch == kRfChVoice) VoiceRx(c, p, len);
			else {
				uint32_t took = BtSerialRx(p, len);
				if (took < len) BtSerialRxDropped(len - took);
			}
		}
		if (c->ch == kRfChObex || c->ch == kRfChSend || c->ch == kRfChVoice) {
			if (c->cfc && c->rxCredits < kRfOurCredits / 2 + 1 &&
			    RfFrame(d, dlci, kRfUih, 1, NULL, 0, kRfOurCredits - c->rxCredits)) c->rxCredits = kRfOurCredits;
		} else DlcCredit(c);
		RfPump();
		break;
	}
}

/* OBEX's replies go out on the file exchange channel; a reply waits for a
 * credit if there is none. */
static void RfObexSend(void *ref, const uint8_t *p, uint32_t n) {
	Dlc *c = DlcOfService(kRfChObex);
	(void)ref;
	if (!c || n > sizeof(c->pend)) return;
	if (c->pendLen || !DlcSend(c, p, (uint16_t)n)) { memcpy(c->pend, p, n); c->pendLen = (uint16_t)n; }
}
static OSStatus SihObexPoll(void *a, void *b) { (void)a; (void)b; ObexPoll(&gObex); RfPump(); return noErr; }
static OSStatus SihRfPump(void *a, void *b) { (void)a; (void)b; RfPump(); return noErr; }
/* The serial drivers' kick: any level, hardware interrupt included. */
static void RfSerialKick(void *ctx) {
	(void)ctx;
	(void)QueueSecondaryInterruptHandler(SihRfPump, NULL, NULL, NULL);
}

/* ---- SDP server: two records, found by UUID, attributes by ID ranges. */
typedef struct { uint16_t id; uint8_t len; uint8_t v[24]; } SdpAttr;
typedef struct { uint32_t handle; uint16_t uuids[6]; int nUuid; SdpAttr a[8]; int nAttr; } SdpRec;
enum { kSdpRecs = 6 };
static SdpRec gSdp[kSdpRecs];

static void SdpAdd(SdpRec *r, uint16_t id, const uint8_t *v, uint8_t len) {
	SdpAttr *a = &r->a[r->nAttr++];
	a->id = id; a->len = len; memcpy(a->v, v, len);
}
static void SdpText(SdpRec *r, uint16_t id, const char *s) {
	uint8_t v[24];
	uint8_t n = (uint8_t)strlen(s);
	v[0] = 0x25; v[1] = n; memcpy(v + 2, s, n);
	SdpAdd(r, id, v, (uint8_t)(n + 2));
}
static void SdpInit(void) {
	static const uint8_t browse[] = { 0x35, 0x03, 0x19, 0x10, 0x02 };
	SdpRec *r;
	{       /* Serial Port */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x01 };
		uint8_t cls[] = { 0x35, 0x03, 0x19, 0x11, 0x01 };
		uint8_t pdl[] = { 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08, kRfChSerial };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x01, 0x09, 0x01, 0x00 };
		r = &gSdp[0]; r->handle = 0x10001;
		r->uuids[0] = 0x1101; r->uuids[1] = 0x0100; r->uuids[2] = 0x0003; r->uuids[3] = 0x1002; r->nUuid = 4;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "Bluetooth Serial");
	}
	{       /* OBEX Object Push */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x02 };
		uint8_t cls[] = { 0x35, 0x03, 0x19, 0x11, 0x05 };
		uint8_t pdl[] = { 0x35, 0x11, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08, kRfChObex,
		                  0x35, 0x03, 0x19, 0x00, 0x08 };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x05, 0x09, 0x01, 0x00 };
		uint8_t fmts[] = { 0x35, 0x02, 0x08, 0xFF };
		r = &gSdp[1]; r->handle = 0x10002;
		r->uuids[0] = 0x1105; r->uuids[1] = 0x0100; r->uuids[2] = 0x0003; r->uuids[3] = 0x0008; r->uuids[4] = 0x1002; r->nUuid = 5;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "OBEX Object Push"); SdpAdd(r, 0x0303, fmts, sizeof(fmts));
	}
	{       /* Hands-Free 1.5, audio gateway: headsets call us back on it */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x03 };
		uint8_t cls[] = { 0x35, 0x06, 0x19, 0x11, 0x1F, 0x19, 0x12, 0x03 };
		uint8_t pdl[] = { 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08, kRfChAgHf };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x1E, 0x09, 0x01, 0x05 };
		uint8_t net[] = { 0x08, 0x00 }, feat[] = { 0x09, 0x00, 0x00 };
		r = &gSdp[2]; r->handle = 0x10003;
		r->uuids[0] = 0x111F; r->uuids[1] = 0x1203; r->uuids[2] = 0x0100; r->uuids[3] = 0x0003; r->uuids[4] = 0x111E; r->uuids[5] = 0x1002; r->nUuid = 6;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "Voice Gateway"); SdpAdd(r, 0x0301, net, sizeof(net)); SdpAdd(r, 0x0311, feat, sizeof(feat));
	}
	{       /* Headset 1.2, audio gateway */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x04 };
		uint8_t cls[] = { 0x35, 0x06, 0x19, 0x11, 0x12, 0x19, 0x12, 0x03 };
		uint8_t pdl[] = { 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08, kRfChAgHs };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x08, 0x09, 0x01, 0x02 };
		r = &gSdp[3]; r->handle = 0x10004;
		r->uuids[0] = 0x1112; r->uuids[1] = 0x1203; r->uuids[2] = 0x0100; r->uuids[3] = 0x0003; r->uuids[4] = 0x1108; r->uuids[5] = 0x1002; r->nUuid = 6;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "Headset Gateway");
	}
	{       /* A2DP 1.2 audio source: headphones look for it before they reconnect */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x05 };
		uint8_t cls[] = { 0x35, 0x03, 0x19, 0x11, 0x0A };
		uint8_t pdl[] = { 0x35, 0x10, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x19, 0x35, 0x06, 0x19, 0x00, 0x19, 0x09, 0x01, 0x02 };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0D, 0x09, 0x01, 0x02 };
		uint8_t feat[] = { 0x09, 0x00, 0x01 };                  /* player */
		r = &gSdp[4]; r->handle = 0x10005;
		r->uuids[0] = 0x110A; r->uuids[1] = 0x0100; r->uuids[2] = 0x0019; r->uuids[3] = 0x110D; r->uuids[4] = 0x1002; r->nUuid = 5;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "Audio Source"); SdpAdd(r, 0x0311, feat, sizeof(feat));
	}
	{       /* AVRCP 1.0 target: headphones look for it before they send their buttons (avrcp.inc) */
		uint8_t h[] = { 0x0A, 0x00, 0x01, 0x00, 0x06 };
		uint8_t cls[] = { 0x35, 0x03, 0x19, 0x11, 0x0C };
		uint8_t pdl[] = { 0x35, 0x10, 0x35, 0x06, 0x19, 0x01, 0x00, 0x09, 0x00, 0x17, 0x35, 0x06, 0x19, 0x00, 0x17, 0x09, 0x01, 0x00 };
		uint8_t prof[] = { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x0E, 0x09, 0x01, 0x00 };
		uint8_t feat[] = { 0x09, 0x00, 0x01 };                  /* category 1: player */
		r = &gSdp[5]; r->handle = 0x10006;
		r->uuids[0] = 0x110C; r->uuids[1] = 0x0100; r->uuids[2] = 0x0017; r->uuids[3] = 0x110E; r->uuids[4] = 0x1002; r->nUuid = 5;
		SdpAdd(r, 0x0000, h, sizeof(h)); SdpAdd(r, 0x0001, cls, sizeof(cls)); SdpAdd(r, 0x0004, pdl, sizeof(pdl));
		SdpAdd(r, 0x0005, browse, sizeof(browse)); SdpAdd(r, 0x0009, prof, sizeof(prof));
		SdpText(r, 0x0100, "Remote Control"); SdpAdd(r, 0x0311, feat, sizeof(feat));
	}
}

static void SdpClientRx(Dev *d, const uint8_t *p, uint16_t n);

/* A data element's header: its total size, and where its contents start. */
static int SdpDe(const uint8_t *p, uint16_t n, uint16_t *hdr, uint32_t *len) {
	uint8_t t, s;
	if (n < 1) return 0;
	t = (uint8_t)(p[0] >> 3); s = (uint8_t)(p[0] & 7);
	(void)t;
	if (s < 5) { *hdr = 1; *len = s == 0 && t == 0 ? 0 : (1u << s); }
	else if (s == 5) { if (n < 2) return 0; *hdr = 2; *len = p[1]; }
	else if (s == 6) { if (n < 3) return 0; *hdr = 3; *len = get16be(p + 1); }
	else { if (n < 5) return 0; *hdr = 5; *len = (uint32_t)get16be(p + 1) << 16 | get16be(p + 3); }
	return *hdr + *len <= n;
}
/* The UUIDs in a search pattern, as 16-bit values (128-bit ones on the base
 * UUID too). Returns how many, -1 if malformed. */
static int SdpPattern(const uint8_t *p, uint16_t n, uint16_t *out, int max, uint16_t *used) {
	uint16_t h, o; uint32_t len; int k = 0;
	if (!SdpDe(p, n, &h, &len) || (p[0] >> 3) != 6) return -1;
	*used = (uint16_t)(h + len);
	for (o = h; o < h + len && k < max; ) {
		uint16_t eh; uint32_t el;
		if (!SdpDe(p + o, (uint16_t)(h + len - o), &eh, &el) || (p[o] >> 3) != 3) return -1;
		if (el == 2) out[k++] = get16be(p + o + 1);
		else if (el == 4) out[k++] = get16be(p + o + 3);
		else if (el == 16) out[k++] = get16be(p + o + 3);
		o = (uint16_t)(o + eh + el);
	}
	return k;
}
static int SdpMatch(const SdpRec *r, const uint16_t *u, int nu) {
	int i, j;
	for (i = 0; i < nu; i++) {
		for (j = 0; j < r->nUuid && r->uuids[j] != u[i]; j++) ;
		if (j == r->nUuid) return 0;
	}
	return nu > 0;
}
/* Attribute ID list: ranges. Returns how many, -1 if malformed. */
static int SdpRanges(const uint8_t *p, uint16_t n, uint16_t lo[], uint16_t hi[], int max, uint16_t *used) {
	uint16_t h, o; uint32_t len; int k = 0;
	if (!SdpDe(p, n, &h, &len) || (p[0] >> 3) != 6) return -1;
	*used = (uint16_t)(h + len);
	for (o = h; o < h + len && k < max; ) {
		uint16_t eh; uint32_t el;
		if (!SdpDe(p + o, (uint16_t)(h + len - o), &eh, &el)) return -1;
		if (el == 2) { lo[k] = hi[k] = get16be(p + o + 1); k++; }
		else if (el == 4) { lo[k] = get16be(p + o + 1); hi[k] = get16be(p + o + 3); k++; }
		o = (uint16_t)(o + eh + el);
	}
	return k;
}
/* One record's attributes in the ranges, as a sequence. */
static uint16_t SdpRecOut(const SdpRec *r, const uint16_t *lo, const uint16_t *hi, int nr, uint8_t *out) {
	uint16_t k = 2;
	int i, j;
	for (i = 0; i < r->nAttr; i++) {
		for (j = 0; j < nr && (r->a[i].id < lo[j] || r->a[i].id > hi[j]); j++) ;
		if (j == nr) continue;
		out[k++] = 0x09; out[k++] = (uint8_t)(r->a[i].id >> 8); out[k++] = (uint8_t)r->a[i].id;
		memcpy(out + k, r->a[i].v, r->a[i].len); k = (uint16_t)(k + r->a[i].len);
	}
	out[0] = 0x35; out[1] = (uint8_t)(k - 2);
	return k;
}
static void SdpReply(Dev *d, uint8_t pdu, const uint8_t *tid, const uint8_t *p, uint16_t n) {
	uint8_t b[400];
	if (n + 5u > sizeof(b)) return;
	b[0] = pdu; b[1] = tid[0]; b[2] = tid[1]; b[3] = (uint8_t)(n >> 8); b[4] = (uint8_t)n;
	memcpy(b + 5, p, n);
	(void)AclSend(d->handle, d->sdpRemote, b, (uint16_t)(n + 5));
}
static void SdpError(Dev *d, const uint8_t *tid, uint16_t code) {
	uint8_t e[2]; e[0] = (uint8_t)(code >> 8); e[1] = (uint8_t)code;
	SdpReply(d, 0x01, tid, e, 2);
}
static void SdpRx(Dev *d, const uint8_t *p, uint16_t n) {
	uint16_t u[12], lo[16], hi[16], used, used2, k = 0;
	uint8_t out[380];
	int nu, nr, i;
	const uint8_t *q;
	if (n < 5) return;
	if (d->sdpClient && (p[0] == 0x07 || p[0] == 0x01)) { SdpClientRx(d, p, n); return; }
	q = p + 5; n = (uint16_t)(n - 5);
	switch (p[0]) {
	case 0x02:                                      /* service search */
		if ((nu = SdpPattern(q, n, u, 12, &used)) < 0) { SdpError(d, p + 1, 3); return; }
		k = 4;
		for (i = 0; i < kSdpRecs; i++) if (SdpMatch(&gSdp[i], u, nu)) {
			uint32_t h = gSdp[i].handle;
			out[k++] = (uint8_t)(h >> 24); out[k++] = (uint8_t)(h >> 16); out[k++] = (uint8_t)(h >> 8); out[k++] = (uint8_t)h;
		}
		out[0] = 0; out[1] = (uint8_t)((k - 4) / 4); out[2] = 0; out[3] = out[1];
		out[k++] = 0;
		SdpReply(d, 0x03, p + 1, out, k);
		Log("%s: SDP search: %u found", AddrStr(d->addr), out[1]);
		break;
	case 0x04: {                                    /* attributes of one record */
		uint32_t h;
		const SdpRec *r = NULL;
		if (n < 7) { SdpError(d, p + 1, 3); return; }
		h = (uint32_t)get16be(q) << 16 | get16be(q + 2);
		for (i = 0; i < kSdpRecs; i++) if (gSdp[i].handle == h) r = &gSdp[i];
		if (!r) { SdpError(d, p + 1, 2); return; }
		if ((nr = SdpRanges(q + 6, (uint16_t)(n - 6), lo, hi, 16, &used)) < 0) { SdpError(d, p + 1, 3); return; }
		k = SdpRecOut(r, lo, hi, nr, out + 2);
		out[0] = (uint8_t)(k >> 8); out[1] = (uint8_t)k;
		k = (uint16_t)(k + 2); out[k++] = 0;
		SdpReply(d, 0x05, p + 1, out, k);
		break;
	}
	case 0x06: {                                    /* search and attributes */
		/* The whole answer is built (a browse matches every record: more
		 * than one packet's worth) and sent in parts of at most what they
		 * asked for, each with a continuation state (the offset) until the
		 * last. A record is at most ~130 bytes. */
		static uint8_t all[kSdpRecs * 160 + 3];
		uint16_t s = 3, max, off = 0, part;
		const uint8_t *cont;
		if ((nu = SdpPattern(q, n, u, 12, &used)) < 0 || used + 2u > n) { SdpError(d, p + 1, 3); return; }
		max = get16be(q + used);
		if ((nr = SdpRanges(q + used + 2, (uint16_t)(n - used - 2), lo, hi, 16, &used2)) < 0) { SdpError(d, p + 1, 3); return; }
		cont = q + used + 2 + used2;
		if (cont < q + n && cont[0] == 2 && cont + 3 <= q + n) off = get16be(cont + 1);
		for (i = 0; i < kSdpRecs; i++)
			if (SdpMatch(&gSdp[i], u, nu) && s + 160u <= sizeof(all)) s = (uint16_t)(s + SdpRecOut(&gSdp[i], lo, hi, nr, all + s));
		all[0] = 0x36; all[1] = (uint8_t)((s - 3) >> 8); all[2] = (uint8_t)(s - 3);
		if (off > s) { SdpError(d, p + 1, 5); return; }        /* invalid continuation state */
		part = (uint16_t)(s - off);
		if (max < 7) max = 7;
		if (part > max) part = max;
		if (part > sizeof(out) - 6) part = (uint16_t)(sizeof(out) - 6);
		out[0] = (uint8_t)(part >> 8); out[1] = (uint8_t)part;
		memcpy(out + 2, all + off, part);
		k = (uint16_t)(2 + part);
		if (off + part < s) { out[k++] = 2; out[k++] = (uint8_t)((off + part) >> 8); out[k++] = (uint8_t)(off + part); }
		else out[k++] = 0;
		SdpReply(d, 0x07, p + 1, out, k);
		Log("%s: SDP search for %04x: %u bytes, sent %u-%u", AddrStr(d->addr), nu ? u[0] : 0, s, off, off + part);
		break;
	}
	default:
		SdpError(d, p + 1, 3);
		break;
	}
}

/* ---- Dialing out: an application opened the Bluetooth Serial port and a
 * device is chosen for it (the panel's "Use for Bluetooth Serial"). Page it
 * if need be, ask its SDP server for the serial port's RFCOMM channel
 * (Serial Port, else Dial-up Networking), open RFCOMM, the multiplexer, the
 * channel. Every step is driven by the answer to the one before. */
static Dev *gSerDev;
static int gVcHspAsked;                 /* the headset dial fell back to the Headset profile */
static void SerState(uint32_t st) { if (gCtl) gCtl->serState = st; }
static void SdpAsk(Dev *d, uint16_t uuid) {
	uint8_t b[24];
	static uint16_t tid = 0x100;
	b[0] = 0x06; b[1] = (uint8_t)(tid >> 8); b[2] = (uint8_t)tid; tid++;
	b[3] = 0; b[4] = 13;                                /* parameters: the 13 bytes below (BlueZ and phones check) */
	b[5] = 0x35; b[6] = 3; b[7] = 0x19; b[8] = (uint8_t)(uuid >> 8); b[9] = (uint8_t)uuid;
	b[10] = 0x01; b[11] = 0x00;                         /* up to 256 bytes of attributes */
	b[12] = 0x35; b[13] = 3; b[14] = 0x09; b[15] = 0x00; b[16] = 0x04;    /* protocol descriptors */
	b[17] = 0;                                          /* no continuation */
	(void)AclSend(d->handle, d->sdpRemote, b, 18);
	Log("%s: asking for %s", AddrStr(d->addr), uuid == 0x1101 ? "their serial port" : uuid == 0x1105 ? "their Object Push" :
	    uuid == 0x111E ? "their Hands-Free service" : uuid == 0x1108 ? "their Headset service" : "dial-up networking");
}
static void SdpClose(Dev *d) {
	uint8_t p[4];
	if (!d->sdpLocal) return;
	put16(p, d->sdpRemote); put16(p + 2, d->sdpLocal);
	Sig(d, 0x06, gSigId++, p, 4);
	d->sdpLocal = d->sdpRemote = 0; d->sdpCfg = 0; d->sdpClient = 0;
}
static void SdpClientRx(Dev *d, const uint8_t *p, uint16_t n) {
	uint16_t i;
	uint8_t ch = 0;
	/* The RFCOMM channel: UUID 0x0003 then a one-byte integer. */
	for (i = 5; i + 5 <= n; i++)
		if (p[i] == 0x19 && p[i + 1] == 0x00 && p[i + 2] == 0x03 && p[i + 3] == 0x08) { ch = p[i + 4]; break; }
	if (!ch && d->sdpAsked == 1 && d->dialVoice) { d->sdpAsked = 2; gVcHspAsked = 1; SdpAsk(d, 0x1108); return; }
	if (!ch && d->sdpAsked == 1 && !d->dialSend) { d->sdpAsked = 2; SdpAsk(d, 0x1103); return; }
	SdpClose(d);
	if (!ch || ch > 30) { SerFail(d, d->dialSend ? "it does not take files" : d->dialVoice ? "it is not a headset" : "no serial port there"); return; }
	d->serCh = ch;
	Log("%s: %s is RFCOMM channel %u", AddrStr(d->addr), d->dialSend ? "send: their Object Push" : d->dialVoice ? (gVcHspAsked ? "voice: their Headset service" : "voice: their Hands-Free service") : "serial: their port", ch);
	SerStep(d);
}
/* The next step for the device being dialed. */
static void SerStep(Dev *d) {
	Dlc *c;
	if (!d->wantSer) return;
	if (!d->serCh) {                                /* first: which channel */
		if (!d->sdpLocal) L2Connect(d, 0x01);
		return;
	}
	if (!d->rfLocal) { L2Connect(d, 0x03); return; }
	if (!d->rfRemote || d->rfCfg != 3) return;
	if (!d->rfMux) {
		if (d->rfInit && !d->rfSabm0) { d->rfSabm0 = 1; (void)RfFrame(d, 0, kRfSabm, 1, NULL, 0, -1); }
		return;
	}
	{
		uint8_t dlci = (uint8_t)((d->serCh << 1) | (d->rfInit ? 0 : 1));
		uint8_t v[8];
		if ((c = DlcFind(d, dlci)) != NULL) return;     /* under way */
		if ((c = DlcNew(d, dlci)) == NULL) { SerFail(d, "no channel free"); return; }
		c->out = 1; c->ch = d->dialSend ? kRfChSend : d->dialVoice ? kRfChVoice : kRfChSerial;   /* to us: sending, a headset, or the serial port */
		v[0] = dlci; v[1] = 0xF0; v[2] = 7; v[3] = 0;
		v[4] = (uint8_t)kRfMaxFrame; v[5] = (uint8_t)(kRfMaxFrame >> 8); v[6] = 0; v[7] = kRfOurCredits;
		RfMux(d, kMuxPn, 1, v, 8);
	}
}
static void SerFail(Dev *d, const char *why) {
	if (!d->wantSer) return;
	d->wantSer = 0; d->serCh = 0;
	if (d->dialSend) { d->dialSend = 0; SendFail(why); return; }
	if (d->dialVoice) { d->dialVoice = 0; VoiceFail(why); return; }
	if (gSerDev == d) gSerDev = NULL;
	SerState(kPanFailed);
	Log("%s: serial: not connected: %s", AddrStr(d->addr), why);
}
static void RfChannelUp(Dev *d) {
	if (d->sdpClient && d->sdpCfg == 3 && !d->sdpAsked && d->wantSer) { d->sdpAsked = 1; gVcHspAsked = 0; SdpAsk(d, d->dialSend ? 0x1105 : d->dialVoice ? 0x111E : 0x1101); }
	if (d->rfInit && d->rfCfg == 3 && d->wantSer) SerStep(d);
}
/* Dial d (wantSer set): page it, or wait for the page under way, or go on
 * at once on an encrypted link, or authenticate one that called us. The
 * encryption event then takes the next step. */
static void DialGo(Dev *d) {
	if (d->state == kIdle) {
		d->weInitiated = 0;
		Log("%s: connecting", AddrStr(d->addr));
		PageNext();
	} else if (d->state == kPaging) {
		;
	} else if (d->encrypted) {
		SerStep(d);
	} else {
		uint8_t h[2];
		put16(h, d->handle);
		Cmd(0x0411, h, 2);
	}
}
/* Secondary interrupt: start dialing. */
static OSStatus SihSerDial(void *a, void *b) {
	uint8_t le[6];
	int k;
	Dev *d;
	(void)b;
	for (k = 0; k < 6; k++) le[k] = ((uint8_t *)a)[5 - k];
	if ((d = DevByAddr(le, 0)) == NULL || !d->haveKey) { Log("%s: serial: not paired", AddrStr(le)); SerState(kPanFailed); return noErr; }
	if (!gPower || d->wantSer) return noErr;
	d->wantSer = 1; d->serCh = 0; d->dialRetried = 0; gSerDev = d;
	SerState(kPanConnecting);
	Log("%s: serial: dialing", AddrStr(le));
	DialGo(d);
	return noErr;
}
/* Secondary interrupt: the application closed the port. Close our channel,
 * and the link too if nothing else uses it. */
static OSStatus SihSerHangup(void *a, void *b) {
	int i;
	(void)a; (void)b;
	for (i = 0; i < 4; i++) {
		Dlc *c = &gDlc[i];
		Dev *d = c->d;
		if (c->state == kDlcFree || !c->out || c->ch != kRfChSerial) continue;
		(void)RfFrame(d, c->dlci, kRfDisc, 1, NULL, 0, -1);
		DlcClosed(c, "the application closed the port");
		d->wantSer = 0; d->serCh = 0;
		if (!d->ctlLocal && !d->intLocal && !d->avSigLocal && !d->avMedLocal && !d->panLocal && d->handle) {
			uint8_t r[3]; put16(r, d->handle); r[2] = 0x13; Cmd(0x0406, r, 3);
		}
	}
	gSerDev = NULL;
	SerState(kPanOff);
	return noErr;
}

#include "obexsend.inc"
#include "voice.inc"

/* Startup and quit, task level. */
static void RfStart(void) {
	ObexHooks h;
	RfCrcInit();
	SdpInit();
	VoiceStart();
	memset(&h, 0, sizeof(h));
	h.send = RfObexSend;
	h.log = Log;
	ObexFileHooks(&h, Log);
	ObexInit(&gObex, &h);
	gSerialAttached = BtSerialAttach(RfSerialKick, NULL);
	Log("serial port: %s", gSerialAttached ? (BtSerialPortInstalled() ? "ready" : "block there, drivers not installed") : "Bluetooth Serial not installed");
}
static void RfQuit(void) {
	(void)ObexDrain(&gObex);
	ObexFileQuit();
	if (gSerialAttached) BtSerialDetach();
}
/* Main loop: files to disk; a held OBEX reply once there is room. */
static void RfTask(void) {
	static unsigned long tryAt;
	static int wanted;
	int want;
	if (ObexDrain(&gObex)) (void)Serial(SihObexPoll, NULL, NULL);
	SendTask();
	VoiceTask();
	if (!gSerialAttached || !gCtl) return;
	want = BtSerialWantsLink();
	if (want && !DlcOfService(kRfChSerial) && !gSerDev &&
	    (gCtl->serAddr[0] | gCtl->serAddr[1] | gCtl->serAddr[2] | gCtl->serAddr[3] | gCtl->serAddr[4] | gCtl->serAddr[5]) &&
	    (!wanted || TickCount() - tryAt > 10 * 60)) {
		static uint8_t a[6];
		tryAt = TickCount();
		memcpy(a, gCtl->serAddr, 6);
		(void)Serial(SihSerDial, a, NULL);
	}
	if (!want && wanted) (void)Serial(SihSerHangup, NULL, NULL);
	wanted = want;
}
