/* os9lives -- the Mac OS half of the BcmBus
 *
 * src/bcm/pcibus.c owns the window logic and stays free of Mac OS headers so
 * it can be tested on the build host. This file supplies the four things that
 * genuinely cannot be: PCI config accesses through the Expansion Manager,
 * memory-mapped reads and writes through the BAR, the I/O barriers those
 * writes need on PowerPC, and a real microsecond delay.
 *
 * Nothing here has a host test, by construction -- it is the part that only
 * means anything against real silicon. So it is kept as small and as dull as
 * possible, and everything with a decision in it lives on the other side of
 * the boundary.
 */

#ifndef OS9LIVES_BCMMMIO_H
#define OS9LIVES_BCMMMIO_H

#include <stdint.h>
#include <NameRegistry.h>

#include "../bcm/pcibus.h"

/* Context the accessors need: which device for config space, and where its
 * BAR0 landed in logical address space. */
typedef struct BcmMmioContext {
	RegEntryID      *device;
	volatile uint8_t *bar0;
} BcmMmioContext;

/* Fill in a BcmPciOps that talks to real hardware. `ctx` must outlive it. */
void BcmMmioMakeOps(BcmMmioContext *ctx, BcmPciOps *ops);

#endif /* OS9LIVES_BCMMMIO_H */
