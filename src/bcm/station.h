/* os9lives -- the station: everything between the protocol modules and the card
 *
 * mlme.c, eapol.c, wpa.c and ether.c are each a crank that knows one protocol.
 * Something has to turn them in the right order: tune before transmitting, put
 * a MAC header on an EAPOL reply, send message 4 BEFORE switching encryption on,
 * judge a received frame by the Protected bit it ARRIVED with. That used to live
 * in src/ndrv/main.c and interrupt.c, where no host test could reach it, and it
 * was wrong in every one of those places while every module test passed.
 *
 * So it lives here, with the card and the OS behind BcmStaOps. test/test_station.c
 * drives it against a simulated access point that speaks real frames.
 *
 * LEVELS. BcmStaRxData runs at secondary interrupt level. Everything else must be
 * mutually exclusive: deferred task level, or a control call wrapped so that a
 * deferred task cannot interleave (see HandleControl in main.c).
 */

#ifndef OS9LIVES_STATION_H
#define OS9LIVES_STATION_H

#include <stdint.h>

#include "beaconmon.h"
#include "bssage.h"
#include "eapol.h"
#include "ether.h"
#include "mgmt.h"
#include "mlme.h"
#include "nonce.h"
#include "ratectl.h"
#include "wpa.h"

typedef enum BcmStaTimer {
	kBcmStaTimerDwell = 0,   /* scan: time on one channel */
	kBcmStaTimerJoin,        /* auth/assoc response overdue */
	kBcmStaTimerEapol,       /* 4-way handshake overdue */
	kBcmStaTimerBeacon,      /* beacon watchdog tick */
	kBcmStaTimerMicFail,     /* TKIP: a MIC failure in the last minute */
	kBcmStaTimerTkipBlock,   /* TKIP: countermeasures, no TKIP for a minute */
	kBcmStaTimerAp,          /* access point: once a second, age the clients */
	kBcmStaTimerAuto,        /* auto-join: time for the next scan */
	kBcmStaTimerBgScan,      /* scanning while associated: the next step */
	kBcmStaTimerCount
} BcmStaTimer;

#define kBcmStaDwellMs    150
#define kBcmStaJoinMs     300
#define kBcmStaEapolMs    10000
#define kBcmStaBeaconMs   100
#define kBcmStaBeaconMiss 30     /* 3 seconds: one second of fading is normal */
#define kBcmStaMicFailMs  60000  /* IEEE 802.11 8.3.2.4: two in 60 s, then 60 s off */

/* Access point (Software Base Station). */
#define kBcmApMaxClients  16
#define kBcmApIdleSec     300     /* unheard this long: gone */
#define kBcmApTickMs      1000

typedef struct BcmApClient {
	uint8_t  mac[6];
	uint8_t  state;          /* 0 free, 1 authenticated, 2 associated */
	uint8_t  challengeOut;   /* shared key: message 2 sent, message 3 due */
	uint16_t idle;           /* seconds since last heard */
	uint16_t lastSeqCtl;     /* duplicate detection: the last data frame's */
	uint8_t  haveSeq;        /* sequence control, once there is one */
	uint8_t  challenge[128];
} BcmApClient;

/* Everything the station needs from outside. Every hook may be NULL. */
typedef struct BcmStaOps {
	void *ctx;
	/* Queue a complete 802.11 frame. Copies it. Returns 1 if queued. */
	int  (*tx)(void *ctx, const uint8_t *frame, uint32_t len,
	           uint8_t rate, uint8_t fallback);
	void (*setChannel)(void *ctx, uint8_t channel);
	/* Program the card's BSSID filter. All zeros when not joined. */
	void (*setBssid)(void *ctx, const uint8_t *bssid);
	/* One-shot. Re-arming replaces. ms == 0 cancels. */
	void (*timer)(void *ctx, BcmStaTimer t, uint32_t ms);
	/* The data path opened or closed. Open means usable, not just associated. */
	void (*link)(void *ctx, int up);
	/* A few bytes that differ between calls; stirred into the nonce PRNG. */
	uint32_t (*entropy)(void *ctx);
	void (*log)(void *ctx, const char *fmt, ...);
	/* IBSS: send this beacon every `intervalTu` (frame NULL: stop, back to
	 * infrastructure mode). The card sends it; the frame excludes the FCS. */
	void (*beacon)(void *ctx, const uint8_t *frame, uint32_t len, uint16_t intervalTu);
	/* Frames still in the card's transmit ring (NULL: assume none). The
	 * background scan waits for zero before it changes channel. */
	uint32_t (*txPending)(void *ctx);
} BcmStaOps;

