/* Host tests for the OBEX Object Push server (src/btobex/obex.c) and the
 * file naming beside it (src/btobex/obexname.c).
 *
 * The byte streams are built here from the IrOBEX 1.2 packet layout
 * (opcode, 2-byte length, headers; header id's top two bits give the
 * encoding: 00 null-terminated UTF-16BE and 01 bytes, both with a 2-byte
 * length that counts the 3-byte header, 10 one byte, 11 four bytes), plus
 * two literal vectors: the spec's CONNECT example and the start of its
 * "PUT jumar.txt" example (IrOBEX 1.2, 3.3.1.9 and 3.3.3.9).
 *
 * The client side is the protocol's: each request waits for its reply.
 * When the server holds a reply (ring full, or the final PUT waiting for
 * the file to be closed), the test does what btd does: ObexDrain at "task
 * level", then ObexPoll at "stack level", until the reply comes.
 */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#include "../src/btobex/obex.c"
#include "../src/btobex/obexname.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

/* For checks made on every call of a fake: silent unless they fail. */
static void check(const char *what, int cond) {
	if (!cond) { printf("FAIL %s\n", what); failures++; }
}

static void eq(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu (0x%lx) want %lu (0x%lx)\n", what, got, got, want, want); failures++; }
}

/* ------------------------------------------------------------ fakes */

static ObexServer gS;

static uint8_t gTx[4096];
static uint32_t gTxLen;
static int gVerbose;

static void FakeSend(void *ref, const uint8_t *p, uint32_t n) {
	(void)ref;
	if (gTxLen + n <= sizeof(gTx)) { memcpy(gTx + gTxLen, p, n); gTxLen += n; }
}

static void FakeLog(const char *fmt, ...) {
	va_list ap;
	if (!gVerbose) return;
	va_start(ap, fmt);
	printf("     log: ");
	vprintf(fmt, ap);
	printf("\n");
	va_end(ap);
}

/* The "disk": the last file begun. */
static struct {
	char name[300], type[80];
	uint32_t length;
	uint8_t data[200000];
	uint32_t got;
	int begun, ended, aborted, open;
	int begins, ends, aborts;
	uint8_t failBegin;          /* begin returns this */
	uint32_t failAfter;         /* data fails once this many bytes are in */
	uint8_t failData;
	uint8_t failEnd;
} gF;

static uint8_t FBegin(void *ref, const char *name, uint32_t length, const char *type) {
	(void)ref;
	check("begin: no file open", !gF.open);
	strcpy(gF.name, name); strcpy(gF.type, type);
	gF.length = length; gF.got = 0;
	gF.begun = 1; gF.ended = gF.aborted = 0;
	gF.begins++;
	if (gF.failBegin) return gF.failBegin;
	gF.open = 1;
	return 0;
}

static uint8_t FData(void *ref, const uint8_t *p, uint32_t n) {
	(void)ref;
	if (!gF.open) { check("data: file open", 0); return kObexRspInternal; }
	if (gF.failData && gF.got + n > gF.failAfter) return gF.failData;
	if (gF.got + n <= sizeof(gF.data)) memcpy(gF.data + gF.got, p, n);
	gF.got += n;
	return 0;
}

static uint8_t FEnd(void *ref) {
	(void)ref;
	check("end: file open", gF.open);
	gF.ends++;
	if (gF.failEnd) return gF.failEnd;       /* still open: abort comes */
	gF.open = 0; gF.ended = 1;
	return 0;
}

static void FAbort(void *ref) {
	(void)ref;
	gF.aborts++;
	gF.open = 0; gF.aborted = 1;
}

static void Reset(void) {
	ObexHooks h;
	memset(&h, 0, sizeof(h));
	h.send = FakeSend; h.log = FakeLog;
	h.begin = FBegin; h.data = FData; h.end = FEnd; h.abort = FAbort;
	ObexInit(&gS, &h);
	ObexConnected(&gS);
	memset(&gF, 0, sizeof(gF));
	gTxLen = 0;
}

/* ---------------------------------------------------------- builders */

typedef struct { uint8_t b[0x10000]; uint32_t n; } Pkt;

static void PktBegin(Pkt *p, uint8_t op) { p->b[0] = op; p->n = 3; }
static void Finish(Pkt *p) { p->b[1] = (uint8_t)(p->n >> 8); p->b[2] = (uint8_t)p->n; }

static void HUnicode(Pkt *p, uint8_t hi, const uint16_t *s) {
	uint32_t k = 0, len, i;
	while (s[k]) k++;
	len = 3 + (k + 1) * 2;
	p->b[p->n] = hi; p->b[p->n + 1] = (uint8_t)(len >> 8); p->b[p->n + 2] = (uint8_t)len;
	for (i = 0; i <= k; i++) { p->b[p->n + 3 + 2 * i] = (uint8_t)(s[i] >> 8); p->b[p->n + 4 + 2 * i] = (uint8_t)s[i]; }
	p->n += len;
}

