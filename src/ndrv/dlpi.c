/* os9lives -- DLPI provider
 *
 * Open Transport talks to a network driver in DLPI, the SVR4 Data Link Provider
 * Interface, carried over STREAMS. Every message the layers above send arrives
 * at the write-side put routine as an M_PROTO or M_PCPROTO block whose first
 * four bytes are a primitive code; the driver replies by allocating its own
 * block and calling qreply.
 *
 * What is implemented here is the control plane only -- enough that a client
 * can open the port, ask what we are, and bind a SAP. No frames move: there is
 * no radio to move them to, and on the emulator's stand-in card there never
 * will be. Transmit and receive belong with milestone 3, on hardware.
 *
 * The state machine is per stream, not per driver: each open gets its own
 * DL_UNBOUND -> DL_IDLE progression, because a provider can have several
 * clients bound to different SAPs at once.
 */

#ifndef OTKERNEL
	#define OTKERNEL 1
#endif

#include <OpenTransport.h>
#include <OpenTransportKernel.h>
#include <OpenTransportProtocol.h>

#include "../common/findhandoff.h"
#include "dlpi.h"
#include "log.h"

/* Style 1: the PPA is implicitly bound by the open, so a client never sends
 * DL_ATTACH_REQ. We have exactly one card, which is precisely the situation
 * Style 1 exists for, and it removes a whole state from the machine below. */
#define kOurProviderStyle  DL_STYLE1

/* Ethernet convention: the DLSAP address is the 6-byte physical address with a
 * 2-byte SAP appended, and a *negative* dl_sap_length says the SAP is at the
 * end rather than the start. Getting this sign wrong is a classic DLPI bug --
 * the client then reads the SAP out of the first two bytes of the MAC address. */
#define kPhysAddrLen  6
#define kSapLen       2
#define kDLSAPAddrLen (kPhysAddrLen + kSapLen)
#define kSnapAddrLen  (kDLSAPAddrLen + 5)   /* SNAP: 00 AA, then OUI and type */

#define kMaxSDU 1500
#define kMinSDU 0

/* dst 6 + src 6 + type 2. The frames crossing the handoff are already plain
 * Ethernet -- src/bcm/ether.c did the 802.11 translation on the driver's side --
 * so this layer never sees an 802.11 header and never builds one. */
#define kEtherHdrLen 14

/* The fallback MAC address, used only when the driver has not told us a real
 * one.
 *
 * Bit 1 of the first octet is set, which marks it locally administered, so it
 * cannot collide with a real vendor's assignment. The rest spells the log
 * magic. It is no longer what we normally report -- OurMacAddr below prefers
 * the address the driver read out of the SPROM -- but it is kept, and kept
 * recognisable, because "the card reports 02:4F:39:..." in a packet trace is an
 * immediate and unambiguous diagnosis: the OT module never found the driver.
 */
static const UInt8 kFakeMacAddr[kPhysAddrLen] = {
	0x02, 0x4F, 0x39, 0x4C, 0x47, 0x01
};

/* Our station address: the driver's if it has one, the placeholder otherwise.
 *
 * Read through a function on every use rather than cached at open time. The
 * driver publishes the address during ITS bring-up, and the OT module can
 * easily be loaded and opened before that has happened -- caching would freeze
 * the placeholder into a stream that could have had the real thing. */
static const UInt8 *OurMacAddr(void) {
	BcmHandoff *h = AttachedHandoff();
	if (h != NULL && h->magic == kBcmHandoffMagic && h->haveAddress)
		return h->macAddress;
	return kFakeMacAddr;
}

