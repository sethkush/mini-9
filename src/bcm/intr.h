/* os9lives -- interrupt acknowledgement and decoding
 *
 * The chip half of interrupt handling. The OS 9 half -- installing an ISR into
 * the interrupt tree, and getting off hardware-interrupt level -- is in
 * src/ndrv/interrupt.c.
 *
 * Two registers per source, and one rule
 * --------------------------------------
 * There is a general interrupt reason at 0x0128 with its mask at 0x012C, and a
 * reason/mask pair for each DMA engine at 0x0020 + n*8. Every reason register
 * is WRITE-ONE-TO-CLEAR: writing back the bits you read is how you acknowledge
 * them. That fact is now load-bearing in three places (MAC suspend polarity,
 * starting the PSM, and here), which is why it is stated every time.
 *
 * The rule: read the reasons, acknowledge them, and only then act on them.
 * Acting first means a second interrupt arriving mid-handler is acknowledged
 * without being seen -- the classic lost-interrupt deadlock, where the card
 * waits for the driver and the driver waits for an interrupt that already
 * happened.
 *
 * Sharing the line, which on this machine is not optional
 * ------------------------------------------------------
 * A mini-PCI slot shares its interrupt with other devices. So the first job of
 * the handler is to decide whether this interrupt is ours AT ALL, and to say
 * no cleanly when it is not. Two things mean "not ours": a reason register
 * reading all-ones (the card is gone, or the window is closed), and a reason
 * that has nothing set once masked. Getting this wrong in the generous
 * direction -- claiming every interrupt -- would break every other device on
 * the line, and would look like a fault in those devices rather than in this
 * driver.
 *
 * Source: register offsets, reason bits and the per-engine masks are from b43
 * (b43.h, dma.h, b43_do_interrupt). The sipsolutions wiki documents the
 * general interrupt register but not the per-engine ones.
 */

#ifndef OS9LIVES_INTR_H
#define OS9LIVES_INTR_H

#include <stdint.h>

#include "backplane.h"
#include "core80211.h"

/* ------------------------------------------------------- registers --- */

/* Per-engine reason/mask pairs. Note the stride is 8, not the DMA engine's
 * 0x20 -- these live in their own block near the bottom of the core window and
 * have nothing to do with the DMA register block at 0x200. Six pairs exist;
 * this driver uses one. */
#define kBcmIntrDmaReasonBase 0x0020
#define kBcmIntrDmaStride     0x0008
#define kBcmIntrDmaReason(n)  (kBcmIntrDmaReasonBase + (n) * kBcmIntrDmaStride)
#define kBcmIntrDmaMask(n)    (kBcmIntrDmaReason(n) + 4)
#define kBcmIntrDmaPairs      6

/* The general pair is already named in core80211.h: kBcm80211RegMacIntrStatus
 * (0x0128) and kBcm80211RegMacIntrMask (0x012C). Aliased here so that code
 * reading as interrupt handling does not have to call them MAC registers. */
#define kBcmIntrGenReason     kBcm80211RegMacIntrStatus
#define kBcmIntrGenMask       kBcm80211RegMacIntrMask

/* ---------------------------------------------------- general bits --- */
/* core80211.h already names the few this project reasoned about earlier; the
 * rest are here, and the two sets agree. */

#define kBcmIntrBeaconTxOk    0x00000008UL
#define kBcmIntrBeaconCancel  0x00000010UL
#define kBcmIntrAtimEnd       0x00000020UL
#define kBcmIntrPmq           0x00000040UL  /* power-management queue */
#define kBcmIntrPioWorkaround 0x00000100UL
#define kBcmIntrMacTxError    0x00000200UL
#define kBcmIntrPhyTxError    0x00000800UL
#define kBcmIntrPmEvent       0x00001000UL
#define kBcmIntrTimer1        0x00004000UL
#define kBcmIntrTxFifoFlushed 0x00010000UL
#define kBcmIntrCcaMeasureOk  0x00020000UL
#define kBcmIntrNoiseSampleOk 0x00040000UL
#define kBcmIntrUcodeDebug    0x08000000UL
#define kBcmIntrTimeout       0x80000000UL

/* What this driver asks to be interrupted about.
 *
 * Deliberately NOT everything. TBTT and beacon interrupts fire constantly in
 * an infrastructure network and this driver has nothing to do with them yet;
 * an interrupt whose handler does nothing is pure overhead at hardware level,
 * which on this OS is the most expensive place to spend time.
 *
 * MAC-suspended is not here on purpose. The radio code polls for that bit while
 * it waits for the MAC to stop, and a handler that acknowledged it first would
 * turn every channel change into a timeout.
 *
 * Errors ARE included even though nothing acts on them yet. An error that
 * arrives and is never reported is indistinguishable from silence, and during
 * bring-up the difference between "no frames" and "no frames, and forty MAC
 * transmit errors" is the difference between a day and an hour. */
