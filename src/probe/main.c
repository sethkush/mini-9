/* os9lives -- Name Registry / PCI probe (userland, phase 1)
 *
 * This is the tool that answers the questions the driver cannot ask safely:
 *
 *   1. Which AirPort card is actually fitted? (PCI vendor/device ID)
 *   2. What is its Name Registry node called? -- because that string, not the
 *      PCI ID, is what the Mac OS driver loader matches a native driver
 *      against, and Apple does not consistently use the generic "pciVVVV,DDDD"
 *      form for AirPort nodes. Guessing it wrong means the driver never loads
 *      and nothing anywhere reports an error.
 *   3. Is the card mapped at all -- does it have assigned-addresses and
 *      AAPL,address properties under this (community-modified) OS 9 build?
 *
 * It runs entirely in userland and only ever reads. It cannot crash the machine
 * the way the driver can, which is exactly why the unknowns get resolved here
 * first and hardcoded into the driver second.
 *
 * Output goes to the console and to "os9lives-probe.txt" beside the app,
 * because the console window dies with the application and the file does not.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <Devices.h>
#include <Files.h>
#include <NameRegistry.h>
#include <OpenTransport.h>
#include <OpenTransportProviders.h>
#include <PCI.h>

#include "../bcm/bcmctl.h"

#ifdef AUTORUN
	/* Built for the System Folder's Startup Items: run at boot, write the
	 * report, then shut the machine down cleanly. That last part matters --
	 * killing the emulator instead would risk losing the report to an unflushed
	 * HFS+ cache, and it removes the mouse from the loop entirely, which is
	 * worth a great deal given Mac OS mouse acceleration makes scripted
	 * clicking unreliable. */
	#include <ShutDown.h>
#endif

#include "../common/ringread.h"
#include "../ndrv/bcm43xx_ids.h"
#include "../ndrv/log.h"

static FILE *gOut;

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void out(const char *fmt, ...) {
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);

	if (gOut != NULL) {
		va_start(ap, fmt);
		vfprintf(gOut, fmt, ap);
		va_end(ap);
		fflush(gOut); /* the interesting run is the one that ends badly */
	}
}

/* Print a property value as text if it looks like text, hex otherwise. Open
 * Firmware string properties are NUL-terminated and may be several strings
 * concatenated (this is normal for "compatible"), so print all of them. */
static void printValue(const unsigned char *v, unsigned long len) {
	unsigned long i;
	int printable = 1;

	for (i = 0; i < len; i++) {
		if (v[i] == 0) continue;
		if (v[i] < 0x20 || v[i] > 0x7E) { printable = 0; break; }
	}

	if (printable && len > 0) {
		unsigned long start = 0;
		for (i = 0; i < len; i++) {
			if (v[i] == 0) {
				if (i > start) out(" \"%s\"", (const char *)&v[start]);
				start = i + 1;
			}
		}
		if (start < len) out(" \"%.*s\"", (int)(len - start), (const char *)&v[start]);
	} else {
		for (i = 0; i < len && i < 32; i++) out(" %02x", v[i]);
		if (len > 32) out(" ...(%lu bytes)", len);
	}
}

static void dumpProperties(RegEntryID *entry) {
	RegPropertyIter iter;
	RegPropertyNameBuf name;
	Boolean done = false;

	if (RegistryPropertyIterateCreate(entry, &iter) != noErr) return;

	while (RegistryPropertyIterate(&iter, name, &done) == noErr && !done) {
		unsigned char buf[256];
		RegPropertyValueSize size = 0;

		out("      %-24s", name);

		if (RegistryPropertyGetSize(entry, name, &size) == noErr) {
			RegPropertyValueSize want = size > sizeof(buf) ? sizeof(buf) : size;
			if (RegistryPropertyGet(entry, name, buf, &want) == noErr) {
				printValue(buf, want);
			}
		}
		out("\n");
	}

	RegistryPropertyIterateDispose(&iter);
}

