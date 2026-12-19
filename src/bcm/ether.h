/* os9lives -- 802.11 <-> Ethernet translation
 *
 * The DLPI provider tells Open Transport we are DL_ETHER, because that is the
 * only reason an 802.11 card can carry TCP/IP and AppleTalk on a system that
 * has never heard of 802.11. This file is the price of that claim: everything
 * above us speaks 14-byte Ethernet headers, the radio speaks 24-byte 802.11
 * headers with an 8-byte LLC/SNAP shim, and something has to convert.
 *
 * It is pure arithmetic over byte buffers -- no bus, no OS, no allocation --
 * which is deliberate, because every rule below is a rule that produces
 * *plausible* output when broken. A frame with the wrong SNAP OUI is a
 * perfectly well-formed frame that the peer silently discards.
 *
 * The three traps, in the order they will bite
 * -------------------------------------------
 * 1. BYTE ORDER IS NOT UNIFORM WITHIN ONE FRAME. The 802.11 MAC header's
 *    numeric fields -- frame control, duration, sequence control -- are
 *    LITTLE-endian. The Ethernet type inside the SNAP header is BIG-endian, as
 *    is everything above it. On a G4 the compiler will not warn about either.
 *    Both are written byte-by-byte here so that the intent is on the page and
 *    the code is host-testable on a little-endian build machine.
 *
 * 2. THE BRIDGE-TUNNEL EXCEPTION, which matters more on this machine than on
 *    any other. RFC 1042 encapsulation puts SNAP OUI 00:00:00 in front of the
 *    Ethernet type. But two protocols must instead use OUI 00:00:F8, the
 *    802.1H "bridge tunnel": AppleTalk AARP (0x80F3) and IPX (0x8137). Getting
 *    this wrong on a Mac is not an edge case -- it is the difference between
 *    AppleTalk working and AppleTalk being invisible while TCP/IP is fine, and
 *    a bug in that shape would be blamed on anything but the SNAP header. The
 *    reason for the exception is historical and worth knowing: those two
 *    protocols already used 802.2 LLC on Ethernet, so a distinct OUI is needed
 *    to tell "was encapsulated" from "was already LLC".
 *
 * 3. A TYPE FIELD BELOW 0x0600 IS A LENGTH, NOT A TYPE. Ethernet II and IEEE
 *    802.3 share a wire format and are told apart by that threshold. A frame
 *    that arrives with a length there is already carrying LLC, so wrapping it
 *    in another LLC/SNAP header would nest one inside the other. Passed
 *    through instead.
 *
 * What this does not do
 * --------------------
 * No fragmentation and no reassembly: a fragmented frame is refused, not
 * dropped silently, and 802.11 fragmentation is off by default on every AP
 * this driver will meet. No 4-address WDS. No A-MSDU deaggregation -- the
 * receive header has a bit for it (kBcmRxMacAmsdu) and this refuses those
 * frames rather than reading the first subframe and calling it the whole
 * thing.
 *
 * Sources: IEEE 802.11-2007 clause 7.1.3 for the MAC header and clause 7.2.2
 * for the address mapping; RFC 1042 for the SNAP encapsulation; IEEE 802.1H
 * for the bridge-tunnel OUI. The address-mapping table below is the part most
 * often gotten backwards, so it is written out in full.
 */

#ifndef OS9LIVES_ETHER_H
#define OS9LIVES_ETHER_H

#include <stdint.h>

#define kBcmEtherAddrLen 6
#define kBcmEtherHdrLen  14   /* dst 6 + src 6 + type 2 */

/* 802.11 MAC header, three-address form. Frame control 2, duration 2, three
 * addresses, sequence control 2. A fourth address exists only for WDS, which
 * this driver refuses. */
#define kBcmWlanHdrLen   24

/* LLC/SNAP: DSAP 0xAA, SSAP 0xAA, control 0x03, then a 3-byte OUI and the
 * 2-byte Ethernet type. */
#define kBcmSnapHdrLen   8

/* QoS data frames carry two extra bytes between the sequence control and the
 * payload. An 802.11e-capable AP can send these to any station, so they are
 * handled rather than refused -- refusing would present as "works on the old
 * router, not the new one". */
#define kBcmQosCtlLen    2

/* The worst-case overhead a transmit buffer must have room for beyond the
 * payload the stack handed down. */
#define kBcmWlanEncapMax (kBcmWlanHdrLen + kBcmQosCtlLen + kBcmSnapHdrLen)

/* Below this, the Ethernet type/length field is a LENGTH -- see trap 3. */
#define kBcmEtherMinType 0x0600

#define kBcmEtherTypeAarp 0x80F3   /* AppleTalk ARP: bridge-tunnel OUI */
#define kBcmEtherTypeIpx  0x8137   /* IPX over Ethernet II: bridge-tunnel OUI */

/* ---------------------------------------------------- frame control ---- */

#define kBcmFcVersionMask  0x0003
#define kBcmFcTypeMask     0x000C
#define kBcmFcSubtypeMask  0x00F0
#define kBcmFcSubtypeShift 4

#define kBcmFcTypeMgmt     0x0000
#define kBcmFcTypeCtl      0x0004
#define kBcmFcTypeData     0x0008

/* Subtype bit 3 (0x08 within the subtype field) marks a QoS data frame. */
#define kBcmFcSubtypeData     0x0
#define kBcmFcSubtypeQosData  0x8

#define kBcmFcToDs         0x0100
#define kBcmFcFromDs       0x0200
#define kBcmFcMoreFrags    0x0400
#define kBcmFcRetry        0x0800
#define kBcmFcPwrMgmt      0x1000
#define kBcmFcMoreData     0x2000
#define kBcmFcProtected    0x4000
#define kBcmFcOrder        0x8000