#define kBcmIntrWanted ( \
	kBcm80211IntrDma | \
	kBcm80211IntrTxCompleted | \
	kBcmIntrMacTxError | \
	kBcmIntrPhyTxError | \
	kBcmIntrTxFifoFlushed | \
	kBcmIntrUcodeDebug | \
	kBcm80211IntrRfDisabled)

/* -------------------------------------------------------- DMA bits --- */

/* Bits 10, 11, 12, 14 and 15. Every one of these means the engine has stopped
 * and will not restart on its own -- a descriptor protocol error, a bus error,
 * a FIFO error. The engine needs a reset, not a retry. */
#define kBcmDmaIrqFatalMask   0x0000DC00UL

/* Bit 13: the receive descriptor ring ran dry. Not fatal -- it means the
 * driver did not post buffers fast enough, and the fix is to post more. Kept
 * separate from the fatal mask for exactly that reason: treating it as fatal
 * would reset the engine every time the machine was briefly busy. */
#define kBcmDmaIrqRxDescUnderflow 0x00002000UL

/* Bit 16: a receive completed. */
#define kBcmDmaIrqRxDone      0x00010000UL

/* Engine 0 receives, so it also reports frames and an empty ring. Engine 1
 * transmits: its completions arrive as transmit status, so only errors. */
#define kBcmDmaIrqMaskEngine0 0x0001FC00UL  /* fatal | underflow | rx done */
#define kBcmDmaIrqMaskTxOnly  0x0000DC00UL  /* fatal only */
#define kBcmDmaIrqMaskRxAlso  0x0001DC00UL  /* fatal | rx done */

/* ----------------------------------------------------------- state --- */

typedef struct BcmIntrState {
	uint32_t general;               /* masked general reason bits */
	uint32_t dma[kBcmIntrDmaPairs]; /* masked per-engine reason bits */
	int      ours;                  /* did this card raise the interrupt? */
	int      deadBus;               /* every read came back all-ones */
	int      fatal;                 /* a DMA engine has stopped for good */
} BcmIntrState;

/* -------------------------------------------------------------- API --- */

/* Turn interrupts on at the chip, with the mask this driver wants. Separate
 * from the OS-side enable, which is a different switch on a different device:
 * this one decides which events the card considers interesting, the other
 * decides whether the CPU is told. Both have to be on. */
void BcmIntrEnable(const BcmBus *bus, uint32_t coreAddr, uint32_t generalMask,
                   uint32_t engine0Mask, uint32_t engine1Mask);

/* Mask every interrupt at the chip and read the mask back, which flushes the
 * write and -- more importantly -- guarantees that no interrupt is in flight by
 * the time this returns. A driver that masks and immediately frees its ring
 * memory without that read-back can still take one more interrupt. */
void BcmIntrDisable(const BcmBus *bus, uint32_t coreAddr);

/* THE TOP HALF. Read the reason registers, decide whether this interrupt
 * belongs to this card, acknowledge what is ours, and mask the card's
 * interrupts so the bottom half can run without racing itself.
 *
 * Returns 1 if the interrupt was ours and the caller should schedule the
 * bottom half; 0 if it was not, in which case NOTHING was acknowledged and no
 * mask was changed -- another device on the shared line owns it.
 *
 * `generalMask` must be the same mask that was programmed. It is passed in
 * rather than read back from the chip because this runs at hardware interrupt
 * level, where one fewer bus read is worth having, and because reading it back
 * would return zero once a previous call had masked it. */
int BcmIntrAcknowledge(const BcmBus *bus, uint32_t coreAddr,
                       uint32_t generalMask, BcmIntrState *out);

/* Re-enable after the bottom half has finished. */
void BcmIntrRearm(const BcmBus *bus, uint32_t coreAddr, uint32_t generalMask);

/* Decoding, for the log. Returns the number of characters written, and always
 * NUL-terminates. A bitmask printed as hex is a lookup every single time; this
 * exists so the transcript from the mini is readable without the header open
 * beside it. */
uint32_t BcmIntrDescribe(uint32_t reason, char *buf, uint32_t bufLen);

/* Is this DMA reason word one the engine can continue past? */
int BcmIntrDmaIsFatal(uint32_t dmaReason);

#endif /* OS9LIVES_INTR_H */
