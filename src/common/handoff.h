/* os9lives -- the frame handoff between the driver and the Open Transport module
 *
 * These are two separate code fragments. The NDRV owns the card, the rings and
 * the interrupt; the 'shlb' owns the STREAMS queue and speaks DLPI. Neither can
 * call the other's functions -- the NDRV does not link -lOpenTptModuleLib and
 * has no allocb, no putnext and no queue pointer; the OT module has no bus and
 * no descriptors. What they share is an address space, which is how the log
 * already crosses the same gap (see findlog.h).
 *
 * So this is a structure the NDRV owns and publishes on its Name Registry node,
 * and the OT module finds and attaches to. Frames travel through it in one
 * direction and out through it in the other.
 *
 * WHY A COPY AND NOT A POINTER
 * ---------------------------
 * The receive path could hand over a pointer into the DMA buffer and save a
 * memcpy. It does not, for two reasons that both matter more than the copy:
 *
 *   - The DMA slot would stay owned by the driver until Open Transport had
 *     finished with the frame, which is a deferred task away. A slow or busy
 *     stack would then stall the receive ring, and the ring is thirty-two slots
 *     deep -- about 20ms at 11 Mbit/s. Copying lets BcmRxRecycle run
 *     immediately, so the card always has buffers.
 *
 *   - The producer runs at interrupt level and the consumer does not. A pointer
 *     handed across that boundary has a lifetime nobody can reason about
 *     locally.
 *
 * THE LEVELS, WHICH ARE THE WHOLE REASON THIS EXISTS
 * -------------------------------------------------
 * The producer runs in the driver's secondary interrupt handler, and Apple is
 * explicit that a PCI driver must treat secondary interrupt level as HARDWARE
 * interrupt level. So the producer may not allocate, may not block, and may not
 * call almost anything in Open Transport. The consumer runs at deferred task
 * level, where allocb and putnext are legal. This ring is the boundary between
 * those two facts. See docs/07-frame-handoff.md for the sources.
 *
 * SINGLE PRODUCER, SINGLE CONSUMER, NO LOCK
 * ----------------------------------------
 * One interrupt-level writer, one deferred-task reader, so no lock is needed --
 * but the index ordering is load-bearing and is stated at each site rather than
 * left to be inferred. There is no atomic primitive in use and none is required:
 * each index is written by exactly one side.
 */

#ifndef OS9LIVES_HANDOFF_H
#define OS9LIVES_HANDOFF_H

#include <stdint.h>

/* 'O9HO'. Checked by the OT module before it trusts a single other field, for
 * the same reason the log ring carries a magic: the pointer comes out of the
 * Name Registry and a stale or wrong one is otherwise indistinguishable from a
 * valid one. */
#define kBcmHandoffMagic    0x4F39484FUL
#define kBcmHandoffVersion  3
#define kBcmHandoffProperty "os9lives-handoff"

/* Staging slots. Each costs a full frame buffer, so this is a real memory
 * decision: sixteen 1536-byte slots is 24KB of the driver's BSS.
 *
 * Sixteen is chosen against the DEFERRED TASK LATENCY, not against the link
 * rate. The ring only has to absorb the frames that arrive between one notify
 * and the deferred task running. At 11 Mbit/s a full-size frame takes about
 * 1.1ms, so sixteen slots is roughly 18ms of grace -- far more than a deferred
 * task should ever take, and if it is not enough the drop counter says so. */
#define kBcmHandoffSlots      16
#define kBcmHandoffFrameMax   1536

/* Management frame queue. Beacons arrive at ~10/sec per AP; the deferred task
 * drains orders of magnitude faster. Eight slots absorb a busy channel (10+
 * APs) between notify and drain. Same SPSC pattern as the data ring. */
#define kBcmMgmtSlots         8

/* Called by the driver at INTERRUPT LEVEL when frames have been staged.
 *
 * Registered by the OT module and therefore executed inside the OT fragment,
 * which is the point: the only legal thing to do here is schedule a deferred
 * task, and OTScheduleDriverDeferredTask lives in a library the driver does not
 * link. Putting the boundary here means each fragment calls only what it can.
 *
 * Must be interrupt-safe. Must not block. Must not allocate. */
typedef void (*BcmHandoffNotify)(void *ctx);

/* Called by the OT module at DEFERRED TASK LEVEL to send a frame the driver
 * should transmit. Returns 1 if it was queued.
 *
 * Registered by the driver. Runs in the driver's fragment, where the rings and
 * the bus live. */
typedef int (*BcmHandoffTransmit)(void *ctx, const uint8_t *eth,
                                  uint32_t length);