static void HName(Pkt *p, const char *ascii) {
	uint16_t u[300];
	uint32_t i;
	for (i = 0; ascii[i]; i++) u[i] = (uint8_t)ascii[i];
	u[i] = 0;
	HUnicode(p, kObexHdrName, u);
}

static void HBytes(Pkt *p, uint8_t hi, const void *d, uint32_t n) {
	uint32_t len = 3 + n;
	p->b[p->n] = hi; p->b[p->n + 1] = (uint8_t)(len >> 8); p->b[p->n + 2] = (uint8_t)len;
	memcpy(p->b + p->n + 3, d, n);
	p->n += len;
}

static void HType(Pkt *p, const char *mime) { HBytes(p, kObexHdrType, mime, (uint32_t)strlen(mime) + 1); }

static void H4(Pkt *p, uint8_t hi, uint32_t v) {
	p->b[p->n] = hi;
	p->b[p->n + 1] = (uint8_t)(v >> 24); p->b[p->n + 2] = (uint8_t)(v >> 16);
	p->b[p->n + 3] = (uint8_t)(v >> 8); p->b[p->n + 4] = (uint8_t)v;
	p->n += 5;
}

static void Connect(Pkt *p, uint16_t max) {
	p->b[0] = kObexOpConnect; p->b[3] = 0x10; p->b[4] = 0; p->b[5] = (uint8_t)(max >> 8); p->b[6] = (uint8_t)max;
	p->n = 7;
}

/* A file's bytes, each depending on its position and a seed. */
static uint8_t Pattern(uint32_t i, uint8_t seed) { return (uint8_t)(i * 7 + (i >> 8) * 13 + seed); }

/* -------------------------------------------------------------- client */

/* Feeds a request split into pieces of at most 'chunk' bytes (0: whole),
 * checks no reply comes before its last byte, then waits for the reply as
 * btd would (drain, poll). Returns the response code, 0 if none came. */
static uint8_t Request(const uint8_t *b, uint32_t n, uint32_t chunk) {
	uint32_t at = 0, start = gTxLen;
	int i;
	if (chunk == 0) chunk = n;
	while (at < n) {
		uint32_t k = n - at < chunk ? n - at : chunk;
		if (at > 0 && gTxLen != start) { check("no reply before the whole request", 0); return 0; }
		ObexRx(&gS, b + at, k);
		at += k;
	}
	for (i = 0; i < 100 && gTxLen == start; i++) {
		(void)ObexDrain(&gS);
		ObexPoll(&gS);
	}
	if (gTxLen == start) return 0;
	return gTx[start];
}

static uint8_t SendPkt(const Pkt *p) { return Request(p->b, p->n, 0); }

/* Sends a whole file in PUT packets of at most 'max' bytes; every request
 * split into 'chunk'-byte pieces. Returns the final reply; *bad counts
 * replies to non-final packets that were not Continue. */
static uint8_t PutFile(const char *name, const char *mime, uint32_t len, uint8_t seed, uint32_t max, uint32_t chunk, int *bad) {
	static Pkt p;
	uint32_t sent = 0;
	int first = 1;
	*bad = 0;
	for (;;) {
		uint32_t room, k;
		int final;
		PktBegin(&p, kObexOpPut);
		if (first) {
			if (name) HName(&p, name);
			if (mime) HType(&p, mime);
			H4(&p, kObexHdrLength, len);
			first = 0;
		}
		room = max - p.n - 3;
		k = len - sent < room ? len - sent : room;
		final = sent + k == len;
		p.b[p.n] = final ? kObexHdrEndOfBody : kObexHdrBody;
		p.b[p.n + 1] = (uint8_t)((k + 3) >> 8); p.b[p.n + 2] = (uint8_t)(k + 3);
		{ uint32_t i; for (i = 0; i < k; i++) p.b[p.n + 3 + i] = Pattern(sent + i, seed); }
		p.n += 3 + k;
		sent += k;
		if (final) p.b[0] |= kObexFinal;
		Finish(&p);
		{
			uint8_t r = Request(p.b, p.n, chunk);
			if (final) return r;
			if (r != kObexRspContinue) { (*bad)++; return r; }
		}
	}
}

static int FileIs(uint32_t len, uint8_t seed) {
	uint32_t i;
	if (gF.got != len) return 0;
	for (i = 0; i < len && i < sizeof(gF.data); i++) if (gF.data[i] != Pattern(i, seed)) return 0;
	return 1;
}

/* --------------------------------------------------------------- tests */

