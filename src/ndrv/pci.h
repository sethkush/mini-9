/* os9lives -- PCI config space and BAR helpers */

#ifndef OS9LIVES_PCI_H
#define OS9LIVES_PCI_H

#include <stdint.h>
#include <NameRegistry.h>

/* Standard PCI config space offsets we care about during enumeration. */
#define kPCIVendorID       0x00
#define kPCIDeviceID       0x02
#define kPCICommand        0x04
#define kPCIStatus         0x06
#define kPCIRevisionID     0x08
#define kPCIClassCode      0x09
#define kPCIBaseAddr0      0x10
#define kPCISubsystemVID   0x2C
#define kPCISubsystemID    0x2E
#define kPCICapPtr         0x34
#define kPCIInterruptLine  0x3C

/* PCI command register bits. */
#define kPCICmdIOSpace     0x0001
#define kPCICmdMemSpace    0x0002
#define kPCICmdBusMaster   0x0004

/* Resolve the six BARs of a device to logical (CPU-visible) addresses, using
 * the "assigned-addresses" and "AAPL,address" Name Registry properties that
 * Open Firmware and the Mac OS PCI bus enumerator leave on the node.
 *
 * Entries for BARs that are absent, or that are I/O rather than memory space,
 * are left NULL. Derived from the equivalent routine in Elliot Nunn's
 * classicvirtio (MIT licence) -- see docs/01-toolchain.md for provenance.
 */
void PCIFindLogicalBARs(RegEntryID *device, void *barArray[6]);

/* Log the interesting parts of the device's config header. Enumeration-only:
 * this touches config space, never the device's own registers, so it is safe
 * to call before we know anything about the chip. */
void PCILogConfigHeader(RegEntryID *device);

/* Enable memory-space decoding and bus mastering. Returns the command
 * register value as left behind. */
uint16_t PCIEnableMemoryAndMaster(RegEntryID *device);

/* Enable memory-space decoding ONLY, leaving bus mastering off.
 *
 * This is what register access needs, and it is deliberately less than the
 * function above. Bus mastering is what lets the chip initiate writes into
 * host memory; until the DMA rings are actually being programmed there is
 * nothing it could legitimately want to write, and Mac OS 9 has neither an
 * IOMMU nor memory protection to contain it if it writes anyway. Reading
 * registers and the SPROM does not need it, so this does not enable it.
 *
 * Note the limit of that: it does not CLEAR the bit either, and Mac OS may
 * have set it during enumeration -- on the emulator it is already on before
 * the driver runs. The log reports what it observes rather than what was
 * intended. Clearing it would mean overriding a decision the OS made about a
 * device it enumerated, which is a bigger intervention than this needs. */
uint16_t PCIEnableMemorySpace(RegEntryID *device);

#endif /* OS9LIVES_PCI_H */
