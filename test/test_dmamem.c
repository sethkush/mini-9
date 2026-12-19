/* Host tests for DMA host-memory arithmetic.
 *
 * Everything here guards against a failure that produces no error and no
 * symptom at the point of the mistake -- the card DMAs to the wrong physical
 * page and something unrelated breaks later. So the tests are mostly about
 * REFUSAL: proving that each bad input is rejected rather than fixed up.
 *
 * What they establish: that the checks fire on the inputs they are meant to.
 * What they cannot establish: that PrepareMemoryForIO on a real G4 ever hands
 * back the shapes tested here. The contiguity check exists precisely because
 * that is unknown.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/dmamem.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lx)\n", what, got);
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

static void testAlignment(void) {
	printf("\n-- alignment --\n");

	eqU32("an already-aligned address is unchanged",
	      BcmDmaMemAlignUp(0x1000, 4096), 0x1000);
	eqU32("one byte past a boundary rounds to the next",
	      BcmDmaMemAlignUp(0x1001, 4096), 0x2000);
	eqU32("one byte short rounds up",
	      BcmDmaMemAlignUp(0x1FFF, 4096), 0x2000);
	eqU32("zero stays zero", BcmDmaMemAlignUp(0, 4096), 0);

	/* The padded size has to cover the worst case: an allocation returning an
	 * address one byte past a page boundary, where the aligned start moves
	 * forward by 4095 bytes and the full ring must still fit after it. */
	{
		uint32_t padded = BcmDmaMemPaddedSize(4096, 4096);
		uint32_t worstBase = 0x10001;
		uint32_t aligned = BcmDmaMemAlignUp(worstBase, 4096);

		ok("a padded allocation survives the worst-case base address",
		   aligned + 4096 <= worstBase + padded);
	}
}

static void testContiguity(void) {
	uint32_t good[3]   = { 0x10000, 0x11000, 0x12000 };
	uint32_t gap[3]    = { 0x10000, 0x11000, 0x13000 };
	uint32_t backwards[2] = { 0x11000, 0x10000 };
	uint32_t unaligned[1] = { 0x10800 };
	uint32_t one[1]    = { 0x10000 };

	printf("\n-- contiguity --\n");

	eqU32("three consecutive pages pass",
	      BcmDmaMemCheckMapping(good, 3, 4096), kBcmDmaMemOk);
	eqU32("a single page passes trivially",
	      BcmDmaMemCheckMapping(one, 1, 4096), kBcmDmaMemOk);

	/* The two ways a mapping table can be non-contiguous. Neither is
	 * recoverable and neither must be papered over: the card follows physical
	 * addresses and would walk straight into the intervening page. */
	eqU32("a gap is rejected",
	      BcmDmaMemCheckMapping(gap, 3, 4096), kBcmDmaMemNotContiguous);
	eqU32("descending pages are rejected too",
	      BcmDmaMemCheckMapping(backwards, 2, 4096), kBcmDmaMemNotContiguous);

	eqU32("a base that is not page-aligned is rejected",
	      BcmDmaMemCheckMapping(unaligned, 1, 4096), kBcmDmaMemNotAligned);

	/* The page size is not a parameter to be accommodated. Every "one page
	 * means contiguous" claim in this driver rests on it being 4096. */
	eqU32("a machine with 8K pages is refused, not accommodated",
	      BcmDmaMemCheckMapping(good, 1, 8192), kBcmDmaMemBadPageSize);
}

static void testTheOneGigabyteCliff(void) {
	/* The single most dangerous case in this file. The descriptor's address
	 * field is 30 bits and the two bits above it are the ROUTING field, so a
	 * physical address of 0x40001000 does not overflow into nothing -- it
	 * becomes address 0x1000 with client-mode routing switched on. A valid
	 * descriptor, pointing at physical page 1, which on this machine is the
	 * low system globals. A Mac Mini G4 takes 1GB, so this is reachable. */
	uint32_t lastGood[1]  = { 0x3FFFF000 };  /* last full page under 1GB */
	uint32_t firstBad[1]  = { 0x40000000 };
	uint32_t bus;

	printf("\n-- the 1GB cliff --\n");

	eqU32("the last page below 1GB is accepted",
	      BcmDmaMemCheckMapping(lastGood, 1, 4096), kBcmDmaMemOk);
	eqU32("the first page at 1GB is refused",
	      BcmDmaMemCheckMapping(firstBad, 1, 4096), kBcmDmaMemAboveOneGig);

	eqU32("a bus address below the cliff converts",
	      BcmDmaMemBusAddress(0x00123000, kBcmDmaRouteClient, &bus),
	      kBcmDmaMemOk);
	eqU32("with the routing field applied",
	      bus, 0x00123000UL | (1UL << 30));

	/* Refused, not masked. Masking is the bug: it turns an impossible address
	 * into a plausible one somewhere else. */
	bus = 0xDEADBEEF;
	eqU32("an address above the cliff is refused",
	      BcmDmaMemBusAddress(0x40001000, kBcmDmaRouteClient, &bus),
	      kBcmDmaMemAboveOneGig);
	eqU32("and the output is not touched", bus, 0xDEADBEEFUL);

	/* A region that STARTS below 1GB and ends above it. Checking only the
	 * base would pass this, and the tail descriptors would be the corrupt
	 * ones -- the hardest possible version to diagnose, because the ring
	 * would work until it wrapped. */
	{
		uint32_t straddling[2] = { 0x3FFFF000, 0x40000000 };
		eqU32("a region straddling the cliff is refused on its last byte",
		      BcmDmaMemCheckMapping(straddling, 2, 4096),
		      kBcmDmaMemAboveOneGig);
	}
}

