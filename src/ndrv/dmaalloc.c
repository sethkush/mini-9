/* os9lives -- DMA memory on Mac OS 9; see dmaalloc.h */

#include <string.h>

#include "dmaalloc.h"
#include "log.h"

void BcmDmaRegionDestroy(BcmDmaRegion *region) {
	if (region == NULL) return;

	/* Order matters and is not symmetric with creation. CheckpointIO with no
	 * further transfers pending is what releases the preparation; freeing the
	 * pool while the pages are still wired for I/O would hand the allocator
	 * back memory the kernel still believes a device may write. */
	if (region->prepared) {
		(void)CheckpointIO(region->prep.preparationID, 0);
		region->prepared = 0;
	}
	if (region->pool != NULL) {
		PoolDeallocate(region->pool);
		region->pool = NULL;
	}
	memset(region, 0, sizeof(*region));
}

BcmDmaMemResult BcmDmaRegionCreate(BcmDmaRegion *region, uint32_t bytes,
                                   uint8_t routing) {
	uint32_t padded, pageSize, i, alignedCpu;
	uint32_t physPages[kBcmDmaMaxPages];
	BcmDmaMemResult r;
	OSStatus err;

	if (region == NULL) return kBcmDmaMemNoMemory;
	memset(region, 0, sizeof(*region));
	if (bytes == 0) return kBcmDmaMemNoMemory;

	/* The page size is checked before anything is allocated. Every contiguity
	 * argument this driver makes assumes 4096, and a machine that disagrees is
	 * refused rather than accommodated -- see dmamem.h. */
	pageSize = (uint32_t)GetLogicalPageSize();
	if (pageSize != kBcmDmaPageSize) {
		LogPrintf("dma: logical page size is %u, expected %u -- refusing\n",
		          (unsigned)pageSize, (unsigned)kBcmDmaPageSize);
		return kBcmDmaMemBadPageSize;
	}

	padded = BcmDmaMemPaddedSize(bytes, kBcmDmaPageSize);

	/* Cheaper to reject here than to allocate and then discover the mapping
	 * tables are too small. */
	if ((padded / kBcmDmaPageSize) + 1 > kBcmDmaMaxPages)
		return kBcmDmaMemTooBig;

	/* Resident: non-pageable. A paged-out buffer still has a physical address,
	 * it simply belongs to something else by then, and the card would not
	 * notice the difference. Cleared, so an unposted descriptor slot reads as
	 * zeros rather than as whatever the heap last held. */
	region->pool = PoolAllocateResident((ByteCount)padded, true);
	if (region->pool == NULL) return kBcmDmaMemNoMemory;
	region->poolBytes = padded;

	alignedCpu = BcmDmaMemAlignUp((uint32_t)region->pool, kBcmDmaPageSize);

	/* Prepare the ALIGNED sub-range, not the whole pool. Preparing the pool
	 * would work, but then physMap[0] would be the physical address of the
	 * pool's first page and the aligned start would sit at some offset into
	 * it -- an offset that has to be added back everywhere, and forgotten
	 * once. Preparing exactly the range we intend to use keeps physMap[0] and
	 * the bus base the same number. */
	memset(&region->prep, 0, sizeof(region->prep));
	region->prep.options = kIOLogicalRanges | kIOIsInput | kIOIsOutput |
	                       kIOCoherentDataPath;
	region->prep.addressSpace = kCurrentAddressSpaceID;
	region->prep.granularity = 0;          /* prepare the whole range */
	region->prep.firstPrepared = 0;
	region->prep.mappingEntryCount = kBcmDmaMaxPages;
	region->prep.logicalMapping = region->logMap;
	region->prep.physicalMapping = region->physMap;
	region->prep.rangeInfo.range.base = (void *)alignedCpu;
	region->prep.rangeInfo.range.length = (ByteCount)bytes;

	err = PrepareMemoryForIO(&region->prep);
	if (err != noErr) {
		LogPrintf("dma: PrepareMemoryForIO failed (%ld)\n", (long)err);
		BcmDmaRegionDestroy(region);
		return kBcmDmaMemNoMemory;
	}
	region->prepared = 1;

	/* PrepareMemoryForIO is permitted to prepare LESS than asked for. A caller
	 * that ignores lengthPrepared gets a ring whose first half is wired and
	 * whose second half is not -- which works, until the unwired half is paged
	 * out under memory pressure and the card keeps writing to it. */
	if (region->prep.lengthPrepared < bytes) {
		LogPrintf("dma: only %lu of %u bytes were prepared -- refusing\n",
		          (unsigned long)region->prep.lengthPrepared, (unsigned)bytes);
		BcmDmaRegionDestroy(region);
		return kBcmDmaMemNoMemory;
	}

	region->pages = (bytes + kBcmDmaPageSize - 1) / kBcmDmaPageSize;
	if (region->pages > kBcmDmaMaxPages) {
		BcmDmaRegionDestroy(region);
		return kBcmDmaMemTooBig;
	}

	/* PhysicalAddress is void*, and the checks want integers. Converted once,
	 * here, rather than casting at each comparison. */
	for (i = 0; i < region->pages; i++)
		physPages[i] = (uint32_t)region->physMap[i];

	r = BcmDmaMemCheckMapping(physPages, region->pages, pageSize);
	if (r != kBcmDmaMemOk) {
		/* Nothing to be done about a non-contiguous allocation except refuse
		 * it. Retrying might well succeed -- the heap's state is what decided
		 * it -- but a driver that loops until the allocator obliges is a
		 * driver that hangs on a fragmented machine. Report and fail. */
		LogPrintf("dma: %u pages at %08lx: %s\n",
		          (unsigned)region->pages, (unsigned long)physPages[0],
		          BcmDmaMemResultName(r));
		BcmDmaRegionDestroy(region);
		return r;
	}

	r = BcmDmaMemBusAddress(physPages[0], routing, &region->block.bus);
	if (r != kBcmDmaMemOk) {
		LogPrintf("dma: physical base %08lx: %s\n",
		          (unsigned long)physPages[0], BcmDmaMemResultName(r));
		BcmDmaRegionDestroy(region);
		return r;
	}

	region->block.cpu = (uint8_t *)alignedCpu;
	region->block.length = bytes;
	region->block.valid = 1;

	LogPrintf("dma: %u bytes at cpu %08lx bus %08lx (%u page%s)\n",
	          (unsigned)bytes, (unsigned long)alignedCpu,
	          (unsigned long)region->block.bus, (unsigned)region->pages,
	          region->pages == 1 ? "" : "s");
	return kBcmDmaMemOk;
}

