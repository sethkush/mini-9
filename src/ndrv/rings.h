/* os9lives -- allocating the DMA rings and frame buffers for real
 *
 * Everything under this was written before anything called it: dmaalloc.c can
 * allocate and prepare memory, dmamem.c can check and slice it, ringset.c can
 * drive a ring built from it. This is the file that actually asks for the
 * memory and hands the pieces to the right places, which is the step that
 * turns four modules into a driver.
 *
 * Three allocations, not fifty
 * ---------------------------
 * The naive shape is one allocation per buffer: sixty-four of them, each
 * over-allocated by a page so it can be page-aligned, which is 400KB of
 * resident system heap to hold 200KB of buffers. This asks for three regions
 * instead:
 *
 *   - one page for the transmit descriptor ring   (contiguous, trivially)
 *   - one page for the receive descriptor ring    (contiguous, trivially)
 *   - one paged region for all the frame buffers  (contiguity NOT required)
 *
 * The rings get their own pages because the card walks a ring as one block and
 * because kBcmDmaRingAlign demands a 4K boundary; at 32 slots a ring is only
 * 256 bytes, so most of each page is slack, and that is fine -- it is two
 * pages, once.
 *
 * The buffers share one paged region because each buffer only has to be
 * contiguous within itself. See "the paged layout" in src/bcm/dmamem.h for why
 * that distinction is what makes this work on a fragmented heap at all.
 *
 * Order of operations, which is not negotiable
 * -------------------------------------------
 * Memory, then rings, then the interrupt path, then -- last -- interrupts
 * enabled at the chip. The moment BcmIntrEnable runs, the card may interrupt,
 * and the bottom half must already have somewhere to put a frame. Doing this
 * in the wrong order does not crash; it silently drops the first frames and
 * lies about it in the counters, which is worse.
 */

#ifndef OS9LIVES_RINGS_H
#define OS9LIVES_RINGS_H

#include <DriverServices.h>

#include "../bcm/ringset.h"
#include "dmaalloc.h"

typedef struct BcmRings {
	BcmDmaRegion txDesc;
	BcmDmaRegion rxDesc;
	BcmDmaRegion bufs;

	BcmDmaMemBlock txBlocks[kBcmTxSlots];
	BcmDmaMemBlock rxBlocks[kBcmRxSlots];

	int allocated;
} BcmRings;

/* How many pages the buffer region needs. Exposed so that the figure can be
 * logged and checked against kBcmDmaMaxPages before anything is allocated,
 * rather than discovered as a failure part-way through. */
uint32_t BcmRingsBufferPages(void);

/* Allocate everything and build both rings into `set`.
 *
 * Does NOT program the engines -- BcmRingSetStart does that, and it is left to
 * the caller because it must not happen until the 802.11 core is out of reset
 * and its microcode is running. Allocating memory is safe at any time; telling
 * a dead core about it is not.
 *
 * On failure nothing is left allocated and `set` is left invalid. There is no
 * partial success by design: a ring set with some slots unbacked would hand the
 * card a descriptor pointing at physical address zero, which on this machine is
 * the system globals rather than a fault.
 */
BcmDmaMemResult BcmRingsCreate(BcmRings *rings, BcmRingSet *set);

/* Release everything. Safe on a zeroed or already-released structure.
 *
 * The caller must have stopped the DMA engines first. This cannot check that,
 * and freeing memory a running engine still holds descriptors for is the one
 * mistake here that corrupts another part of the system rather than this one.
 */
void BcmRingsDestroy(BcmRings *rings);

#endif /* OS9LIVES_RINGS_H */