/* If this node is a Broadcom PCI device, read its config header directly. */
static void checkForBroadcom(RegEntryID *entry, const char *path) {
	unsigned short vendor = 0, device = 0, subVendor = 0, subDevice = 0;
	unsigned char revision = 0;

	if (ExpMgrConfigReadWord(entry, (LogicalAddress)0x00, &vendor) != noErr) return;
	if (vendor != kVendorBroadcom) return;

	ExpMgrConfigReadWord(entry, (LogicalAddress)0x02, &device);
	ExpMgrConfigReadByte(entry, (LogicalAddress)0x08, &revision);
	ExpMgrConfigReadWord(entry, (LogicalAddress)0x2C, &subVendor);
	ExpMgrConfigReadWord(entry, (LogicalAddress)0x2E, &subDevice);

	out("\n"
	    "  *** BROADCOM DEVICE FOUND ***\n"
	    "      path         %s\n"
	    "      vendor:device %04x:%04x rev %02x\n"
	    "      subsystem     %04x:%04x\n"
	    "      chip          %s\n"
	    "      note          %s\n"
	    "  *** put the node name above into the driver's MATCH_NAME ***\n\n",
	    path, vendor, device, revision, subVendor, subDevice,
	    BcmChipName(device), BcmChipNote(device));
}

/* ------------------------------------------- what the loader found on disk */

/* The "Devices" node carries ExtFolderDrivers / ExtFolderDriversDetailed:
 * the driver loader's own record of the native drivers it found in the
 * Extensions folder at boot. This is the difference between "our driver was
 * rejected as a match" and "the loader never even saw the file", which are
 * completely different problems and otherwise indistinguishable.
 */
static void dumpExtFolderDrivers(void) {
	RegEntryIter iter;
	RegEntryID entry;
	Boolean done = false;
	static unsigned char buf[24576];

	out("\n\nDrivers the loader found in Extensions\n");
	out("======================================\n");

	if (RegistryEntryIterateCreate(&iter) != noErr) return;

	while (RegistryEntryIterate(&iter, kRegIterContinue, &entry, &done) == noErr
	       && !done) {
		RegPropertyValueSize size = sizeof(buf);
		unsigned long i, runStart = 0;
		int inRun = 0;

		if (RegistryPropertyGet(&entry, "ExtFolderDriversDetailed",
		                        buf, &size) != noErr)
			continue;

		out("ExtFolderDriversDetailed: %lu bytes\n", (unsigned long)size);
		out("(printable strings of 4+ characters)\n");

		/* The layout is undocumented, so just surface the strings in it --
		 * enough to answer whether our file is listed. */
		for (i = 0; i < size; i++) {
			int printable = (buf[i] >= 0x20 && buf[i] <= 0x7E);
			if (printable && !inRun) { inRun = 1; runStart = i; }
			else if (!printable && inRun) {
				inRun = 0;
				if (i - runStart >= 4) {
					out("  %.*s\n", (int)(i - runStart), (const char *)&buf[runStart]);
				}
			}
		}
		if (inRun && size - runStart >= 4) {
			out("  %.*s\n", (int)(size - runStart), (const char *)&buf[runStart]);
		}
		break;
	}

	RegistryEntryIterateDispose(&iter);
}

/* ------------------------------------------------------- driver log dump */

static void reportLine(void *ctx, const char *line, uint32_t len) {
	(void)ctx; (void)len;
	out("  | %s\n", line);
}

/* Find the driver's published ring buffer and print whatever it logged.
 *
 * This is the whole debug harness minus the network hop, and it runs in one
 * boot with no GUI: if the driver loaded and logged, the lines show up in this
 * report. Uses the same RingReader as the relay, so the code being exercised
 * here is the code the relay depends on.
 */
