/* os9lives -- everything around the 802.11 core: crystal, clocks, PCI bridge
 *
 * The 802.11 core sits on a backplane behind a PCI bridge core, with its clock
 * supplied by ChipCommon. None of that was set up by this driver before. The
 * values are from FreeBSD's bhnd (bhndb_pci.c, bhnd_pwrctl.c, chipcreg.h,
 * bhnd_pci_hostb.c), which covers this chip; bcm-specs documents the registers
 * but not their bits. */

#ifndef OS9LIVES_CHIPSET_H
#define OS9LIVES_CHIPSET_H

#include <stdint.h>

#include "backplane.h"
#include "pcibus.h"

typedef struct BcmChipset {
	uint16_t chipId;
	uint8_t  chipRev, chipPkg;
	uint8_t  ccRev;            /* ChipCommon revision */
	uint32_t ccCaps;
	uint32_t pciAddr;          /* the PCI bridge core; 0 if there is none */
	uint8_t  pciRev;
	uint16_t powerupDelay;     /* for 802.11 register 0x6A8, in microseconds */
	int      clockForced;
} BcmChipset;

/* Turn on the crystal and PLL if they are off. BEFORE ANY BACKPLANE ACCESS: a
 * core with no clock does not answer. Returns 1 if it had to be done. */
int  BcmCrystalOn(const BcmPciOps *ops);
/* The PLL, then the crystal, off: the card draws almost nothing, and answers
 * nothing until BcmCrystalOn. For sleep. Returns 1 if it was on. */
int  BcmCrystalOff(const BcmPciOps *ops);
int  BcmCrystalIsOn(const BcmPciOps *ops);   /* config read only; changes nothing */

/* Identify the chip, then set up its clocks and hold the fast one on. */
void BcmChipsetInit(const BcmBus *bus, uint32_t maxCores, BcmChipset *out);

/* The bridge's DMA behaviour. */
void BcmBridgeInit(const BcmBus *bus, const BcmChipset *cs);

/* Let the given core's interrupt through the bridge to the PCI bus. Without
 * this the core raises interrupts that never arrive. Returns 1 if done. */
int  BcmRouteInterrupt(const BcmBus *bus, const BcmPciOps *ops,
                       const BcmChipset *cs, uint32_t coreIndex);

#endif /* OS9LIVES_CHIPSET_H */
