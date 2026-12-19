/* os9lives -- Bluetooth serial: the serial driver, .BtIn or .BtOut
 *
 * A Mac serial port is a pair of drivers: the input driver takes reads, the
 * output driver takes writes, and either takes the Control and Status calls
 * (Inside Macintosh: Devices, "Serial Driver"). This file is both: built with
 * BTS_OUTPUT=0 it is .BtIn, with BTS_OUTPUT=1 .BtOut. Each build is its own
 * code fragment with its own globals; what the two share -- the line state,
 * the rings, the link to btd -- is the BtSerial block (btserial.h).
 *
 * WHY A NATIVE DRIVER
 * -------------------
 * A classic 'DRVR' is entered from 68k with the parameter block in A0 and the
 * DCE in A1, and would need 68k glue in front of PowerPC code. A native
 * driver ('ndrv' model: TheDriverDescription and DoDriverIO, installed into
 * the unit table with DriverLoaderLib's InstallDriverFromMemory) is entered
 * natively, and the Device Manager gives it the same Open/Close/Read/Write/
 * Control/Status/KillIO calls with the same parameter blocks, by name, through
 * OpenDriver(".BtIn"). Applications cannot tell the difference.
 *
 * WHY CONCURRENT
 * --------------
 * A serial application posts a read and then, while it is pending, asks the
 * same driver how many bytes are waiting (SerGetBuf) or for SerStatus. A
 * driver the Device Manager queues for serves one request at a time, so that
 * Status would wait behind a read that waits for data: deadlock. Declared
 * kDriverIsConcurrent, every request reaches DoDriverIO at once and this file
 * keeps its own queue: Control and Status are answered immediately, reads (or
 * writes) are completed in the order they came, with IOCommandIsComplete.
 *
 * LEVELS AND THE PUMP
 * -------------------
 * Requests arrive at task level, or at interrupt level from an application's
 * completion routine. Kicks from btd arrive at btd's level and are turned
 * into a secondary interrupt handler here. All the queue work is one routine,
 * PumpOnce, and it never runs twice at once: Pump() takes a counter with
 * IncrementAtomic; whoever finds it at zero runs PumpOnce and keeps running it
 * until the counter comes back down, so a request that arrives while the pump
 * is running (from a completion routine the pump itself called, or from an
 * interrupt) just bumps the counter and is served by the pass that follows.
 * Nothing in the pump allocates, waits or calls the Toolbox: it copies bytes,
 * calls IOCommandIsComplete and calls the host's kick.
 *
 * Requests are held in a fixed pool, claimed with CompareAndSwap, ordered by a
 * ticket from IncrementAtomic. KillIO and Close do not touch the pool: they
 * record the newest ticket issued so far, and the pump fails every request at
 * or before it with abortErr -- including one whose intake was still under way
 * when KillIO came, which a sweep of the pool at that moment would miss. */

#include <string.h>
#include <Devices.h>
#include <DriverServices.h>
#include <DriverSynchronization.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <Serial.h>

#include "btserial.h"

#ifndef BTS_OUTPUT
#error "build with -DBTS_OUTPUT=0 (.BtIn) or -DBTS_OUTPUT=1 (.BtOut)"
#endif

#if BTS_OUTPUT
#define kOurName kBtSerialOutName
#else
#define kOurName kBtSerialInName
#endif

#define kOurVersion { 0x01, 0x00, 0x20, 0x01 }   /* 1.0d1 */

OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents contents, IOCommandCode code,
                    IOCommandKind kind);

/* The Device Manager reads this to put us in the unit table. nameInfoStr is
 * only for matching drivers to devices, which never happens to us: the
 * extension installs us by hand. */
DriverDescription TheDriverDescription = {
	kTheDescriptionSignature,
	kInitialDriverDescriptor,
	{ "\x10" "bluetooth-serial", kOurVersion },
	{ kDriverIsConcurrent, kOurName, { 0 } },
	{ 1, { { kServiceCategoryNdrvDriver, kNdrvTypeIsSerial, kOurVersion } } }
};

/* ------------------------------------------------------------ shared state */

static BtSerial *gS;

static void HostKick(void) {
	if (gS) BtSerialCall(&gS->hostKick, &gS->hostCtx);
}

/* Task level only (kInitializeCommand, kOpenCommand): Gestalt and the Memory
 * Manager. The extension has made the block before installing us; making it
 * here as well costs nothing and means the order never matters. */
static BtSerial *FindShared(void) {
	long v = 0;
	BtSerial *s = NULL;
	if (gS) return gS;
	if (Gestalt(kBtSerialSelector, &v) == noErr && v) s = (BtSerial *)v;
	else if ((s = (BtSerial *)NewPtrSysClear(sizeof(BtSerial))) != NULL) {
		BtSerialInit(s);
		if (NewGestaltValue(kBtSerialSelector, (long)s) != noErr) {
			DisposePtr((Ptr)s);
			s = NULL;
		}
	}
	if (!BtSerialValid(s)) return NULL;
	gS = s;
	return s;
}

