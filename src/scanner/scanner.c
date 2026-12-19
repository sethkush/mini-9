/* os9lives -- Open Transport port scanner
 *
 * Why this exists at all is the whole finding of docs/05: declaring an Open
 * Transport service in the driver description and exporting the OT contract is
 * not enough, because nothing in that contract registers a *port*. OT only
 * loads a module once a port naming it exists, and ports are created by port
 * scanners -- separate code fragments, loaded by OT, which call OTRegisterPort.
 * Without one, the driver's OT entry points are never called, silently, which
 * is exactly what we observed for several boots.
 *
 * The shape of this file is taken from Apple's own, in
 * "System Folder/Extensions/Apple Enet DLPI Support", which packages three
 * fragments in one file: OTModl$USBEnet (the driver), OTPortCfg$USBEnetCfgHelper
 * (the control panel's name and icon helper), and OTKrnl$USBOTPortScanner --
 * 1672 bytes, importing exactly OTRegisterPort, OTUnregisterPort,
 * OTCreatePortRef, OTStrCopy and OTMemzero from OTKernelUtilLib, and exporting
 * OTScanPorts. This is the same thing for a PCI card.
 *
 * How OT finds it is not the fragment name -- that is only a convention. It is
 * the 'otan' extension in the cfrg resource declaring interfaceID
 * "OTKrnl$pScnr" (kOTPortScannerInterfaceID). See scanner.r.
 */

#ifndef OTKERNEL
	#define OTKERNEL 1
#endif

#include <OpenTransport.h>
#include <OpenTransportKernel.h>
#include <OpenTransportProtocol.h>

#include <NameRegistry.h>

#include "../common/findlog.h"
#include "../ndrv/log.h"

/* The OT module name. OT prefixes kOTModulePrefix to this to get the fragment
 * name it loads, so this must agree with the "OTModl$bcmwl" in the driver's own
 * cfrg -- see src/otmod/otmod.r. */
#define kModuleName "radio"
/* The port's name. Not "enet...", although Apple's control strip only looks
 * at ports so named: in QEMU an "enet" port of ours took TCP/IP's Ethernet
 * configuration at startup and the Mac waited for the network for ever. The
 * AirPort application and TCP/IP go by the module name and the helper. */
#define kPortName   "radio"
/* OT loads "OTPortCfg$radio" for the name TCP/IP shows ("AirPort"). */
#define kConfigName "radio"

/* Saved so OTClosePorts can unregister exactly what OTScanPorts registered.
 * OTUnregisterPort takes the port NAME, not the ref, so we keep both. */
static OTPortRef gPortRef = 0;
static char      gPortName[kMaxPortNameSize];
static int       gPortRegistered = 0;

/* Which Name Registry node to look for, kept deliberately in step with the
 * driver's MATCH_NAME: a port for a card that is not fitted would be worse than
 * no port at all, because OT would then try to load a driver that cannot
 * attach to anything. Same build-time override as the driver, so `make emu`
 * moves both. */
#ifndef MATCH_NAME_C
	#define MATCH_NAME_C "pci14e4,4320"   /* see driverdesc.c */
#endif

static int strEq(const char *a, const char *b) {
	while (*a && *a == *b) { a++; b++; }
	return *a == 0 && *b == 0;
}

/* Find our device's node, and while we are there adopt the driver's log ring so
 * that everything ends up in one transcript in the right order.
 *
 * Returns true if the node was found; fills entry.
 */
static Boolean findOurNode(RegEntryID *entry) {
	RegEntryIter iter;
	Boolean done = false;
	Boolean found = false;

	if (RegistryEntryIterateCreate(&iter) != noErr) return false;

	while (!found &&
	       RegistryEntryIterate(&iter, kRegIterContinue, entry, &done) == noErr &&
	       !done) {
		RegPropertyValueSize size = 0;
		char name[64];

		size = (RegPropertyValueSize)sizeof(name);
		if (RegistryPropertyGet(entry, "name", name, &size) != noErr) continue;
		name[sizeof(name) - 1] = 0;
		if (!strEq(name, MATCH_NAME_C)) {
			/* The loader matches "compatible" as well as "name", and in the
			 * emulator the node is called rtl8139 while its compatible string
			 * is pci10ec,8139 -- so checking only "name" would miss exactly the
			 * case we test against. compatible holds several NUL-separated
			 * strings; walk them all. */
			char compat[256];
			RegPropertyValueSize clen = (RegPropertyValueSize)sizeof(compat);
			unsigned long i = 0, start = 0;
			int hit = 0;

			if (RegistryPropertyGet(entry, "compatible", compat, &clen) != noErr)
				continue;
			for (i = 0; i < (unsigned long)clen && !hit; i++) {
				if (compat[i] == 0) {
					if (strEq(&compat[start], MATCH_NAME_C)) hit = 1;
					start = i + 1;
				}
			}
			if (!hit) continue;
		}
		found = true;
	}

	RegistryEntryIterateDispose(&iter);
	return found;
}