/* Sequence control: 4 bits of fragment number, 12 of sequence number. */
#define kBcmSeqFragMask    0x000F
#define kBcmSeqNumberShift 4
#define kBcmSeqNumberMax   0x0FFF

/* ------------------------------------------------------------ context ---- */

/* Who we are, which is all the state a converter needs.
 *
 * `seq` is advanced by BcmEtherToWlan. Software sequence numbering is used
 * rather than the microcode's (kBcmTxCtlHwSeqNum) because OpenFWWF's handling
 * of it is not something this project has verified, and a sequence number the
 * driver assigns is a sequence number the driver can see in a log.
 */
typedef struct BcmEtherCtx {
	uint8_t  self[kBcmEtherAddrLen];
	uint8_t  bssid[kBcmEtherAddrLen];
	uint16_t seq;         /* next sequence number, masked to 12 bits */
	int      protect;     /* set the Protected bit: a key is installed */
	int      adhoc;       /* IBSS: no distribution system, so no ToDS/FromDS */
	int      ap;          /* we are the access point: FromDS, addr2 = BSSID = us */
} BcmEtherCtx;

/* Why an address cannot be a station address, or kBcmAddrOk if it can.
 *
 * Separated from the SPROM decoder on purpose: "did we read the SPROM right"
 * and "is this a usable address" are different questions, and only the second
 * one has a decidable answer. A card whose SPROM offset we got wrong usually
 * produces an address that fails one of these tests, so this is also the
 * cheapest available check on the decode itself. */
typedef enum BcmAddrVerdict {
	kBcmAddrOk = 0,
	kBcmAddrAllZeros,    /* unprogrammed, or a field that is not the address */
	kBcmAddrAllOnes,     /* blank flash reads this way */
	kBcmAddrMulticast    /* group bit set: never valid as a station address */
} BcmAddrVerdict;

BcmAddrVerdict BcmEtherCheckStationAddr(const uint8_t *mac);
const char *BcmAddrVerdictName(BcmAddrVerdict v);

typedef enum BcmEtherResult {
	kBcmEtherOk = 0,
	kBcmEtherTooShort,      /* not even a header's worth */
	kBcmEtherNoRoom,        /* the output buffer is too small */
	kBcmEtherNotData,       /* management or control frame */
	kBcmEtherBadVersion,    /* protocol version other than 0 */
	kBcmEtherFragmented,    /* more-frags set, or a non-zero fragment number */
	kBcmEtherWrongDirection,/* four-address WDS, or a frame headed for the AP */
	kBcmEtherOwnFrame,      /* our own broadcast, sent back to us by the AP */
	kBcmEtherAmsdu,         /* aggregated: not deaggregated here */
	kBcmEtherBadSnap,       /* LLC present but not a form we can map back */
	kBcmEtherResultCount    /* not a result: the size of a histogram over them */
} BcmEtherResult;

const char *BcmEtherResultName(BcmEtherResult r);

/* ------------------------------------------------------------ helpers ---- */

/* Read and write the two byte orders explicitly. Named rather than inlined at
 * each use because trap 1 above is a naming problem as much as anything: the
 * bug is always "the right value, the wrong end first". */
uint16_t BcmGetBe16(const uint8_t *p);
uint16_t BcmGetLe16(const uint8_t *p);
void     BcmPutBe16(uint8_t *p, uint16_t v);
void     BcmPutLe16(uint8_t *p, uint16_t v);

/* Which SNAP OUI an Ethernet type must be encapsulated with. Returns 1 for the
 * 802.1H bridge tunnel (00:00:F8) and 0 for RFC 1042 (00:00:00). */
int BcmEtherNeedsBridgeTunnel(uint16_t etherType);

/* ------------------------------------------------------- transmit side ---- */

/* Convert one Ethernet frame into an 802.11 data frame ready for the radio.
 *
 * `eth` is a complete Ethernet frame including its 14-byte header. `out`
 * receives the 802.11 MAC header, the LLC/SNAP shim where one is called for,
 * and the payload. `*outLen` is set to the total on success.
 *
 * The source address in the caller's header is IGNORED and replaced with
 * ctx->self. That is not a liberty: addr2 is the transmitter address, the AP
 * validates it against the station it associated, and a frame claiming any
 * other source is dropped by the AP with no error visible here.
 *
 * Advances ctx->seq on success only, so a refused frame does not leave a gap
 * in the sequence space.
 */
BcmEtherResult BcmEtherToWlan(BcmEtherCtx *ctx,
                              const uint8_t *eth, uint32_t ethLen,
                              uint8_t *out, uint32_t outCap,
                              uint32_t *outLen);

/* -------------------------------------------------------- receive side ---- */

/* Convert one received 802.11 data frame into an Ethernet frame.
 *
 * `wlan` is the frame as BcmRxHarvest reports it: starting at the MAC header,
 * with the trailing FCS already excluded (BcmParseRxHeader subtracts it, so
 * this does not have to guess whether it is there).
 *
 * Refuses anything it cannot map faithfully rather than producing a frame that
 * looks valid. Each refusal has its own result code because during bring-up
 * the distribution of refusals is the diagnosis: all-kBcmEtherNotData means we
 * are seeing beacons and nothing else, which is a different problem from
 * all-kBcmEtherBadSnap.
 */
BcmEtherResult BcmWlanToEther(const BcmEtherCtx *ctx,
                              const uint8_t *wlan, uint32_t wlanLen,
                              uint8_t *out, uint32_t outCap,
                              uint32_t *outLen);

#endif /* OS9LIVES_ETHER_H */
