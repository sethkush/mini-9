/* os9lives -- MLME state machine; see mlme.h */

#include <string.h>

#include "mlme.h"
#include "ether.h"   /* BcmEtherAddrLen, kBcmSeqNumberMax */

/* ----------------------------------------------------- helpers -- */

static BcmMlmeResult none(void) {
	BcmMlmeResult r;
	memset(&r, 0, sizeof(r));
	return r;
}

static BcmMlmeResult act(BcmMlmeAction a) {
	BcmMlmeResult r;
	memset(&r, 0, sizeof(r));
	r.action = a;
	return r;
}

static BcmMlmeResult fail(uint16_t reason) {
	BcmMlmeResult r;
	memset(&r, 0, sizeof(r));
	r.action = kBcmMlmeActJoinFailed;
	r.reason = reason;
	return r;
}

static uint16_t nextSeq(BcmMlmeCtx *ctx) {
	uint16_t s = ctx->seq;
	ctx->seq = (uint16_t)((ctx->seq + 1) & kBcmSeqNumberMax);
	return s;
}

/* Build a probe request for the current scan channel into frameBuf. */
static void buildProbe(BcmMlmeCtx *ctx) {
	ctx->frameLen = BcmMgmtBuildProbeReq(
		ctx->frameBuf, sizeof(ctx->frameBuf),
		ctx->self, nextSeq(ctx),
		ctx->scanSsidLen > 0 ? ctx->scanSsid : NULL, ctx->scanSsidLen,
		ctx->rates, ctx->rateCount);
}

/* Build an auth request for the current target into frameBuf. */
static void buildAuth(BcmMlmeCtx *ctx) {
	ctx->frameLen = BcmMgmtBuildAuth(
		ctx->frameBuf, sizeof(ctx->frameBuf),
		ctx->self, ctx->target.bssid, nextSeq(ctx),
		ctx->authAlgo, 1);
}

void BcmMlmeSetSecurity(BcmMlmeCtx *ctx, uint16_t authAlgo,
                        const uint8_t *ie, uint8_t ieLen) {
	if (ctx == NULL) return;
	ctx->authAlgo = authAlgo;
	ctx->challengeSent = 0;
	if (ie == NULL || ieLen > sizeof(ctx->assocIe)) ieLen = 0;
	if (ieLen) memcpy(ctx->assocIe, ie, ieLen);
	ctx->assocIeLen = ieLen;
}

/* Build an assoc request for the current target into frameBuf. */
static void buildAssoc(BcmMlmeCtx *ctx) {
	uint8_t rates[kBcmMaxRates], n = 0, i, j;
	uint16_t cap = ctx->capability;

	/* Only rates both sides have. If the AP listed none we could parse, offer
	 * all of ours rather than an empty element it is bound to refuse. */
	for (i = 0; i < ctx->rateCount; i++)
		for (j = 0; j < ctx->target.rateCount; j++)
			if ((ctx->target.rates[j] & 0x7F) == ctx->rates[i]) {
				rates[n++] = ctx->rates[i];
				break;
			}
	if (n == 0) {
		memcpy(rates, ctx->rates, ctx->rateCount);
		n = ctx->rateCount;
	}

	if (ctx->target.privacy) cap |= kBcmCapPrivacy;

	ctx->frameLen = BcmMgmtBuildAssocReq(
		ctx->frameBuf, sizeof(ctx->frameBuf),
		ctx->self, ctx->target.bssid, nextSeq(ctx),
		cap, 1,
		ctx->target.ssid, ctx->target.ssidLen,
		rates, n,
		ctx->assocIeLen ? ctx->assocIe : NULL, ctx->assocIeLen);
}

/* --------------------------------------------------- lifecycle -- */

void BcmMlmeInit(BcmMlmeCtx *ctx, const uint8_t *self,
                 const uint8_t *rates, uint8_t rateCount,
                 uint16_t capability) {
	if (ctx == NULL) return;

	memset(ctx, 0, sizeof(*ctx));
	if (self != NULL)
		memcpy(ctx->self, self, kBcmEtherAddrLen);
	if (rates != NULL && rateCount > 0) {
		if (rateCount > kBcmMaxRates) rateCount = kBcmMaxRates;
		memcpy(ctx->rates, rates, rateCount);
		ctx->rateCount = rateCount;
	}
	ctx->capability = capability;
}

