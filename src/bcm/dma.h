/* os9lives -- BCM43xx DMA engine (32-bit, 802.11 core revision < 11)
 *
 * The card moves frames by walking rings of descriptors in host memory. Each
 * descriptor names a buffer and carries flags; the driver advances an index
 * register to tell the card how far it may go; the card advances its own
 * pointer as it consumes them.
 *
 * Why only the 32-bit engine
 * --------------------------
 * Core revision 11 and up use a wider engine with a different register map and
 * a four-word descriptor. The target card is a BCM4318, whose 802.11 core is
 * below revision 11, so the 64-bit engine is not implemented. Writing it blind
 * would double the unverified surface for hardware this project cannot reach.
 * Bcm DmaSupported() says so out loud rather than silently misbehaving.
 *
 * Two things here are consequential and neither is stated by the wiki
 * ------------------------------------------------------------------
 * 1. BYTE ORDER. Descriptors are read by the card, not the CPU, and this CPU
 *    is big-endian while PCI is little-endian. The wiki gives bit masks and
 *    never says which end they live at. This code writes descriptors
 *    little-endian. See the note on BcmDmaPutLe32.
 *
 * 2. The index and pointer registers hold BYTE offsets into the ring, not
 *    slot numbers. That is not stated either, but it is forced: the "current
 *    descriptor pointer" field is 0x00000FFF, and a ring is at most one 4K
 *    page. Twelve bits can address every byte of a 4K page; it cannot be a
 *    slot number, because 4096 slots of 8 bytes would need 32K. The 64-bit
 *    engine agrees -- 0x1FFF against its 8K maximum. Two independent numbers
 *    landing exactly on the page size is not a coincidence.
 *
 * Source: bcm-v4.sipsolutions.net/802.11/DMA and /802.11/Registers.
 * Unverified against silicon.
 */

#ifndef OS9LIVES_DMA_H
#define OS9LIVES_DMA_H

#include <stdint.h>

#include "backplane.h"

/* ---------------------------------------------------- engine layout --- */

/* Six controllers, 0x20 apart, starting at 0x200. */
#define kBcmDmaBase0        0x0200UL
#define kBcmDmaEngineStride 0x0020UL
#define kBcmDmaNumEngines   6

/* Which one does what. The receive half of 0 gets received frames, and the
 * transmit half of 1 is the best-effort queue. */
#define kBcmDmaEngineRx     0
#define kBcmDmaEngineTx     1

/* Register offsets from an engine's base. */
#define kBcmDmaTxControl    0x00
#define kBcmDmaTxRingAddr   0x04
#define kBcmDmaTxIndex      0x08   /* byte offset to stop at */
#define kBcmDmaTxStatus     0x0C
#define kBcmDmaRxControl    0x10
#define kBcmDmaRxRingAddr   0x14
#define kBcmDmaRxIndex      0x18   /* byte offset to stop at */
#define kBcmDmaRxStatus     0x1C

/* TX control */
#define kBcmDmaTxCtlEnable       0x00000001UL
#define kBcmDmaTxCtlSuspend      0x00000002UL
#define kBcmDmaTxCtlLoopback     0x00000004UL
#define kBcmDmaTxCtlFlush        0x00000010UL
#define kBcmDmaTxCtlParityDisable 0x00000800UL
#define kBcmDmaTxCtlAddrExtMask  0x00030000UL

/* RX control */
#define kBcmDmaRxCtlEnable       0x00000001UL
#define kBcmDmaRxCtlFrameOffMask 0x000000FEUL
#define kBcmDmaRxCtlFrameOffShift 1
#define kBcmDmaRxCtlDirectFifo   0x00000100UL
#define kBcmDmaRxCtlSepRxHdr     0x00000200UL
#define kBcmDmaRxCtlOverflowCont 0x00000400UL
#define kBcmDmaRxCtlParityDisable 0x00000800UL
#define kBcmDmaRxCtlAddrExtMask  0x00030000UL

