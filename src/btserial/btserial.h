/* os9lives -- Bluetooth serial: what the serial driver and the Bluetooth host
 * share
 *
 * THE PIECES
 * ----------
 *   - The "Bluetooth Serial" extension (src/btserial/init.c) runs at startup,
 *     makes this structure, installs two native drivers -- .BtIn and .BtOut,
 *     a classic serial driver pair -- and registers them with the
 *     Communications Resource Manager as the port "Bluetooth Serial".
 *   - The drivers (src/btserial/driver.c, built twice) are what applications
 *     open. They own the application side: requests, completions, KillIO.
 *   - The Bluetooth host, btd (src/btd), owns the radio. It links
 *     src/btserial/btd_side.c and speaks RFCOMM; it never touches a parameter
 *     block, and the drivers never touch the radio.
 *
 * Neither side can call the other by name: they are separate code fragments,
 * and btd is an application that may start, quit and start again while the
 * drivers stay put. What they share is this structure, in the system heap,
 * published through Gestalt (kBtSerialSelector), made by whichever side comes
 * first (in practice the extension at startup; btd makes it only when the
 * extension is not installed, and then no driver ever attaches) and never
 * freed: either side may hold the pointer for as long as the machine is up.
 * The same arrangement as the Bluetooth PAN handoff (src/btpan/panfind.c).
 *
 * DATA
 * ----
 * Two byte rings (btsring.h), single producer and single consumer each:
 *   rx: btd -> driver. Producer: btd's receive path (BtSerialRx). Consumer:
 *       the .BtIn driver's pump.
 *   tx: driver -> btd. Producer: the .BtOut driver's pump. Consumer: btd's
 *       send path (BtSerialTxTake).
 *
 * KICKS
 * -----
 * Each side installs a function the other calls when there is something to
 * look at. A kick carries no news: the callee re-reads the state it cares
 * about. That keeps the contract to one rule -- "something changed, look" --
 * and makes a spurious or duplicated kick harmless.
 *
 *   hostKick (btd installs, the drivers call). After the .BtOut pump queued
 *     bytes in tx; after the .BtIn pump took bytes out of rx (room for RFCOMM
 *     credits); after DTR, break or the open state changed. Called at ANY
 *     execution level, hardware interrupt included (a driver request can come
 *     from a completion routine, and the drivers run their pump in the
 *     caller's context). So it may do one thing: arrange to run later --
 *     QueueSecondaryInterruptHandler, or set a flag its event loop polls. No
 *     Memory Manager, no Toolbox, no waiting.
 *
 *   inKick / outKick (the two drivers install, btd calls through
 *     btd_side.c). inKick: bytes arrived in rx, or the connection changed.
 *     outKick: room appeared in tx, or the connection changed. Called by
 *     btd at secondary interrupt, deferred task or task level -- not at
 *     hardware interrupt level. Each just queues the driver's own secondary
 *     interrupt handler, so applications' completion routines always run at
 *     secondary interrupt level and never inside btd's call stack.
 *
 * A function pointer here is a PowerPC transition vector, so calling one that
 * lives in the other fragment is an ordinary indirect call. The caller always
 * copies the pointer and then its context to locals, then tests, then calls;
 * the installer writes the context first and the pointer last, and removing a
 * kick clears only the pointer (the context stays valid, so a caller that read
 * the pointer just before it was cleared still passes a sensible context). btd clears hostKick before it quits (BtSerialDetach); a kick
 * already in flight at that instant is the one window nothing here closes, and
 * the same window as btpan's.
 *
 * STATE
 * -----
 * Every field below says who writes it. A field written by one side and read
 * by the other needs no lock. Where both sides must be able to ask for the
 * same thing (empty the transmit ring), the asker bumps a generation counter
 * it alone writes and the doer records the last generation it honoured in a
 * counter IT alone writes.
 */

#ifndef OS9LIVES_BTSERIAL_H
#define OS9LIVES_BTSERIAL_H

#include <stdint.h>

#include "btsring.h"

#define kBtSerialSelector  'btSP'          /* BtSerial * */
#define kBtSerialMagic     0x42745350UL     /* 'BtSP' */
#define kBtSerialVersion   1

/* What applications see. The driver names are Pascal strings; the CRM port
 * name is what the Modem control panel, ZTerm's port menu and OT show. Not
 * plain "Bluetooth": that is already the PAN port's name in Open Transport
 * (src/btpan), and OT makes an OT port of this one too. */
#define kBtSerialPortName  "Bluetooth Serial"
#define kBtSerialInName    "\x05.BtIn"
#define kBtSerialOutName   "\x06.BtOut"

/* Ring sizes. Receive: RFCOMM's default frame is 127 bytes and a peer given
 * credits sends several frames back to back, so 4K holds about thirty frames
 * -- plenty while an application is slow to post its next read, and btd stops
 * granting credits before it fills (BtSerialRxRoom). Transmit: an application
 * write completes once its bytes are in the ring, so this is how far ahead of
 * the radio an application may get. Both must be powers of two. */
