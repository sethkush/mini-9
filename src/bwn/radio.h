/* os9lives -- the radio: G PHY and BCM2050, by way of FreeBSD's bwn
 *
 * The only header in src/bwn that the rest of the driver includes. There is one
 * card, so there is one radio, and its state is static in bwn_glue.c.
 *
 * Order of use, which is the order FreeBSD's bwn_core_init uses:
 *
 *   BcmRadioAttach     once the core is out of reset, before firmware
 *   BcmRadioGpioInit   firmware running, before the initial values
 *   BcmRadioInit       after the initial values
 *   BcmRadioStart      after the DMA rings exist: the MAC starts here
 *   BcmRadioPeriodic   every kBcmRadioPeriodMs from then on
 *
 * Everything here polls and delays. A channel change takes about 8 ms and a
 * recalibration can take tens, so call it at task or deferred task level, never
 * from the interrupt handler, and never from two levels at once. */

#ifndef OS9LIVES_RADIO_H
#define OS9LIVES_RADIO_H

#include <stdint.h>

#include "../bcm/backplane.h"

typedef void (*BcmRadioLog)(void *ctx, const char *fmt, ...);

typedef struct BcmRadioConfig {
	const BcmBus *bus;
	uint32_t coreAddr;
	uint8_t  coreRev;

	/* ChipCommon's identity register, decoded. */
	uint16_t chipId;
	uint8_t  chipRev, chipPkg;

	/* PCI subsystem vendor and ID, then the SPROM's fields. The four pa0
	 * values and the idle TSSI may be 0 (unknown), which selects the built-in
	 * power table. maxPower is in quarter dBm. */
	uint16_t boardVendor, boardType, boardRev;
	uint32_t boardFlags;
	int16_t  pa0b0, pa0b1, pa0b2;
	int8_t   idleTssi;
	uint8_t  maxPower;
	int      japan;

	int      txPowerDbm;        /* what we ask for; maxPower still caps it */

	uint32_t (*nowMs)(void *ctx);
	BcmRadioLog log;
	void    *ctx;
} BcmRadioConfig;

#define kBcmRadioPeriodMs 15000

/* Identify the PHY and radio and load the calibration values. 0 if this is not
 * a G PHY with a BCM2050, in which case nothing has been configured. */
int  BcmRadioAttach(const BcmRadioConfig *cfg);
void BcmRadioGpioInit(void);
int  BcmRadioInit(void);

void BcmRadioStart(void);
void BcmRadioStop(void);

int  BcmRadioSetChannel(uint8_t channel);
uint8_t BcmRadioChannel(void);

/* One tick of periodic work: LO recalibration, and once a minute the noise
 * slope and the transmit power loop. */
void BcmRadioPeriodic(void);
void BcmRadioLogState(void);   /* power-control state, to the log */

/* The chip's raw signal byte in dBm. `phyStatus3` is the receive header's. */
int  BcmRadioRssiDbm(uint8_t raw, int ofdm, uint16_t phyStatus3);

/* Nested MAC suspend. Returns 1 if the MAC is stopped. */
int  BcmRadioSuspendMac(void);
void BcmRadioResumeMac(void);

/* Failed internal checks so far. Anything but zero is a bug. */
uint32_t BcmRadioFaults(void);

#endif /* OS9LIVES_RADIO_H */
