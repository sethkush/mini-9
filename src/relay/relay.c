/* os9lives -- debug log relay (userland)
 *
 * The second half of the debug harness (see docs/02-debug-harness.md). The
 * driver writes lines into a ring buffer in its own BSS and publishes the
 * buffer's address as a Name Registry property. This application finds that
 * buffer, drains it, and forwards each line over UDP to a listener on another
 * machine -- plus a local file, for the case where the network goes down with
 * the machine.
 *
 * Why the UDP half lives here and not in the driver: opening an Open Transport
 * endpoint is routine from an application and awkward-to-dangerous from driver
 * context, and calling into the network stack to report on the network driver
 * you are currently bringing up is a good way to deadlock. Keeping OT out of
 * the driver entirely is the whole point of the split.
 *
 * Because Mac OS 9 is a single address space with no memory protection, reading
 * the driver's buffer through a raw pointer is legitimate here. The magic field
 * is checked before dereferencing anything, because a stale or wrong pointer
 * would otherwise be read as text and crash the machine we are trying to debug.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Devices.h>
#include <Events.h>
#include <NameRegistry.h>
#include <OpenTransport.h>
#include <OpenTptInternet.h>
#include <OSUtils.h>

#include "../common/ringread.h"
#include "../ndrv/log.h"

#define kDefaultPort   9009
#define kPollTicks     6      /* 6 ticks ~= 1/10 s between polls */

static EndpointRef gEndpoint = kOTInvalidEndpointRef;
static InetAddress gDest;
static FILE *gLocalFile;
static Boolean gHaveNet;

/* ---------------------------------------------------------------- addressing */

/* Parse a dotted quad by hand rather than going through OTInetStringToAddress.
 * That call needs an open internet-services provider and does DNS, neither of
 * which we want during early bring-up -- the listener is a fixed IP on the
 * local segment, and fewer moving parts is the entire design principle here.
 */
static Boolean parseDottedQuad(const char *s, InetHost *out) {
	unsigned long octets[4];
	int i;

	for (i = 0; i < 4; i++) {
		unsigned long v = 0;
		int digits = 0;

		while (*s >= '0' && *s <= '9') {
			v = v * 10 + (unsigned long)(*s - '0');
			s++;
			digits++;
			if (v > 255) return false;
		}
		if (digits == 0) return false;
		octets[i] = v;

		if (i < 3) {
			if (*s != '.') return false;
			s++;
		}
	}
	if (*s != 0 && *s != '\n' && *s != '\r' && *s != ' ') return false;

	*out = (InetHost)((octets[0] << 24) | (octets[1] << 16) |
	                  (octets[2] << 8) | octets[3]);
	return true;
}

/* ---------------------------------------------------------- open transport */

static Boolean netOpen(InetHost host, InetPort port) {
	OSStatus err;
	TBind req, ret;
	InetAddress localAddr, boundAddr;
	int attempt;

	for (attempt = 0; attempt < 10; attempt++) {
		err = InitOpenTransport();
		if (err == noErr) break;
		printf("InitOpenTransport attempt %d failed (%ld), retrying in 3s...\n",
		       attempt + 1, (long)err);
		if (gLocalFile) {
			fprintf(gLocalFile, "relay: InitOpenTransport attempt %d failed (%ld)\n",
			        attempt + 1, (long)err);
			fflush(gLocalFile);
		}
		{
			unsigned long ticks;
			Delay(180, &ticks);  /* 3 seconds */
		}
	}
	if (err != noErr) {
		printf("InitOpenTransport failed after %d attempts (%ld)\n",
		       attempt, (long)err);
		return false;
	}
	if (attempt > 0) {
		printf("InitOpenTransport succeeded on attempt %d\n", attempt + 1);
		if (gLocalFile) {
			fprintf(gLocalFile, "relay: InitOpenTransport ok on attempt %d\n",
			        attempt + 1);
			fflush(gLocalFile);
		}
	}

	gEndpoint = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, NULL, &err);
	if (err != noErr || gEndpoint == kOTInvalidEndpointRef) {
		printf("OTOpenEndpoint(udp) failed (%ld)\n", (long)err);
		return false;
	}

	/* Synchronous and blocking: this application has nothing else to do, and
	 * the asynchronous notifier model would add failure modes for no gain. */
	OTSetSynchronous(gEndpoint);
	OTSetBlocking(gEndpoint);

	/* Bind to any local port -- we only ever send. */
	OTInitInetAddress(&localAddr, 0, kOTAnyInetAddress);
	req.addr.buf = (UInt8 *)&localAddr;
	req.addr.len = sizeof(localAddr);
	req.addr.maxlen = sizeof(localAddr);
	req.qlen = 0;

	ret.addr.buf = (UInt8 *)&boundAddr;
	ret.addr.len = 0;
	ret.addr.maxlen = sizeof(boundAddr);
	ret.qlen = 0;

	err = OTBind(gEndpoint, &req, &ret);
	if (err != noErr) {
		printf("OTBind failed (%ld)\n", (long)err);
		return false;
	}

	OTInitInetAddress(&gDest, port, host);

	printf("relay: sending to %lu.%lu.%lu.%lu:%u\n",
	       (unsigned long)((host >> 24) & 0xFF), (unsigned long)((host >> 16) & 0xFF),
	       (unsigned long)((host >> 8) & 0xFF), (unsigned long)(host & 0xFF),
	       (unsigned)port);
	return true;
}