static void testConnect(void) {
	static const uint8_t specConnect[] = { 0x80, 0x00, 0x07, 0x10, 0x00, 0x20, 0x00 };
	static Pkt p;
	printf("-- CONNECT\n");
	Reset();
	eq("spec CONNECT: Success", Request(specConnect, sizeof(specConnect), 0), kObexRspSuccess);
	eq("reply is 7 bytes", gTxLen, 7);
	ok("reply: version 1.0, flags 0", gTx[1] == 0 && gTx[2] == 7 && gTx[3] == 0x10 && gTx[4] == 0);
	eq("we offer kObexMaxPacket", (unsigned long)(gTx[5] << 8 | gTx[6]), kObexMaxPacket);
	eq("their max packet kept", gS.peerMax, 0x2000);
	ok("session open", gS.session);

	Reset();
	Connect(&p, 0x0400); Finish(&p);
	eq("CONNECT max 0x400: Success", SendPkt(&p), kObexRspSuccess);
	eq("their max packet 0x400", gS.peerMax, 0x400);

	Reset();
	Connect(&p, 100); Finish(&p);
	eq("CONNECT max 100: Success", SendPkt(&p), kObexRspSuccess);
	eq("their max packet raised to the OBEX minimum", gS.peerMax, 255);

	Reset();
	{ static const uint8_t shortc[] = { 0x80, 0x00, 0x05, 0x10, 0x00 };
	  eq("CONNECT without its fields: Bad Request", Request(shortc, sizeof(shortc), 0), kObexRspBadRequest);
	  eq("its reply still has the CONNECT fields", gTxLen, 7); }

	Reset();
	{ static const uint8_t ftp[16] = { 0xF9, 0xEC, 0x7B, 0xC4, 0x95, 0x3C, 0x11, 0xD2, 0x98, 0x4E, 0x52, 0x54, 0x00, 0xDC, 0x9E, 0x09 };
	  Connect(&p, 0x2000); HBytes(&p, kObexHdrTarget, ftp, 16); Finish(&p);
	  eq("CONNECT to File Transfer (Target): Service Unavailable", SendPkt(&p), kObexRspUnavailable);
	  ok("no session", !gS.session); }

	Reset();
	Connect(&p, 0x2000); H4(&p, kObexHdrConnId, 1); Finish(&p);
	eq("CONNECT with other headers: Success", SendPkt(&p), kObexRspSuccess);

	PktBegin(&p, kObexOpDisconnect); Finish(&p);
	eq("DISCONNECT: Success", SendPkt(&p), kObexRspSuccess);
	eq("DISCONNECT reply is 3 bytes", gTxLen - 7, 3);
	ok("session closed", !gS.session);
}

static void testSinglePut(void) {
	static Pkt p;
	printf("-- single-packet PUT\n");
	Reset();
	Connect(&p, 0x2000); Finish(&p); (void)SendPkt(&p);
	PktBegin(&p, kObexOpPut | kObexFinal);
	HName(&p, "hello.txt"); HType(&p, "text/plain"); H4(&p, kObexHdrLength, 5);
	HBytes(&p, kObexHdrEndOfBody, "hello", 5);
	Finish(&p);
	eq("PUT final: Success", SendPkt(&p), kObexRspSuccess);
	ok("name", strcmp(gF.name, "hello.txt") == 0);
	ok("type", strcmp(gF.type, "text/plain") == 0);
	eq("length", gF.length, 5);
	ok("contents", gF.got == 5 && memcmp(gF.data, "hello", 5) == 0);
	ok("ended, not aborted", gF.ended && !gF.aborted);
	eq("one file counted", gS.files, 1);
	ok("server idle again", gS.op == 0 && gS.pending == 0);

	/* No Length, no Type, Body then an empty End-of-Body in the same packet. */
	PktBegin(&p, kObexOpPut | kObexFinal);
	HName(&p, "b.bin");
	HBytes(&p, kObexHdrBody, "abc", 3);
	HBytes(&p, kObexHdrBody, "de", 2);
	HBytes(&p, kObexHdrEndOfBody, "", 0);
	Finish(&p);
	eq("PUT with two Bodies and empty End-of-Body: Success", SendPkt(&p), kObexRspSuccess);
	ok("contents joined", gF.got == 5 && memcmp(gF.data, "abcde", 5) == 0);
	eq("unknown length", gF.length, 0xFFFFFFFFUL);
	ok("no type", gF.type[0] == 0);

	/* Empty file. */
	PktBegin(&p, kObexOpPut | kObexFinal);
	HName(&p, "empty"); HBytes(&p, kObexHdrEndOfBody, "", 0); Finish(&p);
	eq("empty file: Success", SendPkt(&p), kObexRspSuccess);
	ok("empty file made", gF.ended && gF.got == 0 && strcmp(gF.name, "empty") == 0);

	/* PUT without CONNECT (some old phones): still taken. */
	Reset();
	PktBegin(&p, kObexOpPut | kObexFinal);
	HName(&p, "x"); HBytes(&p, kObexHdrEndOfBody, "1", 1); Finish(&p);
	eq("PUT without CONNECT: Success", SendPkt(&p), kObexRspSuccess);

	/* Delete (final PUT, no body). */
	PktBegin(&p, kObexOpPut | kObexFinal);
	HName(&p, "x"); Finish(&p);
	eq("PUT without body (delete): Forbidden", SendPkt(&p), kObexRspForbidden);
	eq("no file begun for it", gF.begins, 1);
}

