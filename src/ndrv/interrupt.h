/* os9lives -- installing an interrupt handler on Mac OS 9
 *
 * Mac OS 9 does not hand a PCI driver an IRQ number. It hands it a position in
 * a tree: the Name Registry node for the device carries a "driver-ist" property
 * holding three InterruptSetMembers -- a chip source, an output-DMA source and
 * an input-DMA source -- and the driver installs a handler at one of them. The
 * parent of that set is the platform code that actually fields the exception,
 * decides which member to poll, and re-enables the line afterwards.
 *
 * Two levels, and only one of them may do anything interesting
 * -----------------------------------------------------------
 * The InterruptHandler runs at HARDWARE INTERRUPT LEVEL. Almost nothing is
 * legal there: no memory allocation, no Memory Manager, no Device Manager, no
 * anything that might block or move memory. This driver's handler does exactly
 * three things -- ask the chip whether the interrupt was its own, acknowledge
 * it, and queue a secondary handler.
 *
 * The SecondaryInterruptHandler2 runs later, at secondary interrupt level, with
 * hardware interrupts enabled. That is where the register work belongs: draining
 * rings, reaping transmits, decoding frames.
 *
 * IT IS NOT WHERE OPEN TRANSPORT WORK BELONGS, and an earlier version of this
 * comment said it was. Apple is explicit that "PCI device drivers must treat
 * secondary interrupt level as hardware interrupt level, applying the same
 * restrictions as hardware interrupt time" -- so allocb and putnext are illegal
 * here, and the documented consequence of calling an OT function that is not
 * permitted at interrupt time is OTBadSyncErr or a crash. An allocb failing
 * under load would have looked exactly like memory pressure.
 *
 * Secondary interrupt level buys the Device Manager freedoms, which is what this
 * code actually uses. It buys nothing from Open Transport. See
 * docs/07-frame-handoff.md for the sources and for the design that follows.
 *
 * Returning the right thing matters more than usual
 * ------------------------------------------------
 * kIsrIsComplete means "handled, do not ask anyone else". A mini-PCI slot
 * shares its line, so claiming an interrupt that was not ours starves whatever
 * device did raise it -- and the symptom appears in that other device, not
 * here. kIsrIsNotComplete passes it on. BcmIntrAcknowledge exists to make that
 * decision honestly; see src/bcm/intr.h.
 *
 * Source: DriverServices.h (Universal Interfaces 3.4) for the API; the two-level
 * structure is Apple's documented model for PCI drivers.
 */

#ifndef OS9LIVES_INTERRUPT_H
#define OS9LIVES_INTERRUPT_H

#include "../bcm/dhcp.h"
#include <DriverServices.h>
#include <NameRegistry.h>

#include "../bcm/intr.h"
#include "../bcm/ratectl.h"
#include "../bcm/ringset.h"
#include "../common/handoff.h"

