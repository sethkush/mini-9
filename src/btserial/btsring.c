/* os9lives -- Bluetooth serial byte rings. See btsring.h for the rules. */

#include <string.h>

#include "btsring.h"

/* Orders the copy against the index that publishes it. `sync` rather than
 * `eieio`: eieio only orders stores against stores, and the consumer's side
 * needs its loads of the bytes finished before its store of `tail`. */
#if defined(__powerpc__) || defined(__ppc__)
#define BtsBarrier() __asm__ __volatile__("sync" ::: "memory")
#else
#define BtsBarrier() __sync_synchronize()
#endif

static uint8_t *Data(const BtsRing *r) {
	return (uint8_t *)r + r->dataOff;
}

int BtsRingInit(BtsRing *r, uint32_t size, uint32_t dataOff) {
	if (size == 0 || (size & (size - 1)) != 0) return 0;
	r->head = 0;
	r->tail = 0;
	r->size = size;
	r->dataOff = dataOff;
	return 1;
}

uint32_t BtsRingCount(const BtsRing *r) {
	uint32_t n = r->head - r->tail;
	/* Read the two indices at different moments and the difference can only
	 * be stale in the safe direction -- unless the ring was never initialised
	 * or the memory is not a ring at all, and then clamping keeps a caller
	 * from copying past the end. */
	return n > r->size ? r->size : n;
}

uint32_t BtsRingSpace(const BtsRing *r) {
	return r->size - BtsRingCount(r);
}

uint32_t BtsRingPut(BtsRing *r, const uint8_t *src, uint32_t n) {
	uint32_t head = r->head;               /* ours: no one else moves it */
	uint32_t space = r->size - (head - r->tail);
	uint32_t at, first;
	uint8_t *d = Data(r);
	if (space > r->size) space = 0;        /* a corrupt ring takes nothing */
	if (n > space) n = space;
	if (n == 0) return 0;
	at = head & (r->size - 1);
	first = r->size - at;
	if (first > n) first = n;
	memcpy(d + at, src, first);
	if (n > first) memcpy(d, src + first, n - first);
	BtsBarrier();                          /* the bytes, then the index */
	r->head = head + n;
	return n;
}

uint32_t BtsRingGet(BtsRing *r, uint8_t *dst, uint32_t n) {
	uint32_t tail = r->tail;               /* ours */
	uint32_t count = r->head - tail;
	uint32_t at, first;
	const uint8_t *d = Data(r);
	if (count > r->size) count = 0;
	if (n > count) n = count;
	if (n == 0) return 0;
	BtsBarrier();                          /* see head, then read what it covers */
	at = tail & (r->size - 1);
	first = r->size - at;
	if (first > n) first = n;
	memcpy(dst, d + at, first);
	if (n > first) memcpy(dst + first, d, n - first);
	BtsBarrier();                          /* finish reading before giving the room back */
	r->tail = tail + n;
	return n;
}

uint32_t BtsRingDiscard(BtsRing *r) {
	uint32_t head = r->head;
	uint32_t n = head - r->tail;
	r->tail = head;
	return n > r->size ? r->size : n;
}