static void testSpecPut(void) {
	/* IrOBEX 1.2 3.3.3.9: PUT, Name "jumar.txt", Length 0x1000, Body
	 * header 0x0403 long (here the body is its 0x400 bytes and a final
	 * empty End-of-Body follows). */
	static const uint8_t head[] = {
		0x02, 0x04, 0x22,
		0x01, 0x00, 0x17, 0x00, 0x4A, 0x00, 0x55, 0x00, 0x4D, 0x00, 0x41, 0x00, 0x52, 0x00, 0x2E,
		0x00, 0x54, 0x00, 0x58, 0x00, 0x54, 0x00, 0x00,
		0xC3, 0x00, 0x00, 0x10, 0x00,
		0x48, 0x04, 0x03,
	};
	static uint8_t pkt[0x422];
	static const uint8_t fin[] = { 0x82, 0x00, 0x06, 0x49, 0x00, 0x03 };
	uint32_t i;
	printf("-- the spec's PUT\n");
	Reset();
	memcpy(pkt, head, sizeof(head));
	for (i = sizeof(head); i < sizeof(pkt); i++) pkt[i] = Pattern(i - sizeof(head), 3);
	eq("first packet (0x422 bytes): Continue", Request(pkt, sizeof(pkt), 0), kObexRspContinue);
	eq("final: Success", Request(fin, sizeof(fin), 0), kObexRspSuccess);
	ok("name JUMAR.TXT", strcmp(gF.name, "JUMAR.TXT") == 0);
	eq("length 0x1000", gF.length, 0x1000);
	ok("0x400 bytes of body", FileIs(0x400, 3));
}

static void testMultiPut(void) {
	int bad;
	uint8_t r;
	static Pkt p;
	printf("-- multi-packet PUT\n");
	Reset();
	Connect(&p, 0x2000); Finish(&p); (void)SendPkt(&p);
	r = PutFile("photo.jpg", "image/jpeg", 100000, 9, kObexMaxPacket, 0, &bad);
	eq("100000 bytes in 8 KB packets: Success", r, kObexRspSuccess);
	eq("every packet before the last: Continue", bad, 0);
	ok("contents", FileIs(100000, 9));
	ok("name", strcmp(gF.name, "photo.jpg") == 0);
	eq("one begin", gF.begins, 1);

	r = PutFile("small.vcf", "text/x-vcard", 3000, 4, 255, 0, &bad);
	eq("3000 bytes in 255-byte packets: Success", r, kObexRspSuccess);
	ok("contents", FileIs(3000, 4));
	eq("two files", gS.files, 2);

	/* Headers alone in the first packet, the body after. */
	PktBegin(&p, kObexOpPut); HName(&p, "late.txt"); H4(&p, kObexHdrLength, 4); Finish(&p);
	eq("headers-only first packet: Continue", SendPkt(&p), kObexRspContinue);
	PktBegin(&p, kObexOpPut); HBytes(&p, kObexHdrBody, "ab", 2); Finish(&p);
	eq("body: Continue", SendPkt(&p), kObexRspContinue);
	PktBegin(&p, kObexOpPut | kObexFinal); HBytes(&p, kObexHdrEndOfBody, "cd", 2); Finish(&p);
	eq("end of body: Success", SendPkt(&p), kObexRspSuccess);
	ok("late.txt = abcd", strcmp(gF.name, "late.txt") == 0 && gF.got == 4 && memcmp(gF.data, "abcd", 4) == 0);
}