static void netSend(const char *line, unsigned long len) {
	TUnitData ud;

	if (!gHaveNet) return;

	ud.addr.buf = (UInt8 *)&gDest;
	ud.addr.len = sizeof(gDest);
	ud.addr.maxlen = sizeof(gDest);
	ud.opt.buf = NULL;
	ud.opt.len = 0;
	ud.opt.maxlen = 0;
	ud.udata.buf = (UInt8 *)line;
	ud.udata.len = len;
	ud.udata.maxlen = len;

	/* A dropped datagram is acceptable; a relay that dies because the listener
	 * went away is not. Errors are counted, not fatal. */
	(void)OTSndUData(gEndpoint, &ud);
}

static void netClose(void) {
	if (gEndpoint != kOTInvalidEndpointRef) {
		OTUnbind(gEndpoint);
		OTCloseProvider(gEndpoint);
		gEndpoint = kOTInvalidEndpointRef;
	}
	CloseOpenTransport();
}

/* ------------------------------------------------------------- ring buffer */

/* Walk the Name Registry looking for any node carrying the driver's published
 * log-buffer property. Searching by property rather than by node name means the
 * relay keeps working even when we change which device the driver claims. */
static LogRing *findRing(void) {
	RegEntryIter iter;
	RegEntryID entry;
	Boolean done = false;
	LogRing *ring = NULL;

	if (RegistryEntryIterateCreate(&iter) != noErr) return NULL;

	while (RegistryEntryIterate(&iter, kRegIterContinue, &entry, &done) == noErr
	       && !done) {
		LogRing *candidate = NULL;
		RegPropertyValueSize size = sizeof(candidate);

		if (RegistryPropertyGet(&entry, kLogProperty, &candidate, &size) != noErr)
			continue;
		if (size != sizeof(candidate) || candidate == NULL)
			continue;

		/* Validate before trusting the pointer with anything else. */
		if (candidate->magic != kLogMagic) {
			printf("relay: found log property but magic is %08lx, ignoring\n",
			       (unsigned long)candidate->magic);
			continue;
		}
		if (candidate->size != kLogBufSize) {
			printf("relay: log buffer size %lu, expected %d -- driver and relay\n"
			       "       were built from different sources, refusing to read\n",
			       (unsigned long)candidate->size, kLogBufSize);
			continue;
		}

		ring = candidate;
		break;
	}

	RegistryEntryIterateDispose(&iter);
	return ring;
}

/* Emit callback handed to the ring reader: console, local file, and the wire.
 * The reader owns line splitting, overrun accounting, and restart resync (see
 * src/common/ringread.c, covered by test/test_ringread.c). */
static void emitLine(void *ctx, const char *line, uint32_t len) {
	char wire[kRingLineMax + 1];

	(void)ctx;

	printf("%s\n", line);

	if (gLocalFile != NULL) {
		fprintf(gLocalFile, "%s\n", line);
		fflush(gLocalFile); /* the run that matters is the one that ends badly */
	}

	/* The datagram carries the newline so the listener's line discipline stays
	 * trivial. Copied rather than appended in place: the reader's buffer is
	 * its own, and scribbling a terminator into it would be a bug waiting to
	 * surface the day the reader stops leaving room for one. */
	if (len > kRingLineMax) len = kRingLineMax;
	memcpy(wire, line, len);
	wire[len] = '\n';
	netSend(wire, len + 1);
}

/* -------------------------------------------------------------------- main */