/* The two checkpoint calls differ only in which direction they announce next,
 * and kMoreIOTransfers keeps the preparation alive across it -- without that
 * flag the checkpoint is a teardown and the next transfer would be to memory
 * that is no longer wired. */
OSStatus BcmDmaRegionCheckpointOutput(BcmDmaRegion *region) {
	if (region == NULL || !region->prepared) return paramErr;
	return CheckpointIO(region->prep.preparationID,
	                    kNextIOIsOutput | kMoreIOTransfers);
}

OSStatus BcmDmaRegionCheckpointInput(BcmDmaRegion *region) {
	if (region == NULL || !region->prepared) return paramErr;
	return CheckpointIO(region->prep.preparationID,
	                    kNextIOIsInput | kMoreIOTransfers);
}

/* --------------------------------------------------- the paged variant --- */

BcmDmaMemResult BcmDmaRegionCreatePaged(BcmDmaRegion *region, uint32_t pages) {
	uint32_t pageSize, bytes, padded, i, alignedCpu;
	OSStatus err;

	if (region == NULL) return kBcmDmaMemNoMemory;
	memset(region, 0, sizeof(*region));
	if (pages == 0) return kBcmDmaMemNoMemory;
	if (pages > kBcmDmaMaxPages) return kBcmDmaMemTooBig;

	pageSize = (uint32_t)GetLogicalPageSize();
	if (pageSize != kBcmDmaPageSize) {
		LogPrintf("dma: logical page size is %u, expected %u -- refusing\n",
		          (unsigned)pageSize, (unsigned)kBcmDmaPageSize);
		return kBcmDmaMemBadPageSize;
	}

	bytes = pages * kBcmDmaPageSize;
	padded = BcmDmaMemPaddedSize(bytes, kBcmDmaPageSize);

	region->pool = PoolAllocateResident((ByteCount)padded, true);
	if (region->pool == NULL) return kBcmDmaMemNoMemory;
	region->poolBytes = padded;

	alignedCpu = BcmDmaMemAlignUp((uint32_t)region->pool, kBcmDmaPageSize);

	memset(&region->prep, 0, sizeof(region->prep));
	region->prep.options = kIOLogicalRanges | kIOIsInput | kIOIsOutput |
	                       kIOCoherentDataPath;
	region->prep.addressSpace = kCurrentAddressSpaceID;
	region->prep.granularity = 0;
	region->prep.firstPrepared = 0;
	region->prep.mappingEntryCount = kBcmDmaMaxPages;
	region->prep.logicalMapping = region->logMap;
	region->prep.physicalMapping = region->physMap;
	region->prep.rangeInfo.range.base = (void *)alignedCpu;
	region->prep.rangeInfo.range.length = (ByteCount)bytes;

	err = PrepareMemoryForIO(&region->prep);
	if (err != noErr) {
		LogPrintf("dma: PrepareMemoryForIO failed (%ld)\n", (long)err);
		BcmDmaRegionDestroy(region);
		return kBcmDmaMemNoMemory;
	}
	region->prepared = 1;

	if (region->prep.lengthPrepared < bytes) {
		LogPrintf("dma: only %lu of %u bytes were prepared -- refusing\n",
		          (unsigned long)region->prep.lengthPrepared, (unsigned)bytes);
		BcmDmaRegionDestroy(region);
		return kBcmDmaMemNoMemory;
	}

	region->pages = pages;

	/* No contiguity check -- that is the entire point. But EVERY page is still
	 * checked on its own, because the two properties dropped here and the two
	 * kept here are different properties. Alignment and the 1GB limit are
	 * facts about each page in isolation; contiguity is a fact about pairs. A
	 * single page above 1GB would silently become a low physical address with
	 * routing bits set, exactly as in the contiguous case. */
	for (i = 0; i < pages; i++) {
		uint32_t phys = (uint32_t)region->physMap[i];
		uint32_t bus;
		BcmDmaMemResult r =
		    BcmDmaMemPageSlice(phys, kBcmDmaPageSize, 0, kBcmDmaPageSize,
		                       kBcmDmaRouteNone, &bus);
		if (r != kBcmDmaMemOk) {
			LogPrintf("dma: paged region page %u at %08lx: %s\n",
			          (unsigned)i, (unsigned long)phys,
			          BcmDmaMemResultName(r));
			BcmDmaRegionDestroy(region);
			return r;
		}
	}

	region->block.cpu = (uint8_t *)alignedCpu;
	region->block.length = bytes;
	/* Left zero deliberately; see the note on `paged` in dmaalloc.h. */
	region->block.bus = 0;
	region->block.valid = 1;
	region->paged = 1;

	LogPrintf("dma: paged region, %u pages at cpu %08lx (phys %08lx..)\n",
	          (unsigned)pages, (unsigned long)alignedCpu,
	          (unsigned long)(uint32_t)region->physMap[0]);
	return kBcmDmaMemOk;
}

BcmDmaMemResult BcmDmaRegionPageBlock(const BcmDmaRegion *region, uint32_t page,
                                      uint32_t offset, uint32_t length,
                                      uint8_t routing, BcmDmaMemBlock *out) {
	BcmDmaMemResult r;
	uint32_t bus;

	if (region == NULL || out == NULL) return kBcmDmaMemNoMemory;
	memset(out, 0, sizeof(*out));
	if (!region->prepared || !region->paged) return kBcmDmaMemNoMemory;
	if (page >= region->pages) return kBcmDmaMemTooBig;

	r = BcmDmaMemPageSlice((uint32_t)region->physMap[page], kBcmDmaPageSize,
	                       offset, length, routing, &bus);
	if (r != kBcmDmaMemOk) return r;

	/* The CPU side is computed from the region base, which IS contiguous in
	 * VIRTUAL memory even when the physical pages are scattered -- that is what
	 * virtual memory is for, and it is the one place in this file where the two
	 * address spaces genuinely do behave differently rather than merely being
	 * different numbers. */
	out->cpu = region->block.cpu + page * kBcmDmaPageSize + offset;
	out->bus = bus;
	out->length = length;
	out->valid = 1;
	return kBcmDmaMemOk;
}
