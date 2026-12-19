/* os9lives -- Bluetooth serial: the byte rings between the Bluetooth host and
 * the serial driver
 *
 * One ring carries bytes off the air to the driver (btd produces, the driver's
 * .BtIn consumes); the other carries bytes from applications to the air (the
 * driver's .BtOut produces, btd consumes). Each has exactly one producer and
 * one consumer, and they may be at different execution levels -- the producer
 * of the receive ring is btd's ACL receive path (secondary interrupt or
 * deferred task), its consumer the driver's pump (task, secondary interrupt or
 * a completion routine) -- so there is no lock and none is needed:
 *
 *   - `head` is written only by the producer, `tail` only by the consumer.
 *     Neither side ever writes the other's index, not even to reset the ring:
 *     the consumer empties it by moving `tail` up to `head` (BtsRingDiscard),
 *     and the producer asks for that through a flag of its own (see
 *     btserial.h, txFlushGen).
 *   - The indices run free (they are not reduced modulo the size) and the
 *     size is a power of two, so `head - tail` is the count even across the
 *     2^32 wrap, and a full ring and an empty one are never confused.
 *   - The producer copies the bytes and THEN publishes `head`; the consumer
 *     reads `head`, copies the bytes, and THEN publishes `tail`. A barrier
 *     sits between the copy and the publish on each side. The Mac mini has
 *     one processor, so the barrier is really for the compiler, but the
 *     PowerPC is weakly ordered and the cost of being right is one `sync`.
 *
 * No Memory Manager, no Toolbox, no OS: plain C over memory the caller owns,
 * so the same file builds into the driver, into btd and into the host test
 * (test/test_btsring.c). */

#ifndef OS9LIVES_BTSRING_H
#define OS9LIVES_BTSRING_H

#include <stdint.h>

typedef struct BtsRing {
	volatile uint32_t head;     /* producer only: bytes ever put */
	volatile uint32_t tail;     /* consumer only: bytes ever taken */
	uint32_t          size;     /* power of two; set once, before either side runs */
	uint32_t          dataOff;  /* the bytes: (uint8_t *)ring + dataOff */
} BtsRing;

/* Set up a ring whose `size` bytes start `dataOff` bytes after the ring
 * itself (so the structure can live in a block shared between code fragments
 * without holding a pointer that would mean different things to each). Only
 * before either side is running. Returns 0 if `size` is not a power of two. */
int BtsRingInit(BtsRing *r, uint32_t size, uint32_t dataOff);

/* Either side, any level. A snapshot: the other side may change it at once,
 * but only ever in the direction that makes the answer conservative (the
 * producer can only add, the consumer only remove). */
uint32_t BtsRingCount(const BtsRing *r);   /* bytes waiting */
uint32_t BtsRingSpace(const BtsRing *r);   /* bytes that could be put */

/* Producer only. Copies up to n bytes in; returns how many fit. */
uint32_t BtsRingPut(BtsRing *r, const uint8_t *src, uint32_t n);

/* Consumer only. Copies up to n bytes out; returns how many there were. */
uint32_t BtsRingGet(BtsRing *r, uint8_t *dst, uint32_t n);

/* Consumer only. Drops everything waiting; returns how much that was. */
uint32_t BtsRingDiscard(BtsRing *r);

#endif