/* ---------------------------------------------------------------- requests */

enum { kReqSlots = 16 };
enum { kSlotFree = 0, kSlotClaimed = 1, kSlotReady = 2 };

typedef struct Req {
	UInt32      state;          /* kSlot*: CompareAndSwap from free, plain stores after */
	UInt32      ticket;         /* order of arrival */
	IOCommandID id;
	IOParam    *pb;
} Req;

static Req     gReq[kReqSlots];
static SInt32  gTicket;          /* last ticket handed out */
static volatile SInt32 gAbortThrough;   /* requests with ticket <= this fail */
static volatile UInt32 gAbortArmed;     /* 0 until the first KillIO/Close */
static SInt32  gPumpCount;       /* see Pump() */
static UInt32  gSihQueued;       /* a PumpSih is queued and has not started */

static void Barrier(void) { __asm__ __volatile__("sync" ::: "memory"); }

/* Ticket a is older than b. Signed difference, so the 2^32 wrap is harmless. */
static int Older(UInt32 a, UInt32 b) { return (SInt32)(a - b) < 0; }

static Req *Claim(void) {
	int i;
	for (i = 0; i < kReqSlots; i++)
		if (CompareAndSwap(kSlotFree, kSlotClaimed, &gReq[i].state)) return &gReq[i];
	return NULL;
}

/* The oldest ready request, and how many are ready. */
static Req *Oldest(UInt32 *nReady) {
	Req *best = NULL;
	UInt32 n = 0;
	int i;
	for (i = 0; i < kReqSlots; i++) {
		Req *r = &gReq[i];
		if (r->state != kSlotReady) continue;
		n++;
		if (!best || Older(r->ticket, best->ticket)) best = r;
	}
	*nReady = n;
	return best;
}

static void Finish(Req *r, OSErr err) {
	IOCommandID id = r->id;
	r->pb = NULL;
	Barrier();
	r->state = kSlotFree;        /* free before completing: the completion
	                                routine may post the next request at once */
	(void)IOCommandIsComplete(id, err);
}

/* Move what can be moved for one request. Returns 1 when it is complete. */
static int Transfer(IOParam *pb, int *moved) {
	uint32_t want, n;
	if (pb->ioActCount < 0) pb->ioActCount = 0;
	if (pb->ioReqCount <= pb->ioActCount) return 1;
	want = (uint32_t)(pb->ioReqCount - pb->ioActCount);
#if BTS_OUTPUT
	n = BtsRingPut(&gS->tx, (const uint8_t *)pb->ioBuffer + pb->ioActCount, want);
#else
	n = BtsRingGet(&gS->rx, (uint8_t *)pb->ioBuffer + pb->ioActCount, want);
#endif
	if (n) {
		pb->ioActCount += (long)n;
		*moved = 1;
	}
	return pb->ioActCount >= pb->ioReqCount;
}

static void PumpOnce(void) {
	int moved = 0;
	UInt32 ready = 0;
	Req *r;
	if (!gS) return;
	for (;;) {
		r = Oldest(&ready);
		if (!r) break;
		if (gAbortArmed && !Older(gAbortThrough, r->ticket)) {
			Finish(r, abortErr);
			continue;
		}
		if (!Transfer(r->pb, &moved)) break;   /* the oldest waits: so do the rest */
		Finish(r, noErr);
	}
#if BTS_OUTPUT
	gS->writesPending = ready;
#else
	gS->readsPending = ready;
#endif
	/* Bytes queued for the radio, or room made for more credits. */
	if (moved) HostKick();
}

/* Returns 1 if the caller now holds the pump and must call PumpRelease. If 0,
 * the holder has been told to make another pass, which serves our caller. */
static int PumpAcquire(void) {
	return IncrementAtomic(&gPumpCount) == 0;
}

static void PumpRelease(void) {
	while (DecrementAtomic(&gPumpCount) != 1) PumpOnce();
}

static void Pump(void) {
	if (PumpAcquire()) {
		PumpOnce();
		PumpRelease();
	}
}

static OSStatus PumpSih(void *p1, void *p2) {
	(void)p1; (void)p2;
	gSihQueued = 0;
	Pump();
	return noErr;
}

/* btd's kick into us: secondary interrupt, deferred task or task level. Do
 * the work in a secondary interrupt handler of our own, so applications'
 * completion routines run there and not inside btd. */