static void dumpDriverLog(void) {
	RegEntryIter iter;
	RegEntryID entry;
	Boolean done = false;
	LogRing *ring = NULL;

	out("\n\nDriver log buffer\n");
	out("=================\n");

	if (RegistryEntryIterateCreate(&iter) != noErr) {
		out("could not iterate the registry\n");
		return;
	}
	while (RegistryEntryIterate(&iter, kRegIterContinue, &entry, &done) == noErr
	       && !done) {
		LogRing *cand = NULL;
		RegPropertyValueSize size = sizeof(cand);
		if (RegistryPropertyGet(&entry, kLogProperty, &cand, &size) != noErr)
			continue;
		if (size != sizeof(cand) || cand == NULL)
			continue;
		ring = cand;
		break;
	}
	RegistryEntryIterateDispose(&iter);

	if (ring == NULL) {
		out("No \"%s\" property found on any node.\n", kLogProperty);
		out("That means the driver never ran DriverStart -- either it was not\n"
		    "loaded at all (wrong match string, or wrong file type), or it was\n"
		    "loaded and died before publishing the buffer.\n");
		return;
	}

	out("Found log buffer at %p\n", (void *)ring);
	out("  magic    %08lx (expected %08lx)\n",
	    (unsigned long)ring->magic, (unsigned long)kLogMagic);
	out("  size     %lu\n", (unsigned long)ring->size);
	out("  writeSeq %lu\n", (unsigned long)ring->writeSeq);

	{
		RingReader rr;
		RingStatus st;
		RingReaderInit(&rr, ring);
		if (!RingReaderValid(&rr)) {
			out("  buffer failed validation -- not dumping it\n");
			return;
		}
		out("--- driver output follows ---\n");
		st = RingReaderDrain(&rr, reportLine, NULL);
		RingReaderFlush(&rr, reportLine, NULL);
		out("--- end (%lu lines, %lu bytes dropped, status %d) ---\n",
		    (unsigned long)rr.lines, (unsigned long)rr.dropped, (int)st);
	}
}

/* Force Open Transport to initialise, then list every port it knows about.
 *
 * Two questions in one, and they are the two that matter right now:
 *
 *   1. Is Open Transport demand-loaded? The driver declares an OT service and
 *      exports the whole OT contract, yet none of ValidateHardware,
 *      GetOTInstallInfo, InitStreamModule or TerminateStreamModule has ever
 *      been called. If OT simply never ran during these boots -- nothing in a
 *      Startup Items probe uses networking -- then that silence means nothing.
 *      InitOpenTransport removes the doubt.
 *
 *   2. Does OT have a port for us? OTPortRecord.fModuleName is the string OT
 *      turns into a fragment name by prefixing kOTModulePrefix ("OTModl$"), so
 *      a port whose fModuleName is "bcmwl" is OT saying it intends to look for
 *      our fragment. Its presence or absence splits the remaining hypotheses
 *      cleanly: a port that exists but never loads us is a fragment or
 *      install_info problem; no port at all is a port-scanner problem, and the
 *      missing OTPortCfg$ fragment becomes the prime suspect.
 *
 * The enumeration is worth having whatever the answer is: it also shows what
 * OT made of the stand-in Ethernet card, which is the closest thing available
 * to a known-good example on this machine.
 */
static void dumpOTPorts(void) {
	OTPortRecord port;
	OTItemCount index = 0;
	OSStatus err;

	out("\n\nOpen Transport ports\n");
	out("====================\n");

	err = InitOpenTransport();
	if (err != noErr) {
		out("InitOpenTransport failed: %d\n", (int)err);
		out("So OT is not running, and its silence so far says nothing about\n"
		    "whether it would ever have adopted the driver.\n");
		return;
	}
	out("InitOpenTransport succeeded -- OT is up.\n\n");

	while (OTGetIndexedPort(&port, index)) {
		out("[%lu] port \"%s\"\n", (unsigned long)index, port.fPortName);
		out("     module   \"%s\"  (would load fragment \"%s%s\")\n",
		    port.fModuleName, kOTModulePrefix, port.fModuleName);
		out("     ref      %08lx  flags %08lx  info %08lx\n",
		    (unsigned long)port.fRef,
		    (unsigned long)port.fPortFlags,
		    (unsigned long)port.fInfoFlags);
		out("     slot     \"%s\"  resource \"%s\"\n",
		    port.fSlotID, port.fResourceInfo);
		out("     %s%s%s\n",
		    (port.fPortFlags & kOTPortIsDLPI) ? "DLPI " : "",
		    (port.fPortFlags & kOTPortIsTPI) ? "TPI " : "",
		    (port.fInfoFlags & kOTPortIsSystemRegistered) ? "system-registered " : "");
		index++;
	}

	if (index == 0) {
		out("OT reports no ports at all, which is a surprise even without our\n"
		    "driver -- the machine has a working Ethernet card.\n");
	} else {
		out("\n%lu port%s total.\n", (unsigned long)index, index == 1 ? "" : "s");
	}

	/* Ask directly as well. OTFindPort matches on port name rather than module
	 * name, and the two need not agree; asking both ways costs nothing and
	 * avoids concluding "absent" from a mismatch in which field to read. */
	if (OTFindPort(&port, "bcmwl")) {
		out("OTFindPort(\"bcmwl\") found a port, module \"%s\".\n",
		    port.fModuleName);
	} else {
		out("OTFindPort(\"bcmwl\") found nothing.\n");
	}

	/* Deliberately no CloseOpenTransport: the point is to leave OT running so
	 * that anything it does lazily still has the chance to happen before the
	 * driver log is read a moment later. */
}