/* TX and RX status share a layout. */
#define kBcmDmaStatusCurDescMask 0x00000FFFUL  /* byte offset; see header note */
#define kBcmDmaStatusStateMask   0x0000F000UL
#define kBcmDmaStatusStateShift  12
#define kBcmDmaStatusErrorMask   0x000F0000UL
#define kBcmDmaStatusErrorShift  16
#define kBcmDmaStatusActiveMask  0xFFF00000UL
#define kBcmDmaStatusActiveShift 20

/* Engine states. TX has a fifth, Suspend Pending; RX does not. */
#define kBcmDmaStateDisabled     0
#define kBcmDmaStateActive       1
#define kBcmDmaStateIdleWait     2
#define kBcmDmaStateStopped      3
#define kBcmDmaStateSuspendPend  4

/* Errors. The two directions share values 0-2 and diverge after. */
#define kBcmDmaErrNone           0
#define kBcmDmaErrDescProtocol   1
#define kBcmDmaErrFifo           2  /* TX underrun / RX overflow */
#define kBcmDmaErrBusBuffer      3
#define kBcmDmaErrBusDescriptor  4

/* ------------------------------------------------------ descriptors --- */

#define kBcmDmaDescSize     8       /* control word + address word */

#define kBcmDmaCtlByteCountMask 0x00001FFFUL   /* 8191 bytes maximum */
#define kBcmDmaCtlAddrExtMask   0x00030000UL
#define kBcmDmaCtlEndOfTable    0x10000000UL
#define kBcmDmaCtlIrqOnDone     0x20000000UL
#define kBcmDmaCtlEndOfFrame    0x40000000UL
#define kBcmDmaCtlStartOfFrame  0x80000000UL

#define kBcmDmaAddrMask         0x3FFFFFFFUL
#define kBcmDmaRoutingMask      0xC0000000UL
#define kBcmDmaRoutingShift     30

#define kBcmDmaRouteNone        0   /* no translation */
#define kBcmDmaRouteClient      1   /* client mode translation, 1GB window */

/* ------------------------------------------------------------ rings --- */

/* A ring must be 4K-aligned and must not exceed one 4K page, which caps it at
 * 512 descriptors. The specification asks for roughly 256 TX descriptors, so
 * the cap is not tight. */
#define kBcmDmaRingAlign    4096
#define kBcmDmaMaxRingBytes 4096
#define kBcmDmaMaxSlots     (kBcmDmaMaxRingBytes / kBcmDmaDescSize)

/* The first RX engine puts a receive header in front of the payload, and the
 * frame offset must leave room for it. 30 bytes is the documented figure. */
#define kBcmDmaRxFrameOffset    30
#define kBcmDmaRxMinBufferSize  1792

typedef struct BcmDmaRing {
	uint32_t  engineBase;   /* MMIO offset of the controller, e.g. 0x200 */
	uint8_t  *descs;        /* CPU-visible pointer to the ring */
	uint32_t  descBusAddr;  /* the address the CARD is given -- not the same */
	uint16_t  numSlots;
	uint16_t  head;         /* next slot the driver will fill */
	uint16_t  tail;         /* oldest slot still owned by the card */
	uint16_t  used;
	uint8_t   routing;      /* applied to every buffer address in this ring */
	uint8_t   isTx;
	uint8_t   valid;
} BcmDmaRing;

/* --------------------------------------------------------------- API --- */

/* Is this 802.11 core revision served by the 32-bit engine? */
int BcmDmaSupported(uint8_t coreRevision);

/* MMIO base of engine `index`. */
uint32_t BcmDmaEngineBase(uint32_t index);

/* Little-endian stores into descriptor memory. Exposed because the byte-order
 * decision is the single most likely thing in this file to be wrong, and a
 * test that can call it directly is how it gets found. */