static void Kicked(void *ctx) {
	(void)ctx;
	if (!CompareAndSwap(0, 1, &gSihQueued)) return;      /* one already queued */
	if (QueueSecondaryInterruptHandler(PumpSih, NULL, NULL, NULL) != noErr) {
		gSihQueued = 0;
		Pump();                  /* the queue is full: run it here instead */
	}
}

static void InstallKick(void) {
#if BTS_OUTPUT
	gS->outCtx = NULL;
	Barrier();
	gS->outKick = Kicked;
#else
	gS->inCtx = NULL;
	Barrier();
	gS->inKick = Kicked;
#endif
}

static void AbortAll(void) {
	gAbortThrough = gTicket;
	Barrier();
	gAbortArmed = 1;
	Pump();
}

/* A Read (.BtIn) or Write (.BtOut). Any level. Returns the DoDriverIO result. */
static OSStatus Queue(IOCommandID id, IOParam *pb, IOCommandKind kind) {
	Req *r;
	int moved = 0;
	UInt32 ready;
	if (!gS) return (kind & kImmediateIOCommandKind) ? notOpenErr : IOCommandIsComplete(id, notOpenErr);
	pb->ioActCount = 0;

	if (kind & kImmediateIOCommandKind) {
		/* Immediate: what can be done now, and never ahead of a queued one. */
		if (PumpAcquire()) {
			if (Oldest(&ready) == NULL) (void)Transfer(pb, &moved);
			PumpOnce();
			PumpRelease();
		}
		if (moved) HostKick();
		return noErr;
	}

	r = Claim();
	if (!r) return IOCommandIsComplete(id, ioErr);   /* sixteen already waiting */
	r->id = id;
	r->pb = pb;
	r->ticket = (UInt32)IncrementAtomic(&gTicket) + 1;
	Barrier();
	r->state = kSlotReady;
	Pump();
	return noErr;                /* complete, or will be */
}

/* ------------------------------------------------------- control and status */

static void SetDTR(int on) {
	gS->dtr = on ? 1 : 0;
	HostKick();
}

/* The baud field of a SerReset word is 115200 / rate - 2. */
static uint32_t BaudFromConfig(uint16_t cfg) {
	uint32_t v = cfg & 0x3FF;
	return 115200UL / (v + 2);
}

static OSErr DoControl(CntrlParam *cp) {
	Byte *b = (Byte *)cp->csParam;
	switch (cp->csCode) {
	case 1:                                     /* killCode */
		AbortAll();
		return noErr;
	case kSERDConfiguration:                    /* SerReset */
		gS->serConfig = (uint16_t)cp->csParam[0];
		gS->baud = BaudFromConfig((uint16_t)cp->csParam[0]);
		return noErr;
	case kSERDInputBuffer:                      /* SerSetBuf: our ring is our buffer */
		return noErr;
	case kSERDSerHShake:
	case kSERDHandshake:
	case kSERDHandshakeRS232: {
		const SerShk *h = (const SerShk *)cp->csParam;
		gS->hshkXOn = h->fXOn;
		gS->hshkCTS = h->fCTS;
		/* fDTR asks for DTR as input flow control; a radio link has its own
		 * (RFCOMM credits), so it is accepted and has nothing to do. */
		return noErr;
	}
	case kSERDClearBreak:
		gS->breakOn = 0;
		HostKick();
		return noErr;
	case kSERDSetBreak:
		gS->breakOn = 1;
		HostKick();
		return noErr;
	case kSERDBaudRate:                         /* the rate asked for is the rate */
		gS->baud = (uint16_t)cp->csParam[0];
		return noErr;
	case kSERD115KBaud:
		gS->baud = 115200;
		return noErr;
	case kSERD230KBaud:
		gS->baud = 230400;
		return noErr;
	case kSERDClockMIDI:                        /* no clock to take from CTS */
		return controlErr;
	case kSERDMiscOptions:
		gS->miscOptions = b[0];
		return noErr;
	case kSERDAssertDTR:
		SetDTR(1);
		return noErr;
	case kSERDNegateDTR:
		SetDTR(0);
		return noErr;
	case kSERDSetXOffFlag:
		gS->xoffHeld = 1;
		return noErr;
	case kSERDClearXOffFlag:
		gS->xoffHeld = 0;
		HostKick();
		return noErr;
	case kSERDSetPEChar:                        /* no parity errors on a radio */
	case kSERDSetPEAltChar:
	case kSERDSendXOn:                          /* RFCOMM credits are the flow control */
	case kSERDSendXOnOut:
	case kSERDSendXOff:
	case kSERDSendXOffOut:
	case kSERDResetChannel:
	case kSERDStickParity:
	case kSERDAssertRTS:
	case kSERDNegateRTS:
		return noErr;
	}
	gS->unknownCalls++;
	gS->lastUnknown = cp->csCode;
	return controlErr;
}

