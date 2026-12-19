/* os9lives -- the cross-fragment frame handoff; see handoff.h
 *
 * Deliberately free of any OS dependency: no Open Transport, no Driver
 * Services, no allocation. It is a ring buffer and a memcpy, which is exactly
 * what a structure shared between two execution levels can afford to be, and it
 * means the whole thing is testable on the build host.
 */

#include <stddef.h>
#include <string.h>

#include "handoff.h"

/* The index arithmetic, in one place. `head == tail` is empty and the ring
 * deliberately never fills completely -- one slot is always left unused so that
 * full and empty are distinguishable without a separate count that both sides
 * would have to write. Fifteen usable slots out of sixteen. */
static uint32_t nextIndex(uint32_t i) {
	return (i + 1) % kBcmHandoffSlots;
}

void BcmHandoffInit(BcmHandoff *h) {
	if (h == NULL) return;
	memset(h, 0, sizeof(*h));
	h->magic = kBcmHandoffMagic;
	h->version = kBcmHandoffVersion;
}

/* ------------------------------------------------------------ producer --- */

int BcmHandoffStage(BcmHandoff *h, const uint8_t *eth, uint32_t length) {
	uint32_t head, next;

	if (h == NULL || h->magic != kBcmHandoffMagic) return 0;
	if (eth == NULL || length == 0) return 0;

	/* Refused rather than truncated. A truncated Ethernet frame is not a smaller
	 * frame -- it is a frame whose payload the stack above will misparse, and it
	 * would be delivered with every appearance of being intact. */
	if (length > kBcmHandoffFrameMax) {
		h->rxOversize++;
		return 0;
	}

	/* Read the consumer's index ONCE into a local. Reading it twice would allow
	 * the two reads to disagree -- the consumer can advance it at any moment --
	 * and the second read is exactly where a "there was room a moment ago" bug
	 * lives. The value can only become MORE favourable after this, never less,
	 * because only the consumer advances the tail and only ever forwards. */
	head = h->head;
	next = nextIndex(head);
	if (next == h->tail) {
		/* Full. Dropped and counted; nothing here may wait. */
		h->rxDropped++;
		return 0;
	}

	h->rx[head].length = length;
	memcpy(h->rx[head].data, eth, length);

	/* The slot's contents are complete BEFORE the head advances. That ordering
	 * is the entire correctness argument on this side: the consumer treats any
	 * slot below `head` as readable, so publishing the index first would offer
	 * it a slot that is still being filled. */
	h->head = next;
	h->rxStaged++;
	return 1;
}

/* ------------------------------------------------- management producer --- */

static uint32_t nextMgmtIndex(uint32_t i) {
	return (i + 1) % kBcmMgmtSlots;
}

int BcmHandoffStageMgmt(BcmHandoff *h, const uint8_t *frame, uint32_t length) {
	if (frame == NULL || length == 0) return 0;
	return BcmHandoffStageEvent(h, kBcmEventMgmt, 0, frame, length);
}

int BcmHandoffStageEvent(BcmHandoff *h, uint32_t kind, uint32_t aux,
                         const uint8_t *frame, uint32_t length) {
	uint32_t head, next;

	if (h == NULL || h->magic != kBcmHandoffMagic) return 0;
	if (frame == NULL && length != 0) return 0;

	if (length > kBcmHandoffFrameMax) {
		h->mgmtOversize++;
		return 0;
	}

	head = h->mgmtHead;
	next = nextMgmtIndex(head);
	if (next == h->mgmtTail) {
		h->mgmtDropped++;
		return 0;
	}

	h->mgmt[head].kind = kind;
	h->mgmt[head].aux = aux;
	h->mgmt[head].length = length;
	if (length != 0) memcpy(h->mgmt[head].data, frame, length);
	h->mgmtHead = next;
	h->mgmtStaged++;
	return 1;
}

void BcmHandoffNotifyIfPending(BcmHandoff *h) {
	if (h == NULL || h->magic != kBcmHandoffMagic) return;
	if (h->notify == NULL) return;
	if (h->head == h->tail && h->mgmtHead == h->mgmtTail && !h->txWaiting) return;
	if (h->txWaiting && h->head == h->tail && h->mgmtHead == h->mgmtTail) h->txWakes++;

	h->notifyCalls++;
	h->notify(h->notifyCtx);
}