static void testSlicing(void) {
	BcmDmaMemBlock region, slice;

	printf("\n-- slicing --\n");

	region.cpu = (uint8_t *)0x10000000UL;
	region.bus = 0x20000000UL;
	region.length = 8192;
	region.valid = 1;

	ok("a slice inside the region succeeds",
	   BcmDmaMemSlice(&region, 4096, 4096, &slice));
	ok("the CPU address advances by the offset",
	   slice.cpu == (uint8_t *)0x10001000UL);
	eqU32("and so does the bus address, by the same amount",
	      slice.bus, 0x20001000UL);
	eqU32("length is the slice's", slice.length, 4096);

	ok("a slice exactly filling the region succeeds",
	   BcmDmaMemSlice(&region, 0, 8192, &slice));

	/* The overflow case: offset + length wraps to a small number and would
	 * compare as inside the region if the check were written the obvious way.
	 * The code subtracts instead, so this is refused. */
	ok("a slice whose offset and length overflow is refused",
	   !BcmDmaMemSlice(&region, 8192, 0xFFFFF000UL, &slice));
	ok("a slice one byte past the end is refused",
	   !BcmDmaMemSlice(&region, 0, 8193, &slice));
	ok("a zero-length slice is refused",
	   !BcmDmaMemSlice(&region, 0, 0, &slice));
	ok("and the failed slice is left inert, not half-filled",
	   slice.valid == 0 && slice.cpu == NULL && slice.bus == 0);

	region.valid = 0;
	ok("an invalid region yields nothing",
	   !BcmDmaMemSlice(&region, 0, 16, &slice));
}

static void testRingSizing(void) {
	printf("\n-- ring sizing --\n");

	eqU32("64 slots is 512 bytes", BcmDmaMemRingBytes(64), 512);
	eqU32("the maximum slot count fills exactly one page",
	      BcmDmaMemRingBytes(kBcmDmaMaxSlots), kBcmDmaMaxRingBytes);
	eqU32("one slot past the maximum is refused",
	      BcmDmaMemRingBytes(kBcmDmaMaxSlots + 1), 0);
	eqU32("zero slots is refused", BcmDmaMemRingBytes(0), 0);
}

/* The paged layout, which exists so that no two physical pages ever have to be
 * neighbours. The test that matters is the last one: that a buffer never spans
 * a page boundary, checked for every buffer at the real driver's sizes. */
