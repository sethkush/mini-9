/*
 * os9lives -- OBEX Object Push server: the part of Bluetooth File Exchange
 * that receives files ("Send file via Bluetooth" on a phone or a Mac).
 *
 * Transport-agnostic and allocation-free: everything is in the ObexServer,
 * which the caller allocates (statically; it is about 41 KB). The transport
 * (RFCOMM over L2CAP, and the SDP record that advertises Object Push) is the
 * caller's; this sees a byte stream in each direction.
 *
 * EXECUTION LEVELS. btd runs its Bluetooth stack in USB completions and in
 * CallSecondaryInterruptHandler2 calls, where the File Manager may not be
 * used synchronously. So the server is split in two:
 *
 *   "stack level"  ObexConnected, ObexDisconnected, ObexRx, ObexPoll.
 *                  May run at secondary interrupt level (or at task level,
 *                  but then ALL four must be called at the same level, never
 *                  one interrupting another -- in btd, through Serial).
 *                  They never touch a file. They call hooks->send (and
 *                  hooks->log if set) and nothing else of the caller's.
 *
 *   "task level"   ObexDrain. Must run at task time (btd: the main loop).
 *                  It takes the queued file events (begin / data / end /
 *                  abort) out of a ring buffer that ObexRx fills, and calls
 *                  hooks->begin, ->data, ->end, ->abort with them. It may be
 *                  interrupted by the stack-level calls at any point (it is
 *                  the ring's only consumer; ObexRx is its only producer).
 *
 * FLOW CONTROL. OBEX is request/response: the sender waits for our reply to
 * each PUT packet. ObexRx replies "Continue" at once if the ring still has
 * room for another full packet, and "Success" to the final packet only once
 * ObexDrain has closed the file (so a full disk is reported to the sender as
 * an error instead of claimed as a success). When it cannot reply yet, the
 * reply is PENDING. Pending replies are sent by ObexPoll, so:
 *
 *     task level:  if (ObexDrain(&srv)) <ask for ObexPoll at stack level>;
 *                  (btd: (void)Serial(SihObexPoll, NULL, NULL);)
 *
 * ObexDrain returns nonzero when a reply is pending; calling ObexPoll when
 * none is pending does nothing, so calling it after every drain is fine too.
 * While the Mac tracks the mouse (no task time), the ring fills and the
 * sender simply waits; nothing is lost.
 *
 * The hooks' file names are Mac OS Roman C strings (the Name header's
 * UTF-16 converted; decomposed accents composed; what Roman lacks is '?').
 */
#ifndef BTOBEX_OBEX_H
#define BTOBEX_OBEX_H

#include <stdint.h>

enum {
	kObexMaxPacket  = 0x2000,       /* what CONNECT offers; the largest packet we take */
	kObexMinPacket  = 255,          /* OBEX minimum, assumed before CONNECT */
	kObexRingSize   = 32768,        /* power of two */
	kObexNameMax    = 255,          /* Mac Roman bytes, before HFS shortening */
	kObexTypeMax    = 63            /* MIME type bytes */
};

/* Request opcodes (final bit 0x80 included where the spec always sets it). */
enum {
	kObexOpConnect    = 0x80,
	kObexOpDisconnect = 0x81,
	kObexOpPut        = 0x02,       /* | 0x80 on the last packet */
	kObexOpGet        = 0x03,
	kObexOpSetPath    = 0x85,
	kObexOpAbort      = 0xFF,
	kObexFinal        = 0x80
};

/* Response codes, final bit included. File hooks return one of the error
 * codes, or 0 for success. */
enum {
	kObexRspContinue       = 0x90,
	kObexRspSuccess        = 0xA0,
	kObexRspBadRequest     = 0xC0,
	kObexRspForbidden      = 0xC3,
	kObexRspNotFound       = 0xC4,
	kObexRspTooLarge       = 0xCD,
	kObexRspInternal       = 0xD0,
	kObexRspNotImplemented = 0xD1,
	kObexRspUnavailable    = 0xD3,
	kObexRspDatabaseFull   = 0xE0
};