/* Called by the OT module at DEFERRED TASK LEVEL when a raw 802.11 management
 * frame has been staged by the driver's bottom half. The handler runs in the
 * driver's fragment, can parse the frame, feed it to the MLME, and transmit
 * any response — all safe at this level.
 *
 * `frame` points into the management queue slot and is valid only until this
 * call returns; the slot is released immediately after. */
typedef void (*BcmHandoffMgmtHandler)(void *ctx, uint32_t kind, uint32_t aux,
                                      const uint8_t *frame, uint32_t length);

/* What a slot in the management queue holds. Said outright, because it cannot be
 * told from the bytes: an Ethernet frame starts with our own address, and one
 * beginning 00 looks exactly like a management frame control. */
enum {
	kBcmEventMgmt  = 1,   /* raw 802.11 management frame; aux = JSSI */
	kBcmEventEapol = 2,   /* Ethernet frame, type 0x888E */
	kBcmEventTimer = 3    /* aux = which timer; no data */
};

#define kBcmTraceSlots 512
typedef struct BcmTraceEntry {
	uint32_t tb;            /* time base, low word */
	uint8_t  kind;          /* 'R' staged, 'N' notify, 'O' delivered to OT,
	                           'T' transmit requested, 'S' tx status,
	                           'P' interrupt taken (type: rx done; seq: general
	                           reason >> 15), 'B' bottom half (type: frames
	                           drained) */
	uint8_t  type;          /* ICMP type, or for 'S' ack (1) / no ack (0) */
	uint16_t seq;           /* ICMP sequence, or for 'S' the frame id */
} BcmTraceEntry;

typedef struct BcmHandoffSlot {
	uint32_t kind;
	uint32_t aux;
	uint32_t length;
	uint8_t  data[kBcmHandoffFrameMax];
} BcmHandoffSlot;

typedef struct BcmHandoff {
	uint32_t magic;
	uint32_t version;

	/* --- upward: the driver stages, the OT module drains ---
	 *
	 * `head` is written only by the producer, `tail` only by the consumer. That
	 * is what removes the need for a lock, and it is why neither side ever
	 * writes the other's index -- not even to reset it. */
	BcmHandoffSlot rx[kBcmHandoffSlots];
	uint32_t       head;      /* producer writes; next slot to fill */
	uint32_t       tail;      /* consumer writes; next slot to drain */

	/* --- the two directions of control --- */
	BcmHandoffNotify   notify;
	void              *notifyCtx;
	BcmHandoffTransmit transmit;
	void              *transmitCtx;

	/* --- management frame queue: the driver stages, the OT module drains ---
	 *
	 * Same SPSC pattern as the data ring above. The producer is the bottom half
	 * (raw 802.11 management frames), the consumer is the deferred task. Kept
	 * separate from the data ring because management frames are raw 802.11, not
	 * Ethernet, and mixing them would require the consumer to distinguish. */
	BcmHandoffSlot mgmt[kBcmMgmtSlots];
	uint32_t       mgmtHead;
	uint32_t       mgmtTail;

	BcmHandoffMgmtHandler mgmtHandler;
	void                 *mgmtHandlerCtx;

	uint32_t mgmtStaged;
	uint32_t mgmtDropped;
	uint32_t mgmtOversize;
	uint32_t mgmtDelivered;

	/* --- what the driver knows and the OT module needs ---
	 *
	 * The MAC address the DLPI provider must report. `haveAddress` exists
	 * because all-zero is a real (and wrong) address, and dlpi.c currently
	 * reports a hardcoded placeholder; a provider that advertised zeros would be
	 * worse than one that admits it does not know yet. */
	uint8_t  macAddress[6];
	int      haveAddress;
	int      linkUp;

	/* --- counters, read from the log ---
	 *
	 * Each is written by exactly one side, like the indices. `rxDropped` is the
	 * interesting one: non-zero under load means the deferred task is not
	 * keeping up, which is a tuning signal; non-zero when idle means something
	 * is wrong.
	 *
	 * "Producer" and "consumer" here mean the EXECUTION LEVEL, not the code
	 * fragment. The two transmit counters are bumped inside the driver's
	 * transmit hook, which lives in the driver's fragment but is called by the
	 * OT module and therefore runs at deferred task level -- the consumer's
	 * level. That is what keeps them single-writer, and it is the one place
	 * where the two ways of drawing the boundary give different answers. */
	uint32_t rxStaged;      /* producer */
	uint32_t rxDropped;     /* producer -- ring was full */
	uint32_t rxOversize;    /* producer -- frame longer than a slot */
	/* DRAINED FROM THE RING, not delivered to a client. The consumer releases
	 * a slot whether or not anything upstream took the frame -- it must, or a
	 * full upstream queue would wedge the receive path -- so this counts frames
	 * that reached the OT fragment and nothing more. Whether a bound client
	 * actually received them is dlpi.c's gRxDelivered, a different number in a
	 * different fragment. Conflating the two would make "the network does not
	 * work" look solved when only half of it is. */
	uint32_t rxDelivered;   /* consumer */
	uint32_t notifyCalls;   /* producer */
	uint32_t txRequested;   /* consumer level -- see above */
	uint32_t txRefused;     /* consumer level -- see above */

	/* Latency trace: one entry per ICMP frame at each stage it passes (and a
	 * few other events), stamped with the PowerPC time base. Written from
	 * both fragments and from any level; a torn entry is harmless. */
	uint32_t       traceNext;
	BcmTraceEntry  trace[kBcmTraceSlots];

	/* --- written by the OT module, read by the driver ---
	 *
	 * A stream is bound to IP (SAP 0x0800) on the port: TCP/IP, or the Software
	 * Base Station's gateway. WirelessSWAPPossible's reason 7 asks this. Last,
	 * so the layout above is unchanged. */
	uint32_t ipBound;

	/* Transmit flow control. transmit() returns kBcmTxBusy when the ring is
	 * full; the OT module then keeps the frame on its write queue and sets
	 * txWaiting, and the driver's bottom half, on reaping transmit slots,
	 * calls notify so the deferred task can re-enable the queue. Dropping the
	 * frame instead made TCP back off: 28 refusals in 10 s of upload, and
	 * 5-10 Mbit/s. */
	volatile uint32_t txWaiting;
	uint32_t txBusy;        /* consumer -- frames held back, not dropped */
	uint32_t txWakes;       /* producer -- notifies for transmit space */
} BcmHandoff;

