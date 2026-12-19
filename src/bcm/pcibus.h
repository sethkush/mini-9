/* os9lives -- a real BcmBus, backed by PCI
 *
 * Everything in src/bcm so far has talked to a BcmBus of function pointers and
 * only ever met a mock. This is the thing that makes those sequences callable:
 * it turns (coreAddr, reg) into an actual access on real silicon.
 *
 * The problem it solves
 * ---------------------
 * The backplane is a 32-bit address space with cores 4KB apart, but only ONE
 * 4KB core window is visible through PCI at a time. Which one is chosen by a
 * register in PCI *config* space (offset 0x80). So every access has to check
 * whether the right core is currently in the window and move it if not --
 * which means a register read can involve a config-space write first.
 *
 * That is why this is worth testing rather than eyeballing. The window logic
 * runs on every single register access in the driver; if it is subtly wrong,
 * every sequence built on top of it reads plausible values from the wrong
 * core. Failures of that shape do not announce themselves.
 *
 * Layering
 * --------
 * This file stays free of Mac OS headers, like the rest of src/bcm, and takes
 * its config-space and MMIO primitives as a BcmPciOps of function pointers.
 * The driver fills those in (src/ndrv/bcmmmio.c); the host tests fill them in
 * with a mock. The byte-swapping and the I/O barriers live on the driver side,
 * because both are architecture-specific and neither is testable here.
 *
 * Source: bcm-v4.sipsolutions.net/Backplane. Unverified against silicon.
 */

#ifndef OS9LIVES_PCIBUS_H
#define OS9LIVES_PCIBUS_H

#include <stdint.h>

#include "backplane.h"

/* The SPROM is not behind the core window. It sits at a fixed offset in BAR0,
 * above the 4KB the window occupies -- 0x1000 for ChipCommon revisions below
 * 31, 0x0800 at and above. It is 16-bit addressed throughout. */
#define kBcmSpromWindowLow  0x1000UL   /* ChipCommon rev < 31 */
#define kBcmSpromWindowHigh 0x0800UL   /* ChipCommon rev >= 31 */

/* A core window is 4KB, so a register offset must fit in it. Anything larger
 * is a caller error, not something to wrap around silently into a neighbour. */
#define kBcmWindowMask      0x0FFFUL

/* The primitives the driver has to supply. Config accesses are 32-bit because
 * the window register is; MMIO comes in both widths because the 802.11 core
 * needs both. */
typedef struct BcmPciOps {
	void    *ctx;
	uint32_t (*cfgRead32)(void *ctx, uint8_t offset);
	void     (*cfgWrite32)(void *ctx, uint8_t offset, uint32_t value);
	uint32_t (*mmioRead32)(void *ctx, uint32_t offset);
	void     (*mmioWrite32)(void *ctx, uint32_t offset, uint32_t value);
	uint16_t (*mmioRead16)(void *ctx, uint32_t offset);
	void     (*mmioWrite16)(void *ctx, uint32_t offset, uint16_t value);
	void     (*delayUs)(void *ctx, uint32_t us);
} BcmPciOps;

typedef struct BcmPciBus {
	BcmPciOps ops;

	/* The window currently believed to be selected, and whether that belief is
	 * worth anything. Cached because otherwise every register access costs a
	 * config write plus a read-back, and the reset sequences do hundreds. */
	uint32_t  currentWindow;
	int       windowKnown;

	/* Counters, not diagnostics-by-side-effect. A driver that had to retry the
	 * window is working but unhappy, and that is worth seeing in the log
	 * without making every access log something. */
	uint32_t  windowSwitches;
	uint32_t  windowRetries;
	uint32_t  windowFailures;

	/* Set once a window write has failed to stick. Every subsequent access is
	 * suspect, so it is recorded rather than forgotten. */
	int       wedged;
} BcmPciBus;

/* Prepare the bus. Does not touch hardware -- in particular it does not assume
 * anything about which window is currently selected, so the first access
 * always programs it. */
void BcmPciBusInit(BcmPciBus *bus, const BcmPciOps *ops);

/* Fill in a BcmBus that routes through this one. The BcmBus keeps a pointer to
 * the BcmPciBus, so the BcmPciBus must outlive it. */
void BcmPciBusBind(BcmPciBus *bus, BcmBus *out);

/* Point the window at the 4KB block containing `coreAddr`. Returns 1 if the
 * window is selected, 0 if the write would not stick after the documented
 * number of retries. */
int BcmPciSelectWindow(BcmPciBus *bus, uint32_t coreAddr);

/* Forget which window is selected. Call after anything that could have moved
 * it behind our back -- a chip reset, a sleep, or a driver restart. */
void BcmPciInvalidateWindow(BcmPciBus *bus);

/* Read the SPROM into `words`. Returns the number of words read. Does not
 * decode: hand the result to SpromDecode. `windowOffset` is one of
 * kBcmSpromWindowLow / High. */
uint32_t BcmPciReadSprom(BcmPciBus *bus, uint32_t windowOffset,
                         uint16_t *words, uint32_t nwords);

/* ------------------------------------------------------- byte order --- */

/* Whether the driver's MMIO accessors are swapping correctly.
 *
 * This is not a guess that has to wait for hardware to be settled -- the chip
 * carries a value that identifies its own byte order. Broadcom's backplane
 * vendor ID is 0x4243, which is "BC" in ASCII, and ASCII text read backwards
 * is obvious. Read any core's ID High register and the vendor field either
 * says 0x4243 (right) or 0x4342 (swapped). Nothing else it could plausibly be.
 *
 * That makes the MMIO byte-order decision self-checking at boot, which is a
 * considerably better position than the descriptor byte order in dma.c, where
 * no such marker exists. */
typedef enum BcmByteOrder {
	kBcmByteOrderOk = 0,      /* vendor reads as 0x4243 -- accessors correct */
	kBcmByteOrderSwapped,     /* vendor reads as 0x4342 -- flip the accessors */
	kBcmByteOrderUnknown      /* neither; the chip is not answering at all */
} BcmByteOrder;

/* Check byte order against the core at `coreAddr`. Core index 0 is ChipCommon
 * on every part this project might meet, so BcmCoreAddress(0) always works and
 * needs nothing to have been identified first. */
BcmByteOrder BcmPciCheckByteOrder(BcmPciBus *bus, uint32_t coreAddr);

const char *BcmByteOrderName(BcmByteOrder order);

#endif /* OS9LIVES_PCIBUS_H */
