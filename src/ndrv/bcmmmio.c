/* os9lives -- the Mac OS half of the BcmBus; see bcmmmio.h */

#include <stddef.h>
#include <stdint.h>

#include <DriverServices.h>
#include <NameRegistry.h>
#include <PCI.h>

#include "bcmmmio.h"

/* ------------------------------------------------------- byte order --- */

/* PowerPC is big-endian; PCI is little-endian; a value read from a device
 * register therefore arrives byte-reversed and has to be turned back.
 *
 * Unlike the descriptor byte order in dma.c, this one does NOT have to be
 * guessed and left to hardware to disprove. The chip carries a self-check:
 * Broadcom's backplane vendor ID is 0x4243, which is "BC" in ASCII, so
 * BcmPciCheckByteOrder can read any core's ID High and tell whether these
 * functions are doing the right thing. The driver runs that check at startup
 * and says so in the log.
 *
 * If it ever reports SWAPPED, the fix is to make these two functions pass
 * their argument through unchanged -- the pair below is the only place the
 * conversion happens.
 *
 * Config space is NOT swapped here: the Expansion Manager's accessors already
 * return values in host order. Doing it twice would cancel out in a way that
 * looks like it works until a value is not a palindrome. */
static uint32_t swap32(uint32_t v) {
	return ((v & 0x000000FFUL) << 24) | ((v & 0x0000FF00UL) << 8) |
	       ((v & 0x00FF0000UL) >> 8)  | ((v & 0xFF000000UL) >> 24);
}

static uint16_t swap16(uint16_t v) {
	return (uint16_t)(((v & 0x00FFU) << 8) | ((v & 0xFF00U) >> 8));
}

/* ----------------------------------------------------- config space --- */

static uint32_t cfgRead32(void *ctx, uint8_t offset) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;
	UInt32 value = 0xFFFFFFFFUL;

	if (c == NULL || c->device == NULL) return 0xFFFFFFFFUL;
	if (ExpMgrConfigReadLong(c->device, (LogicalAddress)(uintptr_t)offset,
	                         &value) != noErr) {
		/* Fail into the absent-device pattern, not zero: pcibus.c compares the
		 * read-back against what it wrote, and zero could coincide. */
		return 0xFFFFFFFFUL;
	}
	return (uint32_t)value;
}

static void cfgWrite32(void *ctx, uint8_t offset, uint32_t value) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;

	if (c == NULL || c->device == NULL) return;
	ExpMgrConfigWriteLong(c->device, (LogicalAddress)(uintptr_t)offset,
	                      (UInt32)value);
}

/* ------------------------------------------------------------ MMIO --- */

/* SynchronizeIO() after every write, and that is not optional.
 *
 * PowerPC stores to device memory are posted: the CPU considers the store done
 * long before it reaches the card. Every ordered sequence in src/bcm -- the
 * backplane reset's write-read-delay steps, the DMA descriptor stores, the
 * window register itself -- depends on writes actually arriving in the order
 * they were issued. Without a barrier the code is correct and the hardware
 * still sees the wrong order, which is the least debuggable class of fault
 * this project could produce. */
static uint32_t mmioRead32(void *ctx, uint32_t offset) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;

	if (c == NULL || c->bar0 == NULL) return 0xFFFFFFFFUL;
	return swap32(*(volatile uint32_t *)(c->bar0 + offset));
}

static void mmioWrite32(void *ctx, uint32_t offset, uint32_t value) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;

	if (c == NULL || c->bar0 == NULL) return;
	*(volatile uint32_t *)(c->bar0 + offset) = swap32(value);
	SynchronizeIO();
}

static uint16_t mmioRead16(void *ctx, uint32_t offset) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;

	if (c == NULL || c->bar0 == NULL) return 0xFFFF;
	return swap16(*(volatile uint16_t *)(c->bar0 + offset));
}

static void mmioWrite16(void *ctx, uint32_t offset, uint16_t value) {
	BcmMmioContext *c = (BcmMmioContext *)ctx;

	if (c == NULL || c->bar0 == NULL) return;
	*(volatile uint16_t *)(c->bar0 + offset) = swap16(value);
	SynchronizeIO();
}

/* ----------------------------------------------------------- delay --- */

/* A real delay, not a spin count. Duration is milliseconds when positive and
 * microseconds when negative, which is why this negates. The reset sequences
 * ask for 1µs and 150µs waits and treating those as advisory is how a PLL
 * gets read before it has locked. */
static void delayUs(void *ctx, uint32_t us) {
	(void)ctx;
	if (us == 0) return;
	DelayForHardware(DurationToAbsolute((Duration)-(SInt32)us));
}

/* ------------------------------------------------------------- ops --- */

void BcmMmioMakeOps(BcmMmioContext *ctx, BcmPciOps *ops) {
	if (ops == NULL) return;

	ops->ctx = ctx;
	ops->cfgRead32 = cfgRead32;
	ops->cfgWrite32 = cfgWrite32;
	ops->mmioRead32 = mmioRead32;
	ops->mmioWrite32 = mmioWrite32;
	ops->mmioRead16 = mmioRead16;
	ops->mmioWrite16 = mmioWrite16;
	ops->delayUs = delayUs;
}