static void testSplits(void) {
	uint32_t chunk;
	int allOk = 1, bad;
	printf("-- requests split at every byte boundary\n");
	/* Every chunk size from 1 byte up: each request arrives in pieces of
	 * that size, so every packet is split at every boundary that size
	 * produces; sizes 1..600 cover each split point of the headers. */
	for (chunk = 1; chunk <= 600 && allOk; chunk++) {
		static Pkt p;
		uint8_t r;
		Reset();
		Connect(&p, 0x2000); Finish(&p);
		if (Request(p.b, p.n, chunk) != kObexRspSuccess) { allOk = 0; break; }
		r = PutFile("split.dat", "application/octet-stream", 1500, (uint8_t)chunk, 600, chunk, &bad);
		if (r != kObexRspSuccess || bad || !FileIs(1500, (uint8_t)chunk) || strcmp(gF.name, "split.dat") != 0) {
			printf("     chunk %u: reply %02x bad %d got %u\n", chunk, r, bad, gF.got);
			allOk = 0;
		}
		PktBegin(&p, kObexOpDisconnect); Finish(&p);
		if (Request(p.b, p.n, chunk) != kObexRspSuccess) allOk = 0;
	}
	ok("chunk sizes 1..600: every file whole, every reply right", allOk);

	/* Each split point of one packet, as two pieces. */
	{
		static Pkt p;
		uint32_t k;
		int good = 1;
		PktBegin(&p, kObexOpPut | kObexFinal);
		HName(&p, "two.txt"); HType(&p, "text/plain"); H4(&p, kObexHdrLength, 10);
		HBytes(&p, kObexHdrEndOfBody, "0123456789", 10);
		Finish(&p);
		for (k = 1; k < p.n; k++) {
			uint32_t start;
			Reset();
			start = gTxLen;
			ObexRx(&gS, p.b, k);
			if (gTxLen != start || gF.begins) good = 0;
			ObexRx(&gS, p.b + k, p.n - k);
			(void)ObexDrain(&gS); ObexPoll(&gS);
			if (gTxLen != start + 3 || gTx[start] != kObexRspSuccess || gF.got != 10 ||
			    memcmp(gF.data, "0123456789", 10) || strcmp(gF.name, "two.txt")) good = 0;
		}
		ok("one packet in two pieces, at each of its split points", good);
	}

	/* Several packets in one call: CONNECT, PUT, DISCONNECT joined, the
	 * file small enough to be closed... no: the PUT's reply waits for the
	 * drain, so a sender that sends DISCONNECT without waiting aborts it
	 * -- the protocol's order. Joined where replies are immediate: */
	{
		static Pkt a, b;
		static uint8_t both[0x200];
		Reset();
		Connect(&a, 0x2000); Finish(&a);
		PktBegin(&b, kObexOpPut); HName(&b, "j.txt"); HBytes(&b, kObexHdrBody, "xy", 2); Finish(&b);
		memcpy(both, a.b, a.n); memcpy(both + a.n, b.b, b.n);
		ObexRx(&gS, both, a.n + b.n);
		eq("CONNECT + PUT in one call: two replies", gTxLen, 10);
		ok("Success then Continue", gTx[0] == kObexRspSuccess && gTx[7] == kObexRspContinue);
		PktBegin(&b, kObexOpPut | kObexFinal); HBytes(&b, kObexHdrEndOfBody, "z", 1); Finish(&b);
		eq("and the rest: Success", SendPkt(&b), kObexRspSuccess);
		ok("j.txt = xyz", gF.got == 3 && memcmp(gF.data, "xyz", 3) == 0);
	}
}

static void testAbort(void) {
	static Pkt p;
	printf("-- ABORT\n");
	Reset();
	Connect(&p, 0x2000); Finish(&p); (void)SendPkt(&p);
	PktBegin(&p, kObexOpPut); HName(&p, "gone.jpg"); HBytes(&p, kObexHdrBody, "partial", 7); Finish(&p);
	eq("first packet: Continue", SendPkt(&p), kObexRspContinue);
	PktBegin(&p, kObexOpAbort); Finish(&p);
	eq("ABORT: Success", SendPkt(&p), kObexRspSuccess);
	(void)ObexDrain(&gS);
	ok("file aborted (deleted), not ended", gF.aborted && !gF.ended && gF.aborts == 1);
	ok("server idle", gS.op == 0 && gS.pending == 0);
	{ int bad; uint8_t r = PutFile("next.txt", "text/plain", 20000, 1, 0x2000, 0, &bad);
	  eq("the next file after it: Success", r, kObexRspSuccess);
	  ok("next file whole", FileIs(20000, 1) && strcmp(gF.name, "next.txt") == 0); }

	/* ABORT with no PUT going. */
	PktBegin(&p, kObexOpAbort); Finish(&p);
	eq("ABORT while idle: Success", SendPkt(&p), kObexRspSuccess);

	/* ABORT sent while our reply is held (the ring is full: no drain). */
	Reset();
	{
		static Pkt q;
		uint32_t i, sent = 0, start;
		int held = 0;
		for (i = 0; i < 10 && !held; i++) {
			PktBegin(&q, kObexOpPut);
			if (i == 0) HName(&q, "held.bin");
			{ uint32_t k = 0x2000 - q.n - 3, j;
			  q.b[q.n] = kObexHdrBody; q.b[q.n + 1] = (uint8_t)((k + 3) >> 8); q.b[q.n + 2] = (uint8_t)(k + 3);
			  for (j = 0; j < k; j++) q.b[q.n + 3 + j] = Pattern(sent + j, 5);
			  q.n += 3 + k; sent += k; }
			Finish(&q);
			start = gTxLen;
			ObexRx(&gS, q.b, q.n);         /* no drain: the ring fills */
			if (gTxLen == start) held = 1;
			else if (gTx[start] != kObexRspContinue) break;
		}
		ok("the server holds its reply when the ring is full", held);
		PktBegin(&q, kObexOpAbort); Finish(&q);
		start = gTxLen;
		ObexRx(&gS, q.b, q.n);
		eq("ABORT while held: one reply", gTxLen - start, 3);
		eq("it is Success", gTx[start], kObexRspSuccess);
		(void)ObexDrain(&gS); ObexPoll(&gS);
		eq("and no other reply after the drain", gTxLen - start, 3);
		ok("file aborted", gF.aborted && !gF.ended);
	}

	/* Link lost in the middle of a file. */
	Reset();
	PktBegin(&p, kObexOpPut); HName(&p, "cut.jpg"); HBytes(&p, kObexHdrBody, "abc", 3); Finish(&p);
	eq("first packet: Continue", SendPkt(&p), kObexRspContinue);
	ObexDisconnected(&gS);
	(void)ObexDrain(&gS);
	ok("link lost: file aborted", gF.aborted && !gF.ended);
	{ uint32_t before = gTxLen; ObexPoll(&gS); eq("no reply on a closed link", gTxLen - before, 0); }
}