/* ------------------------------------------------------------ consumer --- */

uint32_t BcmHandoffPending(const BcmHandoff *h) {
	uint32_t head, tail;

	if (h == NULL || h->magic != kBcmHandoffMagic) return 0;

	/* Both read once, for the same reason as in Stage: the producer can advance
	 * the head at any instant, and a count computed from two reads of a moving
	 * value can come out negative-then-huge once it is unsigned. */
	head = h->head;
	tail = h->tail;
	if (head >= tail) return head - tail;
	return kBcmHandoffSlots - tail + head;
}

int BcmHandoffPeek(const BcmHandoff *h, const uint8_t **data,
                   uint32_t *length) {
	uint32_t tail;

	if (h == NULL || h->magic != kBcmHandoffMagic) return 0;
	if (data == NULL || length == NULL) return 0;

	tail = h->tail;
	if (tail == h->head) return 0;

	*data = h->rx[tail].data;
	*length = h->rx[tail].length;
	return 1;
}

void BcmHandoffRelease(BcmHandoff *h) {
	if (h == NULL || h->magic != kBcmHandoffMagic) return;

	/* Nothing to release. Checked rather than assumed, because advancing the
	 * tail past the head would hand the consumer the whole ring as readable
	 * garbage -- a far worse outcome than a caller's redundant release. */
	if (h->tail == h->head) return;

	h->tail = nextIndex(h->tail);
	h->rxDelivered++;
}

/* ------------------------------------------------- management consumer --- */

int BcmHandoffPeekMgmt(const BcmHandoff *h, const uint8_t **data,
                       uint32_t *length) {
	uint32_t tail;

	if (h == NULL || h->magic != kBcmHandoffMagic) return 0;
	if (data == NULL || length == NULL) return 0;

	tail = h->mgmtTail;
	if (tail == h->mgmtHead) return 0;

	*data = h->mgmt[tail].data;
	*length = h->mgmt[tail].length;
	return 1;
}

void BcmHandoffReleaseMgmt(BcmHandoff *h) {
	if (h == NULL || h->magic != kBcmHandoffMagic) return;
	if (h->mgmtTail == h->mgmtHead) return;

	h->mgmtTail = nextMgmtIndex(h->mgmtTail);
	h->mgmtDelivered++;
}

const BcmHandoffSlot *BcmHandoffPeekEvent(const BcmHandoff *h) {
	if (h == NULL || h->magic != kBcmHandoffMagic) return NULL;
	if (h->mgmtTail == h->mgmtHead) return NULL;
	return &h->mgmt[h->mgmtTail];
}

void BcmHandoffDrainMgmt(BcmHandoff *h) {
	const BcmHandoffSlot *s;

	while ((s = BcmHandoffPeekEvent(h)) != NULL) {
		if (h->mgmtHandler != NULL)
			h->mgmtHandler(h->mgmtHandlerCtx, s->kind, s->aux,
			               s->data, s->length);
		BcmHandoffReleaseMgmt(h);
	}
}

/* ---------------------------------------------------------------- trace --- */

static uint32_t TraceTimeBase(void) {
#if defined(__powerpc__) || defined(__ppc__)
	uint32_t t;
	__asm__ volatile("mftb %0" : "=r"(t));
	return t;
#else
	static uint32_t fake;
	return ++fake;
#endif
}

void BcmHandoffTrace(BcmHandoff *h, uint8_t kind, uint8_t type, uint16_t seq) {
	BcmTraceEntry *e;
	if (h == NULL || h->magic != kBcmHandoffMagic) return;
	e = &h->trace[h->traceNext++ % kBcmTraceSlots];
	e->tb = TraceTimeBase();
	e->kind = kind;
	e->type = type;
	e->seq = seq;
}

void BcmHandoffTraceEth(BcmHandoff *h, uint8_t kind, const uint8_t *eth,
                        uint32_t len) {
	uint32_t ihl;
	if (len < 14 + 20 + 8 || eth[12] != 0x08 || eth[13] != 0x00) return;
	if (eth[23] != 1) return;                       /* ICMP only */
	ihl = (uint32_t)(eth[14] & 15) * 4;
	if (len < 14 + ihl + 8) return;
	BcmHandoffTrace(h, kind, eth[14 + ihl],
	                (uint16_t)((eth[14 + ihl + 6] << 8) | eth[14 + ihl + 7]));
}
