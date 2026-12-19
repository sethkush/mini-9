/* os9lives -- MLME state machine: scan, authenticate, associate
 *
 * Pure protocol logic with no OS dependency. The driver feeds events (frame
 * received, timeout expired) and the MLME responds with actions (send this
 * frame, set this channel). The driver executes the actions using the bus and
 * ring infrastructure; the MLME never touches hardware.
 *
 * WHY IT IS A CRANK, NOT A CALLBACK
 * ----------------------------------
 * A callback-driven MLME inverts control: the state machine calls into the
 * driver, which calls into the bus, which touches hardware — and every one
 * of those calls happens on the MLME's stack, at whatever interrupt level
 * the event arrived on. That makes it impossible to test on the build host
 * and difficult to reason about on the target.
 *
 * A crank-driven MLME returns an action and lets the caller decide when and
 * how to execute it. The test feeds events and checks actions; the driver
 * feeds events and executes actions. Same code, two contexts, no callbacks.
 *
 * FRAME OWNERSHIP
 * ---------------
 * When the MLME produces an action that carries a frame (ActSendProbe,
 * ActSendAuth, ActSendAssoc), the frame lives in ctx->frameBuf and is valid
 * until the next call to any BcmMlme* function. The caller must transmit or
 * copy it before calling again — same pattern as BcmRxToEthernet's staging
 * buffer.
 *
 * SCANNING
 * --------
 * Active only. The MLME iterates a channel list; on each channel it produces
 * ActSendProbe (which implies "set channel first"). The caller is responsible
 * for arming a dwell timer; when it fires, it calls BcmMlmeOnScanTimeout.
 * Beacons and probe responses received during the dwell are fed to
 * BcmMlmeOnBeacon, which accumulates them in the BSS list.
 *
 * JOINING
 * -------
 * BcmMlmeJoin picks a BSS from the scan results and starts the auth → assoc
 * sequence. On success the MLME enters the Associated state and the caller
 * has the AID. On failure (timeout after retries, or an AP refusal) the MLME
 * returns to Idle with a reason code.
 */

#ifndef OS9LIVES_MLME_H
#define OS9LIVES_MLME_H

#include <stdint.h>

#include "mgmt.h"

/* ----------------------------------------------------------- states -- */

typedef enum BcmMlmeState {
	kBcmMlmeIdle = 0,
	kBcmMlmeScanning,
	kBcmMlmeAuthenticating,
	kBcmMlmeAssociating,
	kBcmMlmeAssociated
} BcmMlmeState;

/* ---------------------------------------------------------- actions -- */

typedef enum BcmMlmeAction {
	kBcmMlmeActNone = 0,
	kBcmMlmeActSendProbe,      /* set channel to result.channel, then TX frameBuf */
	kBcmMlmeActScanDone,       /* scan finished; results in ctx->bssList */
	kBcmMlmeActSendAuth,       /* TX frameBuf (auth request) */
	kBcmMlmeActSendAssoc,      /* TX frameBuf (assoc request) */
	kBcmMlmeActJoined,         /* association complete; AID in ctx->aid */
	kBcmMlmeActJoinFailed,     /* join failed; reason in result.reason */
	kBcmMlmeActDisconnected    /* lost association; reason in result.reason */
} BcmMlmeAction;

/* ----------------------------------------------------------- result -- */

typedef struct BcmMlmeResult {
	BcmMlmeAction action;
	uint8_t       channel;     /* for ActSendProbe */
	uint16_t      reason;      /* for ActJoinFailed / ActDisconnected */
	uint8_t       protect;     /* ActSendAuth: WEP-encrypt it (shared key, message 3) */
} BcmMlmeResult;

/* -------------------------------------------------- join fail reasons -- */

#define kBcmMlmeReasonTimeout      0xFFFF
#define kBcmMlmeReasonNotFound     0xFFFE
#define kBcmMlmeReasonBadState     0xFFFD

/* --------------------------------------------------------------- ctx -- */

#define kBcmMlmeMaxChannels    14
#define kBcmMlmeMaxRetries     3
#define kBcmMlmeFrameBufSize   256

typedef struct BcmMlmeCtx {
	BcmMlmeState state;

	/* Our identity. */
	uint8_t  self[6];
	uint8_t  rates[kBcmMaxRates];
	uint8_t  rateCount;
	uint16_t capability;

	/* Scan state. */
	BcmBssList bssList;
	uint8_t  scanChannels[kBcmMlmeMaxChannels];
	uint8_t  scanChannelCount;
	uint8_t  scanChannelIdx;
	uint8_t  scanSsid[kBcmSsidMaxLen];
	uint8_t  scanSsidLen;

	/* Join target, and what we offer it: the authentication algorithm, and
	 * the RSN or WPA element for the association request. */
	BcmBssInfo target;
	uint16_t   aid;
	uint16_t   authAlgo;
	uint8_t    challengeSent;   /* shared key: message 3 went out unanswered */
	uint8_t    assocIe[40];
	uint8_t    assocIeLen;

	/* Retry state. */
	uint8_t  retries;

	/* Sequence counter for management frames (12 bits). */
	uint16_t seq;

	/* Frame staging buffer. Valid after any Act that implies a frame. */
	uint8_t  frameBuf[kBcmMlmeFrameBufSize];
	uint32_t frameLen;
} BcmMlmeCtx;