static void testFlowControl(void) {
	static Pkt p;
	uint32_t sent = 0, start, i;
	int continues = 0, held = 0;
	printf("-- flow control\n");
	Reset();
	for (i = 0; i < 20; i++) {
		int final = i == 19;
		uint32_t k, j;
		PktBegin(&p, final ? kObexOpPut | kObexFinal : kObexOpPut);
		if (i == 0) { HName(&p, "flow.bin"); H4(&p, kObexHdrLength, 0); }
		k = 0x2000 - p.n - 3;
		p.b[p.n] = final ? kObexHdrEndOfBody : kObexHdrBody;
		p.b[p.n + 1] = (uint8_t)((k + 3) >> 8); p.b[p.n + 2] = (uint8_t)(k + 3);
		for (j = 0; j < k; j++) p.b[p.n + 3 + j] = Pattern(sent + j, 6);
		p.n += 3 + k; sent += k;
		Finish(&p);
		start = gTxLen;
		ObexRx(&gS, p.b, p.n);
		if (gTxLen == start) {
			int polls = 0;
			held++;
			/* What btd does: task level drains, then stack level polls. */
			while (gTxLen == start && polls++ < 10) { if (ObexDrain(&gS)) ObexPoll(&gS); }
		}
		if (gTxLen == start) break;
		if (!final && gTx[start] == kObexRspContinue) continues++;
		if (final) eq("final: Success", gTx[start], kObexRspSuccess);
	}
	eq("19 Continues", continues, 19);
	ok("some replies were held until a drain", held >= 2);
	ok("no byte lost", FileIs(sent, 6));
	ok("ring empty at the end", gS.head == gS.tail);
}

