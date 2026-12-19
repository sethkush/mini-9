/* os9lives BCM43xx NDRV -- debug logging ring buffer
 *
 * Design rationale (see docs/02-debug-harness.md):
 *
 * OS 9 has no memory protection, so a bad write anywhere in this driver can
 * take the machine down with no warning and no chance to flush anything. The
 * log therefore has to be (a) cheap enough to call from interrupt context,
 * (b) free of any dependency that might not be available while the driver is
 * starting up, and (c) readable by a separate process that is still alive
 * after we die.
 *
 * So: a plain ring buffer in the driver's own BSS. No allocation, no libc, no
 * Open Transport. The driver publishes the buffer's address as a Name Registry
 * property on its own device node; the userland relay (src/probe) finds it by
 * that property and forwards lines over UDP. Because OS 9 is a single address
 * space, the relay can read the buffer through a raw pointer.
 *
 * Corollary worth remembering: the relay is a *reader* of a buffer that
 * outlives us only as long as RAM does. Anything we need to survive a hard
 * hang has to have already left the machine.
 */

#ifndef OS9LIVES_LOG_H
#define OS9LIVES_LOG_H

#include <stdarg.h>
#include <stdint.h>

#define kLogMagic     0x4F394C47UL /* 'O9LG' */
#define kLogBufSize   16384        /* must be a power of two */
#define kLogProperty  "os9lives-log"

typedef struct LogRing {
	uint32_t magic;    /* kLogMagic, so the relay can sanity-check the pointer */
	uint32_t size;     /* == kLogBufSize */
	uint32_t writeSeq; /* total bytes ever written; NOT masked */
	uint32_t reserved;
	char     data[kLogBufSize];
} LogRing;

/* Initialise the ring and publish it on the given device node. Safe to call
 * more than once. Never fails in a way that should stop the driver loading --
 * losing the log is better than refusing to start.
 */
void LogInit(void *regEntryID);

/* Append a formatted line. Supports a deliberately small subset of printf:
 *   %s %c %d %u %x %X %p %%   with optional zero-padded width (%04x, %02d).
 * No floating point (there is no FPU state we are entitled to touch here).
 */
void LogPrintf(const char *fmt, ...);

/* The same formatter, for callers that already hold a va_list -- adapters for
 * the printf-alike hooks in src/bcm, mostly. */
void LogVPrintf(const char *fmt, va_list ap);

/* Called after every line written while it is set -- from whatever level wrote
 * the line, so the function decides whether it can act. NULL to stop. Used by
 * a start-up stage to let its caller send the log out as it is written: on Mac
 * OS 9 nothing preempts task-level code, so a caller blocked in a stage has no
 * other way to run. */
typedef void (*LogHookFn)(void *ctx);
void LogSetHook(LogHookFn fn, void *ctx);

/* Hex-dump len bytes, 16 per line, prefixed with label. */
void LogHexDump(const char *label, const void *base, uint32_t len);

/* The ring itself, for the rare caller that wants to publish its address. */
LogRing *LogGetRing(void);

/* Redirect this fragment's output into somebody else's ring.
 *
 * The port scanner is a separate code fragment from the driver, so it links its
 * own copy of this file and would otherwise keep its own separate buffer -- two
 * transcripts, with no way to tell what happened in which order. Since OS 9 is a
 * single address space and the driver publishes its ring's address in the Name
 * Registry, a second fragment can simply write into the first one's ring.
 *
 * Passing NULL restores the fragment's own buffer.
 */
void LogAttach(LogRing *ring);

#endif /* OS9LIVES_LOG_H */