typedef enum BcmStaJoinResult {
	kBcmStaJoinStarted = 0,
	kBcmStaJoinBusy,
	kBcmStaJoinNotFound,
	kBcmStaJoinUnsupported,   /* WEP, WPA1, TKIP, 802.1X, or PMF required */
	kBcmStaJoinNoPmk,         /* WPA without a PMK, or WEP without a key */
	kBcmStaJoinBlocked        /* TKIP countermeasures are on */
} BcmStaJoinResult;

typedef struct BcmStation {
	BcmStaOps    ops;
	BcmMlmeCtx   mlme;
	EapolCtx     eapol;
	BcmWpaCtx    wpa;
	BcmEtherCtx  ether;
	RateCtlCtx   rateCtl;
	BeaconMonCtx beaconMon;
	NonceCtx     nonce;
	BssAgeCtx    bssAge;
	uint32_t     scanTick;

	/* Scanning while associated (BcmStaBgScan): one channel at a time, home
	 * in between, the AP told we are dozing while we are away. txHold says
	 * the data path must not transmit now -- the driver answers busy and
	 * the frames wait on their stream. */
	uint8_t      bgChannels[14];
	uint8_t      bgCount, bgIdx, bgPhase, bgHome, bgWait;
	uint8_t      txHold;
	uint32_t     bgScans, bgDone;

	uint8_t  pmk[32];
	int      havePmk;
	int      secure;      /* the joined BSS is protected: cleartext is suspect */
	int      useEapol;    /* WPA/WPA2: keys from the 4-way handshake */
	BcmSecChoice sec;     /* what we offered the AP we are joining */
	WepKey   wepKeys[4];
	uint8_t  wepTx;
	uint8_t  wepShared;   /* try shared key authentication first, as Apple did */
	int      haveWep;
	int      micFailRecent, tkipBlocked;

	/* Access point mode: we are the BSS, BSSID = our address. */
	int      ap;
	uint8_t  apSsid[32], apSsidLen, apChannel;
	BcmApClient apClients[kBcmApMaxClients];
	uint32_t apRelayed, apClass3;

	/* Auto-join (BcmStaAutoJoin): scan, join the strongest BSS with this
	 * SSID, scan again after a pause if it is not there or the join fails. */
	uint8_t  autoSsid[32], autoSsidLen, autoTries;
	uint8_t  autoChannels[16], autoChanCount;
	uint8_t  autoKeep;    /* reconnecting: never give up, just slow down */
	/* The network we are on, once it is up: if the link is lost (the AP
	 * went quiet or sent us away), auto-join looks for it again -- the
	 * same AP or another with its name, whichever is strongest. Cleared
	 * by our own disconnect, or a join to another network. */
	uint8_t  roamSsid[32], roamSsidLen;
	uint8_t  roamSecKind; /* its security (BcmSecKind): only that is rejoined */
	uint32_t reconnects;
	/* Roaming: while the AP we are on is weak, a background scan every
	 * kBcmStaRoamCheckMs; an AP with the same name kBcmStaRoamMarginDb
	 * stronger, heard since the scan began, gets us. */
	uint16_t roamTicks;
	uint8_t  roamScan;
	uint32_t roamMark, roams;
	int      ready;       /* data may flow */
	uint8_t  channel;     /* what the radio was last tuned to */
	int      ibss;        /* in a computer-to-computer network (IBSS) */
	uint8_t  beaconFrame[128];

	/* Built here, not on the stack: these run at deferred task level. */
	uint8_t  txFrame[2048];

	uint32_t rxNotJoined, rxForeign, rxCleartext, rxDecryptFailed, rxAdmitted;
	uint32_t rxDuplicate;    /* retransmissions of a frame already taken */
	uint8_t  dupTa[6];       /* station side: the last sender, and its last */
	uint16_t dupSeqCtl;      /* unicast data frame's sequence control */
	uint8_t  dupValid;
	uint32_t rxDecryptOk;     /* protected frames that decrypted: WEP's key test */
	uint32_t rxMichael;
	uint16_t lastFailStatus;  /* status of the last failed join (auth/assoc), 0 none */
	uint16_t lastDropReason;  /* reason of the last disconnection, 0 none */
	uint32_t txNotReady, txFailed;
} BcmStation;

