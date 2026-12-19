/* os9lives -- Bluetooth serial: the Bluetooth host's half
 *
 * What btd calls to be the far end of the "Bluetooth Serial" port. Add
 * ../btserial/btd_side.c and ../btserial/btsring.c to btd's SRCS. Nothing here
 * knows about RFCOMM, L2CAP or btd's devices; nothing in btd needs to know
 * about parameter blocks or the drivers. See btserial.h for the shared block.
 *
 * LEVELS. "Any level" means hardware interrupt included. The receive calls
 * (BtSerialRxRoom, BtSerialRx, BtSerialRxDropped) must all come from one
 * context at a time -- they are the receive ring's single producer -- and the
 * transmit calls (BtSerialTxPending, BtSerialTxTake) likewise from one context
 * at a time, the transmit ring's single consumer. The two may be different
 * contexts. None of these allocate, block or call the Toolbox, except Attach
 * and Detach.
 *
 * THE LIFE OF A CONNECTION, as btd sees it:
 *   1. BtSerialAttach(kick, ctx) at startup. From then on `kick` is called
 *      whenever there is something to look at.
 *   2. In the kick (or its secondary interrupt handler / event loop):
 *        BtSerialWantsLink()  -> 1: an application has the port open with DTR
 *                                up; connect the chosen device's SPP channel.
 *                                0: drop the channel if one is up.
 *        BtSerialTxPending()  -> bytes waiting; BtSerialTxTake() them into
 *                                RFCOMM frames as credits allow.
 *        BtSerialRxRoom()     -> grew: grant the far end more credits.
 *   3. BtSerialSetConnected(1) once the RFCOMM DLC is open (UA received and
 *      MSC exchanged), BtSerialSetConnected(0) when it closes or the ACL link
 *      drops. That is DCD and CTS to the application.
 *   4. Bytes off the air: BtSerialRx(p, n). It returns how many it took --
 *      fewer than n only if the far end overran the credits it was given.
 *   5. BtSerialDetach() before quitting.
 */

#ifndef OS9LIVES_BTSERIAL_BTD_SIDE_H
#define OS9LIVES_BTSERIAL_BTD_SIDE_H

#include <stdint.h>

#include "btserial.h"

/* Task level, once, at startup. Finds the shared block (or makes it, if the
 * Bluetooth Serial extension is not installed -- then no application can open
 * the port and BtSerialWantsLink stays 0) and installs `kick`, which the
 * drivers call at ANY level, hardware interrupt included: it may only arrange
 * for work to happen later (QueueSecondaryInterruptHandler, or a flag the
 * event loop polls). Returns 1 if the block is there, 0 if not (no memory, or
 * a block of another version: then every call below is a no-op). */
int BtSerialAttach(BtSerialKick kick, void *ctx);

/* Task level, before quitting. Removes the kick, says the link is down. */
void BtSerialDetach(void);

/* Any level. 1: the Bluetooth Serial drivers are installed (there is a port
 * for applications to open). */
int BtSerialPortInstalled(void);

/* Any level. 1: an application has the port open and DTR asserted -- it wants
 * a connection. Changes are followed by a kick. */
int BtSerialWantsLink(void);

/* Secondary interrupt, deferred task or task level (not hardware interrupt:
 * it calls into the drivers). The RFCOMM data channel is open (1) or closed
 * (0). Kicks both drivers. Bytes still waiting in the transmit ring are kept
 * for the next connection; an application that wants them gone closes the
 * port or KillIOs. */
void BtSerialSetConnected(int up);

/* --- the receive ring's producer: one context at a time --- */

/* Bytes that BtSerialRx would take right now. The figure to grant RFCOMM
 * credits against: credits * frame size should never exceed it. */
uint32_t BtSerialRxRoom(void);

/* Bytes off the air for the application. Takes as many as fit and returns
 * that count; the caller keeps or drops the rest (and if it drops them, says
 * so with BtSerialRxDropped). Kicks .BtIn if it took any. Secondary
 * interrupt, deferred task or task level. */
uint32_t BtSerialRx(const uint8_t *p, uint32_t n);

/* The caller threw `n` received bytes away (overrun). Reported to the
 * application as swOverrunErr in SerStatus. Any level. */
void BtSerialRxDropped(uint32_t n);

/* The far end sent a break (RFCOMM RLS/MSC). Reported as breakErr. */
void BtSerialRemoteBreak(void);

/* --- the transmit ring's consumer: one context at a time --- */

/* Bytes the application has written that are waiting to go. Any level. 0
 * while the application holds output off (csCode 21). */
uint32_t BtSerialTxPending(void);

/* Takes up to `max` of them into `dst`; returns how many. Kicks .BtOut if it
 * took any (a pending write may now fit). Secondary interrupt, deferred task
 * or task level. */
uint32_t BtSerialTxTake(uint8_t *dst, uint32_t max);

/* --- the line, as the application set it: for RFCOMM RPN/MSC if wanted --- */
int      BtSerialBreakOn(void);   /* the application holds a break */
uint32_t BtSerialBaud(void);      /* 0 if never set */

/* The block itself, for logging counters. NULL before Attach succeeds. */
BtSerial *BtSerialShared(void);

#endif
