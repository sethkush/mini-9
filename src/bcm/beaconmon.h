/* os9lives -- beacon loss detection
 *
 * Tracks whether beacons from the associated BSS are arriving. The driver
 * calls BeaconMonTick at regular intervals (typically once per beacon
 * interval, ~100ms). If no beacon has been received for `threshold`
 * consecutive ticks, the monitor declares beacon loss.
 *
 * Beacon loss is the primary signal that the AP has gone away or the radio
 * link has failed. The driver uses it to trigger a disconnect and optionally
 * a reconnect scan.
 *
 * No dynamic allocation, no OS dependency.
 */

#ifndef OS9LIVES_BEACONMON_H
#define OS9LIVES_BEACONMON_H

#include <stdint.h>

typedef struct BeaconMonCtx {
	uint16_t threshold;     /* ticks without a beacon before declaring loss */
	uint16_t missCount;     /* consecutive ticks with no beacon */
	uint8_t  lost;          /* 1 if beacon loss has been declared */
	uint8_t  active;        /* 1 if monitoring is active */
	uint32_t beaconsRx;     /* lifetime beacon count */
	uint32_t lossEvents;    /* lifetime loss count */

	/* RSSI tracking. EMA in Q8 fixed-point (value << 8) for smoothing
	 * without floating point. rssiAvg >> 8 is the readable average. */
	uint32_t rssiAvg;       /* EMA of JSSI, Q8 */
	uint8_t  rssiLast;      /* most recent JSSI sample */
	uint8_t  rssiMin;       /* minimum JSSI seen while associated */
	uint8_t  rssiMax;       /* maximum JSSI seen while associated */
	uint8_t  rssiValid;     /* at least one sample received */
} BeaconMonCtx;

/* Initialise the monitor. `threshold` is how many consecutive ticks without
 * a beacon before declaring loss. Typical: 7-10 (700ms-1s at 100ms TU). */
void BeaconMonInit(BeaconMonCtx *ctx, uint16_t threshold);

/* Start or restart monitoring. Call when association completes. */
void BeaconMonReset(BeaconMonCtx *ctx);

/* Stop monitoring. Call on disconnect. */
void BeaconMonStop(BeaconMonCtx *ctx);

/* A beacon from our BSS was received. Resets the miss counter.
 * `jssi` is the raw signal strength from the receive header. */
void BeaconMonBeaconReceived(BeaconMonCtx *ctx);
void BeaconMonBeaconReceivedWithRssi(BeaconMonCtx *ctx, uint8_t jssi);

/* Query the RSSI average (0 if no samples). */
uint8_t BeaconMonRssiAvg(const BeaconMonCtx *ctx);

/* One beacon interval has elapsed. Returns 1 if beacons are OK, 0 if lost.
 * The first call returning 0 increments lossEvents. */
int BeaconMonTick(BeaconMonCtx *ctx);

/* Query: has beacon loss been declared? */
int BeaconMonIsLost(const BeaconMonCtx *ctx);

#endif /* OS9LIVES_BEACONMON_H */