/* Open the port, and find out whether that is what makes OT load the driver.
 *
 * A port now exists and OT still has not loaded OTModl$bcmwl. The remaining
 * explanation that costs nothing to test is that OT loads a DLPI module on
 * demand -- when something actually opens the port -- rather than at
 * registration. Nothing on this machine has any reason to open ours.
 *
 * This is the first thing the project does that can plausibly hang the machine:
 * the driver's DLPI implementation is a stub whose write-side put routine logs
 * and returns, so an OTOpenEndpoint that waits for a DL_INFO_ACK will wait
 * forever. Hence the ordering below -- everything interesting is on disk and
 * flushed before the call is made, so a hang costs the run but not the report.
 */
static volatile OTEventCode gOpenEvent;
static volatile OTResult gOpenResult;
static volatile int gOpenFired;
static EndpointRef gOpenEp;

static pascal void openNotifier(void *ctx, OTEventCode code, OTResult result,
                                void *cookie) {
	(void)ctx;
	gOpenEvent = code;
	gOpenResult = result;
	/* On T_OPENCOMPLETE the cookie is the new endpoint. Keeping it is what lets
	 * us close it again: an endpoint left open stops the machine powering down,
	 * which cost two runs that had to be killed from the host. */
	if (code == T_OPENCOMPLETE) gOpenEp = (EndpointRef)cookie;
	gOpenFired = 1;
}

/* Try one configuration string and report what happened.
 *
 * Asynchronous, deliberately. The synchronous form does not return when the
 * driver fails to answer, and the process that would print the log is the one
 * that is stuck. Opening asynchronously hands control back immediately, so we
 * can give OT a bounded amount of time and then read the ring whether or not
 * the open completed -- and try the next candidate.
 */