void     BcmDmaPutLe32(uint8_t *p, uint32_t v);
uint32_t BcmDmaGetLe32(const uint8_t *p);

/* Prepare a ring. Validates alignment, size and slot count, zeroes the
 * descriptors, and marks the last slot End Of Table. Returns 0 and leaves the
 * ring invalid if anything does not check out -- a misaligned ring is not
 * something to proceed past, because the card would DMA somewhere else. */
int BcmDmaRingInit(BcmDmaRing *ring, uint32_t engineBase, uint8_t *descs,
                   uint32_t descBusAddr, uint16_t numSlots, uint8_t routing,
                   int isTx);

/* Write one descriptor. `flags` carries SOF/EOF/IRQ; End Of Table is applied
 * by this function on the last slot and must not be passed in. Returns 0 if
 * the slot or length is out of range. */
int BcmDmaSetDescriptor(BcmDmaRing *ring, uint16_t slot, uint32_t bufBusAddr,
                        uint16_t length, uint32_t flags);

/* Ring arithmetic. */
uint16_t BcmDmaNextSlot(const BcmDmaRing *ring, uint16_t slot);
uint16_t BcmDmaFreeSlots(const BcmDmaRing *ring);
int      BcmDmaClaimSlot(BcmDmaRing *ring, uint16_t *slot);
int      BcmDmaReleaseSlot(BcmDmaRing *ring);

/* Program the engine with the ring's address and turn it on. RX additionally
 * takes the frame offset. Per the specification the RX control register must
 * not be written until receive buffers have been posted. */
void BcmDmaTxSetup(const BcmBus *bus, uint32_t coreAddr, const BcmDmaRing *ring);
void BcmDmaRxSetup(const BcmBus *bus, uint32_t coreAddr, const BcmDmaRing *ring,
                   uint8_t frameOffset);

/* Hand slots to the card by advancing the stop index to `slot`, expressed as
 * a byte offset. The card will process everything up to but not including it. */
void BcmDmaTxAdvance(const BcmBus *bus, uint32_t coreAddr,
                     const BcmDmaRing *ring, uint16_t slot);
void BcmDmaRxAdvance(const BcmBus *bus, uint32_t coreAddr,
                     const BcmDmaRing *ring, uint16_t slot);

/* Where the card's own pointer currently sits, as a slot number. */
uint16_t BcmDmaTxCurrentSlot(const BcmBus *bus, uint32_t coreAddr,
                             const BcmDmaRing *ring);
uint16_t BcmDmaRxCurrentSlot(const BcmBus *bus, uint32_t coreAddr,
                             const BcmDmaRing *ring);

/* Decode a status word. */
uint32_t BcmDmaState(uint32_t status);
uint32_t BcmDmaError(uint32_t status);
const char *BcmDmaStateName(uint32_t state);
const char *BcmDmaErrorName(uint32_t error, int isTx);

/* Stop one direction of one engine and wait, bounded, for it to report
 * Disabled. Returns 1 if it did. */
int BcmDmaStopTx(const BcmBus *bus, uint32_t coreAddr, uint32_t engineBase);
int BcmDmaStopRx(const BcmBus *bus, uint32_t coreAddr, uint32_t engineBase);

/* Stop every engine in both directions. This is step 1 of the 802.11 core
 * reset, and needs no ring state -- which is what makes it callable from the
 * reset path without the driver having to hand its rings over. Returns 1 only
 * if every engine stopped. */
/* If set, called at each step of BcmDmaStopAllEngines (hardware bring-up). */
extern void (*BcmDmaTrace)(const char *what, uint32_t engine, uint32_t value);

int BcmDmaStopAllEngines(const BcmBus *bus, uint32_t coreAddr);

/* Bounded wait for an engine to reach Disabled: 10ms in 10µs steps. */
#define kBcmDmaStopPollUs 10
#define kBcmDmaStopPolls  1000

#endif /* OS9LIVES_DMA_H */
