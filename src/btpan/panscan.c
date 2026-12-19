/* os9lives -- Bluetooth PAN: the Open Transport port scanner
 *
 * Registers the port "btpan" so Open Transport loads OTModl$btpan for it and
 * TCP/IP offers "Bluetooth" under Connect via. The same job as
 * src/scanner/scanner.c does for the AirPort card, without a card: the port is
 * there whenever this file is, and it is the Bluetooth host's business whether
 * anything is connected behind it (the link goes up when a PAN connection is
 * made). Modelled on Apple's USB Ethernet scanner, which also has no PCI node. */

#ifndef OTKERNEL
	#define OTKERNEL 1
#endif
#include <OpenTransport.h>
#include <OpenTransportKernel.h>

#include "../common/findlog.h"
#include "../common/findhandoff.h"
#include "../ndrv/log.h"
#include "btpan.h"
#include <Files.h>
#include <Folders.h>
#include "../btd/btsettings.h"

/* Give the port this module's address before TCP/IP asks for it: TCP/IP opens
 * the port during startup, before the Bluetooth host runs, and keeps the
 * address it is given then (a stand-in, otherwise: the Mac had a new
 * identity on the network every startup, 2026-12-17). The host saves the
 * address in its settings file; at the first startup there is none yet. */
static void PreloadAddress(void) {
	BcmHandoff *h = FindPublishedHandoff();
	FSSpec spec;
	short v, ref;
	long d, n;
	SetHead head;
	SetPan t;
	if (h == NULL || h->haveAddress) return;
	if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kDontCreateFolder, &v, &d) != noErr) return;
	if (FSMakeFSSpec(v, d, kBtSettingsName, &spec) != noErr) return;
	if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
	n = sizeof(head);
	if (FSRead(ref, &n, &head) == noErr && n == sizeof(head) && head.magic == 'o9bs' && head.version == 1 && head.nDev <= 64 &&
	    SetFPos(ref, fsFromStart, (long)(sizeof(head) + head.nDev * sizeof(SetDev))) == noErr) {
		n = sizeof(t);
		if (FSRead(ref, &n, &t) == noErr && n == sizeof(t) && t.magic == 'o9bn' &&
		    (t.me[0] | t.me[1] | t.me[2] | t.me[3] | t.me[4] | t.me[5])) {
			OTMemcpy(h->macAddress, t.me, 6);
			h->haveAddress = 1;
			LogPrintf("panscan: address %02x:%02x:%02x:%02x:%02x:%02x from the Bluetooth settings\n",
			          t.me[0], t.me[1], t.me[2], t.me[3], t.me[4], t.me[5]);
		}
	}
	(void)FSClose(ref);
}

static int gRegistered;
static char gPortName[kMaxModuleNameSize];      /* OTUnregisterPort takes the name, not the ref */

void OTScanPorts(UInt32 scanType);
void OTScanPorts(UInt32 scanType) {
	OTPortRecord port;
	OSStatus err;
	AttachToPublishedLog();
	LogPrintf("panscan: OTScanPorts(%s)\n", scanType == kOTInitialScan ? "initial" : "after sleep");
	if (gRegistered) return;
	if (scanType == kOTInitialScan) PreloadAddress();
	OTMemzero(&port, sizeof(port));
	port.fRef = OTCreatePortRef(PAN_BUS, kOTEthernetDevice, PAN_SLOT, 0);
	port.fPortFlags = kOTPortIsActive;
	port.fInfoFlags = kOTPortIsDLPI;
	OTStrCopy(port.fPortName, kPanModuleName);
	OTStrCopy(port.fModuleName, kPanModuleName);
	OTStrCopy(port.fResourceInfo, kPanModuleName);     /* OTPortCfg$btpan: the name TCP/IP shows */
	err = OTRegisterPort(&port, NULL);
	if (err != noErr) { LogPrintf("panscan: OTRegisterPort failed: %d\n", (int)err); return; }
	OTStrCopy(gPortName, port.fPortName);
	gRegistered = 1;
	LogPrintf("panscan: registered port \"%s\" ref %08x\n", port.fPortName, (unsigned)port.fRef);
}

/* Without this OT's shutdown waits for a port it cannot close (see scanner.c). */
void OTClosePorts(void);
void OTClosePorts(void) {
	AttachToPublishedLog();
	if (!gRegistered) return;
	(void)OTUnregisterPort(gPortName, NULL);
	gRegistered = 0;
	LogPrintf("panscan: port unregistered\n");
}
