/* os9lives -- host memory for the DMA engine: the arithmetic, without the OS
 *
 * dma.c programs descriptors. It has always taken the ring's CPU pointer and
 * the ring's bus address as two separate arguments, because on this machine
 * they are two different numbers -- and nothing in the tree ever produced the
 * second one. This file is half of closing that: the checks and conversions
 * that decide whether a lump of host memory is usable by the card at all.
 *
 * The OS 9 side -- PoolAllocateResident, PrepareMemoryForIO, CheckpointIO --
 * is in src/ndrv/dmaalloc.c. It is split this way because every rule below can
 * be violated silently, and the consequences land somewhere else entirely:
 *
 *   - A ring that crosses a page boundary is contiguous in virtual memory and
 *     very likely NOT contiguous in physical memory. The card follows physical
 *     addresses. It would read the first part of the ring correctly and then
 *     walk into whatever page happens to follow -- another process's data, or
 *     the system heap. Mac OS 9 has no IOMMU to stop it.
 *
 *   - A physical address above 1GB does not fit the descriptor's 30-bit
 *     address field. The high bits are the ROUTING field. An address of
 *     0x40001000 silently becomes address 0x00001000 with client-mode routing
 *     switched on, and the card DMAs to physical page 1.
 *
 * Neither failure produces an error anywhere. Both produce corruption in an
 * unrelated part of the system, minutes later. So they are checked here, on
 * the build host, where a test can prove the check fires.
 */

#ifndef OS9LIVES_DMAMEM_H
#define OS9LIVES_DMAMEM_H

#include <stdint.h>

#include "dma.h"

/* The page size this code assumes. GetLogicalPageSize() is consulted at run
 * time and a machine that disagrees is refused rather than accommodated: the
 * whole contiguity argument below rests on ring size == page size == 4096, and
 * a driver that quietly carried on with a different page size would have no
 * grounds for believing its rings were contiguous. */
#define kBcmDmaPageSize 4096

typedef enum BcmDmaMemResult {
	kBcmDmaMemOk = 0,
	kBcmDmaMemBadPageSize,     /* the machine's page size is not 4096 */
	kBcmDmaMemNotAligned,      /* the physical base is not page-aligned */
	kBcmDmaMemNotContiguous,   /* the pages are not consecutive */
	kBcmDmaMemAboveOneGig,     /* will not fit the 30-bit address field */
	kBcmDmaMemTooBig,          /* more pages than the caller's table holds */
	kBcmDmaMemNoMemory
} BcmDmaMemResult;

const char *BcmDmaMemResultName(BcmDmaMemResult r);

/* Round `addr` up to the next multiple of `align`, which must be a power of
 * two. Used to carve an aligned ring out of an over-allocated block. */
uint32_t BcmDmaMemAlignUp(uint32_t addr, uint32_t align);

/* How much to allocate so that `bytes` can be placed at an `align` boundary
 * inside it, whatever the allocator returns. */
uint32_t BcmDmaMemPaddedSize(uint32_t bytes, uint32_t align);

/* Check a physical mapping table: `pages` entries, each the physical address
 * of one page of the buffer, in order.
 *
 * This is the check that matters. PrepareMemoryForIO hands back one physical
 * address per page and says nothing about whether they follow one another --
 * because in general they do not. A single-page buffer is contiguous
 * trivially; anything larger has to be verified, and if it fails there is no
 * fixing it up, only rejecting it.
 */
BcmDmaMemResult BcmDmaMemCheckMapping(const uint32_t *physPages,
                                      uint32_t pages, uint32_t pageSize);

/* Turn a physical address into the value that goes in a descriptor: the
 * address with the routing field applied. Refuses anything that will not fit
 * the 30-bit field rather than truncating it into a valid-looking address in
 * the wrong place. Returns 0 on failure and sets *out only on success. */
BcmDmaMemResult BcmDmaMemBusAddress(uint32_t physical, uint8_t routing,
                                    uint32_t *out);

/* A block of host memory prepared for the card. Both addresses, because they
 * are different numbers and confusing them is the defining bug of this layer.
 * `cpu` is what the driver dereferences; `bus` is what the card is told. */
typedef struct BcmDmaMemBlock {
	uint8_t *cpu;
	uint32_t bus;
	uint32_t length;
	int      valid;
} BcmDmaMemBlock;

/* Carve a sub-block out of a prepared, physically contiguous region. Offsets
 * apply identically to both addresses -- which is only true because the region
 * is contiguous, and is the reason contiguity is checked rather than assumed.
 * Returns 0 if the slice does not fit. */
int BcmDmaMemSlice(const BcmDmaMemBlock *region, uint32_t offset,
                   uint32_t length, BcmDmaMemBlock *out);

/* How many bytes a ring of `slots` descriptors needs, or 0 if the slot count
 * is not one the 32-bit engine can serve. */
uint32_t BcmDmaMemRingBytes(uint16_t slots);

/* ------------------------------------ the paged layout, and why it exists ---
 *
 * Everything above this line is about ONE contiguous region. That is the right
 * model for a descriptor ring, which the card walks as a single block. It is
 * the wrong model for frame buffers, and insisting on it is what would make
 * this driver fail to load on a machine that has been running for a while.
 *
 * Thirty-two receive buffers and thirty-two transmit buffers come to about
 * 200KB. Demanding 200KB of physically CONTIGUOUS memory from the OS 9 system
 * heap is asking for something a fragmented machine simply cannot provide, and
 * there is no way to ask more politely. But it is also asking for far more
 * than the hardware needs: every descriptor carries its own address, so the
 * buffers have no relationship to each other at all. Each one needs to be
 * contiguous only WITHIN ITSELF.
 *
 * So the layout below places buffers inside pages and never across them. A
 * single page is contiguous by definition -- that is what a page is -- which
 * means the contiguity requirement disappears rather than being checked and
 * hoped for. One allocation, one preparation, and each page used independently
 * via its own entry in the physical mapping table.
 *
 * The cost is the tail of each page: a 1792-byte receive buffer packs two to a
 * page and wastes 512 bytes, and a 2432-byte transmit buffer packs one and
 * wastes 1664. Around 60KB of slack in total. That is the price of never
 * needing two physical pages to be neighbours, and it is worth paying.
 */

/* How many buffers of `bufSize` fit inside one page without crossing it.
 * Returns 0 if one will not fit at all, which is a caller error rather than a
 * condition to work around -- a buffer bigger than a page has to go back to
 * the contiguous path above. */
uint32_t BcmDmaMemPerPage(uint32_t bufSize, uint32_t pageSize);

/* How many pages `count` buffers of `bufSize` occupy under that packing. */
uint32_t BcmDmaMemPagesFor(uint32_t count, uint32_t bufSize, uint32_t pageSize);

/* Where buffer `index` lives: which page, and at what offset inside it.
 * Returns 0 if the index is beyond `count` buffers. */
int BcmDmaMemPagePlace(uint32_t index, uint32_t count, uint32_t bufSize,
                       uint32_t pageSize, uint32_t *outPage,
                       uint32_t *outOffset);

/* Turn one page's physical address plus an in-page offset into a descriptor bus
 * address. Refuses anything that would run past the end of the page, because
 * that is precisely the case where the next byte belongs to a physical page
 * this region has no claim on -- and unlike the contiguous path, here there is
 * no reason whatever to believe it is the neighbouring one. */
BcmDmaMemResult BcmDmaMemPageSlice(uint32_t physPage, uint32_t pageSize,
                                   uint32_t offset, uint32_t length,
                                   uint8_t routing, uint32_t *outBus);

#endif /* OS9LIVES_DMAMEM_H */
