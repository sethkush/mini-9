/* os9lives -- Bluetooth serial: the Bluetooth host's half. See btd_side.h. */

#include <Gestalt.h>
#include <MacMemory.h>

#include "btd_side.h"

static BtSerial *gSer;

static void KickDrivers(void) {
	if (!gSer) return;
	BtSerialCall(&gSer->inKick, &gSer->inCtx);
	BtSerialCall(&gSer->outKick, &gSer->outCtx);
}

int BtSerialAttach(BtSerialKick kick, void *ctx) {
	long v = 0;
	BtSerial *s = NULL;
	if (gSer) return 1;
	if (Gestalt(kBtSerialSelector, &v) == noErr && v) s = (BtSerial *)v;
	else if ((s = (BtSerial *)NewPtrSysClear(sizeof(BtSerial))) != NULL) {
		BtSerialInit(s);
		if (NewGestaltValue(kBtSerialSelector, (long)s) != noErr) {
			DisposePtr((Ptr)s);
			s = NULL;
		}
	}
	if (!BtSerialValid(s)) return 0;
	s->connected = 0;                /* whatever a previous run left */
	s->hostCtx = ctx;                /* the context, then the pointer */
	s->hostKick = kick;
	s->hostPresent = 1;
	gSer = s;
	KickDrivers();
	return 1;
}

void BtSerialDetach(void) {
	if (!gSer) return;
	gSer->hostKick = NULL;           /* the pointer only; see btserial.h */
	gSer->hostPresent = 0;
	gSer->connected = 0;
	KickDrivers();
	gSer = NULL;
}

int BtSerialPortInstalled(void) {
	return gSer && gSer->installed;
}

int BtSerialWantsLink(void) {
	return gSer && (gSer->inOpen || gSer->outOpen) && gSer->dtr;
}

void BtSerialSetConnected(int up) {
	if (!gSer) return;
	up = up ? 1 : 0;
	if ((int)gSer->connected == up) return;
	if (up) gSer->connects++;
	gSer->connected = (uint32_t)up;
	KickDrivers();
}

uint32_t BtSerialRxRoom(void) {
	return gSer ? BtsRingSpace(&gSer->rx) : 0;
}

uint32_t BtSerialRx(const uint8_t *p, uint32_t n) {
	uint32_t took;
	if (!gSer || n == 0) return 0;
	took = BtsRingPut(&gSer->rx, p, n);
	if (took) {
		gSer->rxBytes += took;
		BtSerialCall(&gSer->inKick, &gSer->inCtx);
	}
	return took;
}

void BtSerialRxDropped(uint32_t n) {
	if (gSer && n) {
		gSer->rxDropped += n;
		BtSerialCall(&gSer->inKick, &gSer->inCtx);
	}
}

void BtSerialRemoteBreak(void) {
	if (!gSer) return;
	gSer->remoteBreaks++;
	BtSerialCall(&gSer->inKick, &gSer->inCtx);
}

/* Honour a flush the driver asked for (its close, or KillIO on .BtOut). We
 * are the transmit ring's consumer, so the emptying is ours to do. */
static void TxFlushIfAsked(void) {
	uint32_t gen = gSer->txFlushGen;
	if (gen != gSer->txFlushDone) {
		BtsRingDiscard(&gSer->tx);
		gSer->txFlushDone = gen;
	}
}

uint32_t BtSerialTxPending(void) {
	if (!gSer || gSer->xoffHeld) return 0;
	if (gSer->txFlushGen != gSer->txFlushDone) return 0;
	return BtsRingCount(&gSer->tx);
}

uint32_t BtSerialTxTake(uint8_t *dst, uint32_t max) {
	uint32_t got;
	if (!gSer) return 0;
	TxFlushIfAsked();
	if (gSer->xoffHeld || max == 0) return 0;
	got = BtsRingGet(&gSer->tx, dst, max);
	if (got) {
		gSer->txBytes += got;
		BtSerialCall(&gSer->outKick, &gSer->outCtx);
	}
	return got;
}

int BtSerialBreakOn(void) {
	return gSer && gSer->breakOn;
}

uint32_t BtSerialBaud(void) {
	return gSer ? gSer->baud : 0;
}

BtSerial *BtSerialShared(void) {
	return gSer;
}