static void tryConfiguration(const char *path) {
	OTConfigurationRef cfg;
	OSStatus err;
	long spins;

	out("\n--- OTCreateConfiguration(\"%s\") ---\n", path);
	if (gOut != NULL) fflush(gOut);
	FlushVol(NULL, 0);

	cfg = OTCreateConfiguration(path);
	if (cfg == NULL || cfg == kOTInvalidConfigurationPtr) {
		out("  configuration rejected -- OT cannot build a stack from that name\n");
		return;
	}

	gOpenFired = 0;
	gOpenEp = NULL;
	err = OTAsyncOpenEndpoint(cfg, 0, NULL, openNotifier, NULL);
	out("  OTAsyncOpenEndpoint -> %d\n", (int)err);
	if (err != noErr) return;

	for (spins = 0; spins < 400 && !gOpenFired; spins++) {
		OTIdle();
	}

	if (gOpenFired) {
		out("  notifier fired: code=%08lx result=%d\n",
		    (unsigned long)gOpenEvent, (int)gOpenResult);
	} else {
		out("  notifier did not fire within %ld idle spins\n", spins);
	}

	/* Bind, to exercise the next DLPI primitive.
	 *
	 * OTBind on a bound-nowhere endpoint makes the 8022 module send a
	 * DL_BIND_REQ down to us; the driver log then says whether our DL_BIND_ACK
	 * was accepted. Async like the open, so a driver that never answers costs a
	 * bounded wait rather than the run. */
	if (gOpenEp != NULL) {
		OSStatus berr;
		T8022Address addr;
		TBind req;

		/* A bind with no address returns TBADADDR (-3150 decodes through
		 * XTI2OSStatus as error 1) and never reaches the driver: the 802.2
		 * module rejects it above us, because an 802.2 endpoint binds to a SAP.
		 * So supply one. 0x88B5 is IEEE's "local experimental EtherType 1",
		 * reserved for exactly this and guaranteed not to collide with a real
		 * protocol. The hardware address is left zero -- we are binding a SAP on
		 * our own card, not addressing a peer. */
		OTMemzero(&addr, sizeof(addr));
		addr.fAddrFamily = AF_8022;
		addr.fSAP = 0x88B5;

		OTMemzero(&req, sizeof(req));
		req.addr.buf = (UInt8 *)&addr;
		req.addr.len = k8022BasicAddressLength;
		req.qlen = 0;   /* connectionless: no incoming connections to queue */

		gOpenFired = 0;
		berr = OTBind(gOpenEp, &req, NULL);
		out("  OTBind(sap=0x88B5) -> %d\n", (int)berr);
		if (berr == noErr) {
			for (spins = 0; spins < 400 && !gOpenFired; spins++) OTIdle();
			if (gOpenFired) {
				out("  bind notifier: code=%08lx result=%d\n",
				    (unsigned long)gOpenEvent, (int)gOpenResult);
			} else {
				out("  bind notifier did not fire within %ld idle spins\n", spins);
			}
		}
	}

	/* HOLD THE ENDPOINT OPEN AND TRY TO RECEIVE.
	 *
	 * Without this the probe bound and closed in the same breath, so there was
	 * no bound stream at the moment any frame arrived -- the driver's receive
	 * path had nowhere to deliver to and the run proved only that binding works.
	 *
	 * On an emulator build the driver manufactures ARP frames on a timer (see
	 * src/ndrv/synth.h). A frame arriving here is the end of a chain that starts
	 * at secondary interrupt level in the driver's fragment and crosses into
	 * this process: staged in shared memory, notified, scheduled onto a deferred
	 * task, turned into an mblk with allocb, put upstream, and delivered by the
	 * 802.2 module to this endpoint. Nothing short of receiving one proves the
	 * whole chain.
	 *
	 * Wall-clock rather than idle spins, because the cost of an OTIdle on an
	 * emulated PowerPC is not something to calibrate a timeout against. */
	/* SEND, before holding open to receive.
	 *
	 * This is the only half of the driver's Open Transport integration that
	 * cannot be reached by manufacturing received frames: it starts above us and
	 * goes down. OTSndUData on the bound endpoint produces a DL_UNITDATA_REQ,
	 * which dlpi.c turns into an Ethernet frame and hands to the driver's
	 * transmit hook in the other fragment.
	 *
	 * Note what this needs: nothing. No TCP/IP configuration, no IP address, no
	 * radio -- just an endpoint already bound to a SAP, which we have. The route
	 * through a configured IP stack answering an ARP request would test the same
	 * path with far more setup and one more thing able to go wrong.
	 *
	 * On an emulator loopback build the driver stages each of these straight
	 * back up, so the receive loop below should return them. */
	if (gOpenEp != NULL) {
		enum { kSendCount = 4 };
		static const UInt8 kDest[6] = { 0x02, 0x4F, 0x39, 0x44, 0x53, 0x54 };
		UInt8 payload[64];
		T8022Address to;
		TUnitData ud;
		int i, sent = 0;

		/* A payload whose every byte encodes its own index, so a frame that
		 * comes back mangled is visibly mangled rather than merely the wrong
		 * length. */
		for (i = 0; i < (int)sizeof(payload); i++)
			payload[i] = (UInt8)(0xA0 + i);

		for (i = 0; i < kSendCount; i++) {
			OTResult r;

			OTMemzero(&to, sizeof(to));
			to.fAddrFamily = AF_8022;
			to.fSAP = 0x88B5;
			OTMemcpy(to.fHWAddr, kDest, 6);

			OTMemzero(&ud, sizeof(ud));
			ud.addr.buf = (UInt8 *)&to;
			ud.addr.len = k8022BasicAddressLength;
			ud.udata.buf = payload;
			ud.udata.len = sizeof(payload);

			r = OTSndUData(gOpenEp, &ud);
			if (i == 0) out("  OTSndUData(%lu bytes) -> %d\n",
			                (unsigned long)sizeof(payload), (int)r);
			if (r == noErr) sent++;
			OTIdle();
		}
		out("  sent %d of %d frames downward\n", sent, (int)kSendCount);
		if (gOut != NULL) fflush(gOut);
	}

	if (gOpenEp != NULL) {
		enum { kHoldTicks = 25 * 60 };   /* TickCount is 60/sec */
		UInt8 rxbuf[1600];
		T8022Address rxaddr;
		TUnitData ud;
		OTFlags flags;
		unsigned long deadline = TickCount() + kHoldTicks;
		long got = 0;

		out("  holding the endpoint open ~25s to receive frames\n");
		if (gOut != NULL) fflush(gOut);

		while ((long)(TickCount() - deadline) < 0) {
			OTResult r;

			OTMemzero(&ud, sizeof(ud));
			ud.addr.buf = (UInt8 *)&rxaddr;
			ud.addr.maxlen = sizeof(rxaddr);
			ud.udata.buf = rxbuf;
			ud.udata.maxlen = sizeof(rxbuf);
			flags = 0;

			r = OTRcvUData(gOpenEp, &ud, &flags);
			if (r == noErr) {
				got++;
				/* The first few in full. A count alone would not distinguish
				 * "our synthetic ARP arrived intact" from "something arrived". */
				if (got <= 4) {
					out("  RECEIVED %lu bytes sap=0x%04x from"
					    " %02x:%02x:%02x:%02x:%02x:%02x\n",
					    (unsigned long)ud.udata.len, (unsigned)rxaddr.fSAP,
					    rxaddr.fHWAddr[0], rxaddr.fHWAddr[1],
					    rxaddr.fHWAddr[2], rxaddr.fHWAddr[3],
					    rxaddr.fHWAddr[4], rxaddr.fHWAddr[5]);
					if (ud.udata.len >= 8)
						out("    payload %02x %02x %02x %02x %02x %02x %02x %02x\n",
						    rxbuf[0], rxbuf[1], rxbuf[2], rxbuf[3],
						    rxbuf[4], rxbuf[5], rxbuf[6], rxbuf[7]);
				}
			}
			OTIdle();
		}
		out("  received %ld frames while holding open\n", got);
		if (gOut != NULL) fflush(gOut);
	}

	if (gOpenEp != NULL) {
		OTCloseProvider(gOpenEp);
		gOpenEp = NULL;
		out("  endpoint closed\n");
	}

	if (gOut != NULL) fflush(gOut);
	FlushVol(NULL, 0);
}