static void testPagedLayout(void) {
	const uint32_t P = kBcmDmaPageSize;

	printf("\n-- the paged layout: contiguity per buffer, not per region --\n");

	/* Packing. 1792 receive buffers go two to a page; 2432 transmit buffers go
	 * one, because two would be 4864 and cross into the next page. */
	eqU32("two 1792-byte receive buffers fit in a page",
	      BcmDmaMemPerPage(1792, P), 2);
	eqU32("only one 2432-byte transmit buffer fits",
	      BcmDmaMemPerPage(2432, P), 1);
	eqU32("a page-sized buffer fits exactly once", BcmDmaMemPerPage(P, P), 1);
	eqU32("a buffer one byte over a page fits nowhere",
	      BcmDmaMemPerPage(P + 1, P), 0);
	eqU32("a zero-size buffer is refused", BcmDmaMemPerPage(0, P), 0);

	eqU32("32 receive buffers need 16 pages",
	      BcmDmaMemPagesFor(32, 1792, P), 16);
	eqU32("32 transmit buffers need 32 pages",
	      BcmDmaMemPagesFor(32, 2432, P), 32);
	/* Rounding up matters: 33 buffers two-to-a-page is 17 pages, not 16.5
	 * truncated to 16, which would leave the last buffer unbacked. */
	eqU32("33 receive buffers need 17 pages, not 16",
	      BcmDmaMemPagesFor(33, 1792, P), 17);

	/* Placement. */
	{
		uint32_t page, off;
		ok("buffer 0 is at page 0 offset 0",
		   BcmDmaMemPagePlace(0, 32, 1792, P, &page, &off) &&
		   page == 0 && off == 0);
		ok("buffer 1 is at page 0 offset 1792",
		   BcmDmaMemPagePlace(1, 32, 1792, P, &page, &off) &&
		   page == 0 && off == 1792);
		ok("buffer 2 starts page 1, not page 0 offset 3584",
		   BcmDmaMemPagePlace(2, 32, 1792, P, &page, &off) &&
		   page == 1 && off == 0);
		ok("buffer 31 is the second on page 15",
		   BcmDmaMemPagePlace(31, 32, 1792, P, &page, &off) &&
		   page == 15 && off == 1792);
		ok("an index past the count is refused",
		   !BcmDmaMemPagePlace(32, 32, 1792, P, &page, &off));
	}

	/* Slicing within a page. */
	{
		uint32_t bus;
		eqU32("a slice inside a page is fine",
		      BcmDmaMemPageSlice(0x00040000UL, P, 1792, 1792,
		                         kBcmDmaRouteClient, &bus),
		      kBcmDmaMemOk);
		eqU32("and carries the offset and the routing",
		      bus, (0x00040000UL + 1792) | (kBcmDmaRouteClient << 30));

		eqU32("a slice one byte past the page end is refused",
		      BcmDmaMemPageSlice(0x00040000UL, P, 2048, P - 2048 + 1,
		                         kBcmDmaRouteNone, &bus),
		      kBcmDmaMemNotContiguous);
		eqU32("a slice filling the page exactly is accepted",
		      BcmDmaMemPageSlice(0x00040000UL, P, 0, P,
		                         kBcmDmaRouteNone, &bus),
		      kBcmDmaMemOk);

		/* The wrap case. offset + length overflows 32 bits and comes out small;
		 * an implementation that added them would see a tiny number and pass. */
		eqU32("an offset and length that wrap 32 bits are refused",
		      BcmDmaMemPageSlice(0x00040000UL, P, 0xFFFFF000UL, 0x2000UL,
		                         kBcmDmaRouteNone, &bus),
		      kBcmDmaMemNotContiguous);

		eqU32("a page address that is not page-aligned is refused",
		      BcmDmaMemPageSlice(0x00040001UL, P, 0, 16,
		                         kBcmDmaRouteNone, &bus),
		      kBcmDmaMemNotAligned);

		/* The 1GB cliff still applies -- the paged path does not get to skip it,
		 * because the descriptor field is the same 30 bits either way. */
		eqU32("a page above 1GB is still refused",
		      BcmDmaMemPageSlice(0x40000000UL, P, 0, 16,
		                         kBcmDmaRouteNone, &bus),
		      kBcmDmaMemAboveOneGig);
	}

	/* THE assertion this layout exists for. At the driver's real sizes, walk
	 * every buffer and confirm it lies wholly inside one page. If any buffer
	 * spanned a boundary, the second half would be in a physical page this
	 * region has no claim on -- and unlike the contiguous path, nothing here
	 * gives any reason to think it is the neighbouring one. */
	{
		struct { uint32_t count, size; const char *what; } groups[] = {
			{ 32, 1792, "receive" },
			{ 32, 2432, "transmit" }
		};
		unsigned g;
		int allInside = 1;

		for (g = 0; g < 2; g++) {
			uint32_t i;
			for (i = 0; i < groups[g].count; i++) {
				uint32_t page, off;
				if (!BcmDmaMemPagePlace(i, groups[g].count, groups[g].size, P,
				                        &page, &off)) { allInside = 0; break; }
				if (off + groups[g].size > P) { allInside = 0; break; }
				/* And the slice must agree, at a plausible physical base. */
				{
					uint32_t bus;
					if (BcmDmaMemPageSlice(0x00100000UL + page * P, P, off,
					                       groups[g].size, kBcmDmaRouteClient,
					                       &bus) != kBcmDmaMemOk) {
						allInside = 0; break;
					}
				}
			}
		}
		ok("every buffer at the real sizes lies wholly within one page",
		   allInside);
	}
}

int main(void) {
	printf("DMA host memory tests\n");

	testAlignment();
	testContiguity();
	testTheOneGigabyteCliff();
	testSlicing();
	testRingSizing();
	testPagedLayout();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