/* ---------------------------------------------------- scanning -- */

BcmMlmeResult BcmMlmeScanStart(BcmMlmeCtx *ctx,
                                const uint8_t *channels, uint8_t channelCount,
                                const uint8_t *ssid, uint8_t ssidLen) {
	BcmMlmeResult r;

	if (ctx == NULL || channels == NULL || channelCount == 0)
		return none();
	if (ctx->state != kBcmMlmeIdle)
		return none();
	if (channelCount > kBcmMlmeMaxChannels)
		channelCount = kBcmMlmeMaxChannels;

	BcmBssListClear(&ctx->bssList);

	memcpy(ctx->scanChannels, channels, channelCount);
	ctx->scanChannelCount = channelCount;
	ctx->scanChannelIdx = 0;

	if (ssid != NULL && ssidLen > 0 && ssidLen <= kBcmSsidMaxLen) {
		memcpy(ctx->scanSsid, ssid, ssidLen);
		ctx->scanSsidLen = ssidLen;
	} else {
		ctx->scanSsidLen = 0;
	}

	ctx->state = kBcmMlmeScanning;

	buildProbe(ctx);

	r = act(kBcmMlmeActSendProbe);
	r.channel = ctx->scanChannels[0];
	return r;
}

BcmMlmeResult BcmMlmeOnBeacon(BcmMlmeCtx *ctx, const BcmBssInfo *bss) {
	if (ctx == NULL || bss == NULL) return none();
	if (ctx->state != kBcmMlmeScanning) return none();

	BcmBssListUpdate(&ctx->bssList, bss);
	return none();
}

BcmMlmeResult BcmMlmeOnScanTimeout(BcmMlmeCtx *ctx) {
	BcmMlmeResult r;

	if (ctx == NULL) return none();
	if (ctx->state != kBcmMlmeScanning) return none();

	ctx->scanChannelIdx++;

	if (ctx->scanChannelIdx >= ctx->scanChannelCount) {
		ctx->state = kBcmMlmeIdle;
		return act(kBcmMlmeActScanDone);
	}

	buildProbe(ctx);

	r = act(kBcmMlmeActSendProbe);
	r.channel = ctx->scanChannels[ctx->scanChannelIdx];
	return r;
}

/* ----------------------------------------------------- joining -- */

BcmMlmeResult BcmMlmeJoin(BcmMlmeCtx *ctx, const uint8_t *bssid) {
	const BcmBssInfo *found;

	if (ctx == NULL || bssid == NULL) return none();
	if (ctx->state != kBcmMlmeIdle) return none();

	found = BcmBssListFind(&ctx->bssList, bssid);
	if (found == NULL) return fail(kBcmMlmeReasonNotFound);

	ctx->target = *found;
	ctx->retries = 0;
	ctx->state = kBcmMlmeAuthenticating;

	buildAuth(ctx);
	return act(kBcmMlmeActSendAuth);
}

BcmMlmeResult BcmMlmeOnAuthResp(BcmMlmeCtx *ctx, const BcmAuthInfo *auth) {
	if (ctx == NULL || auth == NULL) return none();
	if (ctx->state != kBcmMlmeAuthenticating) return none();

	if (auth->statusCode != kBcmStatusSuccess) {
		/* Apple's order: shared key first, open if the AP does not do it. */
		if (ctx->authAlgo == kBcmAuthAlgoShared &&
		    auth->statusCode == kBcmStatusAlgoUnsupported) {
			ctx->authAlgo = kBcmAuthAlgoOpen;
			ctx->retries = 0;
			buildAuth(ctx);
			return act(kBcmMlmeActSendAuth);
		}
		ctx->state = kBcmMlmeIdle;
		return fail(auth->statusCode);
	}

	/* Shared key: the challenge comes in message 2 and goes back, encrypted,
	 * in message 3; message 4 says whether our key was right. */
	if (ctx->authAlgo == kBcmAuthAlgoShared && auth->transactionSeq == 2) {
		BcmMlmeResult r;
		if (auth->challengeLen == 0) { ctx->state = kBcmMlmeIdle; return fail(kBcmStatusChallengeFailure); }
		ctx->frameLen = BcmMgmtBuildAuthChallenge(ctx->frameBuf, sizeof(ctx->frameBuf),
		                                          ctx->self, ctx->target.bssid, nextSeq(ctx),
		                                          auth->challenge, auth->challengeLen);
		ctx->challengeSent = 1;
		r = act(kBcmMlmeActSendAuth);
		r.protect = 1;
		return r;
	}
	if (auth->transactionSeq != (ctx->authAlgo == kBcmAuthAlgoShared ? 4 : 2))
		return none();

	/* Auth succeeded — move to association. */
	ctx->retries = 0;
	ctx->state = kBcmMlmeAssociating;

	buildAssoc(ctx);
	return act(kBcmMlmeActSendAssoc);
}