static void testErrors(void) {
	static Pkt p;
	uint32_t start;
	int bad;
	uint8_t r;
	printf("-- errors\n");
	Reset();
	Connect(&p, 0x2000); Finish(&p); (void)SendPkt(&p);

	PktBegin(&p, 0x86); Finish(&p);
	eq("ACTION (unknown here): Not Implemented", SendPkt(&p), kObexRspNotImplemented);
	PktBegin(&p, 0x10); Finish(&p);
	eq("opcode 0x10: Not Implemented", SendPkt(&p), kObexRspNotImplemented);
	PktBegin(&p, kObexOpSetPath); p.b[3] = 0; p.b[4] = 0; p.n = 5; Finish(&p);
	eq("SETPATH: Not Implemented", SendPkt(&p), kObexRspNotImplemented);
	PktBegin(&p, kObexOpGet | kObexFinal); HType(&p, "text/x-vcard"); Finish(&p);
	eq("GET (default vCard): Not Found", SendPkt(&p), kObexRspNotFound);

	/* Oversize: a packet longer than we offered, then a good one. */
	{
		static uint8_t big[0x3000];
		uint32_t i;
		big[0] = kObexOpPut | kObexFinal; big[1] = 0x30; big[2] = 0x00;
		for (i = 3; i < sizeof(big); i++) big[i] = 0x82;   /* looks like opcodes: must be skipped */
		start = gTxLen;
		ObexRx(&gS, big, 100);
		eq("oversize packet: Request Entity Too Large at once", gTx[start], kObexRspTooLarge);
		ObexRx(&gS, big + 100, sizeof(big) - 100);
		eq("its body skipped, no more replies", gTxLen - start, 3);
		PktBegin(&p, kObexOpPut | kObexFinal); HName(&p, "after.txt"); HBytes(&p, kObexHdrEndOfBody, "ok", 2); Finish(&p);
		eq("next packet: Success", SendPkt(&p), kObexRspSuccess);
		ok("after.txt", strcmp(gF.name, "after.txt") == 0 && gF.got == 2);
	}

	/* Bad lengths. */
	{ static const uint8_t two[] = { 0x82, 0x00, 0x02 };
	  eq("packet length 2: Bad Request", Request(two, 3, 0), kObexRspBadRequest); }
	PktBegin(&p, kObexOpPut | kObexFinal); HName(&p, "x"); p.b[p.n] = kObexHdrEndOfBody; p.b[p.n + 1] = 0; p.b[p.n + 2] = 9; p.n += 3; Finish(&p);
	eq("header running past the packet: Bad Request", SendPkt(&p), kObexRspBadRequest);
	PktBegin(&p, kObexOpPut | kObexFinal); HName(&p, "x"); p.b[p.n++] = kObexHdrLength; p.b[p.n++] = 0; Finish(&p);
	eq("truncated 4-byte header: Bad Request", SendPkt(&p), kObexRspBadRequest);
	eq("no file begun for bad packets", gF.begins, 1);

	/* A request before our reply. */
	Reset();
	{
		static Pkt a;
		PktBegin(&a, kObexOpPut | kObexFinal); HName(&a, "q.txt"); HBytes(&a, kObexHdrEndOfBody, "q", 1); Finish(&a);
		start = gTxLen;
		ObexRx(&gS, a.b, a.n);          /* reply held: the file is not closed yet */
		eq("final PUT: reply held until the file is closed", gTxLen - start, 0);
		PktBegin(&a, kObexOpGet | kObexFinal); Finish(&a);
		ObexRx(&gS, a.b, a.n);
		eq("GET before that reply: Bad Request", gTx[start], kObexRspBadRequest);
		(void)ObexDrain(&gS); ObexPoll(&gS);
		eq("only that reply", gTxLen - start, 3);
	}

	/* The disk fills in the middle. */
	Reset();
	gF.failData = kObexRspDatabaseFull; gF.failAfter = 30000;
	r = PutFile("full.mov", "video/quicktime", 100000, 2, 0x2000, 0, &bad);
	eq("disk full: the sender is told Database Full", r, kObexRspDatabaseFull);
	ok("partial file deleted", gF.aborted && !gF.ended && gF.aborts == 1);
	ok("server idle", gS.op == 0 && gS.pending == 0);
	(void)ObexDrain(&gS);
	eq("abort called once, even after the drain", gF.aborts, 1);
	gF.failData = 0;
	r = PutFile("fine.txt", NULL, 50, 2, 0x2000, 0, &bad);
	eq("the next file: Success", r, kObexRspSuccess);

	/* The file cannot be made. */
	Reset();
	gF.failBegin = kObexRspForbidden;
	r = PutFile("locked.txt", NULL, 50, 2, 0x2000, 0, &bad);
	eq("begin fails on a one-packet file: its error", r, kObexRspForbidden);
	eq("no abort for a file never made", gF.aborts, 0);
	r = PutFile("locked2.txt", NULL, 30000, 2, 0x2000, 0, &bad);
	eq("begin fails on a long file: its error", r, kObexRspForbidden);
	ok("(at a Continue or the end)", 1);

	/* Closing fails. */
	Reset();
	gF.failEnd = kObexRspInternal;
	r = PutFile("close.txt", NULL, 10, 2, 0x2000, 0, &bad);
	eq("close fails: Internal Server Error", r, kObexRspInternal);
	ok("and the file is deleted", gF.aborts == 1);
}

