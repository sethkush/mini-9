/* os9lives -- reader for the driver's log ring buffer
 *
 * Factored out of the relay so it can be executed off-target. This logic is
 * what tells us the truth about what the driver did in the moments before a
 * crash, so "it compiles" is not a good enough standard for it: overrun
 * accounting and restart resynchronisation are exactly the paths that only
 * ever run when something has already gone wrong, which is the worst time to
 * discover they were never tested.
 *
 * Deliberately free of any Mac OS dependency -- it includes only log.h (which
 * needs nothing but stdint.h), so test/test_ringread.c can build and drive it
 * natively. Lines are handed to a callback rather than written anywhere, so the
 * relay can forward them over UDP while the tests just collect them.
 */

#ifndef OS9LIVES_RINGREAD_H
#define OS9LIVES_RINGREAD_H

#include <stdint.h>

#include "../ndrv/log.h"

#define kRingLineMax 512

/* Called once per complete line. len excludes any terminator; the buffer is
 * NUL-terminated at len for convenience but is reused, so copy if you keep it. */
typedef void (*RingLineFn)(void *ctx, const char *line, uint32_t len);

typedef enum RingStatus {
	kRingOk = 0,
	kRingInvalid,    /* magic or size wrong -- do not trust the pointer */
	kRingRestarted   /* writeSeq went backwards; driver reloaded, resynced */
} RingStatus;

typedef struct RingReader {
	const LogRing *ring;
	uint32_t readSeq;
	uint32_t dropped;   /* cumulative bytes lost to overrun */
	uint32_t lines;     /* cumulative complete lines emitted */
	char     line[kRingLineMax];
	uint32_t linePos;
} RingReader;

/* Point a reader at a ring. Starts from sequence zero, not from the ring's
 * current writeSeq: the most valuable lines are the ones the driver wrote
 * during DriverStart, before anything in userland was running to watch. */
void RingReaderInit(RingReader *rr, const LogRing *ring);

/* Verify the ring still looks like a ring. Checks magic AND size, because a
 * driver and relay built from different sources would otherwise silently
 * produce plausible nonsense. */
int RingReaderValid(const RingReader *rr);

/* Drain everything currently available, emitting complete lines. Samples
 * writeSeq exactly once, so a concurrently-writing driver cannot cause this to
 * loop or read past what it has actually written.
 *
 * On overrun, emits a synthetic "*** relay: overrun, N bytes lost ***" line and
 * resynchronises: a visible gap beats a log that quietly is not what happened.
 * On restart (writeSeq behind readSeq), resyncs to zero and returns
 * kRingRestarted.
 */
RingStatus RingReaderDrain(RingReader *rr, RingLineFn emit, void *ctx);

/* Emit any buffered partial line. Call when shutting down, so a driver's last
 * unterminated output is not lost -- which is often the line that matters. */
void RingReaderFlush(RingReader *rr, RingLineFn emit, void *ctx);

#endif /* OS9LIVES_RINGREAD_H */
