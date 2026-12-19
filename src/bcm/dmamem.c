/* os9lives -- DMA host memory arithmetic; see dmamem.h */

#include <stddef.h>

#include "dmamem.h"

const char *BcmDmaMemResultName(BcmDmaMemResult r) {
	switch (r) {
	case kBcmDmaMemOk:            return "ok";
	case kBcmDmaMemBadPageSize:   return "page size is not 4096";
	case kBcmDmaMemNotAligned:    return "physical base is not page-aligned";
	case kBcmDmaMemNotContiguous: return "pages are not physically consecutive";
	case kBcmDmaMemAboveOneGig:   return "physical address will not fit 30 bits";
	case kBcmDmaMemTooBig:        return "more pages than the mapping table holds";
	case kBcmDmaMemNoMemory:      return "allocation failed";
	default:                      return "?";
	}
}

uint32_t BcmDmaMemAlignUp(uint32_t addr, uint32_t align) {
	if (align == 0) return addr;
	return (addr + (align - 1)) & ~(align - 1);
}

uint32_t BcmDmaMemPaddedSize(uint32_t bytes, uint32_t align) {
	if (align <= 1) return bytes;

	/* bytes + align - 1 is the textbook answer and it is wrong here by one
	 * alignment unit in the worst case that matters: if the allocator returns
	 * a block that is already aligned, the padding is unused, but if it
	 * returns one byte past a boundary, the aligned start moves forward by
	 * align-1 and the tail must still hold `bytes`. That is exactly
	 * bytes + align - 1. The extra unit below is not for that -- it is because
	 * this allocation is also the thing we hand to the OS, and asking for a
	 * whole extra alignment unit costs one page while removing an entire class
	 * of off-by-one from the caller. On a 4K ring that is 4K of slack, once,
	 * for the lifetime of the driver. */
	return bytes + align;
}

BcmDmaMemResult BcmDmaMemCheckMapping(const uint32_t *physPages,
                                      uint32_t pages, uint32_t pageSize) {
	uint32_t i;

	if (physPages == NULL || pages == 0) return kBcmDmaMemNoMemory;

	/* The page size is load-bearing, not incidental. Every "one page means
	 * contiguous" argument in this driver assumes 4096, including the choice
	 * to cap rings at one page. */
	if (pageSize != kBcmDmaPageSize) return kBcmDmaMemBadPageSize;

	if ((physPages[0] & (pageSize - 1)) != 0) return kBcmDmaMemNotAligned;

	for (i = 1; i < pages; i++) {
		if (physPages[i] != physPages[i - 1] + pageSize)
			return kBcmDmaMemNotContiguous;
	}

	/* The LAST byte has to fit, not the first. A region starting just under
	 * 1GB and running past it would pass a check on the base address and then
	 * have its tail descriptors wrap into the routing field. */
	{
		uint32_t last = physPages[pages - 1] + pageSize - 1;
		if (last > kBcmDmaAddrMask) return kBcmDmaMemAboveOneGig;
	}

	return kBcmDmaMemOk;
}

BcmDmaMemResult BcmDmaMemBusAddress(uint32_t physical, uint8_t routing,
                                    uint32_t *out) {
	if (out == NULL) return kBcmDmaMemNoMemory;

	/* Refuse rather than mask. Masking would produce a perfectly well-formed
	 * descriptor pointing at the wrong physical page, and the card would
	 * happily DMA there. */
	if (physical > kBcmDmaAddrMask) return kBcmDmaMemAboveOneGig;

	*out = physical | (((uint32_t)routing << kBcmDmaRoutingShift)
	                   & kBcmDmaRoutingMask);
	return kBcmDmaMemOk;
}

int BcmDmaMemSlice(const BcmDmaMemBlock *region, uint32_t offset,
                   uint32_t length, BcmDmaMemBlock *out) {
	if (region == NULL || out == NULL) return 0;

	out->cpu = NULL;
	out->bus = 0;
	out->length = 0;
	out->valid = 0;

	if (!region->valid) return 0;
	if (length == 0) return 0;

	/* Written as a subtraction so it cannot overflow. offset + length could
	 * wrap on a caller error and then compare as inside the region. */
	if (offset > region->length) return 0;
	if (length > region->length - offset) return 0;

	out->cpu = region->cpu + offset;
	out->bus = region->bus + offset;
	out->length = length;
	out->valid = 1;
	return 1;
}

uint32_t BcmDmaMemRingBytes(uint16_t slots) {
	uint32_t bytes;

	if (slots == 0) return 0;
	if (slots > kBcmDmaMaxSlots) return 0;

	bytes = (uint32_t)slots * kBcmDmaDescSize;
	if (bytes > kBcmDmaMaxRingBytes) return 0;
	return bytes;
}

/* ------------------------------------------------------- paged layout --- */

uint32_t BcmDmaMemPerPage(uint32_t bufSize, uint32_t pageSize) {
	if (bufSize == 0 || pageSize == 0) return 0;
	if (bufSize > pageSize) return 0;
	return pageSize / bufSize;
}

uint32_t BcmDmaMemPagesFor(uint32_t count, uint32_t bufSize,
                           uint32_t pageSize) {
	uint32_t perPage = BcmDmaMemPerPage(bufSize, pageSize);
	if (perPage == 0 || count == 0) return 0;
	return (count + perPage - 1) / perPage;
}

int BcmDmaMemPagePlace(uint32_t index, uint32_t count, uint32_t bufSize,
                       uint32_t pageSize, uint32_t *outPage,
                       uint32_t *outOffset) {
	uint32_t perPage = BcmDmaMemPerPage(bufSize, pageSize);

	if (outPage == NULL || outOffset == NULL) return 0;
	if (perPage == 0 || index >= count) return 0;

	*outPage = index / perPage;
	*outOffset = (index % perPage) * bufSize;
	return 1;
}

BcmDmaMemResult BcmDmaMemPageSlice(uint32_t physPage, uint32_t pageSize,
                                   uint32_t offset, uint32_t length,
                                   uint8_t routing, uint32_t *outBus) {
	if (outBus == NULL || pageSize == 0 || length == 0)
		return kBcmDmaMemNoMemory;

	/* The page's own address must be page-aligned, or the "stays within one
	 * physical page" argument does not hold for any offset at all. */
	if ((physPage & (pageSize - 1)) != 0) return kBcmDmaMemNotAligned;

	/* Written as a subtraction so that offset + length cannot wrap around and
	 * come out as a small number that passes. The same shape as BcmDmaMemSlice,
	 * and for the same reason. */
	if (offset > pageSize || length > pageSize - offset)
		return kBcmDmaMemNotContiguous;

	return BcmDmaMemBusAddress(physPage + offset, routing, outBus);
}
