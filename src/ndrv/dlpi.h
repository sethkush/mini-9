/* os9lives -- DLPI provider; see dlpi.c for what is and is not implemented */

#ifndef OS9LIVES_DLPI_H
#define OS9LIVES_DLPI_H

/* Opaque to callers: otmodule.c only ever stores one of these in q_ptr and
 * hands it back. Keeping the layout private means the STREAMS glue does not
 * need to know anything about DLPI state. */
typedef struct StreamState StreamState;

/* Claim and release per-stream state. DlpiAllocStream returns NULL when the
 * fixed pool is exhausted; the caller must fail the open rather than continue
 * with no state, since every later message would then be stateless.
 *
 * `rq` is the READ side of the queue pair -- the direction frames travel
 * upward. It is stored rather than derived because DlpiDeliverFrame has no
 * queue of its own to start from: it runs from a deferred task, not from a
 * STREAMS entry point, so there is no `q` argument to take OTHERQ of. */
StreamState *DlpiAllocStream(queue_t *rq);
void DlpiFreeStream(StreamState *s);

/* Handle one write-side message. Takes ownership of mp in every case. */
void DlpiWritePut(queue_t *q, mblk_t *mp, StreamState *s);

/* Transmit flow control (handoff.h, txWaiting): the write service routine,
 * and the deferred task's wake-up when the driver has room again. */
void DlpiWriteService(queue_t *q, StreamState *s);
void DlpiWakeWriters(void);

/* Send one received Ethernet frame up to every stream that wants it.
 *
 * DEFERRED TASK LEVEL ONLY -- it calls allocb and putnext, which the driver's
 * interrupt path may not. The caller's buffer is copied and not retained.
 *
 * Returns the number of streams it was delivered to, which is legitimately zero
 * when nothing is bound to that SAP: a frame for a protocol nobody asked for is
 * not an error. */
int DlpiDeliverFrame(const UInt8 *eth, UInt32 length);

/* Counters, for the status dump. */
void DlpiLogCounters(void);

/* A stream is bound to this SAP: 0x0800 means TCP/IP runs on this port. */
int DlpiSapBound(UInt32 sap);

#endif /* OS9LIVES_DLPI_H */
