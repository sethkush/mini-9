/* os9lives -- reader for the driver's log ring buffer */

#include <stddef.h>
#include <stdint.h>

#include "ringread.h"

void RingReaderInit(RingReader *rr, const LogRing *ring) {
	rr->ring = ring;
	rr->readSeq = 0;
	rr->dropped = 0;
	rr->lines = 0;
	rr->linePos = 0;
	rr->line[0] = 0;
}

int RingReaderValid(const RingReader *rr) {
	if (rr->ring == NULL) return 0;
	if (rr->ring->magic != kLogMagic) return 0;
	if (rr->ring->size != kLogBufSize) return 0;
	return 1;
}

static void emitCurrent(RingReader *rr, RingLineFn emit, void *ctx) {
	rr->line[rr->linePos] = 0;
	rr->lines++;
	if (emit != NULL) emit(ctx, rr->line, rr->linePos);
	rr->linePos = 0;
}

/* Build the overrun notice without depending on sprintf, so this unit stays
 * free of libc beyond the trivial. */
static void emitOverrun(RingReader *rr, uint32_t lost, RingLineFn emit, void *ctx) {
	static const char pre[] = "*** relay: overrun, ";
	static const char post[] = " bytes lost ***";
	char digits[12];
	int n = 0;
	unsigned i;

	rr->linePos = 0;
	for (i = 0; pre[i] != 0; i++) rr->line[rr->linePos++] = pre[i];

	if (lost == 0) {
		digits[n++] = '0';
	} else {
		while (lost != 0) { digits[n++] = (char)('0' + (lost % 10)); lost /= 10; }
	}
	while (n > 0) rr->line[rr->linePos++] = digits[--n];

	for (i = 0; post[i] != 0; i++) rr->line[rr->linePos++] = post[i];

	emitCurrent(rr, emit, ctx);
}

RingStatus RingReaderDrain(RingReader *rr, RingLineFn emit, void *ctx) {
	uint32_t writeSeq;
	RingStatus status = kRingOk;

	if (!RingReaderValid(rr)) return kRingInvalid;

	/* Sample once. The driver is a concurrent writer and this value must not
	 * move underneath the loop below. */
	writeSeq = rr->ring->writeSeq;

	/* The driver was unloaded and reloaded: its buffer was reinitialised and
	 * writeSeq restarted from zero. Resync rather than sitting there waiting
	 * for a sequence number that will never come back. */
	if (writeSeq < rr->readSeq) {
		rr->readSeq = 0;
		rr->linePos = 0;
		status = kRingRestarted;
	}

	/* The driver lapped us. Report the gap explicitly. */
	if (writeSeq - rr->readSeq > kLogBufSize) {
		uint32_t lost = (writeSeq - rr->readSeq) - kLogBufSize;
		rr->dropped += lost;
		rr->readSeq = writeSeq - kLogBufSize;
		rr->linePos = 0;
		emitOverrun(rr, lost, emit, ctx);
	}

	while (rr->readSeq != writeSeq) {
		char c = rr->ring->data[rr->readSeq & (kLogBufSize - 1)];
		rr->readSeq++;

		if (c == '\n' || c == '\r') {
			/* Emit only non-empty lines, so CRLF does not produce blanks. */
			if (rr->linePos > 0) emitCurrent(rr, emit, ctx);
		} else if (rr->linePos < kRingLineMax - 1) {
			rr->line[rr->linePos++] = c;
		} else {
			/* Pathologically long line: flush what we have and keep going,
			 * rather than discarding the rest of it. */
			emitCurrent(rr, emit, ctx);
			rr->line[rr->linePos++] = c;
		}
	}

	return status;
}

void RingReaderFlush(RingReader *rr, RingLineFn emit, void *ctx) {
	if (rr->linePos > 0) emitCurrent(rr, emit, ctx);
}