/* Which stack actually reaches the driver as DLPI?
 *
 * Opening the bare port name got the driver a TPI T_INFO_REQ (primitive 107),
 * not a DLPI one: OTOpenEndpoint builds a *transport* endpoint, and with
 * nothing between the client and us, the client's TPI arrives raw. A DLPI
 * driver is supposed to sit underneath a converter -- "enet" (kEnetName, module
 * 7101) is the Ethernet one. These candidates test that reading, cheaply,
 * several per boot: OT configuration paths list modules from the top down.
 */
static void tryOpeningOurPort(void) {
	out("\n\nOpening the port\n");
	out("================\n");
	out("Looking for a configuration that reaches the driver as DLPI rather\n"
	    "than TPI. Watch the driver log below for dlpi: lines.\n");

	/* Settled by elimination last run: "tpi8022x,bcmwl" is the stack that
	 * reaches us as DLPI. "enet,bcmwl" and "bcmwl,enet" both fail ENOENT,
	 * "enet(bcmwl)" will not even parse, and plain "enet" opens the built-in
	 * card without involving us. Only the winner is tried now, so that anything
	 * in the driver log is unambiguously attributable to it. */
	tryConfiguration("tpi8022x,bcmwl");
}

/* --------------------------------------------------------- scan test -- */

