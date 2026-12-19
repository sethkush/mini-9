/* os9lives -- the frame path: posting, harvesting, transmitting
 *
 * dma.c programs descriptors and dmamem.c validates host memory. This is the
 * layer between them and the driver: who owns which slot, which slots the card
 * has finished with, and what to do about it.
 *
 * The allocation insight that shapes this file
 * -------------------------------------------
 * A ring must be physically contiguous, because the card walks it as one
 * block. FRAME BUFFERS MUST NOT BE, and that difference is what makes this
 * driver possible on Mac OS 9 at all.
 *
 * Each descriptor carries its own buffer address. So thirty-two receive
 * buffers of 1792 bytes do not need to be one 57KB physically contiguous
 * allocation -- they need to be thirty-two independently contiguous
 * allocations, each small enough to fit in a page. Asking the OS 9 system heap
 * for 57KB of contiguous physical memory would fail on any machine that has
 * been running for a while; asking for thirty-two page-sized pieces succeeds
 * essentially always, because a single page is contiguous by definition.
 *
 * So this file takes buffers as an ARRAY of independently-prepared blocks and
 * never assumes any relationship between them. The cost is one pointer pair
 * per slot; the benefit is an allocation strategy that works on a fragmented
 * heap, which is the only kind this driver will meet.
 *
 * Who owns a slot
 * ---------------
 * TX and RX are mirror images and it is worth being explicit, because the
 * same ring structure serves both and the meanings invert:
 *
 *   TX: the driver fills a slot and hands it to the card. `used` counts slots
 *       the CARD owns. Reaping returns them to the driver.
 *
 *   RX: the driver posts an EMPTY slot and hands it to the card. `used` again
 *       counts slots the card owns -- but here a completed slot contains a
 *       frame to be consumed and then re-posted, not freed.
 *
 * In both directions `used` means "not mine right now", which is the reading
 * that makes BcmDmaFreeSlots correct for both.
 */

#ifndef OS9LIVES_RINGSET_H
#define OS9LIVES_RINGSET_H

#include <stdint.h>

#include "dma.h"
#include "dmamem.h"
#include "ether.h"
#include "frame.h"

/* Slot counts. Small on purpose: every slot costs a buffer, and a driver that
 * asks the OS 9 system heap for a quarter of a megabyte at load time is a
 * driver that fails to load on a busy machine. Thirty-two receive buffers is
 * about 20ms of traffic at 11 Mbit/s, which is far more than the bottom-half
 * latency this OS imposes. */
#define kBcmRxSlots 32
#define kBcmTxSlots 32

/* A receive buffer has to hold the 30-byte receive header, the PLCP, and a
 * maximum 802.11 frame. 1792 is the documented minimum and is what both BSD
 * drivers use. */
#define kBcmRxBufferSize kBcmDmaRxMinBufferSize

/* A transmit buffer holds the TX header, the PLCP and the frame. The header is
 * 0x68 bytes for microcode 410, the PLCP 6, and a 2304-byte MSDU plus 802.11
 * headers and a FCS reaches about 2350. 2432 rounds that up and stays well
 * inside one page, which is what keeps each buffer independently contiguous. */
#define kBcmTxBufferSize 2432

typedef struct BcmRingSlot {
	uint8_t *cpu;
	uint32_t bus;
	uint32_t length;   /* capacity of the buffer, not the frame in it */
} BcmRingSlot;

/* Cache flush callback type. See BcmRingSetStart and BcmRingSet.descFlush. */
typedef void (*BcmRingFlush)(void *ctx);

