/* Host-side tests for the log ring reader.
 *
 * These cover the paths that only ever execute when something has already gone
 * wrong -- overrun, driver restart, truncation, a partial trailing line -- which
 * is exactly why they need testing somewhere other than a crashing Mac.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../src/common/ringread.c"

static int failures;

/* ------------------------------------------------------------ collector */

#define kMaxCollected 64

typedef struct Collector {
	char lines[kMaxCollected][kRingLineMax];
	int count;
} Collector;

static void collect(void *ctx, const char *line, uint32_t len) {
	Collector *c = (Collector *)ctx;
	(void)len;
	if (c->count < kMaxCollected) {
		strcpy(c->lines[c->count], line);
	}
	c->count++;
}

/* ------------------------------------------------------------- fixtures */

/* Build a ring as the driver would leave it, by appending raw text. */
static void ringWrite(LogRing *r, const char *text) {
	while (*text) {
		r->data[r->writeSeq & (kLogBufSize - 1)] = *text++;
		r->writeSeq++;
	}
}

static void ringReset(LogRing *r) {
	memset(r, 0, sizeof(*r));
	r->magic = kLogMagic;
	r->size = kLogBufSize;
	r->writeSeq = 0;
}

static void check(const char *what, int cond) {
	if (cond) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

static void expectLines(const char *what, Collector *c, int n, ...) {
	va_list ap;
	int i, ok = (c->count == n);

	va_start(ap, n);
	for (i = 0; i < n; i++) {
		const char *want = va_arg(ap, const char *);
		if (i < c->count && strcmp(c->lines[i], want) != 0) ok = 0;
	}
	va_end(ap);

	if (ok) {
		printf("ok   %s (%d line%s)\n", what, c->count, c->count == 1 ? "" : "s");
	} else {
		printf("FAIL %s: got %d lines:\n", what, c->count);
		for (i = 0; i < c->count && i < kMaxCollected; i++) {
			printf("       [%s]\n", c->lines[i]);
		}
		failures++;
	}
}

/* ---------------------------------------------------------------- tests */

int main(void) {
	static LogRing ring;
	RingReader rr;
	Collector c;

	/* --- validation ------------------------------------------------- */
	ringReset(&ring);
	RingReaderInit(&rr, NULL);
	check("NULL ring is invalid", !RingReaderValid(&rr));
	check("drain on NULL ring returns kRingInvalid",
	      RingReaderDrain(&rr, NULL, NULL) == kRingInvalid);

	RingReaderInit(&rr, &ring);
	check("well-formed ring is valid", RingReaderValid(&rr));

	ring.magic = 0xDEADBEEF;
	check("bad magic rejected", !RingReaderValid(&rr));
	ring.magic = kLogMagic;

	ring.size = kLogBufSize / 2;
	check("size mismatch rejected (driver/relay skew)", !RingReaderValid(&rr));
	ring.size = kLogBufSize;

	/* --- basic line splitting --------------------------------------- */
	ringReset(&ring);
	ringWrite(&ring, "first\nsecond\n");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	check("drain returns kRingOk", RingReaderDrain(&rr, collect, &c) == kRingOk);
	expectLines("two complete lines", &c, 2, "first", "second");
	check("line counter", rr.lines == 2);
	check("nothing dropped", rr.dropped == 0);

	/* draining again yields nothing new */
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("idempotent when no new data", &c, 0);

	/* --- partial line is held, not emitted -------------------------- */
	ringReset(&ring);
	ringWrite(&ring, "complete\npartial-no-newline");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("partial line withheld", &c, 1, "complete");

	/* ...and appears once terminated */
	ringWrite(&ring, "-now-done\n");
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("partial line completed across drains", &c, 1,
	            "partial-no-newline-now-done");

	/* --- flush emits a trailing partial ----------------------------- */
	ringReset(&ring);
	ringWrite(&ring, "unterminated last words");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("still withheld before flush", &c, 0);
	RingReaderFlush(&rr, collect, &c);
	expectLines("flush emits the partial", &c, 1, "unterminated last words");
	/* flushing twice must not duplicate */
	memset(&c, 0, sizeof(c));
	RingReaderFlush(&rr, collect, &c);
	expectLines("flush is idempotent", &c, 0);

	/* --- CRLF and blank lines --------------------------------------- */
	ringReset(&ring);
	ringWrite(&ring, "crlf\r\n\n\nafter\n");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("CRLF and blank lines produce no empties", &c, 2, "crlf", "after");

	/* --- overrun ---------------------------------------------------- */
	ringReset(&ring);
	{
		/* Write well past the buffer so the reader is lapped. */
		int i;
		for (i = 0; i < (kLogBufSize / 8) + 40; i++) ringWrite(&ring, "abcdefg\n");
	}
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	check("overrun drain still returns kRingOk",
	      RingReaderDrain(&rr, collect, &c) == kRingOk);
	check("overrun reported as dropped bytes", rr.dropped > 0);
	check("first emitted line is the overrun notice",
	      c.count > 0 && strncmp(c.lines[0], "*** relay: overrun, ", 20) == 0);
	check("overrun notice names a byte count",
	      c.count > 0 && strstr(c.lines[0], " bytes lost ***") != NULL);
	check("fully drained after overrun resync", rr.readSeq == ring.writeSeq);

	/* the reported number must match the accounting */
	{
		char want[80];
		sprintf(want, "*** relay: overrun, %lu bytes lost ***",
		        (unsigned long)rr.dropped);
		check("overrun notice count matches rr.dropped",
		      c.count > 0 && strcmp(c.lines[0], want) == 0);
	}

	/* --- driver restart --------------------------------------------- */
	ringReset(&ring);
	ringWrite(&ring, "before restart\n");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("pre-restart line", &c, 1, "before restart");

	/* driver reloads: buffer reinitialised, writeSeq back to zero */
	ringReset(&ring);
	ringWrite(&ring, "after restart\n");
	memset(&c, 0, sizeof(c));
	check("restart detected", RingReaderDrain(&rr, collect, &c) == kRingRestarted);
	expectLines("resyncs and reads the new content", &c, 1, "after restart");

	/* --- long line truncation --------------------------------------- */
	ringReset(&ring);
	{
		int i;
		for (i = 0; i < kRingLineMax + 50; i++) ringWrite(&ring, "L");
		ringWrite(&ring, "\n");
	}
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	/* kRingLineMax + 50 characters split into a full buffer's worth
	 * (kRingLineMax - 1, leaving room for the terminator) plus the remainder. */
	check("over-long line is split, not discarded", c.count == 2);
	check("first chunk fills the line buffer",
	      c.count > 0 && strlen(c.lines[0]) == kRingLineMax - 1);
	check("remainder is kept",
	      c.count > 1 && strlen(c.lines[1]) == (kRingLineMax + 50) - (kRingLineMax - 1));

	/* --- a realistic driver transcript ------------------------------ */
	ringReset(&ring);
	ringWrite(&ring,
	          "\n--- os9lives BCM43xx NDRV 0.0.1d1, refNum=-33 ---\n"
	          "node: matched \"pci14e4,4318\"\n"
	          "pci: vendor=14e4 device=4318 rev=02 class=028000\n"
	          "--- enumeration complete, not touching the radio ---\n");
	RingReaderInit(&rr, &ring);
	memset(&c, 0, sizeof(c));
	RingReaderDrain(&rr, collect, &c);
	expectLines("realistic milestone-2 transcript", &c, 4,
	            "--- os9lives BCM43xx NDRV 0.0.1d1, refNum=-33 ---",
	            "node: matched \"pci14e4,4318\"",
	            "pci: vendor=14e4 device=4318 rev=02 class=028000",
	            "--- enumeration complete, not touching the radio ---");

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