/* Header identifiers used here. */
enum {
	kObexHdrName      = 0x01,
	kObexHdrType      = 0x42,
	kObexHdrLength    = 0xC3,
	kObexHdrTarget    = 0x46,
	kObexHdrBody      = 0x48,
	kObexHdrEndOfBody = 0x49,
	kObexHdrConnId    = 0xCB
};

typedef struct ObexHooks {
	void *ref;                          /* passed to every hook */

	/* Stack level. One whole OBEX response packet (at most 7 bytes here);
	 * the transport frames it. */
	void (*send)(void *ref, const uint8_t *p, uint32_t n);
	/* Stack level, optional (NULL: silent). btd's Log fits. */
	void (*log)(const char *fmt, ...);

	/* Task level (ObexDrain). Return 0, or an OBEX error response code
	 * (e.g. kObexRspDatabaseFull) to fail the transfer. After an error from
	 * begin/data/end the server calls abort for that file (to delete what
	 * was written) unless begin itself failed. length is 0xFFFFFFFF when
	 * the sender gave none; type is "" when it gave none. */
	uint8_t (*begin)(void *ref, const char *name, uint32_t length, const char *type);
	uint8_t (*data)(void *ref, const uint8_t *p, uint32_t n);
	uint8_t (*end)(void *ref);
	void    (*abort)(void *ref);
} ObexHooks;

/* Everything below is private to obex.c; it is here so the caller can
 * allocate the server statically. */
typedef struct ObexServer {
	ObexHooks hooks;

	/* ---- stack level only */
	uint8_t  link;                  /* transport up */
	uint8_t  session;               /* OBEX CONNECT accepted */
	uint16_t peerMax;               /* the sender's max packet length */
	uint32_t rxLen;                 /* bytes of the current packet in rx */
	uint32_t rxNeed;                /* its length, once 3 bytes are in; 0 before */
	uint32_t skip;                  /* bytes of an oversize packet still to drop */
	uint8_t  op;                    /* 0, or kObexOpPut: a PUT in progress */
	uint8_t  began;                 /* BEGIN queued for this PUT */
	uint8_t  pending;               /* reply not sent yet: kWait* in obex.c */
	uint8_t  pendingOp;
	uint32_t gen;                   /* generation of the current file */
	uint32_t length;
	char     name[kObexNameMax + 1];
	char     type[kObexTypeMax + 1];
	uint32_t files;                 /* files completed (statistics) */

	/* ---- the ring: ObexRx writes head, ObexDrain writes tail */
	volatile uint32_t head;
	volatile uint32_t tail;
	uint8_t  ring[kObexRingSize];

	/* ---- task -> stack: results for the file of generation xxGen */
	volatile uint8_t  errCode;      /* first error of file errGen */
	volatile uint32_t errGen;
	volatile uint8_t  doneCode;     /* 0 or error: file doneGen is closed */
	volatile uint32_t doneGen;

	/* ---- task level only */
	uint32_t curGen;
	uint8_t  fileOpen;              /* begin succeeded, not yet ended */
	uint8_t  fileFailed;            /* an error was reported for curGen */

	uint8_t  rx[kObexMaxPacket];
} ObexServer;

/* Any level, before anything else (and not while the others run). */
void ObexInit(ObexServer *s, const ObexHooks *hooks);

/* Stack level. The transport channel opened / closed. Closing in the middle
 * of a file aborts it (queued: the file is deleted at task time). */
void ObexConnected(ObexServer *s);
void ObexDisconnected(ObexServer *s);

/* Stack level. Bytes from the sender, any split: a packet may arrive in
 * pieces over several calls and several packets may come in one call. */
void ObexRx(ObexServer *s, const uint8_t *p, uint32_t n);

/* Stack level. Sends a pending reply if it can be sent now. */
void ObexPoll(ObexServer *s);

/* Task level. Runs the queued file events through the file hooks. Returns
 * nonzero if a reply is pending (call ObexPoll at stack level). */
int ObexDrain(ObexServer *s);

/* Any level. UTF-16BE (n bytes, stops at a 0 code unit) -> Mac OS Roman C
 * string of at most max-1 bytes. Exposed for tests and for btd. */
void ObexUtf16ToRoman(const uint8_t *in, uint32_t n, char *out, uint32_t max);

#endif
