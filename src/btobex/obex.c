/*
 * os9lives -- OBEX Object Push server. See obex.h for the levels and the
 * flow control; this is IrOBEX 1.2 (as profiled by Bluetooth GOEP/OPP) for
 * the receiving side: CONNECT, PUT (one or many packets), ABORT, DISCONNECT;
 * GET is answered Not Found (no default vCard to serve) and everything else
 * Not Implemented.
 *
 * Plain C, no library calls but memset/memcpy: the same file runs in the
 * host test (test/test_obex.c) and at secondary interrupt level in btd.
 */
#include <string.h>
#include "obex.h"

/* Ring records: kind, 0, length (2 bytes, big-endian), payload. */
enum { kRecBegin = 1, kRecData = 2, kRecEnd = 3, kRecAbort = 4 };
enum {
	kRecHdr     = 4,
	kBeginMax   = kRecHdr + 4 + 4 + 1 + kObexNameMax + 1 + kObexTypeMax,
	kReserve    = kRecHdr,          /* an ABORT always fits */
	/* What one more packet can need: its BEGIN, its body as DATA records
	 * (a header per Body header, at most one per 3 bytes, but each
	 * header costs 3 bytes of the packet and a record 4: bounded by
	 * 4/3 of the packet), its END. */
	kPacketNeed = kBeginMax + (kObexMaxPacket * 4) / 3 + kRecHdr + kReserve
};

/* What a pending reply waits for. */
enum { kWaitNone = 0, kWaitRoom = 1, kWaitEnd = 2 };

#define LOG(s, ...) do { if ((s)->hooks.log) (s)->hooks.log(__VA_ARGS__); } while (0)

static uint16_t Get16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t Get32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void Put32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

/* ------------------------------------------------------- Mac OS Roman */

/* Characters 0x80..0xFF of Mac OS Roman, as Unicode (Python's mac_roman;
 * the same table as btd.c's). */
