/* Host-side logic tests for the driver's ring buffer and formatter.
 * These are the only parts of the harness that can be executed off-target. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int gShimPropertyCreated;
void *gShimPropertyValue;

#include "../src/ndrv/log.c"

static int failures;

static void expectRing(const char *what, const char *want) {
	LogRing *r = LogGetRing();
	char got[kLogBufSize + 1];
	unsigned long n = r->writeSeq, i;
	if (n > kLogBufSize) { printf("FAIL %s: wrapped unexpectedly\n", what); failures++; return; }
	for (i = 0; i < n; i++) got[i] = r->data[i];
	got[n] = 0;
	if (strcmp(got, want) != 0) {
		printf("FAIL %s\n  want: [%s]\n  got:  [%s]\n", what, want, got);
		failures++;
	} else {
		printf("ok   %s -> [%s]\n", what, got);
	}
}

/* LogInit deliberately no longer clears writeSeq -- see the lazy-init test
 * below -- so tests that want a clean ring must zero it themselves. */
static void reset(void) {
	LogRing *r = LogGetRing();
	r->magic = 0;
	r->size = 0;
	r->writeSeq = 0;
	LogInit(NULL);
}

int main(void) {
	RegEntryID fake;

	/* --- lazy initialisation ------------------------------------------
	 * The ring must be usable before LogInit runs at all. In the Open
	 * Transport path ValidateHardware logs before DriverStart, and anything
	 * it wrote used to be discarded because the header was still zero. */
	{
		LogRing *r = LogGetRing();
		r->magic = 0; r->size = 0; r->writeSeq = 0;
		LogPrintf("early");
		if (r->magic != kLogMagic || r->size != kLogBufSize) {
			printf("FAIL lazy init: magic=%08lx size=%lu\n",
			       (unsigned long)r->magic, (unsigned long)r->size);
			failures++;
		} else if (r->writeSeq != 5) {
			printf("FAIL lazy init: writeSeq=%lu expected 5\n",
			       (unsigned long)r->writeSeq);
			failures++;
		} else {
			printf("ok   logging before LogInit initialises the ring\n");
		}

		/* ...and LogInit must not throw those early lines away. */
		LogInit(NULL);
		if (r->writeSeq != 5) {
			printf("FAIL LogInit cleared writeSeq (%lu); early output lost\n",
			       (unsigned long)r->writeSeq);
			failures++;
		} else {
			printf("ok   LogInit preserves output written before it\n");
		}
	}

	/* publication */
	reset();
	LogInit(&fake);
	if (gShimPropertyCreated != 1 || gShimPropertyValue != (void *)LogGetRing()) {
		printf("FAIL publication: created=%d ptr=%p ring=%p\n",
		       gShimPropertyCreated, gShimPropertyValue, (void *)LogGetRing());
		failures++;
	} else printf("ok   publishes ring address as a registry property\n");

	if (LogGetRing()->magic != kLogMagic) { printf("FAIL magic\n"); failures++; }
	else printf("ok   magic set to 'O9LG'\n");

	reset(); LogPrintf("plain\n");                    expectRing("literal", "plain\n");
	reset(); LogPrintf("%d %d %d", 0, -42, 12345);    expectRing("%d incl negative", "0 -42 12345");
	reset(); LogPrintf("%u", (uint32_t)4294967295UL); expectRing("%u full range", "4294967295");
	reset(); LogPrintf("%x %X", 0xabcdefUL, 0xabcdefUL); expectRing("%x/%X", "abcdef ABCDEF");
	reset(); LogPrintf("%04x|%02x|%02x", 0x7UL, 0x5UL, 0x1234UL);
	         expectRing("zero-padded width", "0007|05|1234");
	reset(); LogPrintf("%s/%c/%%", "str", 'z');       expectRing("%s %c %%", "str/z/%");
	reset(); LogPrintf("vendor=%04x device=%04x", 0x14e4UL, 0x4318UL);
	         expectRing("realistic pci line", "vendor=14e4 device=4318");
	reset(); LogPrintf("trailing %");                 expectRing("trailing %% does not run off", "trailing ");
	reset(); LogPrintf("%q", 0);                      expectRing("unknown conversion passes through", "%q");

	/* pointer formatting is 8 hex digits, zero padded */
	reset(); LogPrintf("%p", (void *)0x1234);
	expectRing("%p", "0x00001234");

	/* hex dump shape */
	reset();
	{
		unsigned char buf[3] = {0xde, 0xad, 0xbe};
		LogHexDump("cfg", buf, sizeof(buf));
		expectRing("hexdump", "cfg +00: de ad be\n");
	}

	/* wrap behaviour: write more than the buffer, confirm writeSeq keeps
	 * counting (the relay relies on this to detect overrun) */
	reset();
	{
		unsigned long i;
		for (i = 0; i < kLogBufSize + 100; i++) LogPrintf("x");
		if (LogGetRing()->writeSeq != kLogBufSize + 100) {
			printf("FAIL wrap: writeSeq=%lu expected %lu\n",
			       (unsigned long)LogGetRing()->writeSeq,
			       (unsigned long)(kLogBufSize + 100));
			failures++;
		} else printf("ok   writeSeq keeps counting past wrap (overrun detectable)\n");
		/* and the last byte written must be at the masked position */
		if (LogGetRing()->data[(kLogBufSize + 99) & (kLogBufSize - 1)] != 'x') {
			printf("FAIL wrap: last byte not at masked offset\n"); failures++;
		} else printf("ok   wrapped writes land at masked offsets\n");
	}

	/* LogAttach: a second code fragment (the OT port scanner) writes into the
	 * driver's ring rather than keeping its own, so that one transcript shows
	 * both in real order. The validation matters more than the redirection --
	 * attaching to a bad pointer would scribble over whatever it points at, and
	 * OS 9 has no memory protection to stop it. */
	reset();
	{
		static LogRing other;
		other.magic = kLogMagic;
		other.size = kLogBufSize;
		other.writeSeq = 0;

		LogAttach(&other);
		LogPrintf("redirected");
		if (other.writeSeq != 10 || LogGetRing()->writeSeq != 0) {
			printf("FAIL LogAttach: own=%lu other=%lu\n",
			       (unsigned long)LogGetRing()->writeSeq,
			       (unsigned long)other.writeSeq);
			failures++;
		} else printf("ok   LogAttach redirects output into another ring\n");

		/* A ring with the wrong magic is not a ring. */
		other.magic = 0;
		LogAttach(&other);
		LogPrintf("back home");
		if (other.writeSeq != 10 || LogGetRing()->writeSeq != 9) {
			printf("FAIL LogAttach: bad magic was not rejected (own=%lu other=%lu)\n",
			       (unsigned long)LogGetRing()->writeSeq,
			       (unsigned long)other.writeSeq);
			failures++;
		} else printf("ok   LogAttach rejects a ring with the wrong magic\n");

		LogAttach(NULL);
		LogPrintf("!");
		if (LogGetRing()->writeSeq != 10) {
			printf("FAIL LogAttach(NULL) did not restore the local ring\n");
			failures++;
		} else printf("ok   LogAttach(NULL) restores the fragment's own ring\n");
	}

	/* --- length modifiers --------------------------------------------
	 *
	 * This block exists because its absence cost a boot cycle and produced a
	 * crash that looked nothing like a logging fault.
	 *
	 * Before the fix, "%lu" fell through to the default case: it printed a
	 * literal "%l" and consumed NO argument. Everything after it in the same
	 * call then took the wrong vararg, so a following "%s" was handed an
	 * integer and dereferenced it -- an address error during extension load,
	 * with no diagnostic and no obvious connection to the log.
	 *
	 * The OUTPUT tests below are the easy half. The ARGUMENT CONSUMPTION test
	 * is the one that matters: it is the property that actually crashed, and a
	 * test that only checked the digits would have passed throughout. */
	reset();
	LogPrintf("%lu", (unsigned long)42);
	expectRing("%lu prints the number, not a literal %l", "42");

	reset();
	LogPrintf("%ld", (long)-7);
	expectRing("%ld handles the sign", "-7");

	reset();
	LogPrintf("%08lx", (unsigned long)0xDEAD);
	expectRing("%08lx keeps its width and zero padding", "0000dead");

	reset();
	LogPrintf("%hu", (unsigned)9);
	expectRing("%hu is accepted too (short promotes to int)", "9");

	/* THE ONE THAT CRASHED. A %s after a %l must receive the string, which is
	 * only true if the %l consumed exactly one argument. This is the shape of
	 * the real line from dmaalloc.c that took the machine down. */
	reset();
	LogPrintf("%u at %08lx: %s", 3u, (unsigned long)0x1000, "ok");
	expectRing("a %s AFTER a %l still gets its string",
	           "3 at 00001000: ok");

	reset();
	LogPrintf("%08lx %08lx %s", (unsigned long)1, (unsigned long)2, "tail");
	expectRing("two %l conversions consume two arguments",
	           "00000001 00000002 tail");

	/* An unknown conversion must still not consume an argument silently -- that
	 * is the behaviour that turned a typo into a crash. It prints visibly
	 * instead, so the log itself shows the mistake. */
	reset();
	LogPrintf("%q|%s", "kept");
	expectRing("an unknown conversion is shown, not silently swallowed",
	           "%q|kept");

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