static const UInt8 kBroadcastAddr[kPhysAddrLen] = {
	0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

/* Per-stream state, from a fixed pool.
 *
 * A pool rather than OTAllocMem because open can run at a time when allocation
 * is awkward, and because a bring-up driver with an unbounded number of streams
 * is not a situation worth supporting yet. Running out is reported, not
 * ignored: a silent failure here would look like a hang to the client. */
/* Eight: TCP/IP's IP and ARP streams, AppleTalk, and the Software Base
 * Station's gateway, which opens IP and ARP streams of its own on the port. */
#define kMaxStreams 8

typedef struct StreamState {
	int      inUse;
	UInt32   dlState;   /* DL_UNBOUND / DL_IDLE */
	UInt32   sap;       /* EtherType; or an 802.2 SAP (1..0xFF): AppleTalk, 0xAA */
	queue_t *rq;        /* read side, for delivering frames upward */
	UInt8    snap[4][5];    /* SAP 0xAA: the SNAP headers sub-bound (OUI, type) */
	UInt8    snapCount;
} StreamState;


/* An 802.2 stream: bound to a one-byte LLC SAP, framed 802.3 + LLC. */
#define IsLlcSap(sap) ((sap) != 0 && (sap) <= 0xFF)
#define kLlcSnap 0xAA

static StreamState gStreams[kMaxStreams];
static void publishIpBound(void);

static void publishIpBound(void) {
	BcmHandoff *h = AttachedHandoff();
	if (h != NULL && h->magic == kBcmHandoffMagic) h->ipBound = (uint32_t)DlpiSapBound(0x0800);
}

int DlpiSapBound(UInt32 sap) {
	int i;
	for (i = 0; i < kMaxStreams; i++)
		if (gStreams[i].inUse && gStreams[i].dlState == DL_IDLE && gStreams[i].sap == sap)
			return 1;
	return 0;
}

/* Receive counters. Read from the log; the interesting comparison is
 * rxDelivered against the driver's own rxStaged, which is printed alongside it
 * by BcmIntrLogCounters -- staged frames that were never delivered mean the
 * deferred task is not running, and delivered frames with no listener mean
 * nothing above us has bound to the SAP. */
static UInt32 gRxDelivered;
static UInt32 gRxNoListener;
static UInt32 gRxAllocFailed;
static UInt32 gRxFlowControlled;
static UInt32 gRxRunt;
static UInt32 gTxSent;
static UInt32 gTxRefused;

StreamState *DlpiAllocStream(queue_t *rq) {
	int i;
	for (i = 0; i < kMaxStreams; i++) {
		if (!gStreams[i].inUse) {
			gStreams[i].inUse = 1;
			gStreams[i].dlState = DL_UNBOUND;
			gStreams[i].sap = 0;
			gStreams[i].snapCount = 0;
			gStreams[i].rq = rq;
			return &gStreams[i];
		}
	}
	LogPrintf("dlpi: no free stream state (max %d)\n", kMaxStreams);
	return NULL;
}

void DlpiFreeStream(StreamState *s) {
	if (s == NULL) return;
	/* The queue pointer is cleared, not just the flag. A closed stream's queue
	 * is not ours to put messages on, and the delivery loop below walks the
	 * whole pool -- so a stale pointer here would be a putnext into a torn-down
	 * queue on the next frame that arrived. */
	s->rq = NULL;
	s->inUse = 0;
	if (s->sap == 0x0800) { s->sap = 0; publishIpBound(); }
}

/* ------------------------------------------------------------- replies ---- */

/* Allocate a reply block of the given size and set its STREAMS message type.
 * Returns NULL if allocation failed, which the caller must handle by dropping
 * the request rather than by pretending it succeeded -- the client is waiting. */
static mblk_t *allocReply(OTByteCount size, unsigned char type) {
	mblk_t *mp = allocb(size, 0);
	if (mp == NULL) {
		LogPrintf("dlpi: allocb(%u) failed\n", (unsigned)size);
		return NULL;
	}
	mp->b_datap->db_type = type;
	mp->b_wptr = mp->b_rptr + size;
	return mp;
}

static void sendErrorAck(queue_t *q, UInt32 badPrim, UInt32 dlErrno,
                         UInt32 unixErrno) {
	mblk_t *mp = allocReply(sizeof(dl_error_ack_t), M_PCPROTO);
	dl_error_ack_t *ack;

	if (mp == NULL) return;
	ack = (dl_error_ack_t *)mp->b_rptr;
	ack->dl_primitive = DL_ERROR_ACK;
	ack->dl_error_primitive = badPrim;
	ack->dl_errno = dlErrno;
	ack->dl_unix_errno = unixErrno;

	LogPrintf("dlpi: -> DL_ERROR_ACK for prim %u, errno %u\n",
	          (unsigned)badPrim, (unsigned)dlErrno);
	qreply(q, mp);
}

static void sendOkAck(queue_t *q, UInt32 prim) {
	mblk_t *mp = allocReply(sizeof(dl_ok_ack_t), M_PCPROTO);
	dl_ok_ack_t *ack;

	if (mp == NULL) return;
	ack = (dl_ok_ack_t *)mp->b_rptr;
	ack->dl_primitive = DL_OK_ACK;
	ack->dl_correct_primitive = prim;

	LogPrintf("dlpi: -> DL_OK_ACK for prim %u\n", (unsigned)prim);
	qreply(q, mp);
}

/* DL_INFO_ACK carries two addresses after the fixed structure: our own DLSAP
 * address and the broadcast address. Both are described by an offset from the
 * start of the message, which is why the block is bigger than the struct. */
static void sendInfoAck(queue_t *q, StreamState *s) {
	/* As Apple's Ethernet DLPI (DLE) answers -- AppleTalk decides from it
	 * how to use the port: unbound, the bare 6-byte address and no SAP;
	 * bound, MAC and 2-byte SAP (8); SNAP-bound, MAC, AA AA and the SNAP
	 * header (13, SAP length -7). The SDU shrinks by the LLC/SNAP header. */
	int bound = s != NULL && s->dlState == DL_IDLE;
	int snapped = bound && s->sap == kLlcSnap && s->snapCount > 0;
	OTByteCount alen = !bound ? kPhysAddrLen : snapped ? kSnapAddrLen : kDLSAPAddrLen;
	OTByteCount addrOff = sizeof(dl_info_ack_t);
	OTByteCount brdcstOff = addrOff + alen;
	OTByteCount total = brdcstOff + kPhysAddrLen;
	mblk_t *mp = allocReply(total, M_PCPROTO);
	dl_info_ack_t *ack;
	UInt8 *base, *addr;
	const UInt8 *mac;
	int i;

	if (mp == NULL) return;

	base = (UInt8 *)mp->b_rptr;
	ack = (dl_info_ack_t *)base;

	ack->dl_primitive = DL_INFO_ACK;
	ack->dl_max_sdu = kMaxSDU - (snapped ? 8 : bound && IsLlcSap(s->sap) ? 3 : 0);
	ack->dl_min_sdu = kMinSDU;
	ack->dl_addr_length = alen;
	/* DL_ETHER rather than DL_CSMACD: 802.11 is presented to the stack as
	 * Ethernet, which is the whole reason an 802.11 card can carry TCP/IP on a
	 * system that has never heard of 802.11. */
	ack->dl_mac_type = DL_ETHER;
	ack->dl_reserved = 0;
	ack->dl_current_state = s != NULL ? s->dlState : DL_UNBOUND;
	ack->dl_sap_length = !bound ? 0 : snapped ? -7 : -kSapLen;   /* negative: after the address */
	ack->dl_service_mode = DL_CLDLS; /* connectionless, as all Ethernet is */
	ack->dl_qos_length = 0;
	ack->dl_qos_offset = 0;
	ack->dl_qos_range_length = 0;
	ack->dl_qos_range_offset = 0;
	ack->dl_provider_style = kOurProviderStyle;
	ack->dl_addr_offset = addrOff;
	ack->dl_version = DL_VERSION_2;
	ack->dl_brdcst_addr_length = kPhysAddrLen;
	ack->dl_brdcst_addr_offset = brdcstOff;
	ack->dl_growth = 0;

	mac = OurMacAddr();
	addr = base + addrOff;
	for (i = 0; i < kPhysAddrLen; i++) addr[i] = mac[i];
	/* SAP goes after the address, big-endian, matching the negative
	 * dl_sap_length declared above. */
	if (snapped) {
		addr[kPhysAddrLen] = kLlcSnap;
		addr[kPhysAddrLen + 1] = kLlcSnap;
		OTMemcpy(addr + kDLSAPAddrLen, s->snap[0], 5);
	} else if (bound) {
		addr[kPhysAddrLen] = (UInt8)(s->sap >> 8);
		addr[kPhysAddrLen + 1] = (UInt8)(s->sap & 0xff);
	}

	addr = base + brdcstOff;
	for (i = 0; i < kPhysAddrLen; i++) addr[i] = kBroadcastAddr[i];

	LogPrintf("dlpi: -> DL_INFO_ACK state=%u sap=%u mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
	          (unsigned)ack->dl_current_state, (unsigned)(s != NULL ? s->sap : 0),
	          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	qreply(q, mp);
}

static void sendBindAck(queue_t *q, StreamState *s) {
	OTByteCount addrOff = sizeof(dl_bind_ack_t);
	OTByteCount total = addrOff + kDLSAPAddrLen;
	mblk_t *mp = allocReply(total, M_PCPROTO);
	dl_bind_ack_t *ack;
	UInt8 *addr;
	const UInt8 *mac;
	int i;

	if (mp == NULL) return;

	ack = (dl_bind_ack_t *)mp->b_rptr;
	ack->dl_primitive = DL_BIND_ACK;
	ack->dl_sap = s->sap;
	ack->dl_addr_length = kDLSAPAddrLen;
	ack->dl_addr_offset = addrOff;
	ack->dl_max_conind = 0;   /* connectionless: no incoming connections */
	ack->dl_xidtest_flg = 0;  /* we generate neither XID nor TEST frames */

	mac = OurMacAddr();
	addr = (UInt8 *)mp->b_rptr + addrOff;
	for (i = 0; i < kPhysAddrLen; i++) addr[i] = mac[i];
	addr[kPhysAddrLen] = (UInt8)(s->sap >> 8);
	addr[kPhysAddrLen + 1] = (UInt8)(s->sap & 0xff);

	LogPrintf("dlpi: -> DL_BIND_ACK sap=%u\n", (unsigned)s->sap);
	qreply(q, mp);
}

/* ------------------------------------------------------- receive path ---- */

/* Pull the two-byte EtherType out of a frame, big-endian.
 *
 * Assembled from bytes rather than cast through a UInt16 *: the frame sits in a
 * shared staging slot at an offset we do not control, and a misaligned halfword
 * load is not something to rely on even where it happens to work. */
static UInt32 EtherTypeOf(const UInt8 *eth) {
	return ((UInt32)eth[12] << 8) | (UInt32)eth[13];
}

/* Deliver one frame to one stream as DL_UNITDATA_IND.
 *
 * The message is two blocks, which is the DLPI convention and not an
 * optimisation: an M_PROTO block holding the indication and the addresses,
 * with the payload chained behind it as M_DATA. Clients that want the payload
 * alone follow b_cont; clients that want the addresses read them out of the
 * first block. Flattening the two into one would be a message no DLPI client
 * can parse.
 *
 * Returns 1 on success. */
static int deliverToStream(StreamState *s, const UInt8 *eth, const UInt8 *payload,
                           UInt32 payloadLen, UInt32 sap, const UInt8 *snap) {
	/* As Apple's Ethernet DLPI (DLE) does it: 8-byte addresses, MAC and
	 * SAP -- the EtherType, or 00 and the LLC SAP -- and 13 for SNAP, the
	 * five SNAP bytes after 00 AA. */
	OTByteCount alen = snap != NULL ? kSnapAddrLen : kDLSAPAddrLen;
	OTByteCount destOff = sizeof(dl_unitdata_ind_t);
	OTByteCount srcOff = destOff + alen;
	OTByteCount total = srcOff + alen;
	dl_unitdata_ind_t *ind;
	mblk_t *mp, *data;
	UInt8 *base, *addr;
	int i, side;

	if (!canputnext(s->rq)) {
		gRxFlowControlled++;
		return 0;
	}
	mp = allocb(total, 0);
	if (mp == NULL) {
		gRxAllocFailed++;
		return 0;
	}
	data = allocb(payloadLen, 0);
	if (data == NULL) {
		freeb(mp);
		gRxAllocFailed++;
		return 0;
	}

	mp->b_datap->db_type = M_PROTO;
	mp->b_wptr = mp->b_rptr + total;
	base = (UInt8 *)mp->b_rptr;
	ind = (dl_unitdata_ind_t *)base;
	ind->dl_primitive = DL_UNITDATA_IND;
	ind->dl_dest_addr_length = alen;
	ind->dl_dest_addr_offset = destOff;
	ind->dl_src_addr_length = alen;
	ind->dl_src_addr_offset = srcOff;
	/* 0 unicast, 1 multicast, 2 broadcast, as DLE reports it. */
	ind->dl_group_address = !(eth[0] & 1) ? 0 :
	    (eth[0] & eth[1] & eth[2] & eth[3] & eth[4] & eth[5]) == 0xFF ? 2 : 1;

	for (side = 0; side < 2; side++) {
		addr = base + (side == 0 ? destOff : srcOff);
		for (i = 0; i < kPhysAddrLen; i++) addr[i] = eth[side * kPhysAddrLen + i];
		addr[kPhysAddrLen] = (UInt8)(sap >> 8);
		addr[kPhysAddrLen + 1] = (UInt8)(sap & 0xff);
		if (snap != NULL) OTMemcpy(addr + kDLSAPAddrLen, snap, 5);
	}

	/* The payload, without the Ethernet (and LLC/SNAP) header. */
	data->b_datap->db_type = M_DATA;
	OTMemcpy(data->b_rptr, payload, payloadLen);
	data->b_wptr = data->b_rptr + payloadLen;
	mp->b_cont = data;
	/* Onto our own read queue, not putnext: this runs in a deferred task,
	 * which can interrupt OT in the middle of plumbing a stream (AppleTalk
	 * linking under DDP when it is moved to this port); putnext then walked
	 * a half-built queue chain and froze the Mac. The read service routine
	 * passes it up when STREAMS runs it, which it does only at safe points. */
	if (!putq(s->rq, mp)) {
		freemsg(mp);
		gRxAllocFailed++;
		return 0;
	}
	return 1;
}

/* Does this stream want an Ethernet II frame of `type`, an LLC frame for
 * `dsap`, or a SNAP frame of `snapType`? DLE matches SNAP by type alone. */
static int SnapBound(const StreamState *s, UInt32 snapType) {
	int k;
	if (s->sap != kLlcSnap) return 0;
	for (k = 0; k < s->snapCount; k++)
		if (((UInt32)s->snap[k][3] << 8 | s->snap[k][4]) == snapType) return 1;
	return 0;
}

int DlpiDeliverFrame(const UInt8 *eth, UInt32 length) {
	UInt32 sap;
	int i, delivered = 0;

	if (eth == NULL) return 0;

	/* A frame with no room for a payload is not a frame we can describe as
	 * one. Refused rather than delivered with a zero-length SDU, because the
	 * subtraction below would otherwise underflow into an enormous unsigned
	 * length -- the single most dangerous arithmetic mistake available in this
	 * file, since it becomes the size of a memcpy. */
	if (length < kEtherHdrLen) {
		gRxRunt++;
		return 0;
	}

	sap = EtherTypeOf(eth);

	/* Three kinds, as DLE sorts them: Ethernet II (type above 1500); 802.3
	 * with LLC, to the stream bound to its DSAP; 802.3 with SNAP (DSAP 0xAA),
	 * to the streams that sub-bound its type. The length field, not the
	 * frame, says where an 802.3 frame ends: a cable pads short ones. An
	 * Ethernet II frame also goes to a stream that sub-bound its type with
	 * SNAP: 802.11 carries RFC 1042 / 802.1H SNAP, which ether.c unwraps to
	 * Ethernet II -- AARP (SNAP 00:00:00:80:F3) arrives that way. */
	{
		const UInt8 *snap = NULL, *payload = eth + kEtherHdrLen;
		UInt32 plen = length - kEtherHdrLen, dsap = 0;
		UInt8 asSnap[5];
		if (sap < 0x0600) {
			if (sap < plen) plen = sap;
			if (plen < 3) { gRxRunt++; return 0; }
			dsap = eth[14];
			if (dsap == kLlcSnap && plen >= 8 && eth[16] == 0x03) {
				snap = eth + 17; payload = eth + 22; plen -= 8;
			} else { payload = eth + 17; plen -= 3; }
		} else {
			asSnap[0] = asSnap[1] = asSnap[2] = 0;
			asSnap[3] = (UInt8)(sap >> 8); asSnap[4] = (UInt8)sap;
		}
		for (i = 0; i < kMaxStreams; i++) {
			StreamState *s = &gStreams[i];

			if (!s->inUse || s->rq == NULL) continue;
			if (s->dlState != DL_IDLE) continue;   /* not bound: wants nothing */

			/* A stream bound to SAP 0 takes everything, whole: not in DLPI,
			 * but what a protocol-agnostic client asks for by binding zero. */
			if (s->sap == 0) {
				if (deliverToStream(s, eth, eth + kEtherHdrLen, length - kEtherHdrLen, sap, NULL))
					delivered++;
			} else if (sap >= 0x0600) {
				if (s->sap == sap) {
					if (deliverToStream(s, eth, payload, plen, sap, NULL)) delivered++;
				} else if (SnapBound(s, sap)) {
					if (deliverToStream(s, eth, payload, plen, kLlcSnap, asSnap)) delivered++;
				}
			} else if (snap != NULL) {
				if (SnapBound(s, (UInt32)snap[3] << 8 | snap[4]) &&
				    deliverToStream(s, eth, payload, plen, kLlcSnap, snap)) delivered++;
			} else if (IsLlcSap(s->sap) && s->sap == dsap) {
				if (deliverToStream(s, eth, payload, plen, dsap, NULL)) delivered++;
			}
		}
	}

	if (delivered == 0) gRxNoListener++;
	else                gRxDelivered++;
	return delivered;
}

void DlpiLogCounters(void) {
	LogPrintf("dlpi: rx delivered=%lu no-listener=%lu runt=%lu\n",
	          (unsigned long)gRxDelivered, (unsigned long)gRxNoListener,
	          (unsigned long)gRxRunt);
	LogPrintf("dlpi: rx allocb-failed=%lu flow-controlled=%lu\n",
	          (unsigned long)gRxAllocFailed,
	          (unsigned long)gRxFlowControlled);
	LogPrintf("dlpi: tx sent=%lu refused=%lu\n",
	          (unsigned long)gTxSent, (unsigned long)gTxRefused);
}

/* ------------------------------------------------------ transmit path ---- */

/* The staging buffer for one outbound frame.
 *
 * A file static rather than a local, for the same reason the driver's staging
 * buffers are struct members: this is 1514 bytes, and a stack frame that size
 * is not something to risk on an OS with no memory protection and no guard
 * pages. Safe as a single shared buffer because DlpiWritePut is serialised by
 * the module's synchronisation level -- SQLVL_MODULE, the most conservative
 * one, which allows exactly one entry point at a time across the whole module.
 *
 * THAT IS A REAL DEPENDENCY, not an incidental one. If SQLVL is ever loosened
 * to SQLVL_QUEUE or SQLVL_QUEUEPAIR -- as docs/07 §5 notes Apple's own Ethernet
 * drivers do -- two streams could be here at once and this buffer becomes a
 * data race that corrupts frames rather than crashing. Loosen the level and
 * this must become per-stream in the same change. */
static UInt8 gTxFrame[kEtherHdrLen + kMaxSDU];

/* Handle DL_UNITDATA_REQ: build an Ethernet frame and hand it to the driver.
 *
 * Does NOT take ownership of mp -- the caller frees it, or, on kBcmTxBusy,
 * keeps it queued to send again. Returns 1 sent, 0 dropped, kBcmTxBusy. */
static int sendFrame(mblk_t *mp, StreamState *s) {
	dl_unitdata_req_t *req = (dl_unitdata_req_t *)mp->b_rptr;
	BcmHandoff *h = AttachedHandoff();
	const UInt8 *dest;
	const UInt8 *src;
	const UInt8 *snap = NULL;
	UInt32 type, msgLen, payloadLen = 0, hl, alen, at;
	mblk_t *b;
	int i, llc;

	/* Unbound streams may send, as with Apple's Ethernet DLPI (DLE): the
	 * framing comes from the address length and the stream's binding. */
	if (s == NULL) { gTxRefused++; return 0; }

	/* The message must be long enough to BE a DL_UNITDATA_REQ before any of its
	 * fields are read. */
	msgLen = (UInt32)(mp->b_wptr - mp->b_rptr);
	if (msgLen < sizeof(dl_unitdata_req_t)) {
		gTxRefused++;
		LogPrintf("dlpi: DL_UNITDATA_REQ is %lu bytes, shorter than the %lu-byte"
		          " primitive -- dropped\n", (unsigned long)msgLen,
		          (unsigned long)sizeof(dl_unitdata_req_t));
		return 0;
	}

	/* The bounds test is written as a SUBTRACTION: offset + length can wrap. */
	alen = req->dl_dest_addr_length;
	if ((alen != kPhysAddrLen && alen != kDLSAPAddrLen && alen != kSnapAddrLen) ||
	    req->dl_dest_addr_offset > msgLen || alen > msgLen - req->dl_dest_addr_offset) {
		gTxRefused++;
		LogPrintf("dlpi: DL_UNITDATA_REQ address is %lu bytes at offset %lu,"
		          " in a %lu-byte message -- dropped\n", (unsigned long)alen,
		          (unsigned long)req->dl_dest_addr_offset, (unsigned long)msgLen);
		return 0;
	}
	dest = (const UInt8 *)mp->b_rptr + req->dl_dest_addr_offset;

	/* DLE's rules. 13 bytes: SNAP, OUI and type from the address (bytes
	 * 8-12), whatever the stream. 8: the SAP from bytes 6-7. 6: the stream's
	 * own SAP. Then by the stream: SNAP-bound sends SNAP with its first
	 * sub-bound header, LLC-bound sends LLC (DSAP from the address, SSAP
	 * ours), otherwise Ethernet II -- or, unbound with a 6-byte address,
	 * a bare 802.3 frame. */
	llc = 0;
	type = s->dlState == DL_IDLE ? s->sap : 0;
	if (alen == kSnapAddrLen) {
		snap = dest + kDLSAPAddrLen;
	} else {
		if (alen == kDLSAPAddrLen) type = (UInt32)dest[6] << 8 | dest[7];
		if (s->dlState == DL_IDLE && s->sap == kLlcSnap && s->snapCount > 0) snap = s->snap[0];
		else if (s->dlState == DL_IDLE && IsLlcSap(s->sap)) llc = 1;
	}
	hl = snap != NULL ? 8 : llc ? 3 : 0;

	for (b = mp->b_cont; b != NULL; b = b->b_cont)
		payloadLen += (UInt32)(b->b_wptr - b->b_rptr);
	if (payloadLen + hl > kMaxSDU) {
		gTxRefused++;
		LogPrintf("dlpi: outbound SDU is %lu bytes, over the %d MTU -- dropped\n",
		          (unsigned long)payloadLen, kMaxSDU - (int)hl);
		return 0;
	}

	if (h == NULL || h->magic != kBcmHandoffMagic || h->transmit == NULL) {
		gTxRefused++;
		LogPrintf("dlpi: no driver transmit hook -- dropped\n");
		return 0;
	}

	src = OurMacAddr();
	for (i = 0; i < kPhysAddrLen; i++) {
		gTxFrame[i] = dest[i];
		gTxFrame[kPhysAddrLen + i] = src[i];
	}
	if (snap != NULL) {
		gTxFrame[14] = kLlcSnap; gTxFrame[15] = kLlcSnap; gTxFrame[16] = 0x03;
		OTMemcpy(gTxFrame + 17, snap, 5);
	} else if (llc) {
		gTxFrame[14] = (UInt8)type;
		gTxFrame[15] = (UInt8)s->sap;
		gTxFrame[16] = 0x03;
	}
	if (snap != NULL || llc || type < 0x0600) type = payloadLen + hl;   /* 802.3 */
	gTxFrame[12] = (UInt8)(type >> 8);
	gTxFrame[13] = (UInt8)(type & 0xff);

	at = kEtherHdrLen + hl;
	for (b = mp->b_cont; b != NULL; b = b->b_cont) {
		UInt32 n = (UInt32)(b->b_wptr - b->b_rptr);
		OTMemcpy(gTxFrame + at, b->b_rptr, n);
		at += n;
	}

	{
		int r;
		r = h->transmit(h->transmitCtx, gTxFrame, kEtherHdrLen + hl + payloadLen);
		if (r == kBcmTxBusy) return kBcmTxBusy;
		if (r) gTxSent++; else gTxRefused++;
		return r ? 1 : 0;
	}
}

/* The ring is full: keep the frame at the head of this stream's write queue,
 * and stop putq from scheduling the service routine until the driver has
 * room (DlpiWakeWriters). Later frames queue behind it in order; once the
 * queue passes the module's high-water mark, TCP/IP above us stops sending
 * -- flow control instead of loss. */
static void holdFrame(queue_t *q, mblk_t *mp) {
	BcmHandoff *h = AttachedHandoff();
	noenable(q);
	(void)putbq(q, mp);
	if (h != NULL && h->magic == kBcmHandoffMagic) { h->txBusy++; h->txWaiting = 1; }
}

/* DEFERRED TASK LEVEL, when the driver says transmit slots were freed: let
 * every stream with frames held back run its service routine again. */
void DlpiWakeWriters(void) {
	BcmHandoff *h = AttachedHandoff();
	int i;
	if (h != NULL && h->magic == kBcmHandoffMagic) h->txWaiting = 0;
	for (i = 0; i < kMaxStreams; i++) {
		queue_t *wq;
		if (!gStreams[i].inUse || gStreams[i].rq == NULL) continue;
		wq = OTHERQ(gStreams[i].rq);
		if (wq->q_first != NULL) { enableok(wq); qenable(wq); }
	}
}

/* The write service routine: send what was held back, in order, until the
 * ring is full again. */
void DlpiWriteService(queue_t *q, StreamState *s) {
	mblk_t *mp;
	while ((mp = getq(q)) != NULL) {
		if ((mp->b_datap->db_type == M_PROTO || mp->b_datap->db_type == M_PCPROTO) &&
		    (OTByteCount)(mp->b_wptr - mp->b_rptr) >= sizeof(UInt32) &&
		    *(UInt32 *)mp->b_rptr == DL_UNITDATA_REQ) {
			if (sendFrame(mp, s) == kBcmTxBusy) { holdFrame(q, mp); return; }
			freemsg(mp);
		} else {
			DlpiWritePut(q, mp, s);
		}
	}
}

/* ------------------------------------------------------------ dispatch ---- */

/* Handle one write-side message. Takes ownership of mp in all cases: every path
 * out of here either frees it or hands it somewhere that will. The previous
 * version leaked every message it saw, which was tolerable only because nothing
 * was ever sent to it. */
void DlpiWritePut(queue_t *q, mblk_t *mp, StreamState *s) {
	unsigned char type = mp->b_datap->db_type;
	UInt32 prim;

	if (type == M_DATA) {
		/* An outbound frame with no DLPI header -- only legal once bound, and
		 * only meaningful once there is a radio. Dropped, loudly. */
		LogPrintf("dlpi: M_DATA (%u bytes) dropped -- no transmit path yet\n",
		          (unsigned)(mp->b_wptr - mp->b_rptr));
		freemsg(mp);
		return;
	}

	if (type == M_IOCTL) {
		/* Every ioctl must be answered: the sender (TCP/IP, Proxym, an I_STR
		 * from an application) waits for the reply, synchronously if it was
		 * an I_STR, and a dropped one held the whole Mac for ~20 s at every
		 * boot. None are needed -- DL_IOC_HDR_INFO is an optional fast path
		 * and everyone falls back to DL_UNITDATA -- so all are refused. */
		struct iocblk *ioc = (struct iocblk *)mp->b_rptr;
		if ((OTByteCount)(mp->b_wptr - mp->b_rptr) < sizeof(struct iocblk)) {
			freemsg(mp);
			return;
		}
		/* I_OTSetFramingType ('O' << 8 | 2): TCP/IP asks it when its
		 * configuration leaves the framing to the driver (as the AirPort
		 * Setup Assistant's does), and does not load if it is refused.
		 * kOTGetFramingValue (-1) asks what we carry; anything we carry, or
		 * 0 for the default, is accepted. */
		if (ioc->ioc_cmd == 0x4F02) {
			enum { kEthernet = 0x01, k8022 = 0x08 };
			long want = 0;
			if (mp->b_cont && mp->b_cont->b_wptr - mp->b_cont->b_rptr >= 4)
				want = *(long *)mp->b_cont->b_rptr;
			if (want == -1 || want == 0 || (want & ~(long)(kEthernet | k8022)) == 0) {
				mp->b_datap->db_type = M_IOCACK;
				ioc->ioc_count = 0;
				ioc->ioc_error = 0;
				ioc->ioc_rval = want == -1 ? (kEthernet | k8022) : 0;
				if (mp->b_cont) { freemsg(mp->b_cont); mp->b_cont = NULL; }
				LogPrintf("dlpi: framing %ld: ok\n", want);
				qreply(q, mp);
				return;
			}
		}
		LogPrintf("dlpi: ioctl %08lx refused\n", (unsigned long)ioc->ioc_cmd);
		mp->b_datap->db_type = M_IOCNAK;
		ioc->ioc_count = 0;
		ioc->ioc_rval = 0;
		ioc->ioc_error = EINVAL;
		if (mp->b_cont) { freemsg(mp->b_cont); mp->b_cont = NULL; }
		qreply(q, mp);
		return;
	}

	if (type == M_FLUSH) {
		/* Frames held back for a full ring are the only thing queued. */
		if (*mp->b_rptr & FLUSHW) flushq(q, FLUSHDATA);
		if (*mp->b_rptr & FLUSHR) {
			*mp->b_rptr &= (unsigned char)~FLUSHW;
			qreply(q, mp);
		} else {
			freemsg(mp);
		}
		return;
	}

	if (type != M_PROTO && type != M_PCPROTO) {
		LogPrintf("dlpi: unexpected message type %u dropped\n", (unsigned)type);
		freemsg(mp);
		return;
	}

	if ((OTByteCount)(mp->b_wptr - mp->b_rptr) < sizeof(UInt32)) {
		LogPrintf("dlpi: runt proto message (%u bytes)\n",
		          (unsigned)(mp->b_wptr - mp->b_rptr));
		freemsg(mp);
		return;
	}

	prim = ((dl_info_req_t *)mp->b_rptr)->dl_primitive;

	/* TPI, not DLPI -- the stream is wired up wrong.
	 *
	 * DLPI primitives are small (DL_ATTACH_REQ is the largest at 0x1F among the
	 * ones we care about); TPI's start at 100 (T_INFO_REQ is 107). Seeing one
	 * here means a client's transport endpoint is talking straight to us with
	 * no DLPI converter in between, which is a configuration error above us and
	 * not something to answer with a DL_ERROR_ACK -- the client would not
	 * understand the reply. Say so plainly instead.
	 */
	if (prim >= 100) {
		LogPrintf("dlpi: TPI primitive %u on a DLPI driver -- wrong stack, "
		          "no converter above us\n", (unsigned)prim);
		freemsg(mp);
		return;
	}

	switch (prim) {
	case DL_INFO_REQ:
		LogPrintf("dlpi: <- DL_INFO_REQ\n");
		sendInfoAck(q, s);
		break;

	case DL_BIND_REQ: {
		dl_bind_req_t *req = (dl_bind_req_t *)mp->b_rptr;
		LogPrintf("dlpi: <- DL_BIND_REQ sap=%u service_mode=%u\n",
		          (unsigned)req->dl_sap, (unsigned)req->dl_service_mode);
		if (s == NULL) {
			sendErrorAck(q, prim, DL_SYSERR, 0);
		} else if (s->dlState != DL_UNBOUND) {
			sendErrorAck(q, prim, DL_OUTSTATE, 0);
		} else {
			s->sap = req->dl_sap;
			s->snapCount = 0;
			s->dlState = DL_IDLE;
			publishIpBound();
			sendBindAck(q, s);
		}
		break;
	}

	case DL_UNBIND_REQ:
		LogPrintf("dlpi: <- DL_UNBIND_REQ\n");
		if (s == NULL || s->dlState != DL_IDLE) {
			sendErrorAck(q, prim, DL_OUTSTATE, 0);
		} else {
			s->dlState = DL_UNBOUND;
			s->sap = 0;
			s->snapCount = 0;
			publishIpBound();
			sendOkAck(q, prim);
		}
		break;

	case DL_SUBS_BIND_REQ: {
		/* SNAP under SAP 0xAA: a hierarchical bind of five bytes, OUI and
		 * type -- AppleTalk's 08:00:07:80:9B, AARP's 00:00:00:80:F3. */
		dl_subs_bind_req_t *req = (dl_subs_bind_req_t *)mp->b_rptr;
		UInt32 len = (UInt32)(mp->b_wptr - mp->b_rptr);
		const UInt8 *v = NULL;
		if (len >= sizeof(*req) && req->dl_subs_sap_offset <= len &&
		    req->dl_subs_sap_length <= len - req->dl_subs_sap_offset)
			v = (const UInt8 *)mp->b_rptr + req->dl_subs_sap_offset;
		{
			UInt8 d[6];
			OTMemzero(d, sizeof(d));
			if (v) OTMemcpy(d, v, req->dl_subs_sap_length < 6 ? req->dl_subs_sap_length : 6);
			LogPrintf("dlpi: <- DL_SUBS_BIND_REQ class %lu, %lu bytes: %02x %02x %02x %02x %02x %02x (bound sap %lu)\n",
			          v ? (unsigned long)req->dl_subs_bind_class : 0UL,
			          v ? (unsigned long)req->dl_subs_sap_length : 0UL,
			          d[0], d[1], d[2], d[3], d[4], d[5], s ? (unsigned long)s->sap : 0UL);
		}
		if (s == NULL || s->dlState != DL_IDLE) {
			sendErrorAck(q, prim, DL_OUTSTATE, 0);
		} else if (v == NULL || req->dl_subs_sap_length != 5 || s->sap != kLlcSnap ||
		           s->snapCount >= 4) {
			sendErrorAck(q, prim, DL_BADADDR, 0);
		} else {
			mblk_t *ack = allocReply(sizeof(dl_subs_bind_ack_t) + 5, M_PCPROTO);
			OTMemcpy(s->snap[s->snapCount++], v, 5);
			if (ack != NULL) {
				dl_subs_bind_ack_t *a = (dl_subs_bind_ack_t *)ack->b_rptr;
				a->dl_primitive = DL_SUBS_BIND_ACK;
				a->dl_subs_sap_offset = sizeof(*a);
				a->dl_subs_sap_length = 5;
				OTMemcpy((UInt8 *)ack->b_rptr + sizeof(*a), v, 5);
				qreply(q, ack);
			}
		}
		break;
	}

	case DL_SUBS_UNBIND_REQ: {
		dl_subs_unbind_req_t *req = (dl_subs_unbind_req_t *)mp->b_rptr;
		UInt32 len = (UInt32)(mp->b_wptr - mp->b_rptr);
		int k;
		LogPrintf("dlpi: <- DL_SUBS_UNBIND_REQ\n");
		if (s != NULL && len >= sizeof(*req) && req->dl_subs_sap_offset <= len &&
		    req->dl_subs_sap_length == 5 && 5 <= len - req->dl_subs_sap_offset) {
			const UInt8 *v = (const UInt8 *)mp->b_rptr + req->dl_subs_sap_offset;
			for (k = 0; k < s->snapCount; k++)
				if (OTMemcmp(s->snap[k], v, 5)) {
					OTMemcpy(s->snap[k], s->snap[s->snapCount - 1], 5);
					s->snapCount--;
					break;
				}
		}
		sendOkAck(q, prim);
		break;
	}

	case DL_ATTACH_REQ:
	case DL_DETACH_REQ:
		/* Style 1 binds the PPA at open, so a client should never send these.
		 * DL_NOTSUPPORTED is the honest answer, and tells a Style 2 client to
		 * stop rather than leaving it waiting. */
		LogPrintf("dlpi: <- attach/detach prim %u -- not supported under Style 1\n",
		          (unsigned)prim);
		sendErrorAck(q, prim, DL_NOTSUPPORTED, 0);
		break;

	case DL_UNITDATA_REQ:
		/* Behind frames already held, to keep the order. */
		if (q->q_first != NULL) { (void)putq(q, mp); return; }
		if (sendFrame(mp, s) == kBcmTxBusy) { holdFrame(q, mp); return; }
		break;

	case DL_PHYS_ADDR_REQ: {
		dl_phys_addr_req_t *req = (dl_phys_addr_req_t *)mp->b_rptr;
		OTByteCount addrOff = sizeof(dl_phys_addr_ack_t);
		OTByteCount total = addrOff + kPhysAddrLen;
		mblk_t *ack;
		dl_phys_addr_ack_t *reply;
		const UInt8 *mac;
		int i;

		LogPrintf("dlpi: <- DL_PHYS_ADDR_REQ type=%u\n",
		          (unsigned)req->dl_addr_type);

		ack = allocReply(total, M_PCPROTO);
		if (ack == NULL) break;

		reply = (dl_phys_addr_ack_t *)ack->b_rptr;
		reply->dl_primitive = DL_PHYS_ADDR_ACK;
		reply->dl_addr_length = kPhysAddrLen;
		reply->dl_addr_offset = addrOff;

		mac = OurMacAddr();
		for (i = 0; i < kPhysAddrLen; i++)
			((UInt8 *)ack->b_rptr)[addrOff + i] = mac[i];

		LogPrintf("dlpi: -> DL_PHYS_ADDR_ACK mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
		          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		qreply(q, ack);
		break;
	}

	case DL_PROMISCON_REQ:
	case DL_PROMISCOFF_REQ:
		LogPrintf("dlpi: <- DL_PROMISC%s_REQ\n",
		          prim == DL_PROMISCON_REQ ? "ON" : "OFF");
		sendOkAck(q, prim);
		break;

	case DL_ENABMULTI_REQ:
	case DL_DISABMULTI_REQ:
		LogPrintf("dlpi: <- DL_%sMULTI_REQ\n",
		          prim == DL_ENABMULTI_REQ ? "ENAB" : "DISAB");
		sendOkAck(q, prim);
		break;

	default:
		/* Everything else -- multicast, promiscuous mode, physical address
		 * changes -- is a real primitive we simply have not written yet. Saying
		 * so beats silence: the log then names exactly what the stack wanted. */
		LogPrintf("dlpi: <- unhandled primitive %u\n", (unsigned)prim);
		sendErrorAck(q, prim, DL_NOTSUPPORTED, 0);
		break;
	}

	freemsg(mp);
}