static const uint16_t kRoman[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
	0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

/* Base + combining mark -> the Roman character, for names that arrive
 * decomposed (Mac OS X sends "e" U+0301 for "é"). Every two-character NFD
 * of the Roman set (Python's unicodedata). */
static const struct { uint8_t base; uint16_t mark; uint8_t roman; } kCompose[] = {
	{0x41,0x0308,0x80},{0x41,0x030A,0x81},{0x43,0x0327,0x82},{0x45,0x0301,0x83},{0x4E,0x0303,0x84},
	{0x4F,0x0308,0x85},{0x55,0x0308,0x86},{0x61,0x0301,0x87},{0x61,0x0300,0x88},{0x61,0x0302,0x89},
	{0x61,0x0308,0x8A},{0x61,0x0303,0x8B},{0x61,0x030A,0x8C},{0x63,0x0327,0x8D},{0x65,0x0301,0x8E},
	{0x65,0x0300,0x8F},{0x65,0x0302,0x90},{0x65,0x0308,0x91},{0x69,0x0301,0x92},{0x69,0x0300,0x93},
	{0x69,0x0302,0x94},{0x69,0x0308,0x95},{0x6E,0x0303,0x96},{0x6F,0x0301,0x97},{0x6F,0x0300,0x98},
	{0x6F,0x0302,0x99},{0x6F,0x0308,0x9A},{0x6F,0x0303,0x9B},{0x75,0x0301,0x9C},{0x75,0x0300,0x9D},
	{0x75,0x0302,0x9E},{0x75,0x0308,0x9F},{0x3D,0x0338,0xAD},{0x41,0x0300,0xCB},{0x41,0x0303,0xCC},
	{0x4F,0x0303,0xCD},{0x79,0x0308,0xD8},{0x59,0x0308,0xD9},{0x41,0x0302,0xE5},{0x45,0x0302,0xE6},
	{0x41,0x0301,0xE7},{0x45,0x0308,0xE8},{0x45,0x0300,0xE9},{0x49,0x0301,0xEA},{0x49,0x0302,0xEB},
	{0x49,0x0308,0xEC},{0x49,0x0300,0xED},{0x4F,0x0301,0xEE},{0x4F,0x0302,0xEF},{0x4F,0x0300,0xF1},
	{0x55,0x0301,0xF2},{0x55,0x0302,0xF3},{0x55,0x0300,0xF4},
};

void ObexUtf16ToRoman(const uint8_t *in, uint32_t n, char *out, uint32_t max) {
	uint32_t i, k = 0;
	if (max == 0) return;
	for (i = 0; i + 1 < n && k + 1 < max; i += 2) {
		uint16_t u = Get16(in + i);
		if (u == 0) break;
		if (u >= 0xD800 && u <= 0xDBFF) {           /* a pair: nothing in Roman */
			if (i + 3 < n) i += 2;
			out[k++] = '?';
		} else if (u >= 0x0300 && u <= 0x036F) {    /* combining: onto the last */
			unsigned c;
			if (k == 0) continue;
			for (c = 0; c < sizeof(kCompose) / sizeof(kCompose[0]); c++)
				if (kCompose[c].base == (uint8_t)out[k - 1] && kCompose[c].mark == u) {
					out[k - 1] = (char)kCompose[c].roman;
					break;
				}
			/* no composition: the mark is dropped, the letter stays */
		} else if (u < 0x80) {
			out[k++] = (char)u;
		} else {
			unsigned c;
			for (c = 0; c < 128 && kRoman[c] != u; c++) ;
			out[k++] = c < 128 ? (char)(0x80 + c) : '?';
		}
	}
	out[k] = 0;
}

/* ------------------------------------------------------------ the ring */

static uint32_t Room(const ObexServer *s) { return kObexRingSize - (s->head - s->tail); }

static void RingPut(ObexServer *s, uint32_t at, const uint8_t *p, uint32_t n) {
	uint32_t o = at & (kObexRingSize - 1), first = kObexRingSize - o;
	if (first > n) first = n;
	memcpy(s->ring + o, p, first);
	if (n > first) memcpy(s->ring, p + first, n - first);
}

static void RingGet(const ObexServer *s, uint32_t at, uint8_t *p, uint32_t n) {
	uint32_t o = at & (kObexRingSize - 1), first = kObexRingSize - o;
	if (first > n) first = n;
	memcpy(p, s->ring + o, first);
	if (n > first) memcpy(p + first, s->ring, n - first);
}

/* One record, published by moving head only after it is all written. The
 * caller has checked the room (kReserve stays free for an ABORT). */
static void QueueRec(ObexServer *s, uint8_t kind, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn) {
	uint8_t h[kRecHdr];
	uint32_t at = s->head;
	h[0] = kind; h[1] = 0; h[2] = (uint8_t)((an + bn) >> 8); h[3] = (uint8_t)(an + bn);
	RingPut(s, at, h, kRecHdr);
	if (an) RingPut(s, at + kRecHdr, a, an);
	if (bn) RingPut(s, at + kRecHdr + an, b, bn);
	s->head = at + kRecHdr + an + bn;
}

static void QueueBegin(ObexServer *s) {
	uint8_t b[kBeginMax - kRecHdr];
	uint32_t k = 0, nl = (uint32_t)strlen(s->name), tl = (uint32_t)strlen(s->type);
	Put32(b, s->gen); Put32(b + 4, s->length); k = 8;
	b[k++] = (uint8_t)nl; memcpy(b + k, s->name, nl); k += nl;
	b[k++] = (uint8_t)tl; memcpy(b + k, s->type, tl); k += tl;
	QueueRec(s, kRecBegin, b, k, NULL, 0);
}

/* ------------------------------------------------------ stack level */

static void Send(ObexServer *s, const uint8_t *p, uint32_t n) {
	if (s->link && s->hooks.send) s->hooks.send(s->hooks.ref, p, n);
}

static void Reply(ObexServer *s, uint8_t code) {
	uint8_t r[3];
	r[0] = code; r[1] = 0; r[2] = 3;
	Send(s, r, 3);
}

static void ReplyConnect(ObexServer *s, uint8_t code) {
	uint8_t r[7];
	r[0] = code; r[1] = 0; r[2] = 7;
	r[3] = 0x10;                        /* OBEX 1.0 */
	r[4] = 0;                           /* flags */
	r[5] = kObexMaxPacket >> 8; r[6] = kObexMaxPacket & 0xFF;
	Send(s, r, 7);
}

/* The PUT in progress ends; if its file was started, the task deletes it. */
static void AbortOp(ObexServer *s) {
	if (s->op && s->began) {
		if (Room(s) >= kRecHdr) QueueRec(s, kRecAbort, NULL, 0, NULL, 0);
		else LOG(s, "obex: no room to queue an abort");
	}
	s->op = 0; s->began = 0; s->pending = kWaitNone;
}

/* The final reply was given (END is queued already): no abort. */
static void DoneOp(ObexServer *s) { s->op = 0; s->began = 0; s->pending = kWaitNone; }

static void TryPending(ObexServer *s) {
	if (s->pending == kWaitRoom) {
		if (s->errGen == s->gen) {
			uint8_t code = s->errCode;
			LOG(s, "obex: \"%s\" failed (%02x)", s->name, code);
			AbortOp(s);
			Reply(s, code);
		} else if (Room(s) >= kPacketNeed) {
			s->pending = kWaitNone;
			Reply(s, kObexRspContinue);
		}
	} else if (s->pending == kWaitEnd) {
		if (s->doneGen == s->gen) {
			uint8_t code = s->doneCode;
			DoneOp(s);
			if (code == 0) { s->files++; LOG(s, "obex: \"%s\" received", s->name); }
			else LOG(s, "obex: \"%s\" failed (%02x)", s->name, code);
			Reply(s, code ? code : kObexRspSuccess);
		}
	}
}

/* Walks the headers of a packet from offset 3 (or 7 for CONNECT). Calls
 * fn for each; returns 0 if they do not exactly fill the packet. */
typedef void (*HdrFn)(ObexServer *s, uint8_t hi, const uint8_t *v, uint32_t vn, void *ctx);
static int Headers(ObexServer *s, const uint8_t *p, uint32_t n, uint32_t i, HdrFn fn, void *ctx) {
	while (i < n) {
		uint8_t hi = p[i];
		uint32_t hl;
		switch (hi >> 6) {
		case 0: case 1:                 /* Unicode / bytes: 2-byte length */
			if (i + 3 > n) return 0;
			hl = Get16(p + i + 1);
			if (hl < 3 || i + hl > n) return 0;
			if (fn) fn(s, hi, p + i + 3, hl - 3, ctx);
			break;
		case 2:                         /* one byte */
			hl = 2;
			if (i + hl > n) return 0;
			if (fn) fn(s, hi, p + i + 1, 1, ctx);
			break;
		default:                        /* four bytes */
			hl = 5;
			if (i + hl > n) return 0;
			if (fn) fn(s, hi, p + i + 1, 4, ctx);
			break;
		}
		i += hl;
	}
	return 1;
}

typedef struct { uint32_t need; uint8_t body; uint8_t target; } PutScan;

static void ScanHdr(ObexServer *s, uint8_t hi, const uint8_t *v, uint32_t vn, void *ctx) {
	PutScan *c = (PutScan *)ctx;
	switch (hi) {
	case kObexHdrName:
		if (!s->began) ObexUtf16ToRoman(v, vn, s->name, sizeof(s->name));
		break;
	case kObexHdrType:
		if (!s->began) {
			uint32_t k;
			for (k = 0; k < vn && k < kObexTypeMax && v[k]; k++) s->type[k] = (char)v[k];
			s->type[k] = 0;
		}
		break;
	case kObexHdrLength:
		if (!s->began) s->length = Get32(v);
		break;
	case kObexHdrBody:
	case kObexHdrEndOfBody:
		c->body = 1;
		c->need += kRecHdr + vn;
		break;
	case kObexHdrTarget:
		c->target = 1;
		break;
	default:
		break;                          /* Connection ID, Time, Description, SRM... */
	}
}

static void QueueHdr(ObexServer *s, uint8_t hi, const uint8_t *v, uint32_t vn, void *ctx) {
	(void)ctx;
	if (hi != kObexHdrBody && hi != kObexHdrEndOfBody) return;
	if (!s->began) { QueueBegin(s); s->began = 1; }
	if (vn) QueueRec(s, kRecData, v, vn, NULL, 0);
}

static void HandlePut(ObexServer *s, const uint8_t *p, uint32_t n) {
	int final = (p[0] & kObexFinal) != 0;
	PutScan c;
	if (!s->op) {
		s->op = kObexOpPut;
		s->began = 0;
		s->gen++;
		s->name[0] = 0; s->type[0] = 0;
		s->length = 0xFFFFFFFFUL;
	}
	if (s->errGen == s->gen) {          /* the task failed this file */
		uint8_t code = s->errCode;
		LOG(s, "obex: \"%s\" failed (%02x)", s->name, code);
		AbortOp(s);
		Reply(s, code);
		return;
	}
	memset(&c, 0, sizeof(c));
	if (!Headers(s, p, n, 3, ScanHdr, &c)) {
		LOG(s, "obex: PUT with bad headers");
		AbortOp(s);
		Reply(s, kObexRspBadRequest);
		return;
	}
	if (final && !s->began && !c.body) {
		/* No body at all: a delete (or nothing). We delete nothing. */
		LOG(s, "obex: PUT without a body (delete \"%s\") refused", s->name);
		AbortOp(s);
		Reply(s, kObexRspForbidden);
		return;
	}
	if (!s->began && c.body) c.need += kBeginMax;
	if (final) c.need += kRecHdr;
	c.need += kReserve;
	if (Room(s) < c.need) {
		LOG(s, "obex: no room for a packet (%lu free, %lu needed)", (unsigned long)Room(s), (unsigned long)c.need);
		AbortOp(s);
		Reply(s, kObexRspUnavailable);
		return;
	}
	(void)Headers(s, p, n, 3, QueueHdr, NULL);
	if (final) {
		QueueRec(s, kRecEnd, NULL, 0, NULL, 0);
		s->pending = kWaitEnd;
	} else
		s->pending = kWaitRoom;
	TryPending(s);
}

static void Dispatch(ObexServer *s, const uint8_t *p, uint32_t n) {
	uint8_t op = p[0];
	if (s->pending && op != kObexOpAbort && op != kObexOpDisconnect) {
		/* A request before our reply to the last: the sender is not
		 * following the protocol. */
		LOG(s, "obex: request %02x before our reply", op);
		AbortOp(s);
		Reply(s, kObexRspBadRequest);
		return;
	}
	if (s->op && (op & 0x7F) != kObexOpPut) AbortOp(s);
	switch (op) {
	case kObexOpConnect: {
		PutScan c;
		memset(&c, 0, sizeof(c));
		if (n < 7 || !Headers(s, p, n, 7, ScanHdr, &c)) {
			LOG(s, "obex: bad CONNECT");
			ReplyConnect(s, kObexRspBadRequest);
			break;
		}
		if (c.target) {
			/* A directed connection: File Transfer or Sync, not Push. */
			LOG(s, "obex: CONNECT for a service (Target) refused");
			ReplyConnect(s, kObexRspUnavailable);
			break;
		}
		s->peerMax = Get16(p + 5);
		if (s->peerMax < kObexMinPacket) s->peerMax = kObexMinPacket;
		s->session = 1;
		LOG(s, "obex: connected (their packets up to %u, ours %u)", s->peerMax, kObexMaxPacket);
		ReplyConnect(s, kObexRspSuccess);
		break;
	}
	case kObexOpDisconnect:
		s->session = 0;
		Reply(s, kObexRspSuccess);
		break;
	case kObexOpAbort:
		Reply(s, kObexRspSuccess);
		break;
	case kObexOpPut:
	case kObexOpPut | kObexFinal:
		HandlePut(s, p, n);
		break;
	case kObexOpGet:
	case kObexOpGet | kObexFinal:
		Reply(s, kObexRspNotFound);
		break;
	default:
		LOG(s, "obex: opcode %02x not implemented", op);
		Reply(s, kObexRspNotImplemented);
		break;
	}
}

void ObexInit(ObexServer *s, const ObexHooks *hooks) {
	memset(s, 0, sizeof(*s));
	s->hooks = *hooks;
	s->peerMax = kObexMinPacket;
}

static void ResetLink(ObexServer *s) {
	AbortOp(s);
	s->session = 0;
	s->peerMax = kObexMinPacket;
	s->rxLen = s->rxNeed = s->skip = 0;
}

void ObexConnected(ObexServer *s) {
	ResetLink(s);
	s->link = 1;
}

void ObexDisconnected(ObexServer *s) {
	if (s->op && s->began) LOG(s, "obex: link closed during \"%s\"", s->name);
	ResetLink(s);
	s->link = 0;
}

void ObexRx(ObexServer *s, const uint8_t *p, uint32_t n) {
	while (n) {
		uint32_t k;
		if (s->skip) {
			k = s->skip < n ? s->skip : n;
			s->skip -= k; p += k; n -= k;
			continue;
		}
		if (s->rxNeed == 0) {
			s->rx[s->rxLen++] = *p++; n--;
			if (s->rxLen < 3) continue;
			s->rxNeed = Get16(s->rx + 1);
			if (s->rxNeed < 3) {
				LOG(s, "obex: packet length %lu", (unsigned long)s->rxNeed);
				s->rxLen = s->rxNeed = 0;
				AbortOp(s);
				Reply(s, kObexRspBadRequest);
				continue;
			}
			if (s->rxNeed > kObexMaxPacket) {
				LOG(s, "obex: packet of %lu bytes, more than we offered", (unsigned long)s->rxNeed);
				s->skip = s->rxNeed - 3;
				s->rxLen = s->rxNeed = 0;
				AbortOp(s);
				Reply(s, kObexRspTooLarge);
				continue;
			}
		} else {
			k = s->rxNeed - s->rxLen;
			if (k > n) k = n;
			memcpy(s->rx + s->rxLen, p, k);
			s->rxLen += k; p += k; n -= k;
		}
		if (s->rxLen == s->rxNeed) {
			uint32_t len = s->rxNeed;
			s->rxLen = s->rxNeed = 0;
			Dispatch(s, s->rx, len);
		}
	}
}

void ObexPoll(ObexServer *s) {
	if (s->pending) TryPending(s);
}

/* ------------------------------------------------------- task level */

static void Fail(ObexServer *s, uint8_t code) {
	s->fileFailed = 1;
	s->errCode = code;
	s->errGen = s->curGen;              /* after the code: the stack reads gen first */
}

int ObexDrain(ObexServer *s) {
	while (s->tail != s->head) {
		uint32_t at = s->tail, len;
		uint8_t h[kRecHdr];
		RingGet(s, at, h, kRecHdr);
		len = (uint32_t)h[2] << 8 | h[3];
		at += kRecHdr;
		switch (h[0]) {
		case kRecBegin: {
			uint8_t b[kBeginMax - kRecHdr];
			char name[kObexNameMax + 1], type[kObexTypeMax + 1];
			uint32_t nl, tl, length;
			uint8_t code;
			RingGet(s, at, b, len);
			if (s->fileOpen && !s->fileFailed && s->hooks.abort) s->hooks.abort(s->hooks.ref);
			s->curGen = Get32(b);
			length = Get32(b + 4);
			nl = b[8]; memcpy(name, b + 9, nl); name[nl] = 0;
			tl = b[9 + nl]; memcpy(type, b + 10 + nl, tl); type[tl] = 0;
			s->fileOpen = 0; s->fileFailed = 0;
			code = s->hooks.begin ? s->hooks.begin(s->hooks.ref, name, length, type) : kObexRspInternal;
			if (code) Fail(s, code);
			else s->fileOpen = 1;
			break;
		}
		case kRecData:
			if (s->fileOpen && !s->fileFailed) {
				uint32_t o = at & (kObexRingSize - 1), first = kObexRingSize - o;
				uint8_t code;
				if (first > len) first = len;
				code = s->hooks.data(s->hooks.ref, s->ring + o, first);
				if (!code && len > first) code = s->hooks.data(s->hooks.ref, s->ring, len - first);
				if (code) {
					if (s->hooks.abort) s->hooks.abort(s->hooks.ref);
					s->fileOpen = 0;
					Fail(s, code);
				}
			}
			break;
		case kRecEnd: {
			uint8_t code = 0;
			if (s->fileOpen && !s->fileFailed) {
				code = s->hooks.end ? s->hooks.end(s->hooks.ref) : 0;
				if (code) {
					if (s->hooks.abort) s->hooks.abort(s->hooks.ref);
					Fail(s, code);
				}
			} else if (s->fileFailed)
				code = s->errCode;
			else
				code = kObexRspInternal;
			s->fileOpen = 0;
			s->doneCode = code;
			s->doneGen = s->curGen;
			break;
		}
		case kRecAbort:
			if (s->fileOpen && !s->fileFailed && s->hooks.abort) s->hooks.abort(s->hooks.ref);
			s->fileOpen = 0;
			break;
		}
		s->tail = at + len;             /* the room is free only now */
	}
	return s->pending != kWaitNone;
}