static void tryScanTest(void) {
	short refNum = 0;
	OSErr err;
	CntrlParam pb;
	int i;

	out("\n\nDriver control interface test\n");
	out("=============================\n");

	err = OpenDriver((ConstStr255Param)"\p.BCM43xx", &refNum);
	if (err != noErr) {
		out("OpenDriver(.BCM43xx) failed: %d — cannot test control interface\n",
		    (int)err);
		return;
	}
	out("opened .BCM43xx (refNum=%d)\n", (int)refNum);

	/* Query state before scan. */
	{
		BcmStsState state;
		memset(&pb, 0, sizeof(pb));
		pb.ioCRefNum = refNum;
		pb.csCode = kBcmStsGetState;
		*(void **)pb.csParam = &state;
		err = PBStatusSync((ParmBlkPtr)&pb);
		if (err == noErr) {
			out("state: mlme=%u bssCount=%lu\n",
			    (unsigned)state.mlmeState, (unsigned long)state.bssCount);
		} else {
			out("GetState failed: %d\n", (int)err);
		}
	}

	/* Start a scan. */
	{
		BcmCtlScanReq req;
		memset(&req, 0, sizeof(req));
		memset(&pb, 0, sizeof(pb));
		pb.ioCRefNum = refNum;
		pb.csCode = kBcmCtlScan;
		*(void **)pb.csParam = &req;
		err = PBControlSync((ParmBlkPtr)&pb);
		out("scan start: %d\n", (int)err);
	}

	/* The driver's own timer moves the scan along; let it work. */
	for (i = 0; i < 12; i++) {
		unsigned long dummy;
		Delay(12, &dummy);
		memset(&pb, 0, sizeof(pb));
		pb.ioCRefNum = refNum;
		pb.csCode = kBcmCtlPoll;
		*(void **)pb.csParam = NULL;
		PBControlSync((ParmBlkPtr)&pb);
	}
	{ unsigned long dummy; Delay(12, &dummy); }

	/* Read the BSS list. */
	{
		BcmStsBssList list;
		uint32_t j;

		memset(&list, 0, sizeof(list));
		memset(&pb, 0, sizeof(pb));
		pb.ioCRefNum = refNum;
		pb.csCode = kBcmStsGetBssList;
		*(void **)pb.csParam = &list;
		err = PBStatusSync((ParmBlkPtr)&pb);
		if (err != noErr) {
			out("GetBssList failed: %d\n", (int)err);
			return;
		}

		out("%lu network%s found:\n", (unsigned long)list.count,
		    list.count == 1 ? "" : "s");

		for (j = 0; j < list.count; j++) {
			BcmStsBssEntry *e = &list.entries[j];
			char ssid[33];
			memcpy(ssid, e->ssid, e->ssidLen);
			ssid[e->ssidLen] = 0;

			out("  %02x:%02x:%02x:%02x:%02x:%02x  ch=%u  %s  \"%s\"\n",
			    e->bssid[0], e->bssid[1], e->bssid[2],
			    e->bssid[3], e->bssid[4], e->bssid[5],
			    (unsigned)e->channel,
			    e->hasRsn ? "WPA2" : (e->hasWpa ? "WPA" : "open"),
			    e->ssidLen > 0 ? ssid : "(hidden)");
		}
	}
}

