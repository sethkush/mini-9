/* os9lives -- interrupt acknowledgement and decoding; see intr.h */

#include <stddef.h>

#include "intr.h"

void BcmIntrEnable(const BcmBus *bus, uint32_t coreAddr, uint32_t generalMask,
                   uint32_t engine0Mask, uint32_t engine1Mask) {
	if (bus == NULL || bus->write32 == NULL) return;

	/* Clear any stale reasons BEFORE unmasking. Write-one-to-clear, so writing
	 * all-ones acknowledges everything latched. Without this, enabling
	 * interrupts immediately delivers whatever the card has been sitting on
	 * since the last reset -- including, during bring-up, the MAC Suspended
	 * bit that starting the microcode raised. The handler would run before the
	 * driver was ready to be interrupted. */
	bus->write32(bus->ctx, coreAddr, kBcmIntrGenReason, 0xFFFFFFFFUL);
	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaReason(0), 0xFFFFFFFFUL);
	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaReason(1), 0xFFFFFFFFUL);

	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaMask(0), engine0Mask);
	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaMask(1), engine1Mask);

	/* The general mask goes LAST. It is the master switch, and every other
	 * source has to be configured before it opens. */
	bus->write32(bus->ctx, coreAddr, kBcmIntrGenMask, generalMask);
}

void BcmIntrDisable(const BcmBus *bus, uint32_t coreAddr) {
	if (bus == NULL || bus->write32 == NULL) return;

	bus->write32(bus->ctx, coreAddr, kBcmIntrGenMask, 0);

	/* Read the mask back. Not for the value -- it is discarded -- but because
	 * on memory-mapped I/O the read cannot complete until the write ahead of it
	 * has, so this is what makes "interrupts are now off" true rather than
	 * merely requested. A driver that masks and then immediately frees its
	 * rings without this can still take one more interrupt, into a handler
	 * whose memory has gone. */
	if (bus->read32) (void)bus->read32(bus->ctx, coreAddr, kBcmIntrGenMask);

	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaMask(0), 0);
	bus->write32(bus->ctx, coreAddr, kBcmIntrDmaMask(1), 0);
}

int BcmIntrAcknowledge(const BcmBus *bus, uint32_t coreAddr,
                       uint32_t generalMask, BcmIntrState *out) {
	uint32_t reason, dma0, dma1;

	if (out == NULL) return 0;
	out->general = 0;
	out->dma[0] = 0;
	out->dma[1] = 0;
	out->dma[2] = 0;
	out->dma[3] = 0;
	out->dma[4] = 0;
	out->dma[5] = 0;
	out->ours = 0;
	out->deadBus = 0;
	out->fatal = 0;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return 0;

	reason = bus->read32(bus->ctx, coreAddr, kBcmIntrGenReason);

	/* All-ones is not a reason word, it is the absence of a card. On a shared
	 * line this is a real and recurring case -- another device interrupts, we
	 * are asked whether it was us, and our card has been powered down or its
	 * address window closed. Answering "yes" here would acknowledge nothing
	 * and claim an interrupt that belongs to a working device, which would
	 * hang that device rather than this one. */
	if (reason == kBcm80211DeadBusValue) {
		out->deadBus = 1;
		return 0;
	}

	reason &= generalMask;
	if (reason == 0) return 0;   /* not ours: somebody else's interrupt */

	/* The two engines in use. The others have a mask of zero. */
	dma0 = bus->read32(bus->ctx, coreAddr, kBcmIntrDmaReason(0));
	if (dma0 == kBcm80211DeadBusValue) {
		/* The general register answered but this one did not. Treat it as no
		 * DMA reason rather than as a dead bus: the interrupt is genuinely
		 * ours, it still has to be acknowledged, and inventing fatal DMA bits
		 * out of a floating bus would reset an engine that is fine. */
		dma0 = 0;
	}
	dma0 &= kBcmDmaIrqMaskEngine0;
	dma1 = bus->read32(bus->ctx, coreAddr, kBcmIntrDmaReason(1));
	if (dma1 == kBcm80211DeadBusValue) dma1 = 0;
	dma1 &= kBcmDmaIrqMaskTxOnly;

	/* ACKNOWLEDGE BEFORE ACTING, and acknowledge exactly what was read.
	 *
	 * Writing the value read back is the write-one-to-clear acknowledge. It
	 * must not be all-ones: bits that arrived between the read above and the
	 * write here would be cleared without ever having been seen, and the event
	 * they represented would be lost. On a receive path that means a frame
	 * sitting in a ring that nobody is ever told about, and a driver waiting
	 * for an interrupt that already happened. */
	bus->write32(bus->ctx, coreAddr, kBcmIntrGenReason, reason);
	if (dma0 != 0)
		bus->write32(bus->ctx, coreAddr, kBcmIntrDmaReason(0), dma0);
	if (dma1 != 0)
		bus->write32(bus->ctx, coreAddr, kBcmIntrDmaReason(1), dma1);

	/* Mask the card's interrupts for the duration of the bottom half. The
	 * bottom half runs at a lower level and can be preempted by another
	 * hardware interrupt from this same card; without this it would re-enter
	 * work it is already doing. BcmIntrRearm undoes it. */
	bus->write32(bus->ctx, coreAddr, kBcmIntrGenMask, 0);

	out->general = reason;
	out->dma[0] = dma0;
	out->dma[1] = dma1;
	out->fatal = BcmIntrDmaIsFatal(dma0) || BcmIntrDmaIsFatal(dma1);
	out->ours = 1;
	return 1;
}

