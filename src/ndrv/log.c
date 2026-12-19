/* os9lives BCM43xx NDRV -- debug logging ring buffer */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include <NameRegistry.h>

#include "log.h"

static LogRing gRing;            /* in BSS: zeroed at load */
static LogRing *gTarget = &gRing; /* where emit() writes; see LogAttach */

/* The ring has to be usable before LogInit runs.
 *
 * In the Open Transport path, ValidateHardware is called at boot *before* the
 * driver is installed into the OT module registry -- long before DriverStart.
 * Anything it logged used to vanish, because the buffer header was still zero
 * and the reader rejected it. Initialising lazily here means whichever entry
 * point runs first gets a working log.
 *
 * Kept out of static initialisers deliberately: initialising the 16KB data[]
 * array would move the whole struct from BSS into the driver's data section. */
static void ensureInit(void) {
	if (gTarget->magic != kLogMagic) {
		gTarget->magic = kLogMagic;
		gTarget->size = kLogBufSize;
	}
}

LogRing *LogGetRing(void) {
	return &gRing;
}

void LogAttach(LogRing *ring) {
	/* Only adopt a ring that is already a ring. Attaching to a stale or bogus
	 * pointer would scribble over whatever it actually points at, and in a
	 * system with no memory protection that is a reboot at best. */
	if (ring != NULL && ring->magic == kLogMagic && ring->size == kLogBufSize) {
		gTarget = ring;
	} else {
		gTarget = &gRing;
	}
}

void LogInit(void *regEntryID) {
	/* Note: does NOT clear writeSeq. An earlier entry point may already have
	 * logged, and those lines are usually the interesting ones. */
	ensureInit();

	/* Publish the address so the userland relay can find us. A failure here is
	 * not fatal -- we just lose remote logging, and the relay falls back to
	 * scanning for the magic. */
	if (regEntryID != NULL) {
		LogRing *p = gTarget;
		/* The property value is the pointer itself (4 bytes on 32-bit PPC),
		 * not the buffer -- hence sizeof(LogRing *), deliberately. */
		RegistryPropertyCreate((RegEntryID *)regEntryID, kLogProperty,
		                       &p, sizeof(LogRing *));
	}
}

static void put(char c) {
	/* Single producer, so a plain masked store is enough. The relay tolerates
	 * a torn line; it never tolerates a torn writeSeq, which is why writeSeq is
	 * bumped only after the byte is in place. */
	gTarget->data[gTarget->writeSeq & (kLogBufSize - 1)] = c;
	gTarget->writeSeq++;
}

/* Every line starts with the time since startup, "  27.4 ", from the Ticks
 * low-memory global: readable at any interrupt level and from every fragment
 * that links this file (driver, OT module, scanner), with no library. */
#if defined(__powerpc__) || defined(__ppc__)
static void stamp(void) {
	uint32_t t = *(volatile uint32_t *)0x16A, s = t / 60, d = (t % 60) / 6;
	char b[12];
	int i = 0;
	do { b[i++] = (char)('0' + s % 10); s /= 10; } while (s && i < 10);
	while (i < 4) b[i++] = ' ';
	while (i) put(b[--i]);
	put('.'); put((char)('0' + d)); put(' ');
}
#endif

static void emit(char c) {
	ensureInit();
#if defined(__powerpc__) || defined(__ppc__)     /* not in the host tests */
	if (gTarget->writeSeq == 0 ||
	    gTarget->data[(gTarget->writeSeq - 1) & (kLogBufSize - 1)] == '\n')
		stamp();
#endif
	put(c);
}

static void emitStr(const char *s) {
	while (*s) emit(*s++);
}

static void emitUnsigned(uint32_t v, uint32_t base, int upper, int width, int zero) {
	char tmp[12];
	int n = 0;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	if (v == 0) {
		tmp[n++] = '0';
	} else {
		while (v != 0) {
			tmp[n++] = digits[v % base];
			v /= base;
		}
	}
	while (n < width) tmp[n++] = zero ? '0' : ' ';
	while (n > 0) emit(tmp[--n]);
}

