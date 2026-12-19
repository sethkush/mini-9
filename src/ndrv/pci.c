/* os9lives -- PCI config space and BAR helpers */

#include <stdint.h>

#include <NameRegistry.h>
#include <PCI.h>

#include "bcm43xx_ids.h"
#include "log.h"
#include "pci.h"

#define kMaxAddrs 10

void PCIFindLogicalBARs(RegEntryID *device, void *barArray[6]) {
	uint32_t assignAddrs[5 * kMaxAddrs];
	void *applAddrs[kMaxAddrs];
	RegPropertyValueSize size;
	int i;

	for (i = 0; i < 6; i++) barArray[i] = NULL;
	for (i = 0; i < 5 * kMaxAddrs; i++) assignAddrs[i] = 0;
	for (i = 0; i < kMaxAddrs; i++) applAddrs[i] = NULL;

	/* "assigned-addresses" holds a list of 5-word PCI address triples; the
	 * i'th triple corresponds to the i'th entry of "AAPL,address", which is
	 * where Mac OS mapped it into logical address space. */
	size = sizeof(assignAddrs);
	if (RegistryPropertyGet(device, "assigned-addresses", assignAddrs, &size) != noErr) {
		LogPrintf("pci: no assigned-addresses property -- device not mapped?\n");
		return;
	}

	size = sizeof(applAddrs);
	if (RegistryPropertyGet(device, "AAPL,address", applAddrs, &size) != noErr) {
		LogPrintf("pci: no AAPL,address property -- no logical mapping\n");
		return;
	}

	for (i = 0; i < kMaxAddrs; i++) {
		uint8_t bar;

		/* Top two bits of the phys.hi word give the address space; 2 and 3 are
		 * 32- and 64-bit memory space. Skip config and I/O space. */
		if (((assignAddrs[i * 5] >> 24) & 3) < 2) continue;

		/* Low byte is the config-space offset of the BAR (0x10, 0x14, ...) */
		bar = (uint8_t)assignAddrs[i * 5];
		if (bar < kPCIBaseAddr0) continue;
		if ((bar - kPCIBaseAddr0) % 4) continue;
		bar = (uint8_t)((bar - kPCIBaseAddr0) / 4);
		if (bar > 5) continue;

		barArray[bar] = applAddrs[i];
	}
}

void PCILogConfigHeader(RegEntryID *device) {
	uint16_t vendor = 0, deviceID = 0, command = 0, status = 0;
	uint16_t subVendor = 0, subDevice = 0;
	uint8_t revision = 0, intLine = 0, capPtr = 0;
	uint32_t classCode = 0;
	void *bars[6];
	int i;

	ExpMgrConfigReadWord(device, (LogicalAddress)kPCIVendorID, &vendor);
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCIDeviceID, &deviceID);
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCICommand, &command);
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCIStatus, &status);
	ExpMgrConfigReadByte(device, (LogicalAddress)kPCIRevisionID, &revision);
	ExpMgrConfigReadLong(device, (LogicalAddress)kPCIClassCode, &classCode);
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCISubsystemVID, &subVendor);
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCISubsystemID, &subDevice);
	ExpMgrConfigReadByte(device, (LogicalAddress)kPCICapPtr, &capPtr);
	ExpMgrConfigReadByte(device, (LogicalAddress)kPCIInterruptLine, &intLine);

	LogPrintf("pci: vendor=%04x device=%04x rev=%02x class=%06x\n",
	          vendor, deviceID, revision, classCode >> 8);
	LogPrintf("pci: subsystem=%04x:%04x command=%04x status=%04x\n",
	          subVendor, subDevice, command, status);
	LogPrintf("pci: capptr=%02x intline=%02x\n", capPtr, intLine);

	if (vendor == kVendorBroadcom) {
		LogPrintf("pci: chip=%s (%s)\n",
		          BcmChipName(deviceID), BcmChipNote(deviceID));
	} else {
		LogPrintf("pci: NOT a Broadcom part -- we matched the wrong node!\n");
	}

	PCIFindLogicalBARs(device, bars);
	for (i = 0; i < 6; i++) {
		if (bars[i] != NULL) LogPrintf("pci: BAR%d -> %p\n", i, bars[i]);
	}
}

uint16_t PCIEnableMemorySpace(RegEntryID *device) {
	uint16_t command = 0;

	ExpMgrConfigReadWord(device, (LogicalAddress)kPCICommand, &command);
	command |= kPCICmdMemSpace;
	ExpMgrConfigWriteWord(device, (LogicalAddress)kPCICommand, command);

	command = 0;
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCICommand, &command);

	/* Report bus mastering as observed, not as intended. We do not set it --
	 * but we do not clear it either, and Mac OS may well have enabled it
	 * during enumeration. Saying "off (deliberately)" when the bit is
	 * actually on would be the driver lying to its own log, which is the one
	 * thing this project cannot afford. */
	LogPrintf("pci: memory space %s; bus mastering %s, not enabled by us "
	          "(command=%04x)\n",
	          (command & kPCICmdMemSpace) ? "ENABLED" : "DID NOT STICK",
	          (command & kPCICmdBusMaster) ? "was already ON" : "off",
	          command);
	return command;
}

uint16_t PCIEnableMemoryAndMaster(RegEntryID *device) {
	uint16_t command = 0;

	ExpMgrConfigReadWord(device, (LogicalAddress)kPCICommand, &command);
	command |= (kPCICmdMemSpace | kPCICmdBusMaster);
	ExpMgrConfigWriteWord(device, (LogicalAddress)kPCICommand, command);

	/* Read back: on some bridges a write that the hardware declines is silent,
	 * and we would rather find that out here than when a DMA read returns
	 * nothing later. */
	command = 0;
	ExpMgrConfigReadWord(device, (LogicalAddress)kPCICommand, &command);
	LogPrintf("pci: command register now %04x%s\n", command,
	          (command & kPCICmdMemSpace) ? "" : " -- MEM BIT DID NOT STICK");
	return command;
}