static void testNames(void) {
	char out[64];
	static const uint8_t cafe[] = { 0x00, 'c', 0x00, 'a', 0x00, 'f', 0x00, 'e', 0x03, 0x01, 0x00, '.', 0x00, 'j', 0x00, 'p', 0x00, 'g', 0x00, 0x00 };
	static const uint8_t cafe2[] = { 0x00, 'c', 0x00, 'a', 0x00, 'f', 0x00, 0xE9, 0x00, 0x00 };
	static const uint8_t emoji[] = { 0xD8, 0x3D, 0xDE, 0x00, 0x00, 'a', 0x00, 0x00 };
	static const uint8_t cjk[] = { 0x65, 0xE5, 0x67, 0x2C, 0x00, '.', 0x00, 't', 0x00, 'x', 0x00, 't', 0x00, 0x00 };
	static const uint8_t mark[] = { 0x00, 'x', 0x03, 0x31, 0x20, 0xAC, 0x00, 0x00 };
	static const uint8_t lone[] = { 0x03, 0x01, 0x00, 'a', 0x00, 0x00 };
	unsigned char h[32];
	uint32_t t, c;
	printf("-- names\n");
	ObexUtf16ToRoman(cafe, sizeof(cafe), out, sizeof(out));
	ok("decomposed e + acute -> Roman 0x8E", strcmp(out, "caf\x8E.jpg") == 0);
	ObexUtf16ToRoman(cafe2, sizeof(cafe2), out, sizeof(out));
	ok("precomposed U+00E9 -> Roman 0x8E", strcmp(out, "caf\x8E") == 0);
	ObexUtf16ToRoman(emoji, sizeof(emoji), out, sizeof(out));
	ok("surrogate pair -> one '?'", strcmp(out, "?a") == 0);
	ObexUtf16ToRoman(cjk, sizeof(cjk), out, sizeof(out));
	ok("characters Roman lacks -> '?'", strcmp(out, "??.txt") == 0);
	ObexUtf16ToRoman(mark, sizeof(mark), out, sizeof(out));
	ok("mark with no composition dropped; euro -> 0xDB", strcmp(out, "x\xDB") == 0);
	ObexUtf16ToRoman(lone, sizeof(lone), out, sizeof(out));
	ok("leading mark dropped", strcmp(out, "a") == 0);
	ObexUtf16ToRoman(cjk, sizeof(cjk), out, 4);
	ok("cut at the buffer", strcmp(out, "??.") == 0);
	ObexUtf16ToRoman(cafe, 7, out, sizeof(out));
	ok("odd byte count: the last half unit ignored", strcmp(out, "caf") == 0);

#define HFS(name, mime, dup, want) do { ObexHfsName(name, mime, dup, h); \
	if (h[0] == strlen(want) && memcmp(h + 1, want, h[0]) == 0) printf("ok   hfs \"%s\" %u -> \"%s\"\n", name ? name : "(null)", dup, want); \
	else { printf("FAIL hfs \"%s\" %u -> \"%.*s\", want \"%s\"\n", name ? name : "(null)", dup, h[0], h + 1, want); failures++; } } while (0)
	HFS("photo.jpg", NULL, 0, "photo.jpg");
	HFS("photo.jpg", NULL, 1, "photo 1.jpg");
	HFS("photo.jpg", NULL, 12, "photo 12.jpg");
	HFS("a:b:c.txt", NULL, 0, "abc.txt");
	HFS(".hidden", NULL, 0, "hidden");
	HFS("..x.jpg", NULL, 0, "x.jpg");
	HFS("tab\there", NULL, 0, "tabhere");
	HFS("", "image/jpeg", 0, "Untitled.jpg");
	HFS(NULL, NULL, 0, "Untitled");
	HFS(":::", "text/x-vcard", 2, "Untitled 2.vcf");
	HFS("A very long file name from a phone.jpeg", NULL, 0, "A very long file name from.jpeg");
	HFS("A very long file name from a phone.jpeg", NULL, 3, "A very long file name fr 3.jpeg");
	HFS("IMG_20261217_123456_HDR_portrait.jpg", NULL, 0, "IMG_20261217_123456_HDR_por.jpg");
	HFS("a name with a long extension.verylongextension", NULL, 0, "a name with a long extension.ve");
	HFS("no extension at all but quite long indeed", NULL, 1, "no extension at all but quite 1");
	HFS("short is ok .jpg", NULL, 0, "short is ok .jpg");
	HFS("abcdefghijklmnopqrstuvwxyz zzzz.jpg", NULL, 0, "abcdefghijklmnopqrstuvwxyz.jpg");
	HFS("thirty one characters exactly.x", NULL, 0, "thirty one characters exactly.x");
	HFS("thirty one characters exact .xy", NULL, 1, "thirty one characters exac 1.xy");

	ok("JPG by extension, any case", ObexBuiltinType("IMG.JPG", NULL, &t, &c) && t == FOUR('J','P','E','G') && c == FOUR('o','g','l','e'));
	ok("vcf by extension", ObexBuiltinType("card.vcf", "", &t, &c) && t == FOUR('T','E','X','T') && c == FOUR('t','t','x','t'));
	ok("by MIME when no extension", ObexBuiltinType("photo", "image/png", &t, &c) && t == FOUR('P','N','G','f'));
	ok("any text/ type is TEXT", ObexBuiltinType("note", "text/x-something", &t, &c) && t == FOUR('T','E','X','T'));
	ok("extension first, then MIME", ObexBuiltinType("a.mp3", "image/png", &t, &c) && t == FOUR('M','P','G','3'));
	ok("unknown: 0 and ????", !ObexBuiltinType("a.xyz", "application/x-unknown", &t, &c) && t == FOUR('?','?','?','?') && c == t);
}

int main(int argc, char **argv) {
	gVerbose = argc > 1 && strcmp(argv[1], "-v") == 0;
	testConnect();
	testSinglePut();
	testSpecPut();
	testMultiPut();
	testSplits();
	testAbort();
	testFlowControl();
	testErrors();
	testNames();
	if (failures) { printf("%d FAILED\n", failures); return 1; }
	printf("test_obex: all passed\n");
	return 0;
}