void BcmStaInit(BcmStation *sta, const BcmStaOps *ops, const uint8_t self[6]);

/* NULL clears it. */
void BcmStaSetPmk(BcmStation *sta, const uint8_t *pmk);

/* WEP's four default keys (len 0 unset), the one to send with, and whether
 * to try shared key authentication first. NULL clears them. */
void BcmStaSetWep(BcmStation *sta, const WepKey *keys, uint8_t txIndex, int shared);

int  BcmStaScan(BcmStation *sta, const uint8_t *channels, uint8_t count,
                const uint8_t *ssid, uint8_t ssidLen);
void BcmStaScanAbort(BcmStation *sta);
/* A scan or join the user asked for takes precedence over auto-join's own:
 * Yield stops an auto-join scan in progress (auto-join carries on later);
 * Preempt ends auto-join altogether, and a join it has under way. */
void BcmStaYield(BcmStation *sta);
void BcmStaPreempt(BcmStation *sta);
/* Scan the given channels while staying associated; 0 if not now (not
 * joined, not ready, an access point or IBSS, or one already running).
 * bgPhase is non-zero until it finishes; results merge into the BSS list. */
int  BcmStaBgScan(BcmStation *sta, const uint8_t *channels, uint8_t count);
BcmStaJoinResult BcmStaJoin(BcmStation *sta, const uint8_t bssid[6]);

/* Join a network by name with no one deciding in between: scan, join the
 * strongest BSS that has this SSID, and if it is missing or the join fails,
 * scan again after kBcmStaAutoPauseMs -- `tries` scans at most. All of it runs
 * from frames and timers, so it finishes even while an application holds the
 * Mac in a synchronous call (at startup: one waiting for DHCP, which only the
 * link coming up can answer). Set the key first. Ends when the link is ready,
 * on BcmStaDisconnect, or when the network needs a key we lack. */
#define kBcmStaAutoPauseMs 3000
#define kBcmStaRoamWeakDbm  (-70)
#define kBcmStaRoamMarginDb 8
#define kBcmStaRoamCheckMs  30000
int  BcmStaAutoJoin(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                    const uint8_t *channels, uint8_t count, uint8_t tries);

/* Start a computer-to-computer network (open IBSS) called `ssid` on
 * `channel`, from idle. Returns 1 when it is up. */
/* Be an access point: open, or WEP (`wep` NULL for open) with open and
 * shared key authentication both accepted. Only from idle. Returns 1. */
int  BcmStaStartAp(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                   uint8_t channel, const WepKey *wep);
/* Deauthenticate everyone and stop beaconing. */
void BcmStaStopAp(BcmStation *sta);
/* Associated clients. */
int  BcmStaApClientCount(const BcmStation *sta);

/* wep: protect it with the keys from BcmStaSetWep (0 if there are none). */
int  BcmStaStartIbss(BcmStation *sta, const uint8_t *ssid, uint8_t ssidLen,
                     uint8_t channel, int wep);
void BcmStaDisconnect(BcmStation *sta);

/* Events. `jssi` is the receive header's signal figure, 0 if unknown. */
void BcmStaOnMgmt(BcmStation *sta, const uint8_t *frame, uint32_t len,
                  uint8_t jssi);
void BcmStaOnEapol(BcmStation *sta, const uint8_t *eth, uint32_t len);
void BcmStaOnTimer(BcmStation *sta, BcmStaTimer t);

/* Encapsulate, encrypt and queue one Ethernet frame from the stack. */
int  BcmStaSendEthernet(BcmStation *sta, const uint8_t *eth, uint32_t len);

/* Decide whether one received 802.11 data frame may go any further.
 *
 * Returns 1 and points *out at a cleartext 802.11 frame: either the input
 * itself or `work`, which must not be the buffer the result is then converted
 * into. Returns 0 for a frame to discard, having counted why. */
int  BcmStaRxData(BcmStation *sta, const uint8_t *frame, uint32_t len,
                  uint8_t *work, uint32_t workCap,
                  const uint8_t **out, uint32_t *outLen);

/* SSIDs are arbitrary bytes with no terminator; this makes one printable. */
const char *BcmStaSsidText(const uint8_t *ssid, uint8_t len, char out[33]);

#endif /* OS9LIVES_STATION_H */
