/* os9lives -- beacon loss detection; see beaconmon.h */

#include <stddef.h>
#include <string.h>

#include "beaconmon.h"

void BeaconMonInit(BeaconMonCtx *ctx, uint16_t threshold) {
	if (ctx == NULL) return;
	memset(ctx, 0, sizeof(*ctx));
	ctx->threshold = threshold > 0 ? threshold : 1;
}

void BeaconMonReset(BeaconMonCtx *ctx) {
	if (ctx == NULL) return;
	ctx->missCount = 0;
	ctx->lost = 0;
	ctx->active = 1;
}

void BeaconMonStop(BeaconMonCtx *ctx) {
	if (ctx == NULL) return;
	ctx->active = 0;
	ctx->missCount = 0;
	ctx->lost = 0;
}

void BeaconMonBeaconReceived(BeaconMonCtx *ctx) {
	if (ctx == NULL || !ctx->active) return;
	ctx->missCount = 0;
	ctx->lost = 0;
	ctx->beaconsRx++;
}

int BeaconMonTick(BeaconMonCtx *ctx) {
	if (ctx == NULL || !ctx->active) return 1;

	ctx->missCount++;
	if (ctx->missCount >= ctx->threshold) {
		if (!ctx->lost) {
			ctx->lost = 1;
			ctx->lossEvents++;
		}
		return 0;
	}
	return 1;
}

void BeaconMonBeaconReceivedWithRssi(BeaconMonCtx *ctx, uint8_t jssi) {
	if (ctx == NULL || !ctx->active) return;
	BeaconMonBeaconReceived(ctx);

	ctx->rssiLast = jssi;
	if (!ctx->rssiValid) {
		ctx->rssiAvg = (uint32_t)jssi << 8;
		ctx->rssiMin = jssi;
		ctx->rssiMax = jssi;
		ctx->rssiValid = 1;
	} else {
		/* EMA with alpha = 1/8: avg = avg * 7/8 + sample * 1/8.
		 * In Q8: avg = avg - avg/8 + (sample << 8)/8. */
		ctx->rssiAvg = ctx->rssiAvg - (ctx->rssiAvg >> 3) +
		               ((uint32_t)jssi << 5);
		if (jssi < ctx->rssiMin) ctx->rssiMin = jssi;
		if (jssi > ctx->rssiMax) ctx->rssiMax = jssi;
	}
}

uint8_t BeaconMonRssiAvg(const BeaconMonCtx *ctx) {
	if (ctx == NULL || !ctx->rssiValid) return 0;
	return (uint8_t)(ctx->rssiAvg >> 8);
}

int BeaconMonIsLost(const BeaconMonCtx *ctx) {
	if (ctx == NULL) return 0;
	return ctx->lost;
}