static void emitSigned(int32_t v, int width, int zero) {
	if (v < 0) {
		emit('-');
		emitUnsigned((uint32_t)(-v), 10, 0, width > 0 ? width - 1 : 0, zero);
	} else {
		emitUnsigned((uint32_t)v, 10, 0, width, zero);
	}
}

/* The formatter proper. Split out from LogPrintf so that callers holding a
 * va_list -- notably the SpromPrintf adapter in main.c -- can reach it without
 * a second copy of this loop existing to drift out of step with it. */
static void format(const char *fmt, va_list ap) {
	while (*fmt) {
		int zero = 0, width = 0;

		if (*fmt != '%') {
			emit(*fmt++);
			continue;
		}
		fmt++; /* consume '%' */

		if (*fmt == '0') { zero = 1; fmt++; }
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}

		/* LENGTH MODIFIERS, skipped rather than rejected.
		 *
		 * This is not cosmetic, and leaving it out cost a boot. Without it,
		 * "%lu" fell through to the default case below, which prints a literal
		 * "%l" and -- the part that matters -- CONSUMES NO ARGUMENT. Every
		 * conversion after it in the same call then took the wrong vararg, so a
		 * later "%s" was handed an integer and dereferenced it. That is an
		 * address error at extension-load time with no diagnostic, and it looked
		 * exactly like a driver bug rather than a logging bug.
		 *
		 * The line that actually did it was in dmaalloc.c:
		 *   "dma: %u bytes at cpu %08lx bus %08lx (%u page%s)"
		 * where %s ended up reading the bus address as a char *.
		 *
		 * Skipping is CORRECT here rather than merely convenient: this target is
		 * 32-bit PowerPC, where long and int are both 32 bits, so %lu and %u
		 * pass identical varargs. 'h' likewise -- short is promoted to int.
		 *
		 * "%ll" is a different matter: a 64-bit argument would be two words and
		 * skipping it would mis-consume exactly the way this bug did. Nothing in
		 * the tree uses it, and test_log.c asserts that stays true, which is
		 * cheaper than supporting a width this driver has no use for. */
		while (*fmt == 'l' || *fmt == 'h') fmt++;

		switch (*fmt) {
		case 's': emitStr(va_arg(ap, const char *)); break;
		case 'c': emit((char)va_arg(ap, int)); break;
		case 'd': emitSigned(va_arg(ap, int32_t), width, zero); break;
		case 'u': emitUnsigned(va_arg(ap, uint32_t), 10, 0, width, zero); break;
		case 'x': emitUnsigned(va_arg(ap, uint32_t), 16, 0, width, zero); break;
		case 'X': emitUnsigned(va_arg(ap, uint32_t), 16, 1, width, zero); break;
		case 'p': emitStr("0x");
		          emitUnsigned((uint32_t)va_arg(ap, void *), 16, 0, 8, 1); break;
		case '%': emit('%'); break;
		case 0:   return; /* trailing '%' -- stop rather than run off */
		default:  emit('%'); emit(*fmt); break;
		}
		fmt++;
	}
}

/* See LogSetHook. Per fragment, like everything in this file: only lines this
 * fragment writes call it. */
static LogHookFn gHook;
static void *gHookCtx;
static int gInHook;

void LogSetHook(LogHookFn fn, void *ctx) {
	gHook = NULL;
	gHookCtx = ctx;
	gHook = fn;
}

void LogVPrintf(const char *fmt, va_list ap) {
	format(fmt, ap);
	if (gHook != NULL && !gInHook) {
		gInHook = 1;
		gHook(gHookCtx);
		gInHook = 0;
	}
}

void LogPrintf(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	LogVPrintf(fmt, ap);
	va_end(ap);
}

void LogHexDump(const char *label, const void *base, uint32_t len) {
	const uint8_t *p = (const uint8_t *)base;
	uint32_t i;

	for (i = 0; i < len; i += 16) {
		uint32_t j;
		LogPrintf("%s +%02x:", label, i);
		for (j = 0; j < 16 && i + j < len; j++) {
			LogPrintf(" %02x", p[i + j]);
		}
		LogPrintf("\n");
	}
}