typedef struct BcmIntrContext {
	const BcmBus     *bus;
	uint32_t          coreAddr;
	uint32_t          generalMask;

	/* The rings, or NULL before they exist. NULL is a supported state, not an
	 * error: the handler is installed during bring-up so that the driver-ist
	 * lookup and the ownership test get exercised, and that happens before
	 * there is anything to drain. */
	BcmRingSet       *rings;

	/* The station: decides which data frames may go further, decrypts them,
	 * and takes the ACK results that drive rate adaptation. NULL means frames
	 * are drained and counted, nothing more. */
	struct BcmStation *sta;

	/* Called at secondary interrupt level when a DMA engine has failed. The
	 * chip's interrupts are masked and stay masked: the core needs a complete
	 * restart, which takes far too long to do from here, so this must only
	 * arrange for one. */
	/* Nonzero while the frame path runs. The card latches reasons even with its
	 * mask shut, so on a shared line another device's interrupt would have us
	 * claim them, and then reopen the mask under a core reset. */
	volatile int live;

	void             (*failed)(void);

	/* The staging ring the Open Transport module drains, or NULL if there is
	 * none. NULL is again a supported state and a common one: the driver loads
	 * long before OT looks at the 'shlb', so early frames are converted,
	 * counted and dropped. That is the correct behaviour -- there is nobody to
	 * give them to -- and rxNoHandoff says how many. */
	BcmHandoff       *handoff;

	InterruptSetMember member;
	InterruptHandler   priorHandler;
	InterruptEnabler   priorEnabler;
	InterruptDisabler  priorDisabler;
	void              *priorRefCon;
	int                installed;
	int                controllerEnabled; /* the platform's enabler was called */

	/* Counters. Read from the log, so they are the only visibility into a path
	 * that cannot print from where it runs. `spurious` is the interesting one:
	 * on a shared line it should be non-zero and roughly track the other
	 * device's activity. Zero spurious interrupts on a shared line means the
	 * "is it ours" test is answering yes too readily. */
	uint32_t           taken;      /* interrupts that were ours */
	uint32_t           spurious;   /* asked, and it was not ours */
	uint32_t           deadBus;    /* reason register read as all-ones */
	uint32_t           queued;     /* secondary handlers successfully queued */
	uint32_t           queueFailed;
	uint32_t           bottomHalves;
	uint32_t           fatalDma;
	uint32_t           lastGeneral;
	uint32_t           lastDma0, lastDma1;

	uint32_t           rxDrained;    /* frames taken out of the receive ring */
	uint32_t           rxConverted;  /* ...and successfully made into Ethernet */
	uint32_t           rxNoAddress;  /* drained before we knew our own address */
	uint32_t           rxNoHandoff;  /* converted, but the OT module is absent */
	uint32_t           rxStaged;     /* ...and handed over for delivery */
	uint32_t           rxMgmtStaged; /* management frames routed to mgmt queue */
	uint32_t           txReaped;
	uint32_t           rxNoRings;    /* interrupts with nothing to drain into */
	uint32_t           rxUnderflow;  /* RX descriptor ring ran dry */
	uint32_t           txErrors;     /* MAC/PHY TX errors reported */
	uint32_t           txStatusRead; /* TX status FIFO entries drained */
	uint32_t           txAcked;      /* TX frames acknowledged by peer */
	uint32_t           txNoAck;      /* TX frames with no ACK */
	uint32_t           rxBadFcs;     /* received damaged */
	/* The last transmit status reports, raw, with the frame each was for. */
	uint32_t           txLog0[16], txLog1[16];
	uint16_t           txLogFc[16];
	uint8_t            txLogRate[16];
	uint32_t           txLogNext;
	uint32_t           rxType[4];    /* mgmt, control, data, reserved */
	uint32_t           rxMgmtFull;   /* management frame, event queue full */
	/* Converted data frames by EtherType, and the DHCP probe's reply. */
	uint32_t           rxIpv4, rxArp, rxEapol, rxOtherType;
	uint32_t           dhcpXid;      /* 0: no probe outstanding */
	uint32_t           dhcpReplies;
	BcmDhcpReply       dhcpReply;
} BcmIntrContext;

/* Hand the rings, the identity and the staging ring to the interrupt path.
 * Separate from BcmIntrInstall because the handler is installed before any of
 * them exists -- see the note above. Any of them may be NULL.
 *
 * One call rather than three setters on purpose: these are read together by the
 * bottom half on every frame, and three entry points is three chances to update
 * two of them and leave the third describing a previous state. */
void BcmIntrSetRings(BcmIntrContext *ctx, BcmRingSet *rings,
                     struct BcmStation *sta, BcmHandoff *handoff);

/* Find the device's driver-ist property and install our handler at the chip
 * source. `bus` and `coreAddr` are captured for the handler to use; they must
 * remain valid until BcmIntrUninstall.
 *
 * Does NOT enable interrupts at the chip -- call BcmIntrEnable for that, and
 * call it only once the rings exist. Installing a handler for a chip that is
 * not yet interrupting is safe; the reverse is not. */
OSStatus BcmIntrInstall(BcmIntrContext *ctx, RegEntryID *node,
                        const BcmBus *bus, uint32_t coreAddr,
                        uint32_t generalMask);

/* Put back whatever was there before. Masks the chip first, in that order:
 * removing the handler while the card can still interrupt leaves the platform
 * dispatching to a handler that is no longer ours. */
/* Unmask the card's source at the interrupt controller (the platform's
 * enabler). Without it the handler never runs. */
void BcmIntrControllerEnable(BcmIntrContext *ctx);

OSStatus BcmIntrUninstall(BcmIntrContext *ctx);

/* Print the counters. */
void BcmIntrLogCounters(const BcmIntrContext *ctx);

#endif /* OS9LIVES_INTERRUPT_H */
