/* os9lives -- EAPOL 4-way handshake for WPA2-PSK
 *
 * After the MLME associates with a WPA2 AP, the 4-way handshake runs over
 * the data path (EtherType 0x888E) to derive per-session encryption keys.
 *
 * The handshake is crank-driven like the MLME: the caller feeds EAPOL frames
 * in, and the state machine produces frames to send and keys to install.
 *
 * THE FOUR MESSAGES
 * -----------------
 *   Msg 1 (AP → us):  ANonce
 *   Msg 2 (us → AP):  SNonce + MIC(KCK, msg2)
 *   Msg 3 (AP → us):  GTK(encrypted with KEK) + MIC(KCK, msg3)
 *   Msg 4 (us → AP):  MIC(KCK, msg4)
 *
 * After message 3 is verified and message 4 is sent, the pairwise key (TK)
 * is ready for CCMP.
 *
 * No dynamic allocation, no OS dependency.
 *
 * Sources: IEEE 802.11i-2004, IEEE 802.1X-2004 (EAPOL frame format).
 */

#ifndef OS9LIVES_EAPOL_H
#define OS9LIVES_EAPOL_H

#include <stdint.h>

#include "aes.h"

/* EtherType for EAPOL frames. */
#define kEapolEtherType   0x888E

/* EAPOL packet types. */
#define kEapolTypePacket   0
#define kEapolTypeStart    1
#define kEapolTypeLogoff   2
#define kEapolTypeKey      3

/* EAPOL-Key descriptor types: RSN (WPA2), and WPA's own. */
#define kEapolKeyTypeRsn   2
#define kEapolKeyTypeWpa   254

/* EAPOL-Key info flags (big-endian in the frame). */
#define kEapolKeyInfoDescVersion  0x0007
#define kEapolKeyInfoPairwise     0x0008
#define kEapolKeyInfoInstall      0x0040
#define kEapolKeyInfoAck          0x0080
#define kEapolKeyInfoMic          0x0100
#define kEapolKeyInfoSecure       0x0200
#define kEapolKeyInfoKeyIndex     0x0030  /* WPA: the group key's ID */
#define kEapolKeyInfoError        0x0400
#define kEapolKeyInfoRequest      0x0800
#define kEapolKeyInfoEncKeyData   0x1000

/* Descriptor versions: 1 = HMAC-MD5 MIC and RC4 key data (TKIP pairwise),
 * 2 = HMAC-SHA1 MIC and AES key wrap (CCMP pairwise). */
#define kEapolDescVersionRc4Md5   1
#define kEapolDescVersionAesCcmp  2

/* Frame sizes. */
#define kEapolHdrLen          4    /* version 1, type 1, body_length 2 */
#define kEapolKeyHdrLen       95   /* fixed part of EAPOL-Key body */
#define kEapolNonceLen        32
#define kEapolMicLen          16   /* for AES-CCMP descriptor version */
#define kPmkLen               32
#define kPtkLen               64   /* KCK 16 + KEK 16 + TK 16, or TK 32 for TKIP */
#define kKckLen               16
#define kKekLen               16
#define kTkLen                16

/* --------------------------------------------------------- state -- */

typedef enum EapolState {
	kEapolIdle = 0,
	kEapolWaitMsg1,      /* associated, waiting for AP's first message */
	kEapolWaitMsg3,      /* sent msg2, waiting for msg3 */
	kEapolDone,          /* handshake complete, keys installed */
	kEapolFailed
} EapolState;

typedef enum EapolAction {
	kEapolActNone = 0,
	kEapolActSendMsg2,   /* frameBuf contains msg2 to transmit */
	kEapolActSendMsg4,   /* frameBuf contains msg4 to transmit */
	kEapolActKeysReady,  /* TK is ready for CCMP; also sends msg4 */
	kEapolActGtkRekey,   /* new GTK ready; frameBuf has group msg2 to send */
	kEapolActSendReport, /* frameBuf has a MIC failure report to send */
	kEapolActFailed      /* handshake failed */
} EapolAction;

typedef struct EapolResult {
	EapolAction action;
	uint16_t    reason;
} EapolResult;

#define kEapolReasonMicFail    1
#define kEapolReasonBadMsg     2
#define kEapolReasonTimeout    3
#define kEapolReasonReplay     4

/* Maximum frame buffer for EAPOL-Key messages we build. */
#define kEapolFrameBufSize   256
#define kGtkMaxLen           32
#define kEapolRsnIeMax       40

