/* Host tests for the Bluetooth serial port's shared block: the byte rings
 * (src/btserial/btsring.c) and the Bluetooth host's half (btd_side.c).
 *
 * The rings are crossed by two execution levels on the Mac -- btd's receive
 * path and the driver's pump -- so beyond the arithmetic (empty, full,
 * wraparound, the 2^32 index wrap) the property that matters is that a
 * producer and a consumer running at the same time never lose, repeat or
 * reorder a byte. That is tested with two real threads on the host, which is
 * a harsher test than the Mac's one processor: the host is multi-core and,
 * on Apple silicon, weakly ordered like the PowerPC, so a missing barrier
 * shows up as a corrupted stream rather than passing by luck.
 *
 * btd_side.c is compiled against shims for Gestalt and the Memory Manager
 * (test/btsshim) and driven the way btd and the drivers would drive it. */

#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "../src/btserial/btsring.c"
#include "../src/btserial/btd_side.c"

long gShimGestaltValue;
int gShimGestaltSet;

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eq(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

/* A ring with its bytes right after it, as in BtSerial. */
typedef struct TestRing {
	BtsRing r;
	uint8_t data[16];
	uint8_t guard[16];       /* must never be written */
} TestRing;

static void initTest(TestRing *t) {
	memset(t, 0, sizeof *t);
	memset(t->guard, 0xA5, sizeof t->guard);
	BtsRingInit(&t->r, 16, (uint32_t)(t->data - (uint8_t *)&t->r));
}

static int guardIntact(const TestRing *t) {
	unsigned i;
	for (i = 0; i < sizeof t->guard; i++) if (t->guard[i] != 0xA5) return 0;
	return 1;
}

static void testInit(void) {
	BtsRing r;
	ok("init refuses size 0", !BtsRingInit(&r, 0, 0));
	ok("init refuses size 12", !BtsRingInit(&r, 12, 0));
	ok("init takes size 16", BtsRingInit(&r, 16, 0));
}

static void testEmptyFull(void) {
	TestRing t;
	uint8_t in[32], out[32];
	unsigned i;
	for (i = 0; i < sizeof in; i++) in[i] = (uint8_t)(i + 1);
	initTest(&t);

	eq("empty: count", BtsRingCount(&t.r), 0);
	eq("empty: space", BtsRingSpace(&t.r), 16);
	eq("empty: get takes nothing", BtsRingGet(&t.r, out, 4), 0);
	eq("empty: get moved no index", t.r.tail, 0);

	eq("put 10", BtsRingPut(&t.r, in, 10), 10);
	eq("count 10", BtsRingCount(&t.r), 10);
	eq("put 10 more takes only 6 (full)", BtsRingPut(&t.r, in + 10, 10), 6);
	eq("full: count is the whole size", BtsRingCount(&t.r), 16);
	eq("full: space 0", BtsRingSpace(&t.r), 0);
	eq("full: put takes nothing", BtsRingPut(&t.r, in, 1), 0);
	ok("full: nothing written past the data", guardIntact(&t));

	memset(out, 0, sizeof out);
	eq("get all 16", BtsRingGet(&t.r, out, 32), 16);
	ok("bytes come out as they went in", memcmp(out, in, 16) == 0);
	eq("empty again", BtsRingCount(&t.r), 0);
	eq("zero-length put", BtsRingPut(&t.r, in, 0), 0);
	eq("zero-length get", BtsRingGet(&t.r, out, 0), 0);
}

static void testWraparound(void) {
	TestRing t;
	uint8_t in[16], out[16];
	unsigned i, round, good = 1;
	initTest(&t);
	/* Offset the indices so every put and get below straddles the end. */
	eq("prime 11", BtsRingPut(&t.r, in, 11), 11);
	eq("drain 11", BtsRingGet(&t.r, out, 11), 11);
	for (round = 0; round < 40; round++) {
		uint32_t n = 3 + round % 13;           /* 3..15 bytes */
		for (i = 0; i < n; i++) in[i] = (uint8_t)(round * 31 + i);
		if (BtsRingPut(&t.r, in, n) != n) good = 0;
		memset(out, 0, sizeof out);
		if (BtsRingGet(&t.r, out, n) != n) good = 0;
		if (memcmp(in, out, n) != 0) good = 0;
	}
	ok("40 rounds across the end of the buffer, bytes intact", good);
	ok("wraparound wrote nothing past the data", guardIntact(&t));

	/* A put split across the end, read back in pieces. */
	initTest(&t);
	BtsRingPut(&t.r, in, 14);
	BtsRingGet(&t.r, out, 14);                 /* head = tail = 14 */
	for (i = 0; i < 10; i++) in[i] = (uint8_t)(0x40 + i);
	eq("put 10 at offset 14 (2 then 8)", BtsRingPut(&t.r, in, 10), 10);
	ok("first two bytes at the end", t.data[14] == 0x40 && t.data[15] == 0x41);
	ok("the rest at the start", t.data[0] == 0x42 && t.data[7] == 0x49);
	eq("get 1", BtsRingGet(&t.r, out, 1), 1);
	eq("get 9", BtsRingGet(&t.r, out + 1, 9), 9);
	ok("split read reassembles", memcmp(in, out, 10) == 0);
}

static void testIndexWrap(void) {
	TestRing t;
	uint8_t in[16], out[16];
	unsigned i;
	initTest(&t);
	/* The indices run free; take them across 2^32. */
	t.r.head = t.r.tail = 0xFFFFFFF8u;
	for (i = 0; i < 16; i++) in[i] = (uint8_t)(0x80 + i);
	eq("put 16 across the 2^32 wrap", BtsRingPut(&t.r, in, 16), 16);
	eq("head wrapped", t.r.head, 8);
	eq("count is right across the wrap", BtsRingCount(&t.r), 16);
	eq("full across the wrap", BtsRingPut(&t.r, in, 1), 0);
	eq("get 16 across the wrap", BtsRingGet(&t.r, out, 16), 16);
	ok("bytes intact across the wrap", memcmp(in, out, 16) == 0);
	eq("empty, tail wrapped too", t.r.tail, 8);
}

static void testDiscardAndCorrupt(void) {
	TestRing t;
	uint8_t in[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, out[8];
	initTest(&t);
	BtsRingPut(&t.r, in, 8);
	eq("discard drops what was waiting", BtsRingDiscard(&t.r), 8);
	eq("discard: empty", BtsRingCount(&t.r), 0);
	eq("discard moved only tail", t.r.head, 8);
	/* A ring whose indices are nonsense must not be read or written past. */
	t.r.head = 1000;
	t.r.tail = 0;
	eq("corrupt: count clamps to size", BtsRingCount(&t.r), 16);
	eq("corrupt: put takes nothing", BtsRingPut(&t.r, in, 8), 0);
	ok("corrupt: guard intact", guardIntact(&t));
	(void)out;
}

/* ---- producer and consumer at the same time ---------------------------- */

enum { kStreamBytes = 4 * 1024 * 1024 };

typedef struct Stream {
	BtsRing r;
	uint8_t data[64];                         /* small: forces constant wrapping */
	volatile int errors;
	volatile uint32_t got;
} Stream;

static Stream gStream;

static uint8_t streamByte(uint32_t i) { return (uint8_t)(i * 7 + (i >> 8)); }

static void *producer(void *arg) {
	uint32_t sent = 0, seed = 12345;
	uint8_t buf[50];
	(void)arg;
	while (sent < kStreamBytes) {
		uint32_t n, i, put;
		seed = seed * 1103515245u + 12345u;
		n = 1 + (seed >> 16) % 50;
		if (n > kStreamBytes - sent) n = kStreamBytes - sent;
		for (i = 0; i < n; i++) buf[i] = streamByte(sent + i);
		put = BtsRingPut(&gStream.r, buf, n);
		sent += put;                          /* the rest goes next time */
	}
	return NULL;
}

static void *consumer(void *arg) {
	uint32_t got = 0, seed = 999;
	uint8_t buf[50];
	(void)arg;
	while (got < kStreamBytes) {
		uint32_t n, i, took;
		seed = seed * 1103515245u + 12345u;
		n = 1 + (seed >> 16) % 50;
		took = BtsRingGet(&gStream.r, buf, n);
		for (i = 0; i < took; i++)
			if (buf[i] != streamByte(got + i)) gStream.errors++;
		got += took;
	}
	gStream.got = got;
	return NULL;
}

static void testConcurrent(void) {
	pthread_t p, c;
	memset(&gStream, 0, sizeof gStream);
	BtsRingInit(&gStream.r, sizeof gStream.data,
	            (uint32_t)(gStream.data - (uint8_t *)&gStream.r));
	pthread_create(&c, NULL, consumer, NULL);
	pthread_create(&p, NULL, producer, NULL);
	pthread_join(p, NULL);
	pthread_join(c, NULL);
	eq("two threads: every byte arrived", gStream.got, kStreamBytes);
	eq("two threads: none lost, repeated or reordered", (unsigned long)gStream.errors, 0);
}

/* ---- btd's half ---------------------------------------------------------- */

static int gHostKicks, gInKicks, gOutKicks;
static void hostKick(void *ctx) { (void)ctx; gHostKicks++; }
static void inKick(void *ctx) { (void)ctx; gInKicks++; }
static void outKick(void *ctx) { (void)ctx; gOutKicks++; }

/* What a driver's open does to the block (driver.c DoOpen), without one. */
static void driverOpens(BtSerial *s) {
	s->inCtx = NULL; s->inKick = inKick;
	s->outCtx = NULL; s->outKick = outKick;
	s->inOpen = s->outOpen = 1;
	s->dtr = 1;
}

static void testBtdSide(void) {
	BtSerial *s;
	uint8_t buf[64], msg[5] = { 'h', 'e', 'l', 'l', 'o' };
	uint32_t i;

	ok("before attach: no link wanted", !BtSerialWantsLink());
	eq("before attach: rx takes nothing", BtSerialRx(msg, 5), 0);
	ok("attach makes the block when the extension has not", BtSerialAttach(hostKick, NULL));
	s = (BtSerial *)gShimGestaltValue;
	ok("block published and valid", gShimGestaltSet && BtSerialValid(s));
	ok("the block the host uses is the published one", BtSerialShared() == s);
	ok("host kick installed", s->hostKick == hostKick && s->hostPresent);
	ok("no port without the extension", !BtSerialPortInstalled());

	driverOpens(s);
	ok("open with DTR: link wanted", BtSerialWantsLink());
	s->dtr = 0;
	ok("DTR negated: no link wanted", !BtSerialWantsLink());
	s->dtr = 1;

	gInKicks = gOutKicks = 0;
	BtSerialSetConnected(1);
	ok("connected", s->connected == 1 && s->connects == 1);
	ok("connecting kicks both drivers", gInKicks == 1 && gOutKicks == 1);
	BtSerialSetConnected(1);
	ok("no kick for no change", gInKicks == 1 && gOutKicks == 1);

	eq("rx room starts at the ring size", BtSerialRxRoom(), kBtSerialRxSize);
	eq("rx takes a message", BtSerialRx(msg, 5), 5);
	ok("rx kicks .BtIn", gInKicks == 2);
	eq("rx room shrinks", BtSerialRxRoom(), kBtSerialRxSize - 5);
	eq("the driver reads it", BtsRingGet(&s->rx, buf, sizeof buf), 5);
	ok("as sent", memcmp(buf, msg, 5) == 0);
	for (i = 0; i < kBtSerialRxSize / 64; i++) BtSerialRx(buf, 64);
	eq("rx full: takes nothing more (credit overrun)", BtSerialRx(msg, 5), 0);
	BtSerialRxDropped(5);
	eq("dropped bytes are counted for SerStatus", s->rxDropped, 5);
	BtsRingDiscard(&s->rx);

	/* Transmit: the driver puts, btd takes. */
	gOutKicks = 0;
	BtsRingPut(&s->tx, msg, 5);
	eq("tx pending", BtSerialTxPending(), 5);
	s->xoffHeld = 1;
	eq("held off: nothing pending", BtSerialTxPending(), 0);
	eq("held off: take gives nothing", BtSerialTxTake(buf, 64), 0);
	s->xoffHeld = 0;
	eq("take 3", BtSerialTxTake(buf, 3), 3);
	ok("take kicks .BtOut (room for a pending write)", gOutKicks == 1);
	eq("take the rest", BtSerialTxTake(buf + 3, 64), 2);
	ok("tx bytes in order", memcmp(buf, msg, 5) == 0);
	eq("tx counted", s->txBytes, 5);

	/* The driver's close asks for tx to be thrown away. */
	BtsRingPut(&s->tx, msg, 5);
	s->txFlushGen++;
	eq("flush asked: nothing pending", BtSerialTxPending(), 0);
	eq("flush asked: take discards", BtSerialTxTake(buf, 64), 0);
	eq("flush honoured", s->txFlushDone, s->txFlushGen);
	eq("ring empty after flush", BtsRingCount(&s->tx), 0);
	BtsRingPut(&s->tx, msg, 2);
	eq("writes after the flush go out", BtSerialTxTake(buf, 64), 2);

	BtSerialRemoteBreak();
	eq("remote break counted", s->remoteBreaks, 1);
	s->breakOn = 1;
	ok("break seen by the host", BtSerialBreakOn());
	s->baud = 9600;
	eq("baud seen by the host", BtSerialBaud(), 9600);

	gInKicks = gOutKicks = 0;
	BtSerialDetach();
	ok("detach: kick removed, link down", s->hostKick == NULL && !s->hostPresent && !s->connected);
	ok("detach kicks the drivers (DCD dropped)", gInKicks == 1 && gOutKicks == 1);
	ok("after detach: calls are no-ops", BtSerialRx(msg, 5) == 0 && !BtSerialWantsLink());

	/* A second run of btd finds the same block. */
	ok("re-attach", BtSerialAttach(hostKick, NULL) && BtSerialShared() == s);
	s->connected = 1;                         /* as a crashed run might leave it */
	BtSerialDetach();
	BtSerialAttach(hostKick, NULL);
	ok("attach clears a stale connection", s->connected == 0);
	BtSerialDetach();

	/* A block of another version is left alone. */
	s->version = 99;
	ok("refuses a block of another version", !BtSerialAttach(hostKick, NULL));
	s->version = kBtSerialVersion;
}

int main(void) {
	testInit();
	testEmptyFull();
	testWraparound();
	testIndexWrap();
	testDiscardAndCorrupt();
	testConcurrent();
	testBtdSide();
	if (failures) {
		printf("\n%d FAILED\n", failures);
		return 1;
	}
	printf("\nall btserial tests passed\n");
	return 0;
}