void BcmIntrRearm(const BcmBus *bus, uint32_t coreAddr, uint32_t generalMask) {
	if (bus == NULL || bus->write32 == NULL) return;
	bus->write32(bus->ctx, coreAddr, kBcmIntrGenMask, generalMask);
}

int BcmIntrDmaIsFatal(uint32_t dmaReason) {
	return (dmaReason & kBcmDmaIrqFatalMask) != 0;
}

/* ------------------------------------------------------- describing --- */

typedef struct BcmIntrName {
	uint32_t    bit;
	const char *name;
} BcmIntrName;

/* Ordered low bit to high, so a decoded line reads the same way every time. */
static const BcmIntrName gNames[] = {
	{ kBcm80211IntrMacSuspended,  "mac-suspended" },
	{ kBcm80211IntrBeaconTemplate, "beacon-template" },
	{ kBcm80211IntrTbtt,          "tbtt" },
	{ kBcmIntrBeaconTxOk,         "beacon-tx-ok" },
	{ kBcmIntrBeaconCancel,       "beacon-cancel" },
	{ kBcmIntrAtimEnd,            "atim-end" },
	{ kBcmIntrPmq,                "pmq" },
	{ kBcmIntrPioWorkaround,      "pio-workaround" },
	{ kBcmIntrMacTxError,         "MAC-TX-ERROR" },
	{ kBcmIntrPhyTxError,         "PHY-TX-ERROR" },
	{ kBcmIntrPmEvent,            "pm-event" },
	{ kBcm80211IntrGpTimer0,      "psm-watchdog" },
	{ kBcmIntrTimer1,             "timer1" },
	{ kBcm80211IntrDma,           "dma" },
	{ kBcmIntrTxFifoFlushed,      "txfifo-flushed" },
	{ kBcmIntrCcaMeasureOk,       "cca-measured" },
	{ kBcmIntrNoiseSampleOk,      "noise-sampled" },
	{ kBcmIntrUcodeDebug,         "UCODE-DEBUG" },
	{ kBcm80211IntrRfDisabled,    "RF-DISABLED" },
	{ kBcm80211IntrTxCompleted,   "tx-completed" },
	{ kBcm80211IntrPhyStatus,     "phy-status" },
	{ kBcmIntrTimeout,            "TIMEOUT" }
};

#define kBcmIntrNameCount ((uint32_t)(sizeof(gNames) / sizeof(gNames[0])))

uint32_t BcmIntrDescribe(uint32_t reason, char *buf, uint32_t bufLen) {
	uint32_t used = 0;
	uint32_t i;
	uint32_t known = 0;

	if (buf == NULL || bufLen == 0) return 0;
	buf[0] = '\0';
	if (bufLen == 1) return 0;

	for (i = 0; i < kBcmIntrNameCount; i++) {
		const char *s;

		if ((reason & gNames[i].bit) == 0) continue;
		known |= gNames[i].bit;

		if (used > 0 && used + 1 < bufLen) buf[used++] = ' ';
		for (s = gNames[i].name; *s != '\0' && used + 1 < bufLen; s++)
			buf[used++] = *s;
	}

	/* Anything set that this table does not name is reported as a residue in
	 * hex rather than dropped. A driver that silently discards unknown
	 * interrupt bits is a driver that cannot tell you why the card is
	 * interrupting -- which is the one question worth asking. */
	if ((reason & ~known) != 0) {
		static const char hex[] = "0123456789ABCDEF";
		uint32_t rest = reason & ~known;
		int shift;
		int seen = 0;

		if (used > 0 && used + 1 < bufLen) buf[used++] = ' ';
		if (used + 1 < bufLen) buf[used++] = '+';
		for (shift = 28; shift >= 0; shift -= 4) {
			uint32_t nib = (rest >> shift) & 0xF;
			if (nib == 0 && !seen && shift != 0) continue;
			seen = 1;
			if (used + 1 < bufLen) buf[used++] = hex[nib];
		}
	}

	if (used == 0 && used + 1 < bufLen) {
		const char *s;
		for (s = "none"; *s != '\0' && used + 1 < bufLen; s++) buf[used++] = *s;
	}

	buf[used] = '\0';
	return used;
}