typedef struct BcmRingSet {
	BcmDmaRing  tx;
	BcmDmaRing  rx;

	BcmRingSlot txBuf[kBcmTxSlots];
	BcmRingSlot rxBuf[kBcmRxSlots];

	uint16_t    txCount;
	uint16_t    rxCount;
	uint16_t    rxSkip;                 /* slots left of an oversized frame */
	uint8_t     txRated[kBcmTxSlots];   /* see BcmTxWasRated */
	uint16_t    txFc[kBcmTxSlots];      /* frame control, for diagnostics */
	uint8_t     txRate[kBcmTxSlots];    /* rate, 500 kbps units, ditto */

	/* What the radio is tuned to. The caller sets it before transmitting; a
	 * frame that names any other channel is dropped by the microcode. */
	uint8_t     channel;

	/* Statistics. These are the only visibility into a path that runs at
	 * secondary interrupt level, so they are kept even where nothing reads
	 * them yet. */
	uint32_t    framesSent;
	uint32_t    framesReceived;
	uint32_t    txDropped;      /* no free slot */
	uint32_t    txTooLong;
	uint32_t    rxOversize;     /* the card reported more than the buffer holds */
	uint32_t    rxBadHeader;
	uint32_t    rxPostFailed;

	/* Why frames were refused by the translation layer, indexed by
	 * BcmEtherResult. Kept as a histogram rather than a single counter because
	 * during bring-up the DISTRIBUTION is the diagnosis: all-kBcmEtherNotData
	 * means the radio is up and we are seeing only beacons, which is a
	 * completely different problem from all-kBcmEtherBadSnap. */
	uint32_t    rxRefused[kBcmEtherResultCount];
	uint32_t    txEncapFailed;

	/* Staging buffers for the conversion, held HERE rather than on the stack.
	 * Both conversions need a whole frame's worth of scratch, and a 2KB stack
	 * frame at secondary interrupt level is not something to risk on an OS with
	 * no memory protection and no guard pages -- an overrun would corrupt
	 * whatever sits below the interrupt stack and surface somewhere else
	 * entirely. Costing 4KB of BSS to avoid that is an easy trade. */
	uint8_t     txStaging[kBcmTxBufferSize];
	uint8_t     rxEther[kBcmRxBufferSize];
	uint8_t     rxPlain[kBcmRxBufferSize];   /* decrypted 802.11 */

	/* Per-descriptor cache flush. On a write-back CPU cache (G4), the card
	 * cannot see descriptor writes until they are flushed to memory. Called
	 * after each descriptor write that the card needs to see immediately:
	 * BcmTxEnqueue (TX descriptor) and BcmRxRecycle (RX descriptor). NULL
	 * is fine for host tests where there is no cache to flush. */
	BcmRingFlush descFlush;
	void        *descFlushCtx;

	int         valid;
} BcmRingSet;

/* ------------------------------------------------------------ setup --- */

/* Build both rings. `txDesc` and `rxDesc` are prepared, page-aligned,
 * physically contiguous blocks of at least kBcmTxSlots * 8 and
 * kBcmRxSlots * 8 bytes. `txBufs` and `rxBufs` are arrays of independently
 * prepared buffers -- no relationship between them is assumed or required.
 *
 * Returns 0 and leaves the set invalid if anything does not check out. There is
 * no partial success: a ring set with some slots unbacked would DMA into
 * address zero. */
int BcmRingSetInit(BcmRingSet *set,
                   const BcmDmaMemBlock *txDesc, const BcmDmaMemBlock *rxDesc,
                   const BcmDmaMemBlock *txBufs, uint16_t txCount,
                   const BcmDmaMemBlock *rxBufs, uint16_t rxCount);

/* Program both engines and post every receive buffer. Also how the rings are
 * started again after a core reset.
 *
 * Order is not negotiable and is the reason this is one function rather than
 * two: the specification says the receive control register must not be written
 * until buffers have been posted, and posting means writing descriptors that
 * the engine will read the moment it is enabled. Splitting this would invite a
 * caller to get it backwards. Returns 1 if the receive ring came up.
 *
 * `flush` closes the gap that being one function would otherwise create.
 * On a G4 the CPU's cache is write-back and the card cannot see through it, so
 * freshly written descriptors can be sitting in cache while the card reads stale
 * memory -- and the moment the receive engine is enabled it reads the ring. That
 * makes the instant between the last descriptor write and BcmDmaRxSetup the only
 * correct place for a cache flush, and a caller that owns the memory is the only
 * one who can perform it. Passing NULL is allowed and is right for the host
 * tests, where there is no cache to flush; on real hardware it is a bug.
 *
 * The transmit ring deliberately gets no flush. It is enabled while completely
 * empty, and its stop index is equal to its current pointer, so the engine has
 * nothing to fetch and knows it -- there are no descriptors whose visibility
 * could matter yet. The first BcmTxEnqueue is where that changes.
 */
