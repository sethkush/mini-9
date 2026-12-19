/* os9lives -- allocating DMA-capable memory on Mac OS 9
 *
 * This is the piece that was missing: dma.c has always wanted a bus address
 * for every ring and buffer, and nothing in the tree produced one.
 *
 * How it works
 * ------------
 * PoolAllocateResident gives non-pageable memory from the system heap.
 * Non-pageable matters absolutely: a paged-out buffer still has a physical
 * address, it just belongs to something else now, and the card would not
 * notice.
 *
 * PrepareMemoryForIO then does two things -- it wires the pages down for the
 * duration and it reports the physical address of each one. The physical
 * addresses are what the descriptors carry.
 *
 * CheckpointIO is the cache-coherency call. On a G4 the CPU has a write-back
 * cache the card cannot see through: a descriptor written by the CPU can sit
 * in cache while the card reads stale memory, and a frame written by the card
 * can be shadowed by a stale cache line the CPU reads instead. Checkpointing
 * between transfers is what makes the two agree. kIOCoherentDataPath is
 * requested as well, but it is a request -- it does not remove the need to
 * checkpoint, and this driver does not assume it was honoured.
 *
 * What this deliberately does not do
 * ----------------------------------
 * It does not scatter-gather. Every block it hands out is physically
 * contiguous or it is refused. That costs flexibility and buys the ability to
 * state, in one sentence, that cpu + n and bus + n address the same byte --
 * which is the assumption every caller makes anyway, usually without saying
 * so.
 *
 * See src/bcm/dmamem.h for the checks, and for what going wrong looks like.
 */

#ifndef OS9LIVES_DMAALLOC_H
#define OS9LIVES_DMAALLOC_H

#include <DriverServices.h>

#include "../bcm/dmamem.h"

/* The largest region this allocator will prepare, in pages. A TX ring, an RX
 * ring and a modest pool of frame buffers fit inside this comfortably; the
 * limit exists so the mapping tables can be fixed-size members rather than a
 * second allocation that also has to be freed on every error path. */
#define kBcmDmaMaxPages 64

typedef struct BcmDmaRegion {
	void              *pool;      /* what PoolAllocateResident returned */
	uint32_t           poolBytes;

	BcmDmaMemBlock     block;     /* the aligned, prepared, usable region */

	IOPreparationTable prep;
	LogicalAddress     logMap[kBcmDmaMaxPages];
	PhysicalAddress    physMap[kBcmDmaMaxPages];
	uint32_t           pages;

	int                prepared;  /* PrepareMemoryForIO succeeded */

	/* Set when the region was created by BcmDmaRegionCreatePaged, which does
	 * NOT require the pages to be physically consecutive. `block.bus` is
	 * meaningless in that case and is left zero, because a single bus address
	 * for the whole region would be a lie: page 3 is not page 0 plus 12KB.
	 * Use BcmDmaRegionPageBlock instead. */
	int                paged;
} BcmDmaRegion;

/* Allocate and prepare `bytes` of page-aligned, physically contiguous,
 * non-pageable memory. Returns kBcmDmaMemOk and fills in `region` on success;
 * on failure nothing is left allocated and `region` is inert.
 *
 * The routing value is applied to the region's base bus address, so callers
 * get a value they can hand straight to a descriptor. */
BcmDmaMemResult BcmDmaRegionCreate(BcmDmaRegion *region, uint32_t bytes,
                                   uint8_t routing);

/* Allocate and prepare `pages` pages of non-pageable memory WITHOUT requiring
 * them to be physically consecutive.
 *
 * This is the allocator for frame buffers, and the reason it exists is in
 * src/bcm/dmamem.h under "the paged layout": buffers need to be contiguous only
 * within themselves, so demanding one contiguous 200KB region -- which a
 * fragmented OS 9 heap cannot supply -- buys nothing. One allocation, one
 * preparation, each page then used independently.
 *
 * Every page is still checked individually for page alignment and for fitting
 * under 1GB. Dropping the contiguity requirement does not drop those: the
 * descriptor's address field is the same 30 bits either way.
 */
BcmDmaMemResult BcmDmaRegionCreatePaged(BcmDmaRegion *region, uint32_t pages);

/* A buffer inside a paged region: `length` bytes at `offset` within page
 * `page`. Fills in both addresses. Refuses anything that would cross out of
 * the page, since the next page is not known to be anywhere in particular. */
BcmDmaMemResult BcmDmaRegionPageBlock(const BcmDmaRegion *region, uint32_t page,
                                      uint32_t offset, uint32_t length,
                                      uint8_t routing, BcmDmaMemBlock *out);

/* Release everything. Safe to call on a zeroed or already-released region,
 * which is what makes the error paths in Create able to share one exit. */
void BcmDmaRegionDestroy(BcmDmaRegion *region);

/* Cache coherency. Call before letting the card read memory the CPU wrote
 * (Output) and after the card has written memory the CPU is about to read
 * (Input). Returns the OSStatus so a caller can log it; a failure here is not
 * recoverable but it IS diagnostic, because silent cache incoherency is
 * otherwise indistinguishable from a descriptor-format bug. */
OSStatus BcmDmaRegionCheckpointOutput(BcmDmaRegion *region);
OSStatus BcmDmaRegionCheckpointInput(BcmDmaRegion *region);

#endif /* OS9LIVES_DMAALLOC_H */