/* OT's entry point. Called once with kOTInitialScan at startup, and again with
 * kOTScanAfterSleep on wake. */
void OTScanPorts(UInt32 scanType);

void OTScanPorts(UInt32 scanType) {
	RegEntryID entry;
	OTPortRecord port;
	OSStatus err;

	if (!findOurNode(&entry)) {
		/* Nothing to register. Not an error: this extension will be sitting in
		 * the Extensions folder of machines with no card in them. */
		return;
	}

	AttachToPublishedLog();
	LogPrintf("scan: OTScanPorts(%s)\n",
	          scanType == kOTInitialScan ? "initial" : "after-sleep");

	OTMemzero(&port, sizeof(port));

	/* Let OT compose the port ref rather than writing the bits by hand. The
	 * built-in Ethernet's ref is 0x040a0000 and decoding it by inspection was
	 * ambiguous, which is a good reason to use the documented constructor and
	 * not a hand-rolled constant.
	 *
	 * Slot 1 keeps us clear of the built-in Ethernet at slot 0 while both exist
	 * in the emulator; on the Mac mini the AirPort card is the only 802.11
	 * device and this can be revisited once a real node is in front of us. */
	port.fRef = OTCreatePortRef(kOTPCIBus, kOTEthernetDevice, 1, 0);
	port.fPortFlags = kOTPortIsActive;
	port.fInfoFlags = kOTPortIsDLPI;
	port.fCapabilities = 0;
	port.fNumChildPorts = 0;
	port.fChildPorts = NULL;

	/* fPortName is an out parameter as much as an in one: OTRegisterPort
	 * returns the name the port was actually registered under, which is how
	 * "gmac" becomes the port "enet0". Seed it with the module name and read
	 * back what we were given. */
	OTStrCopy(port.fPortName, kPortName);
	OTStrCopy(port.fModuleName, kModuleName);
	port.fSlotID[0] = 0;

	/* What OT prefixes with kPortConfigLibPrefix to find the OTPortCfg$
	 * fragment that supplies the user-visible name and icon: ours lives in
	 * the WirelessAPI file (src/wirelessapi). */
	OTStrCopy(port.fResourceInfo, kConfigName);

	err = OTRegisterPort(&port, NULL);
	if (err != noErr) {
		LogPrintf("scan: OTRegisterPort failed: %d\n", (int)err);
		return;
	}

	gPortRef = port.fRef;
	OTStrCopy(gPortName, port.fPortName);
	gPortRegistered = 1;

	LogPrintf("scan: registered port \"%s\" module \"%s\" ref=%08x\n",
	          port.fPortName, port.fModuleName, (unsigned)port.fRef);
	LogPrintf("scan: OT should now load \"%s%s\"\n",
	          kOTModulePrefix, port.fModuleName);
}

/* Called by OT during shutdown. Without this, OT sees a registered port
 * with no cleanup path and the shutdown sequence hangs — ShutDwnPower
 * never completes.
 *
 * Apple's own port scanners (e.g. USBOTPortScanner in Apple Enet DLPI
 * Support) export OTClosePorts alongside OTScanPorts. The fact that OT
 * calls it only during shutdown, and only for port scanners that export it,
 * is why the stall was initially reproducible: omitting the export is not
 * a compile error, it is a hang 90 seconds into a test run. */
void OTClosePorts(void);

void OTClosePorts(void) {
	AttachToPublishedLog();

	if (!gPortRegistered) {
		LogPrintf("scan: OTClosePorts -- nothing to unregister\n");
		return;
	}

	LogPrintf("scan: OTClosePorts -- unregistering port \"%s\" ref=%08x\n",
	          gPortName, (unsigned)gPortRef);
	OTUnregisterPort(gPortName, NULL);
	gPortRegistered = 0;
}