int main(void) {
	RegEntryIter iter;
	RegEntryID entry;
	Boolean done = false;
	unsigned long count = 0;

	gOut = fopen("os9lives-probe.txt", "w");

	out("os9lives Name Registry probe\n");
	out("============================\n\n");

	if (RegistryEntryIterateCreate(&iter) != noErr) {
		out("could not create a registry iterator -- is the Name Registry present?\n");
		if (gOut) fclose(gOut);
		return 1;
	}

	while (RegistryEntryIterate(&iter, kRegIterContinue, &entry, &done) == noErr
	       && !done) {
		char path[512];

		path[0] = 0;
		/* Note: RegistryCStrEntryToPath takes the buffer size by value, and
		 * there is a separate RegistryEntryToPathSize to ask how much is
		 * needed. A node whose path exceeds our buffer is reported rather than
		 * silently truncated -- during bring-up, a surprise is information. */
		if (RegistryCStrEntryToPath(&entry, path, (RegPathNameSize)sizeof(path))
		    != noErr) {
			RegPathNameSize needed = 0;
			if (RegistryEntryToPathSize(&entry, &needed) == noErr) {
				sprintf(path, "<path too long: needs %lu bytes>",
				        (unsigned long)needed);
			} else {
				strcpy(path, "<unnamed>");
			}
		}

		count++;
		out("[%lu] %s\n", count, path);
		dumpProperties(&entry);
		checkForBroadcom(&entry, path);
	}

	RegistryEntryIterateDispose(&iter);

	out("\n%lu registry entries walked.\n", count);
	dumpExtFolderDrivers();
	/* Before the log dump, not after: if starting OT is what finally makes it
	 * call into the driver, those lines have to already be in the ring by the
	 * time the ring is read. */
	dumpOTPorts();
	dumpDriverLog();

	/* Scan test BEFORE the OT endpoint test. The synthetic beacon timer fires
	 * for a limited window; the OT endpoint hold-open (~25s) consumes most of
	 * it. Running the scan first means beacons are still arriving and the BSS
	 * list is populated rather than empty. */
	tryScanTest();

	/* Last, because it is the only step that can hang, and because the log dump
	 * above is the "before" half of the comparison. */
	tryOpeningOurPort();

	/* Ports again, after the module has been loaded. */
	out("\nPorts again, now that the module has been loaded\n");
	out("================================================\n");
	dumpOTPorts();

	out("\nDriver log again, after the open attempt\n");
	out("========================================\n");
	dumpDriverLog();
	out("If no Broadcom device appeared, the card is either absent, disabled,\n"
	    "or this OS build's PCI enumeration never created a node for it --\n"
	    "which would be a finding in itself, and the next thing to chase.\n");

	if (gOut != NULL) fclose(gOut);

	/* Force the report to disk rather than trusting it to a shutdown.
	 *
	 * fclose only hands the data to the File Manager; the HFS+ volume can still
	 * be holding it in cache. Depending on ShutDwnPower to flush turned out to be
	 * fragile -- once the driver declared an Open Transport service the machine
	 * stopped powering off, and killing the emulator then lost the report
	 * entirely. FlushVol makes the report durable independently of how the
	 * session ends, which matters even more on real hardware where the
	 * interesting run is the one that ends in a hang. */
	FlushVol(NULL, 0);

	/* Set the file type so Finder does not try to open it with SimpleText.
	 * SimpleText refuses files over 32KB, puts up a modal dialog, and blocks
	 * ShutDwnPower — which is how every AUTORUN cycle hangs. Type 'BINA'
	 * has no default handler, so Finder leaves the file alone. */
	{
		FSSpec spec;
		FInfo finfo;
		if (FSMakeFSSpec(0, 0, (ConstStr255Param)"\pos9lives-probe.txt", &spec) == noErr) {
			if (FSpGetFInfo(&spec, &finfo) == noErr) {
				finfo.fdType = 'BINA';
				finfo.fdCreator = 'OS9L';
				FSpSetFInfo(&spec, &finfo);
			}
		}
	}

#ifdef AUTORUN
	/* Close OT before shutting down. An open endpoint left behind causes
	 * ShutDwnPower to hang waiting for OT teardown to complete — which it
	 * never does when an endpoint is still referenced. This was the shutdown
	 * stall that was misattributed to the driver's OT port registration for
	 * several sessions. */
	CloseOpenTransport();

	printf("\nWrote os9lives-probe.txt. Shutting down.\n");
	ShutDwnPower();
	/* not reached */
	return 0;
#else
	printf("\nWrote os9lives-probe.txt. Press return to quit.\n");
	getchar();
	return 0;
#endif
}
