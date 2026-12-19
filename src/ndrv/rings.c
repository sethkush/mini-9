/* os9lives -- allocating the rings for real; see rings.h */

#include <string.h>

#include "log.h"
#include "rings.h"

/* The card sees our memory at 0x40000000 and up, so every address it is given
 * carries that. A ring's own address goes straight into a register and has it
 * added here. A buffer's goes into a descriptor, and BcmDmaSetDescriptor adds
 * it there: adding it here as well made every descriptor be refused. */
#define kBcmRingRouting   kBcmDmaRouteClient
#define kBcmBufferRouting kBcmDmaRouteNone

uint32_t BcmRingsBufferPages(void) {
	return BcmDmaMemPagesFor(kBcmRxSlots, kBcmRxBufferSize, kBcmDmaPageSize) +
	       BcmDmaMemPagesFor(kBcmTxSlots, kBcmTxBufferSize, kBcmDmaPageSize);
}

void BcmRingsDestroy(BcmRings *rings) {
	if (rings == NULL) return;

	BcmDmaRegionDestroy(&rings->bufs);
	BcmDmaRegionDestroy(&rings->rxDesc);
	BcmDmaRegionDestroy(&rings->txDesc);
	memset(rings, 0, sizeof(*rings));
}

/* Carve `count` buffers of `size` out of the paged region, starting at page
 * `firstPage`. Returns kBcmDmaMemOk only if every one of them came out valid --
 * a partially filled block array is the shape that produces a descriptor
 * pointing at address zero. */
static BcmDmaMemResult carveBuffers(const BcmDmaRegion *region,
                                    uint32_t firstPage, uint32_t count,
                                    uint32_t size, BcmDmaMemBlock *out) {
	uint32_t i;

	for (i = 0; i < count; i++) {
		uint32_t page, offset;
		BcmDmaMemResult r;

		if (!BcmDmaMemPagePlace(i, count, size, kBcmDmaPageSize,
		                        &page, &offset))
			return kBcmDmaMemTooBig;

		r = BcmDmaRegionPageBlock(region, firstPage + page, offset, size,
		                          kBcmBufferRouting, &out[i]);
		if (r != kBcmDmaMemOk) {
			LogPrintf("rings: buffer %u (page %u+%u offset %u): %s\n",
			          (unsigned)i, (unsigned)firstPage, (unsigned)page,
			          (unsigned)offset, BcmDmaMemResultName(r));
			return r;
		}
	}
	return kBcmDmaMemOk;
}

BcmDmaMemResult BcmRingsCreate(BcmRings *rings, BcmRingSet *set) {
	uint32_t rxPages, txPages, totalPages, ringBytes;
	BcmDmaMemResult r;

	if (rings == NULL || set == NULL) return kBcmDmaMemNoMemory;
	memset(rings, 0, sizeof(*rings));
	memset(set, 0, sizeof(*set));

	ringBytes = BcmDmaMemRingBytes(kBcmRxSlots);
	if (ringBytes == 0) {
		LogPrintf("rings: %u slots is not a size the engine can serve\n",
		          (unsigned)kBcmRxSlots);
		return kBcmDmaMemTooBig;
	}

	rxPages = BcmDmaMemPagesFor(kBcmRxSlots, kBcmRxBufferSize, kBcmDmaPageSize);
	txPages = BcmDmaMemPagesFor(kBcmTxSlots, kBcmTxBufferSize, kBcmDmaPageSize);
	totalPages = rxPages + txPages;

	/* Checked before a single byte is allocated. The mapping tables inside a
	 * BcmDmaRegion are fixed-size members, so exceeding them is a compile-time
	 * fact discovered at run time -- worth reporting as the arithmetic it is
	 * rather than as an allocation failure it is not. */
	if (rxPages == 0 || txPages == 0 || totalPages > kBcmDmaMaxPages) {
		LogPrintf("rings: need %u pages (%u rx + %u tx), limit is %u\n",
		          (unsigned)totalPages, (unsigned)rxPages, (unsigned)txPages,
		          (unsigned)kBcmDmaMaxPages);
		return kBcmDmaMemTooBig;
	}

	LogPrintf("rings: %u rx + %u tx slots, %u buffer pages, %u-byte rings\n",
	          (unsigned)kBcmRxSlots, (unsigned)kBcmTxSlots,
	          (unsigned)totalPages, (unsigned)ringBytes);

	/* The descriptor rings. A whole page each: the card walks a ring as one
	 * block and wants it 4K-aligned, and one page is contiguous by definition,
	 * so this is the one place where asking for contiguous memory cannot fail
	 * for fragmentation reasons. */
	r = BcmDmaRegionCreate(&rings->txDesc, kBcmDmaPageSize, kBcmRingRouting);
	if (r != kBcmDmaMemOk) {
		LogPrintf("rings: transmit descriptor ring: %s\n",
		          BcmDmaMemResultName(r));
		goto fail;
	}

	r = BcmDmaRegionCreate(&rings->rxDesc, kBcmDmaPageSize, kBcmRingRouting);
	if (r != kBcmDmaMemOk) {
		LogPrintf("rings: receive descriptor ring: %s\n",
		          BcmDmaMemResultName(r));
		goto fail;
	}

	/* The frame buffers, in one paged region. */
	r = BcmDmaRegionCreatePaged(&rings->bufs, totalPages);
	if (r != kBcmDmaMemOk) {
		LogPrintf("rings: %u pages of frame buffers: %s\n",
		          (unsigned)totalPages, BcmDmaMemResultName(r));
		goto fail;
	}

	/* Receive buffers occupy the low pages, transmit the high ones. The split
	 * is arbitrary but it must match between here and the page arithmetic
	 * above, which is why totalPages is computed from the same two calls. */
	r = carveBuffers(&rings->bufs, 0, kBcmRxSlots, kBcmRxBufferSize,
	                 rings->rxBlocks);
	if (r != kBcmDmaMemOk) goto fail;

	r = carveBuffers(&rings->bufs, rxPages, kBcmTxSlots, kBcmTxBufferSize,
	                 rings->txBlocks);
	if (r != kBcmDmaMemOk) goto fail;

	if (!BcmRingSetInit(set, &rings->txDesc.block, &rings->rxDesc.block,
	                    rings->txBlocks, kBcmTxSlots,
	                    rings->rxBlocks, kBcmRxSlots)) {
		/* BcmRingSetInit refuses for reasons it has already validated one by
		 * one, so there is nothing more specific to say here than that it did.
		 * It leaves the set invalid rather than partly built. */
		LogPrintf("rings: BcmRingSetInit refused the memory\n");
		r = kBcmDmaMemNoMemory;
		goto fail;
	}

	rings->allocated = 1;
	LogPrintf("rings: ready -- tx desc bus %08lx, rx desc bus %08lx\n",
	          (unsigned long)rings->txDesc.block.bus,
	          (unsigned long)rings->rxDesc.block.bus);
	return kBcmDmaMemOk;

fail:
	/* One exit for every failure. Freeing what was allocated so far is exactly
	 * what BcmDmaRegionDestroy is safe to do on a zeroed region, which is why
	 * this can be unconditional. */
	BcmRingsDestroy(rings);
	memset(set, 0, sizeof(*set));
	return r;
}