#define kBtSerialRxSize    4096
#define kBtSerialTxSize    4096

typedef void (*BtSerialKick)(void *ctx);

typedef struct BtSerial {
	uint32_t magic;           /* kBtSerialMagic: checked before trusting anything */
	uint32_t version;         /* kBtSerialVersion */
	uint32_t length;          /* sizeof(BtSerial) as built by the maker */

	/* --- btd installs; the drivers call --- */
	BtSerialKick hostKick;
	void        *hostCtx;
	volatile uint32_t hostPresent;   /* btd: 1 between BtSerialAttach and Detach */

	/* --- the drivers install; btd calls --- */
	BtSerialKick inKick;      /* .BtIn: rx has bytes / connection changed */
	void        *inCtx;
	BtSerialKick outKick;     /* .BtOut: tx has room / connection changed */
	void        *outCtx;

	/* --- written by the drivers --- */
	volatile uint32_t inOpen;        /* .BtIn open count */
	volatile uint32_t outOpen;       /* .BtOut open count */
	volatile uint32_t dtr;           /* DTR asserted: an open port wants a link.
	                                    Asserted by the open, negated by close or
	                                    by csCode 18; either driver may write it,
	                                    only ever at task level */
	volatile uint32_t breakOn;       /* the application holds a break (csCode 12) */
	volatile uint32_t xoffHeld;      /* output held by csCode 21 (as though XOFF
	                                    had arrived); btd's take returns nothing */
	volatile uint32_t txFlushGen;    /* .BtOut bumps: "throw tx away" */
	volatile uint32_t readsPending;  /* .BtIn: requests not yet complete */
	volatile uint32_t writesPending; /* .BtOut: likewise */
	/* The line as the application set it (SerReset, csCode 13 and friends).
	 * Meaningless to a radio link, but RFCOMM can carry it to the far end
	 * (Remote Port Negotiation) if btd chooses to. */
	volatile uint32_t baud;          /* bits per second; 0 until set */
	volatile uint16_t serConfig;     /* the last SerReset word, as given */
	volatile uint8_t  hshkCTS;       /* the application asked for CTS flow control */
	volatile uint8_t  hshkXOn;       /* ... for XON/XOFF output flow control */
	volatile uint8_t  miscOptions;   /* csCode 16; 0x80: leave DTR up on close */
	uint8_t           pad[3];
	volatile uint32_t unknownCalls;  /* Control/Status csCodes we refused: how many, */
	volatile int16_t  lastUnknown;   /* the last one (Status ones negated), so the */
	int16_t           pad2;          /* harness can see what a client expected */

	/* --- written by btd --- */
	volatile uint32_t connected;     /* the RFCOMM channel is open: DCD and CTS */
	volatile uint32_t txFlushDone;   /* the last txFlushGen btd honoured */
	volatile uint32_t remoteBreaks;  /* breaks the far end has sent */
	volatile uint32_t rxDropped;     /* bytes btd had to throw away: overrun */
	volatile uint32_t rxBytes;       /* totals, for the harness */
	volatile uint32_t txBytes;
	volatile uint32_t connects;      /* times connected went 0 -> 1 */

	/* --- written by the extension at startup, for the harness --- */
	volatile uint32_t installed;     /* 1: both drivers are in the unit table */
	volatile int16_t  inRefNum;
	volatile int16_t  outRefNum;
	volatile int32_t  installErr;    /* the first thing that failed, or 0 */

	BtsRing rx;                      /* btd -> .BtIn */
	BtsRing tx;                      /* .BtOut -> btd */
	uint8_t rxData[kBtSerialRxSize];
	uint8_t txData[kBtSerialTxSize];
} BtSerial;

/* Fill in a freshly cleared block. Task level; before it is published. */
static inline void BtSerialInit(BtSerial *s) {
	s->magic = kBtSerialMagic;
	s->version = kBtSerialVersion;
	s->length = sizeof(BtSerial);
	BtsRingInit(&s->rx, kBtSerialRxSize,
	            (uint32_t)((uint8_t *)s->rxData - (uint8_t *)&s->rx));
	BtsRingInit(&s->tx, kBtSerialTxSize,
	            (uint32_t)((uint8_t *)s->txData - (uint8_t *)&s->tx));
}

static inline int BtSerialValid(const BtSerial *s) {
	return s && s->magic == kBtSerialMagic && s->version == kBtSerialVersion &&
	       s->length == sizeof(BtSerial);
}

/* Call a kick the other side installed: the pointer, then its context (the
 * installer wrote them in the other order), then test, then call. */
static inline void BtSerialCall(BtSerialKick volatile *fn, void *volatile *ctx) {
	BtSerialKick f = *fn;
	void *c = *ctx;
	if (f) f(c);
}

#endif