/* If set, called at each step of BcmRingSetStart (hardware bring-up). */
extern void (*BcmRingTrace)(const char *what);

int BcmRingSetStart(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                    BcmRingFlush flush, void *flushCtx);

/* --------------------------------------------------------- receiving --- */

typedef struct BcmRxFrame {
	const uint8_t *data;      /* payload, past the receive header and PLCP */
	uint32_t       length;    /* payload bytes */
	BcmRxInfo      info;      /* the decoded receive header */
	uint16_t       slot;
} BcmRxFrame;

/* Harvest one completed receive slot, if any.
 *
 * Returns 1 and fills `out` when a frame is available. The slot stays owned by
 * the driver until BcmRxRecycle is called for it, so the caller may hold the
 * data across a copy without the card overwriting it. Returns 0 when the ring
 * is empty, which is the normal end of a drain loop.
 *
 * A frame whose header does not decode, or whose length exceeds the buffer, is
 * counted and SKIPPED rather than returned -- and recycled internally, because
 * a slot the caller never sees is a slot the caller will never recycle. That
 * asymmetry is the kind of thing that leaks a ring dry over hours. */
int BcmRxHarvest(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 BcmRxFrame *out);

/* Give a harvested slot back to the card. Must be called exactly once for
 * every frame BcmRxHarvest returned. */
int BcmRxRecycle(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 uint16_t slot);

/* Convert a harvested frame into an Ethernet frame the stack above can use.
 *
 * On success sets *out to set->rxEther and *outLen to its length, and returns
 * kBcmEtherOk. The pointer is valid only until the next call: there is one
 * staging buffer, which is sufficient because the drain loop finishes with each
 * frame before harvesting the next, and is worth stating because a caller that
 * queued the pointers instead would find they all aliased.
 *
 * Every refusal is tallied in set->rxRefused. Does NOT recycle the slot --
 * that stays the caller's job either way, so that the ownership rule has no
 * exceptions. */
BcmEtherResult BcmRxToEthernet(BcmRingSet *set, const BcmRxFrame *frame,
                               const BcmEtherCtx *ectx,
                               const uint8_t **out, uint32_t *outLen);

/* ------------------------------------------------------ transmitting --- */

/* Queue one frame. Copies it -- the caller's buffer is not retained, because
 * an Open Transport message block cannot be held until a card finishes with it
 * without pinning STREAMS resources for an unbounded time.
 *
 * `rate` is a kBcmRate* value from frame.h. `fallbackRate` is the rate to
 * use after the primary rate fails (0 = same as primary). The BCM43xx
 * microcode retries at the primary rate for shortRetry attempts, then
 * switches to the fallback rate. Returns 1 if queued. */
int BcmTxEnqueue(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                 const uint8_t *frame, uint32_t length, uint8_t rate,
                 uint8_t fallbackRate, uint32_t ucodeRev);

/* Queue one ETHERNET frame: encapsulate it as 802.11 and hand it to the card.
 * This is the entry point the DLPI side wants; BcmTxEnqueue above is the raw
 * one, kept separate so that management frames -- which are not Ethernet and
 * never will be -- have a way in that does not pretend otherwise.
 *
 * `ectx` supplies our address, the BSSID and the sequence counter, and is
 * advanced on success. Returns 1 if queued. */
int BcmTxEnqueueEthernet(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr,
                         BcmEtherCtx *ectx, const uint8_t *eth, uint32_t ethLen,
                         uint8_t rate, uint32_t ucodeRev);

/* Does the transmit status with this frame ID describe a unicast data frame,
 * which is the only kind the rate controller should learn from? */
int BcmTxWasRated(const BcmRingSet *set, uint16_t frameId);

/* Reclaim slots the card has finished with. Returns how many were reclaimed. */
uint32_t BcmTxReap(BcmRingSet *set, const BcmBus *bus, uint32_t coreAddr);

/* How many frames can be queued right now. */
uint16_t BcmTxRoom(const BcmRingSet *set);

#endif /* OS9LIVES_RINGSET_H */