/* -------------------------------------------------------- lifecycle -- */

/* Initialise the MLME. `self` is our MAC address. `rates` and `rateCount`
 * are the rates we support, in 500 kbps units. `capability` is our
 * capability information field (ESS, short preamble, etc.). */
void BcmMlmeInit(BcmMlmeCtx *ctx, const uint8_t *self,
                 const uint8_t *rates, uint8_t rateCount,
                 uint16_t capability);

/* --------------------------------------------------------- scanning -- */

/* Start an active scan. `channels` is the list of channels to probe;
 * `channelCount` is how many. `ssid`/`ssidLen` is the SSID to probe for,
 * or NULL/0 for a broadcast (wildcard) scan.
 *
 * Returns ActSendProbe with the first channel. The caller must:
 *   1. Set the radio to result.channel.
 *   2. Transmit ctx->frameBuf (the probe request).
 *   3. Arm a dwell timer.
 *
 * Returns ActNone if the MLME is not idle or the channel list is empty. */
BcmMlmeResult BcmMlmeScanStart(BcmMlmeCtx *ctx,
                                const uint8_t *channels, uint8_t channelCount,
                                const uint8_t *ssid, uint8_t ssidLen);

/* A beacon or probe response was received during a scan. The MLME adds it
 * to the BSS list. Always returns ActNone. */
BcmMlmeResult BcmMlmeOnBeacon(BcmMlmeCtx *ctx, const BcmBssInfo *bss);

/* The dwell timer for the current channel expired. Returns ActSendProbe
 * with the next channel, or ActScanDone if all channels are done. */
BcmMlmeResult BcmMlmeOnScanTimeout(BcmMlmeCtx *ctx);

/* ---------------------------------------------------------- joining -- */

/* Join a BSS discovered during scanning. Looks up `bssid` in the BSS list,
 * copies the target info, and starts authentication.
 *
 * Returns ActSendAuth on success. The caller must:
 *   1. Set the radio to the target's channel (ctx->target.channel).
 *   2. Transmit ctx->frameBuf (the auth request).
 *   3. Arm an auth timeout.
 *
 * Returns ActJoinFailed with reason kBcmMlmeReasonNotFound if the BSSID is
 * not in the BSS list. Returns ActNone if the MLME is not idle. */
BcmMlmeResult BcmMlmeJoin(BcmMlmeCtx *ctx, const uint8_t *bssid);

/* Before BcmMlmeJoin: open or shared key authentication (shared falls back
 * to open if the AP does not do it), and the security element, or none. */
void BcmMlmeSetSecurity(BcmMlmeCtx *ctx, uint16_t authAlgo,
                        const uint8_t *ie, uint8_t ieLen);

/* An authentication response was received.
 * On success → ActSendAssoc. On failure → ActJoinFailed. */
BcmMlmeResult BcmMlmeOnAuthResp(BcmMlmeCtx *ctx, const BcmAuthInfo *auth);

/* The auth timer expired. Retries if under the limit, otherwise
 * → ActJoinFailed with kBcmMlmeReasonTimeout. */
BcmMlmeResult BcmMlmeOnAuthTimeout(BcmMlmeCtx *ctx);

/* An association response was received.
 * On success → ActJoined. On failure → ActJoinFailed. */
BcmMlmeResult BcmMlmeOnAssocResp(BcmMlmeCtx *ctx,
                                  const BcmAssocRespInfo *resp);

/* The assoc timer expired. Retries or → ActJoinFailed. */
BcmMlmeResult BcmMlmeOnAssocTimeout(BcmMlmeCtx *ctx);

/* ---------------------------------------------------- disconnection -- */

/* A deauth or disassoc frame was received, or the user requested disconnect.
 * Returns ActDisconnected. */
BcmMlmeResult BcmMlmeDisconnect(BcmMlmeCtx *ctx, uint16_t reasonCode);

/* An IBSS: no authentication or association, so straight to "associated"
 * with `bss` as the target, whether we started it or found it. */
void BcmMlmeStartIbss(BcmMlmeCtx *ctx, const BcmBssInfo *bss);

/* --------------------------------------------------- query helpers -- */

BcmMlmeState BcmMlmeGetState(const BcmMlmeCtx *ctx);
const char  *BcmMlmeStateName(BcmMlmeState state);

#endif /* OS9LIVES_MLME_H */