typedef struct EapolCtx {
	EapolState state;

	/* What the AP and we agreed at association (EapolConfigure). */
	uint8_t  descType;         /* kEapolKeyTypeRsn or kEapolKeyTypeWpa */
	uint8_t  descVersion;      /* 1 with a TKIP pairwise key, else 2 */
	uint8_t  ptkLen;           /* 48, or 64 for TKIP */
	uint8_t  gtkRsc[8];        /* the group key's starting counter, LE */
	uint8_t  requestCounter[8];/* ours, for MIC failure reports */

	/* Our identity. */
	uint8_t  selfAddr[6];
	uint8_t  apAddr[6];

	/* PMK: either provided directly or derived from passphrase via PBKDF2. */
	uint8_t  pmk[kPmkLen];
	int      havePmk;

	/* Nonces. */
	uint8_t  anonce[kEapolNonceLen];
	uint8_t  snonce[kEapolNonceLen];

	/* Derived keys. */
	uint8_t  ptk[kPtkLen];     /* KCK || KEK || TK */
	int      havePtk;

	/* Group Transient Key, extracted from msg3's encrypted key data. */
	uint8_t  gtk[kGtkMaxLen];
	uint8_t  gtkLen;
	uint8_t  gtkIndex;         /* key ID (0-3) from the RSN KDE */
	int      haveGtk;

	/* Highest replay counter seen in a frame whose MIC VERIFIED. Message 1
	 * has no MIC, so its counter is echoed in message 2 and never stored:
	 * otherwise one forged message 1 with a huge counter locks the AP out. */
	uint8_t  replayCounter[8];
	int      haveReplay;

	/* Our RSN IE, tag and length included; message 2 must repeat the one the
	 * association request carried. */
	uint8_t  rsnIe[kEapolRsnIeMax];
	uint8_t  rsnIeLen;

	/* A fresh nonce for the next rekey, kept apart from the live one so that a
	 * forged message 1 cannot disturb a working connection. */
	uint8_t  nextSnonce[kEapolNonceLen];
	int      haveNextSnonce;

	/* Frame staging buffer. */
	uint8_t  frameBuf[kEapolFrameBufSize];
	uint32_t frameLen;
} EapolCtx;

/* Access the three PTK components. */
#define EapolKck(ctx) ((ctx)->ptk)
#define EapolKek(ctx) ((ctx)->ptk + kKckLen)
#define EapolTk(ctx)  ((ctx)->ptk + kKckLen + kKekLen)

/* Access the GTK after a successful handshake. */
#define EapolGtk(ctx)      ((ctx)->gtk)
#define EapolGtkLen(ctx)   ((ctx)->gtkLen)
#define EapolGtkIndex(ctx) ((ctx)->gtkIndex)

/* ---------------------------------------------------- lifecycle -- */

/* Initialise. `selfAddr` and `apAddr` are the station and AP MAC addresses.
 * `pmk` is the 32-byte Pairwise Master Key. `snonce` is our 32-byte nonce
 * (the caller must provide random bytes — this module has no RNG). */
void EapolInit(EapolCtx *ctx, const uint8_t selfAddr[6],
               const uint8_t apAddr[6], const uint8_t pmk[kPmkLen],
               const uint8_t snonce[kEapolNonceLen]);

void EapolSetRsnIe(EapolCtx *ctx, const uint8_t *ie, uint8_t len);

/* WPA (descriptor 254) or RSN, and whether the pairwise cipher is TKIP.
 * After EapolInit; the default is RSN with CCMP. */
void EapolConfigure(EapolCtx *ctx, int wpa1, int pairwiseTkip);

/* TKIP countermeasures: a MIC failure report to the AP, in frameBuf.
 * Returns kEapolActSendReport, or None before the keys are up. */
EapolResult EapolMicFailure(EapolCtx *ctx, int pairwise);

/* Supply the SNonce a rekey will use. Until then the old one is reused. */
void EapolSetNextSnonce(EapolCtx *ctx, const uint8_t snonce[kEapolNonceLen]);

/* Start the handshake (after MLME association). Moves to WaitMsg1. */
void EapolStart(EapolCtx *ctx);

/* Feed an EAPOL-Key frame received from the AP.
 * `frame` is the Ethernet payload starting at the EAPOL header (version byte).
 * Returns the action to take. */
EapolResult EapolOnFrame(EapolCtx *ctx, const uint8_t *frame, uint32_t frameLen);

/* Query. */
EapolState EapolGetState(const EapolCtx *ctx);
const char *EapolStateName(EapolState state);

#endif /* OS9LIVES_EAPOL_H */