BcmMlmeResult BcmMlmeOnAuthTimeout(BcmMlmeCtx *ctx) {
	if (ctx == NULL) return none();
	if (ctx->state != kBcmMlmeAuthenticating) return none();

	ctx->retries++;
	if (ctx->retries >= kBcmMlmeMaxRetries) {
		ctx->state = kBcmMlmeIdle;
		/* hostapd, like many APs, says nothing to a challenge that fails to
		 * decrypt: the frame dies in its WEP code. Silence after message 3
		 * is a wrong key, which the AirPort app reports as one. */
		return fail(ctx->challengeSent ? kBcmStatusChallengeFailure
		                               : kBcmMlmeReasonTimeout);
	}

	buildAuth(ctx);
	return act(kBcmMlmeActSendAuth);
}

BcmMlmeResult BcmMlmeOnAssocResp(BcmMlmeCtx *ctx,
                                  const BcmAssocRespInfo *resp) {
	if (ctx == NULL || resp == NULL) return none();
	if (ctx->state != kBcmMlmeAssociating) return none();

	if (resp->statusCode != kBcmStatusSuccess) {
		ctx->state = kBcmMlmeIdle;
		return fail(resp->statusCode);
	}

	ctx->aid = resp->aid;
	ctx->state = kBcmMlmeAssociated;
	return act(kBcmMlmeActJoined);
}

BcmMlmeResult BcmMlmeOnAssocTimeout(BcmMlmeCtx *ctx) {
	if (ctx == NULL) return none();
	if (ctx->state != kBcmMlmeAssociating) return none();

	ctx->retries++;
	if (ctx->retries >= kBcmMlmeMaxRetries) {
		ctx->state = kBcmMlmeIdle;
		return fail(kBcmMlmeReasonTimeout);
	}

	buildAssoc(ctx);
	return act(kBcmMlmeActSendAssoc);
}

/* ------------------------------------------------ disconnection -- */

BcmMlmeResult BcmMlmeDisconnect(BcmMlmeCtx *ctx, uint16_t reasonCode) {
	BcmMlmeResult r;

	if (ctx == NULL) return none();

	ctx->state = kBcmMlmeIdle;
	ctx->aid = 0;

	r = act(kBcmMlmeActDisconnected);
	r.reason = reasonCode;
	return r;
}

void BcmMlmeStartIbss(BcmMlmeCtx *ctx, const BcmBssInfo *bss) {
	if (ctx == NULL || bss == NULL) return;
	ctx->target = *bss;
	ctx->state = kBcmMlmeAssociated;
	ctx->aid = 0;
}

/* ------------------------------------------------ query helpers -- */

BcmMlmeState BcmMlmeGetState(const BcmMlmeCtx *ctx) {
	if (ctx == NULL) return kBcmMlmeIdle;
	return ctx->state;
}

const char *BcmMlmeStateName(BcmMlmeState state) {
	switch (state) {
	case kBcmMlmeIdle:            return "idle";
	case kBcmMlmeScanning:        return "scanning";
	case kBcmMlmeAuthenticating:  return "authenticating";
	case kBcmMlmeAssociating:     return "associating";
	case kBcmMlmeAssociated:      return "associated";
	default:                      return "unknown";
	}
}