static Boolean readConfig(InetHost *host, InetPort *port) {
	FILE *f = fopen("relay.cfg", "r");
	char buf[128];

	*port = kDefaultPort;

	if (f != NULL) {
		if (fgets(buf, sizeof(buf), f) != NULL) {
			char *sp = strchr(buf, ' ');
			if (sp != NULL) {
				*sp = 0;
				*port = (InetPort)atoi(sp + 1);
			}
			if (parseDottedQuad(buf, host)) {
				fclose(f);
				printf("relay: using relay.cfg\n");
				return true;
			}
		}
		fclose(f);
		printf("relay: relay.cfg unreadable, asking instead\n");
	}

	printf("Listener IP address (dotted quad, e.g. 192.168.1.5)\n");
	printf("or press return to log locally only: ");
	fflush(stdout);

	if (fgets(buf, sizeof(buf), stdin) == NULL) return false;
	if (buf[0] == '\n' || buf[0] == '\r' || buf[0] == 0) return false;

	if (!parseDottedQuad(buf, host)) {
		printf("relay: not a dotted quad, logging locally only\n");
		return false;
	}

	printf("Port [%d]: ", kDefaultPort);
	fflush(stdout);
	if (fgets(buf, sizeof(buf), stdin) != NULL && buf[0] >= '0' && buf[0] <= '9') {
		*port = (InetPort)atoi(buf);
	}
	return true;
}

int main(void) {
	LogRing *ring;
	InetHost host = 0;
	InetPort port = kDefaultPort;
	RingReader reader;
	unsigned long scanCount = 0;

	printf("os9lives debug log relay\n");
	printf("========================\n\n");

	/* Initialised up front with no ring, so that quitting during the scan loop
	 * below still reaches a well-defined RingReaderFlush. */
	RingReaderInit(&reader, NULL);

	gLocalFile = fopen("os9lives-relay.log", "a");
	if (gLocalFile == NULL) printf("relay: could not open local log file\n");
	else { fprintf(gLocalFile, "relay: starting\n"); fflush(gLocalFile); }

	/* Find the ring BEFORE opening the network. The Name Registry lookup
	 * needs no OT, and InitOpenTransport can hang if TCP/IP is not configured
	 * yet (DHCP on the sungem may not have completed during Startup Items).
	 * Finding the ring first means local logging starts immediately. */
	printf("\nlooking for the driver's log buffer (click the mouse to quit)...\n");
	if (gLocalFile) { fprintf(gLocalFile, "relay: looking for ring\n"); fflush(gLocalFile); }
	for (;;) {
		unsigned long ticks;

		ring = findRing();
		if (ring != NULL) break;
		if (Button()) goto done;

		if (++scanCount % 50 == 0) {
			printf("relay: still no log buffer -- is the driver loaded?\n");
			if (gLocalFile) {
				fprintf(gLocalFile, "relay: poll %lu, no ring\n",
				        (unsigned long)scanCount);
				fflush(gLocalFile);
			}
		}
		Delay(kPollTicks, &ticks);
	}

	printf("relay: found log buffer at %p, draining from the start\n", (void *)ring);
	if (gLocalFile) { fprintf(gLocalFile, "relay: found ring at %p\n", (void *)ring); fflush(gLocalFile); }

	/* RingReaderInit starts at sequence zero rather than the ring's current
	 * writeSeq, so we pick up whatever the driver logged during DriverStart --
	 * before this application was running to watch.
	 *
	 * Drain once BEFORE opening the network: the boot log is the most
	 * valuable output, and InitOpenTransport can hang if DHCP has not
	 * completed yet. One drain here guarantees the boot log reaches the
	 * local file even if the network never comes up. */
	RingReaderInit(&reader, ring);
	(void)RingReaderDrain(&reader, emitLine, NULL);

	/* Now try the network. If InitOpenTransport hangs here, the boot log
	 * is already on disk in os9lives-relay.log. */
	if (readConfig(&host, &port)) {
		gHaveNet = netOpen(host, port);
		if (!gHaveNet) printf("relay: continuing with local logging only\n");
	} else {
		printf("relay: local logging only\n");
	}

	for (;;) {
		unsigned long ticks;
		RingStatus status = RingReaderDrain(&reader, emitLine, NULL);

		if (status == kRingInvalid) {
			printf("relay: log buffer no longer valid -- driver unloaded\n");
			break;
		}
		if (status == kRingRestarted) {
			printf("relay: driver restarted, resynced from the start\n");
		}

		if (Button()) break;

		Delay(kPollTicks, &ticks);
	}

done:
	/* Flush a trailing partial line -- often the last thing the driver managed
	 * to write before it stopped, which makes it the line most worth having. */
	RingReaderFlush(&reader, emitLine, NULL);

	printf("\nrelay: stopping. %lu lines, %lu bytes dropped to overrun.\n",
	       (unsigned long)reader.lines, (unsigned long)reader.dropped);

	if (gHaveNet) netClose();
	if (gLocalFile != NULL) fclose(gLocalFile);

	printf("Press return to quit.\n");
	getchar();
	return 0;
}