/* What has happened since this driver's last SerStatus. */
static uint32_t gSeenDropped, gSeenBreaks;

static OSErr DoStatus(CntrlParam *cp) {
	switch (cp->csCode) {
	case kSERDInputCount:                       /* SerGetBuf */
	{
		long n = (long)BtsRingCount(&gS->rx);
		memcpy(cp->csParam, &n, sizeof n);
	}
		return noErr;
	case kSERDStatus: {                         /* SerStatus */
		SerStaRec *st = (SerStaRec *)cp->csParam;
		uint32_t dropped = gS->rxDropped, breaks = gS->remoteBreaks;
		Byte errs = 0;
		if (dropped != gSeenDropped) errs |= swOverrunErr;
		if (breaks != gSeenBreaks) errs |= breakErr;
		gSeenDropped = dropped;
		gSeenBreaks = breaks;
		st->cumErrs = errs;
		st->xOffSent = 0;
		st->rdPend = gS->readsPending ? 1 : 0;
		st->wrPend = gS->writesPending ? 1 : 0;
		st->ctsHold = (gS->hshkCTS && !gS->connected) ? 1 : 0;
		st->xOffHold = gS->xoffHeld ? 1 : 0;
		st->dsrHold = 0;
		st->modemStatus = gS->connected ? (dcdEvent | ctsEvent) : 0;
		return noErr;
	}
	case kSERDVersion:
		*(Byte *)cp->csParam = 2;
		return noErr;
	case kSERDGetDCD:
		cp->csParam[0] = gS->connected ? 1 : 0;
		return noErr;
	}
	if (cp->csCode != 43) {                     /* kDriverGestaltCode: asked of everyone */
		gS->unknownCalls++;
		gS->lastUnknown = (int16_t)-cp->csCode;
	}
	return statusErr;
}

/* ---------------------------------------------------------- open and close */

static OSErr DoOpen(void) {
	if (!FindShared()) return openErr;
	InstallKick();
#if BTS_OUTPUT
	gS->outOpen = 1;
#else
	BtsRingDiscard(&gS->rx);     /* a fresh open does not see the last session */
	gS->inOpen = 1;
#endif
	gSeenDropped = gS->rxDropped;
	gSeenBreaks = gS->remoteBreaks;
	gS->xoffHeld = 0;
	SetDTR(1);                   /* opening asserts DTR: btd may now connect */
	return noErr;
}

static OSErr DoClose(void) {
	if (!gS) return noErr;
	AbortAll();
#if BTS_OUTPUT
	gS->outOpen = 0;
	gS->breakOn = 0;
	gS->txFlushGen++;            /* btd empties tx: it is the consumer */
	if (!(gS->miscOptions & 0x80)) gS->dtr = 0;   /* "leave DTR asserted on close" */
#else
	gS->inOpen = 0;
	BtsRingDiscard(&gS->rx);
	if (!gS->outOpen && !(gS->miscOptions & 0x80)) gS->dtr = 0;
#endif
	HostKick();
	return noErr;
}

/* ------------------------------------------------------------- the entry */

OSStatus DoDriverIO(AddressSpaceID spaceID, IOCommandID cmdID,
                    IOCommandContents contents, IOCommandCode code,
                    IOCommandKind kind) {
	OSStatus err;
	(void)spaceID;

	switch (code) {
	case kReadCommand:
	case kWriteCommand:
#if BTS_OUTPUT
		if (code == kReadCommand) { err = readErr; break; }
#else
		if (code == kWriteCommand) { err = writErr; break; }
#endif
		return Queue(cmdID, (IOParam *)contents.pb, kind);

	case kControlCommand:
		err = gS ? DoControl((CntrlParam *)contents.pb) : notOpenErr;
		break;
	case kStatusCommand:
		err = gS ? DoStatus((CntrlParam *)contents.pb) : notOpenErr;
		break;
	case kKillIOCommand:
		AbortAll();
		err = noErr;
		break;

	case kOpenCommand:
		err = DoOpen();
		break;
	case kCloseCommand:
		err = DoClose();
		break;

	case kInitializeCommand:
	case kReplaceCommand:
		/* At install time, task level, from the extension. */
		err = FindShared() ? noErr : openErr;
		if (err == noErr) InstallKick();
		break;
	case kFinalizeCommand:
	case kSupersededCommand:
		if (gS) {
			AbortAll();
#if BTS_OUTPUT
			gS->outKick = NULL;
#else
			gS->inKick = NULL;
#endif
		}
		err = noErr;
		break;

	default:
		err = paramErr;
		break;
	}

	/* Immediate calls return their result; the rest are completed. */
	if (kind & kImmediateIOCommandKind) return err;
	return IOCommandIsComplete(cmdID, (OSErr)err);
}