#define kBcmTxBusy (-1)

/* Record an ICMP frame passing stage `kind` (others are ignored). */
void BcmHandoffTraceEth(BcmHandoff *h, uint8_t kind, const uint8_t *eth,
                        uint32_t len);
/* Record any event. */
void BcmHandoffTrace(BcmHandoff *h, uint8_t kind, uint8_t type, uint16_t seq);


/* ------------------------------------------------------------ producer --- */

/* Prepare a handoff structure. The driver calls this before publishing it. */
void BcmHandoffInit(BcmHandoff *h);

/* Stage one Ethernet frame. INTERRUPT LEVEL: copies and returns, nothing else.
 *
 * Returns 1 if it was staged. A full ring drops the frame and counts it rather
 * than waiting, because there is nothing at interrupt level that may wait. Does
 * NOT call the notify hook -- the caller does that once after draining a whole
 * batch, since one deferred task can collect any number of frames and
 * scheduling it per frame is wasted work. */
int BcmHandoffStage(BcmHandoff *h, const uint8_t *eth, uint32_t length);

/* Stage an event for the driver's own deferred-level handler. Same rules as
 * BcmHandoffStage. `data` may be NULL when `length` is 0. */
int BcmHandoffStageEvent(BcmHandoff *h, uint32_t kind, uint32_t aux,
                         const uint8_t *data, uint32_t length);

/* kBcmEventMgmt with no signal figure. */
int BcmHandoffStageMgmt(BcmHandoff *h, const uint8_t *frame, uint32_t length);

/* Call the registered notify hook, if there is one and if anything is waiting
 * in EITHER queue. Separate from Stage so a drain loop notifies once. */
void BcmHandoffNotifyIfPending(BcmHandoff *h);

/* ------------------------------------------------------------ consumer --- */

/* How many frames are waiting. */
uint32_t BcmHandoffPending(const BcmHandoff *h);

/* Take the next frame. Returns 1 and points `data`/`length` at the slot, which
 * stays valid until BcmHandoffRelease is called for it -- so the consumer may
 * copy it into an mblk without racing the producer.
 *
 * The producer can only overwrite a slot the consumer has released, which is
 * what makes that guarantee true rather than merely likely. */
int BcmHandoffPeek(const BcmHandoff *h, const uint8_t **data, uint32_t *length);

/* Release the frame most recently returned by Peek, freeing the slot for the
 * producer. Advancing the tail is the ONLY write the consumer makes to a shared
 * index, and it must happen after the frame has been copied out -- not before,
 * or the producer may overwrite a slot still being read. */
void BcmHandoffRelease(BcmHandoff *h);

/* ------------------------------------------------- management consumer --- */

const BcmHandoffSlot *BcmHandoffPeekEvent(const BcmHandoff *h);
int  BcmHandoffPeekMgmt(const BcmHandoff *h, const uint8_t **data,
                        uint32_t *length);
void BcmHandoffReleaseMgmt(BcmHandoff *h);

/* Drain the management queue, calling the registered handler for each frame.
 * Convenience for the deferred task, which would otherwise duplicate this
 * loop. */
void BcmHandoffDrainMgmt(BcmHandoff *h);

#endif /* OS9LIVES_HANDOFF_H */
