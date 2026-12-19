/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2009-2010 Weongyo Jeong <weongyo@freebsd.org>
 * Copyright (c) 2016 Landon Fuller <landonf@FreeBSD.org>
 * Copyright (c) 2017 The FreeBSD Foundation
 * All rights reserved.
 * 
 * Portions of this software were developed by Landon Fuller
 * under sponsorship from the FreeBSD Foundation.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer,
 *    without modification.
 * 2. Redistributions in binary form must reproduce at minimum a disclaimer
 *    similar to the "NO WARRANTY" disclaimer below ("Disclaimer") and any
 *    redistribution must be conditioned upon including a substantially
 *    similar Disclaimer requirement for further binary redistribution.
 *
 * NO WARRANTY
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF NONINFRINGEMENT, MERCHANTIBILITY
 * AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE FOR SPECIAL, EXEMPLARY,
 * OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 * IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGES.
 */

/*
 * os9lives -- the functions FreeBSD's G PHY code calls, and the parts of
 * if_bwn.c that set up the chip around it.
 *
 * The register sequences here are adapted from FreeBSD's if_bwn.c, so its
 * notice above applies. Each function names the one it follows.
 */

#include "bwn_os9.h"
#include "if_bwn_phy_g.h"
#include "radio.h"
#include "../bcm/core80211.h"

static struct bwn_softc gSc;
static struct bwn_mac   gMac;
static BcmRadioConfig   gCfg;
static int              gAttached;
static int              gReady;
static int              gSuspendFailed;
static uint32_t         gTick;
static uint32_t         gFaults;

/* ------------------------------------------------- kernel stand-ins --- */

/* log.c's formatter knows no varargs-to-varargs call, so messages from the
 * FreeBSD code go out as their format string alone. They are rare. */
void bwn_printf(const char *fmt, ...) {
	if (gCfg.log) gCfg.log(gCfg.ctx, "radio: %s", fmt);
}

void bwn_kassert(const char *fmt, ...) {
	(void)fmt;
	gFaults++;
	if (gCfg.log && gFaults <= 4)
		gCfg.log(gCfg.ctx, "radio: internal check failed (%u so far)\n",
		         (unsigned)gFaults);
}

uint32_t BcmRadioFaults(void) { return gFaults; }

/* One 64-byte TSSI table plus the LO calibration entries. An entry lives 28
 * seconds and there is at most one per attenuation pair in use. */
#define kPoolBlocks 64
#define kPoolBlockSize 64
static union { uint8_t b[kPoolBlockSize]; uint64_t align; } gPool[kPoolBlocks];
static uint8_t gPoolUsed[kPoolBlocks];

void *bwn_alloc(size_t size) {
	int i;
	if (size > kPoolBlockSize) return NULL;
	for (i = 0; i < kPoolBlocks; i++) {
		if (gPoolUsed[i]) continue;
		gPoolUsed[i] = 1;
		memset(&gPool[i], 0, sizeof(gPool[i]));
		return &gPool[i];
	}
	return NULL;
}

void bwn_release(void *p) {
	int i;
	for (i = 0; i < kPoolBlocks; i++)
		if (p == (void *)&gPool[i]) { gPoolUsed[i] = 0; return; }
}

void bwn_delay(uint32_t us) {
	if (gCfg.bus->delayUs) gCfg.bus->delayUs(gCfg.bus->ctx, us);
}

/* Ten minutes ahead of the real uptime. The PHY code decides whether a
 * measurement is stale by comparing its time, initially 0, with now minus as
 * much as 176 seconds. A driver that starts 30 seconds after power-on would
 * find "never measured" to be fresh, and program the transmit bias with the
 * 0xff that means unset. */
unsigned long bwn_now_ms(void) {
	return (unsigned long)(gCfg.nowMs ? gCfg.nowMs(gCfg.ctx) : 0) + 600000UL;
}

void bwn_nanouptime(struct bwn_timespec *ts) {
	unsigned long ms = bwn_now_ms();
	ts->tv_sec = (long)(ms / 1000);
	ts->tv_nsec = (long)(ms % 1000) * 1000000L;
}

int bhnd_nvram_getvar_int8(struct bwn_softc *sc, int name, int8_t *out) {
	if (name != BHND_NVAR_PA0ITSSIT) return ENOENT;
	*out = sc->sc_pa0itssit;
	return 0;
}

int bhnd_nvram_getvar_int16(struct bwn_softc *sc, int name, void *out) {
	int16_t v;
	switch (name) {
	case BHND_NVAR_PA0B0:     v = sc->sc_pa0b0; break;
	case BHND_NVAR_PA0B1:     v = sc->sc_pa0b1; break;
	case BHND_NVAR_PA0B2:     v = sc->sc_pa0b2; break;
	case BHND_NVAR_PA0MAXPWR: v = sc->sc_pa0maxpwr; break;
	default: return ENOENT;
	}
	memcpy(out, &v, sizeof(v));
	return 0;
}

int bhnd_nvram_getvar_uint8(struct bwn_softc *sc, int name, uint8_t *out) {
	if (name != BHND_NVAR_CC) return ENOENT;
	*out = sc->sc_cc;
	return 0;
}

/* -------------------------------------------------------- chip access --- */

uint16_t bwn_read_2(uint32_t reg) {
	return gCfg.bus->read16(gCfg.bus->ctx, gCfg.coreAddr, reg);
}
uint32_t bwn_read_4(uint32_t reg) {
	return gCfg.bus->read32(gCfg.bus->ctx, gCfg.coreAddr, reg);
}
void bwn_write_2(uint32_t reg, uint16_t v) {
	gCfg.bus->write16(gCfg.bus->ctx, gCfg.coreAddr, reg, v);
}
void bwn_write_4(uint32_t reg, uint32_t v) {
	gCfg.bus->write32(gCfg.bus->ctx, gCfg.coreAddr, reg, v);
}

uint16_t bwn_shm_read_2(struct bwn_mac *mac, uint16_t way, uint16_t off) {
	(void)mac;
	return Bcm80211ObjRead16(gCfg.bus, gCfg.coreAddr, way, off);
}
void bwn_shm_write_2(struct bwn_mac *mac, uint16_t way, uint16_t off,
                     uint16_t v) {
	(void)mac;
	Bcm80211ObjWrite16(gCfg.bus, gCfg.coreAddr, way, off, v);
}
uint32_t bwn_shm_read_4(struct bwn_mac *mac, uint16_t way, uint16_t off) {
	(void)mac;
	return Bcm80211ObjRead32(gCfg.bus, gCfg.coreAddr, way, off);
}
void bwn_shm_write_4(struct bwn_mac *mac, uint16_t way, uint16_t off,
                     uint32_t v) {
	(void)mac;
	Bcm80211ObjWrite32(gCfg.bus, gCfg.coreAddr, way, off, v);
}

uint64_t bwn_hf_read(struct bwn_mac *mac) {
	(void)mac;
	return Bcm80211ReadHostFlags(gCfg.bus, gCfg.coreAddr);
}
void bwn_hf_write(struct bwn_mac *mac, uint64_t v) {
	(void)mac;
	(void)Bcm80211WriteHostFlags(gCfg.bus, gCfg.coreAddr, v);
}

/* ------------------------------------------------------- MAC control --- */

/* bwn_psctl. FreeBSD ignores the flags too: always awake, never asleep. */
void bwn_psctl(struct bwn_mac *mac, uint32_t flags) {
	int i;
	(void)flags;

	BWN_WRITE_4(mac, BWN_MACCTL,
	    (BWN_READ_4(mac, BWN_MACCTL) | BWN_MACCTL_AWAKE) & ~BWN_MACCTL_HWPS);
	BWN_READ_4(mac, BWN_MACCTL);
	for (i = 0; i < 100; i++) {
		if (bwn_shm_read_2(mac, BWN_SHARED, BWN_SHARED_UCODESTAT)
		        != BWN_SHARED_UCODESTAT_SLEEP)
			break;
		DELAY(10);
	}
}

/* bwn_mac_suspend and bwn_mac_enable. Counted, because they nest: every caller
 * in the PHY code suspends around its own work. The count starts at 1, so
 * nothing before BcmRadioStart turns the MAC on. */
void bwn_mac_suspend(struct bwn_mac *mac) {
	if (mac->mac_suspended == 0) {
		bwn_psctl(mac, BWN_PS_AWAKE);
		gSuspendFailed = !Bcm80211MacSuspend(gCfg.bus, gCfg.coreAddr);
		if (gSuspendFailed) bwn_printf("the MAC did not suspend\n");
	}
	mac->mac_suspended++;
}

void bwn_mac_enable(struct bwn_mac *mac) {
	mac->mac_suspended--;
	KASSERT(mac->mac_suspended >= 0, ("unbalanced"));
	if (mac->mac_suspended < 0) mac->mac_suspended = 0;
	if (mac->mac_suspended == 0) {
		Bcm80211MacEnable(gCfg.bus, gCfg.coreAddr);
		bwn_psctl(mac, 0);
	}
}

int bwn_reset_core(struct bwn_mac *mac, int g_mode) {
	(void)mac;
	Bcm80211CoreReset(gCfg.bus, gCfg.coreAddr,
	                  g_mode ? kBcm80211TmslGModeEnable : 0);
	return 0;
}

/* bwn_dummy_transmission: one frame sent from template RAM with no antenna
 * power, which the calibration measures. */
void bwn_dummy_transmission(struct bwn_mac *mac, int ofdm, int paon) {
	struct bwn_phy *phy = &mac->mac_phy;
	uint32_t buffer[5] = { 0, 0x00d40000, 0, 0x01000000, 0 };
	unsigned int i, max_loop;
	(void)paon;

	max_loop = ofdm ? 0x1e : 0xfa;
	buffer[0] = ofdm ? 0x000201cc : 0x000b846e;
	for (i = 0; i < 5; i++)
		(void)Bcm80211RamWrite32(gCfg.bus, gCfg.coreAddr,
		                         (uint16_t)(i * 4), buffer[i]);

	BWN_WRITE_2(mac, 0x0568, 0x0000);
	BWN_WRITE_2(mac, 0x07c0, gSc.sc_hwrev < 11 ? 0x0000 : 0x0100);
	BWN_WRITE_2(mac, 0x050c, ofdm ? 0x41 : 0x40);
	BWN_WRITE_2(mac, 0x0508, 0x0000);
	BWN_WRITE_2(mac, 0x050a, 0x0000);
	BWN_WRITE_2(mac, 0x054c, 0x0000);
	BWN_WRITE_2(mac, 0x056a, 0x0014);
	BWN_WRITE_2(mac, 0x0568, 0x0826);
	BWN_WRITE_2(mac, 0x0500, 0x0000);
	BWN_WRITE_2(mac, 0x0502, 0x0030);
	BWN_READ_2(mac, 0x0502);

	if (phy->rf_ver == 0x2050 && phy->rf_rev <= 5)
		BWN_RF_WRITE(mac, 0x0051, 0x0017);
	for (i = 0; i < max_loop; i++) {
		if (BWN_READ_2(mac, 0x050e) & 0x0080) break;
		DELAY(10);
	}
	for (i = 0; i < 10; i++) {
		if (BWN_READ_2(mac, 0x050e) & 0x0400) break;
		DELAY(10);
	}
	for (i = 0; i < 25; i++) {
		if (!(BWN_READ_2(mac, 0x0690) & 0x0100)) break;
		DELAY(10);
	}
	if (phy->rf_ver == 0x2050 && phy->rf_rev <= 5)
		BWN_RF_WRITE(mac, 0x0051, 0x0037);
}

/* bwn_switch_channel. The microcode is told the channel as well as the radio:
 * it discards frames whose header names a different one. */
int bwn_switch_channel(struct bwn_mac *mac, int chan) {
	uint16_t saved = bwn_shm_read_2(mac, BWN_SHARED, BWN_SHARED_CHAN);
	int error;

	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_CHAN, (uint16_t)chan);
	error = bwn_phy_g_switch_channel(mac, (uint32_t)chan);
	if (error) {
		bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_CHAN, saved);
		return error;
	}
	mac->mac_phy.chan = (unsigned)chan;
	DELAY(8000);
	return 0;
}

/* ------------------------------------------------------------ attach --- */

int BcmRadioAttach(const BcmRadioConfig *cfg) {
	struct bwn_phy *phy = &gMac.mac_phy;
	uint16_t v;
	uint32_t id;
	uint16_t maxpwr;

	gAttached = gReady = 0;
	if (cfg == NULL || cfg->bus == NULL) return 0;
	gCfg = *cfg;
	gFaults = 0;
	gTick = 0;
	memset(gPoolUsed, 0, sizeof(gPoolUsed));

	memset(&gSc, 0, sizeof(gSc));
	gSc.sc_dev = &gSc;
	gSc.sc_hwrev = cfg->coreRev;
	gSc.sc_cid.chip_id  = cfg->chipId;
	gSc.sc_cid.chip_rev = cfg->chipRev;
	gSc.sc_cid.chip_pkg = cfg->chipPkg;
	gSc.sc_board_info.board_vendor = cfg->boardVendor;
	gSc.sc_board_info.board_type   = cfg->boardType;
	gSc.sc_board_info.board_rev    = cfg->boardRev;
	gSc.sc_board_info.board_flags  = cfg->boardFlags;
	gSc.sc_pa0b0 = cfg->pa0b0;
	gSc.sc_pa0b1 = cfg->pa0b1;
	gSc.sc_pa0b2 = cfg->pa0b2;
	gSc.sc_pa0itssit = cfg->idleTssi;
	gSc.sc_pa0maxpwr = cfg->maxPower;
	gSc.sc_cc = cfg->japan ? BWN_SPROM1_CC_JP : BWN_SPROM1_CC_WORLDWIDE;
	gSc.sc_ic.ic_opmode = IEEE80211_M_STA;

	/* bwn_sprom_bugfixes: some Apple cards have this flag missing. */
	if (cfg->boardVendor == 0x106b && cfg->boardType == 0x4e &&
	    cfg->boardRev > 0x40)
		gSc.sc_board_info.board_flags |= BHND_BFL_PACTRL;

	memset(&gMac, 0, sizeof(gMac));
	gMac.mac_sc = &gSc;
	gMac.mac_status = BWN_MAC_STATUS_UNINIT;
	gMac.mac_suspended = 1;

	/* bwn_phy_getinfo */
	v = BWN_READ_2(&gMac, BWN_PHYVER);
	phy->gmode  = 1;
	phy->rf_on  = 1;
	phy->analog = (uint8_t)((v & BWN_PHYVER_ANALOG) >> 12);
	phy->type   = (uint8_t)((v & BWN_PHYVER_TYPE) >> 8);
	phy->rev    = (uint8_t)(v & BWN_PHYVER_VERSION);
	id = Bcm80211RadioRead32(gCfg.bus, gCfg.coreAddr, BWN_RFCTL_ID);
	phy->rf_rev   = (uint8_t)(id >> 28);
	phy->rf_ver   = (uint16_t)((id & 0x0ffff000) >> 12);
	phy->rf_manuf = (uint16_t)(id & 0xfff);
	if (cfg->log)
		cfg->log(cfg->ctx, "radio: PHY type %u rev %u analog %u, radio %04x"
		         " rev %u\n", (unsigned)phy->type, (unsigned)phy->rev,
		         (unsigned)phy->analog, (unsigned)phy->rf_ver,
		         (unsigned)phy->rf_rev);

	if (phy->type != BWN_PHYTYPE_G || phy->rev == 0 || phy->rev > 9 ||
	    phy->rf_manuf != 0x17f || phy->rf_ver != 0x2050) {
		if (cfg->log) cfg->log(cfg->ctx, "radio: not supported\n");
		return 0;
	}
	/* Revisions the code has tables for; see bwn_wa_init. */
	if (phy->rev == 3 || phy->rev == 4 || phy->rev == 5) {
		if (cfg->log) cfg->log(cfg->ctx, "radio: no tables for this PHY"
		                                 " revision\n");
		return 0;
	}

	phy->phy_read   = bwn_phy_g_read;
	phy->phy_write  = bwn_phy_g_write;
	phy->rf_read    = bwn_phy_g_rf_read;
	phy->rf_write   = bwn_phy_g_rf_write;
	phy->use_hwpctl = bwn_phy_g_hwpctl;
	phy->hwpctl     = 0;                /* FreeBSD's default */
	phy->txpower    = cfg->txPowerDbm;
	phy->chan       = 1;

	if (bwn_phy_g_attach(&gMac) != 0) return 0;

	/* init_pre clears the whole structure and puts back only two fields, so
	 * the power limit attach just read is lost and the power loop would work
	 * towards 0 dBm. Carried across here. */
	maxpwr = phy->phy_g.pg_pa0maxpwr;
	bwn_phy_g_init_pre(&gMac);
	phy->phy_g.pg_pa0maxpwr = maxpwr;

	if (bwn_phy_g_prepare_hw(&gMac) != 0) return 0;
	gAttached = 1;
	return 1;
}

/* -------------------------------------------------------------- setup --- */

/* bwn_gpio_init and bwn_gpio_control. Pins 0-3 are the LEDs; pin 9, on boards
 * that have it, switches the power amplifier, and without it the card receives
 * but is not heard. ChipCommon decides who drives each pin. */
void BcmRadioGpioInit(void) {
	struct bwn_mac *mac = &gMac;
	uint32_t pins = 0xf, ctl;
	uint32_t cc = BcmCoreAddress(0);

	(void)mac;                          /* the register macros ignore it */
	if (!gAttached) return;
	if (gSc.sc_board_info.board_flags & BHND_BFL_PACTRL) pins |= 0x200;

	BWN_WRITE_4(mac, BWN_MACCTL,
	    BWN_READ_4(mac, BWN_MACCTL) & ~BWN_MACCTL_GPOUT_MASK);
	BWN_WRITE_2(mac, BWN_GPIO_MASK, BWN_READ_2(mac, BWN_GPIO_MASK) | pins);

	ctl = gCfg.bus->read32(gCfg.bus->ctx, cc, BWN_GPIOCTL);
	gCfg.bus->write32(gCfg.bus->ctx, cc, BWN_GPIOCTL, ctl | pins);
}

static void setAntennaForReplies(struct bwn_mac *mac) {
	static const uint16_t where[2] = {
		BWN_SHARED_ACKCTS_PHYCTL, BWN_SHARED_PROBE_RESP_PHYCTL };
	int i;
	for (i = 0; i < 2; i++) {
		uint16_t v = bwn_shm_read_2(mac, BWN_SHARED, where[i]);
		v = (uint16_t)((v & ~BWN_TX_PHY_ANT) | BWN_TX_PHY_ANT01AUTO);
		bwn_shm_write_2(mac, BWN_SHARED, where[i], v);
	}
}

/* bwn_rate_init: duplicate each basic-rate entry where replies look it up. The
 * index is the rate's PLCP code. */
static void initRates(struct bwn_mac *mac) {
	static const uint8_t ofdm[] = { 0xb, 0xa, 0xe, 0x9, 0xd, 0x8, 0xc };
	static const uint8_t cck[] = { 0x0a, 0x14, 0x37, 0x6e };
	unsigned i;
	for (i = 0; i < N(ofdm); i++) {
		uint16_t off = (uint16_t)(0x480 + (ofdm[i] & 0xf) * 2);
		bwn_shm_write_2(mac, BWN_SHARED, (uint16_t)(off + 0x20),
		                bwn_shm_read_2(mac, BWN_SHARED, off));
	}
	for (i = 0; i < N(cck); i++) {
		uint16_t off = (uint16_t)(0x4c0 + (cck[i] & 0xf) * 2);
		bwn_shm_write_2(mac, BWN_SHARED, (uint16_t)(off + 0x20),
		                bwn_shm_read_2(mac, BWN_SHARED, off));
	}
}

/* Separate queues off, as Linux's b43_qos_init does with qos=0. FreeBSD turns
 * them on, but OpenFWWF does not have them ("must be disabled"), and with one
 * transmit queue and no WMM there is nothing to gain with other firmware. The
 * access timing is then the contention window Bcm80211CoreInit sets. */
static void initQueues(struct bwn_mac *mac) {
	bwn_hf_write(mac, bwn_hf_read(mac) & ~(uint64_t)BWN_HF_EDCF);
	BWN_WRITE_2(mac, BWN_IFSCTL, (uint16_t)
	    (BWN_READ_2(mac, BWN_IFSCTL) & ~BWN_IFSCTL_USE_EDCF));
}

/* The PHY half of bwn_chip_init, then what bwn_core_init adds. */
int BcmRadioInit(void) {
	struct bwn_mac *mac = &gMac;
	struct bwn_phy *phy = &mac->mac_phy;
	uint32_t ctl;
	uint64_t hf;
	uint16_t txctl;

	if (!gAttached) return 0;

	bwn_phy_switch_analog(mac, 1);

	/* bwn_phy_init */
	phy->chan = bwn_phy_g_get_default_chan(mac);
	bwn_phy_g_rf_onoff(mac, 1);
	bwn_phy_g_init(mac);
	if (bwn_switch_channel(mac, (int)phy->chan) != 0) return 0;

	(void)bwn_phy_g_im(mac, BWN_IMMODE_NONE);
	bwn_phy_g_set_antenna(mac, BWN_ANT_DEFAULT);
	setAntennaForReplies(mac);

	BWN_WRITE_4(mac, 0x0100, 0x01000000);
	ctl = BWN_READ_4(mac, BWN_MACCTL);
	BWN_WRITE_4(mac, BWN_MACCTL, ctl & ~BWN_MACCTL_STA);

	/* bwn_set_opmode: a station that hears only what is meant for it. */
	ctl &= ~(BWN_MACCTL_HOSTAP | BWN_MACCTL_PASS_CTL | BWN_MACCTL_PASS_BADPLCP |
	         BWN_MACCTL_PASS_BADFCS | BWN_MACCTL_PROMISC);
	/* Beacons from every network, or a scan finds only our own. */
	ctl |= BWN_MACCTL_STA | BWN_MACCTL_BEACON_PROMISC;
	BWN_WRITE_4(mac, BWN_MACCTL, ctl);
	BWN_WRITE_2(mac, 0x612, 50);

	BWN_WRITE_4(mac, 0x0188, 0x80000000);
	BWN_WRITE_4(mac, 0x018c, 0x02000000);
	BWN_WRITE_4(mac, BWN_INTR_REASON, 0x00004000);

	hf = bwn_hf_read(mac) | BWN_HF_GPHY_SYM_WORKAROUND;
	if (gSc.sc_board_info.board_flags & BHND_BFL_PACTRL)
		hf |= BWN_HF_PAGAINBOOST_OFDM_ON;
	if (phy->rev == 1)    hf |= BWN_HF_GPHY_DC_CANCELFILTER;
	if (phy->rf_rev < 6)  hf |= BWN_HF_FORCE_VCO_RECALC;
	if (phy->rf_rev == 6) hf |= BWN_HF_4318_TSSI;
	if (gSc.sc_board_info.board_flags & BHND_BFL_NOPLLDOWN)
		hf |= BWN_HF_SLOWCLOCK_REQ_OFF;
	hf &= ~BWN_HF_SKIP_CFP_UPDATE;
	bwn_hf_write(mac, hf);

	initRates(mac);

	/* bwn_set_phytxctl */
	txctl = BWN_TX_PHY_ENC_CCK | BWN_TX_PHY_ANT01AUTO | BWN_TX_PHY_TXPWR;
	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_BEACON_PHYCTL, txctl);
	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_ACKCTS_PHYCTL, txctl);
	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_PROBE_RESP_PHYCTL, txctl);

	initQueues(mac);

	/* bwn_spu_setdelay and bwn_set_pretbtt, for an associated station. */
	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_SPU_WAKEUP,
	                phy->rf_rev == 8 ? 2400 : 1050);
	bwn_shm_write_2(mac, BWN_SHARED, BWN_SHARED_PRETBTT, 250);
	BWN_WRITE_2(mac, BWN_TSF_CFP_PRETBTT, 250);

	mac->mac_status = BWN_MAC_STATUS_INITED;
	gReady = 1;
	return 1;
}

/* ------------------------------------------------------------ running --- */

/* bwn_core_start: empty the transmit status queue, then let the MAC go. */
void BcmRadioStart(void) {
	int i;
	if (!gReady) return;
	for (i = 0; i < 1024; i++) {
		if (!(BWN_READ_4(&gMac, BWN_XMITSTAT_0) & 1)) break;
		(void)BWN_READ_4(&gMac, BWN_XMITSTAT_1);
	}
	if (gMac.mac_suspended > 0) bwn_mac_enable(&gMac);
}

void BcmRadioStop(void) {
	if (!gReady) return;
	gReady = 0;
	if (gMac.mac_suspended == 0) bwn_mac_suspend(&gMac);
	bwn_phy_g_rf_onoff(&gMac, 0);
	gMac.mac_phy.rf_on = 0;
	bwn_phy_g_exit(&gMac);
	bwn_phy_switch_analog(&gMac, 0);
	gMac.mac_status = BWN_MAC_STATUS_UNINIT;
}

int BcmRadioSetChannel(uint8_t channel) {
	int ok;
	if (!gReady || channel < 1 || channel > 14) return 0;
	if (gMac.mac_phy.chan == channel) return 1;
	bwn_mac_suspend(&gMac);
	ok = bwn_switch_channel(&gMac, channel) == 0;
	bwn_mac_enable(&gMac);
	return ok;
}

uint8_t BcmRadioChannel(void) { return (uint8_t)gMac.mac_phy.chan; }

int BcmRadioSuspendMac(void) {
	if (!gReady) return 0;
	bwn_mac_suspend(&gMac);
	return !gSuspendFailed;
}

void BcmRadioResumeMac(void) {
	if (gReady) bwn_mac_enable(&gMac);
}

/* bwn_tasks. */
void BcmRadioPeriodic(void) {
	if (!gReady) return;
	if (gTick % 4 == 0) {
		bwn_phy_g_task_60s(&gMac);
		if (!(gSc.sc_board_info.board_vendor == PCI_VENDOR_BROADCOM &&
		      gSc.sc_board_info.board_type == BHND_BOARD_BU4306) &&
		    bwn_phy_g_recalc_txpwr(&gMac, 0) == BWN_TXPWR_RES_NEED_ADJUST)
			bwn_phy_g_set_txpwr(&gMac);
	}
	bwn_phy_g_task_15s(&gMac);
	gTick++;
}

/* The power-control state, for `stats`: what the transmitter is set to and
 * what the loop that sets it is seeing. */
void BcmRadioLogState(void) {
	struct bwn_mac *mac = &gMac;
	struct bwn_phy_g *pg = &mac->mac_phy.phy_g;
	unsigned cck, ofdm;
	if (!gReady || gCfg.log == NULL) return;
	cck  = bwn_shm_read_2(mac, BWN_SHARED, BWN_SHARED_TSSI_CCK);
	ofdm = bwn_shm_read_2(mac, BWN_SHARED, BWN_SHARED_TSSI_OFDM_G);
	gCfg.log(gCfg.ctx, "radio: bbatt %u rfatt %u padmix %d txctl %02x;"
	    " tssi shm cck %04x ofdm %04x avg %u idle %d cur %d; maxpwr %u"
	    " txpower %d hwpctl %d tick %lu\n",
	    (unsigned)pg->pg_bbatt.att, (unsigned)pg->pg_rfatt.att,
	    pg->pg_rfatt.padmix, (unsigned)pg->pg_txctl, cck, ofdm,
	    (unsigned)pg->pg_avgtssi, pg->pg_idletssi, pg->pg_curtssi,
	    (unsigned)pg->pg_pa0maxpwr, (int)mac->mac_phy.txpower,
	    (int)mac->mac_phy.hwpctl, (unsigned long)gTick);
	gCfg.log(gCfg.ctx, "radio: rf 43 %04x 52 %04x 7a %04x; phy 15 %04x"
	    " 60 %04x 29 %04x 0802 %04x 0810 %04x\n",
	    (unsigned)bwn_phy_g_rf_read(mac, 0x43), (unsigned)bwn_phy_g_rf_read(mac, 0x52),
	    (unsigned)bwn_phy_g_rf_read(mac, 0x7a), (unsigned)bwn_phy_g_read(mac, 0x15),
	    (unsigned)bwn_phy_g_read(mac, 0x60), (unsigned)bwn_phy_g_read(mac, 0x29),
	    (unsigned)bwn_phy_g_read(mac, 0x0802), (unsigned)bwn_phy_g_read(mac, 0x0810));
}

/* bwn_rx_rssi_calc, for the BCM2050. */
int BcmRadioRssiDbm(uint8_t raw, int ofdm, uint16_t phyStatus3) {
	int adjust = (phyStatus3 & 0x0400) != 0;
	int v;

	if (ofdm) {
		v = raw > 127 ? (int)raw - 256 : (int)raw;
		v = v * 73 / 64;
		return adjust ? v + 25 : v - 3;
	}
	if (gSc.sc_board_info.board_flags & BHND_BFL_ADCDIV) {
		v = gMac.mac_phy.phy_g.pg_nrssi_lt[raw > 63 ? 63 : raw];
		v = (31 - v) * -131 / 128 - 57;
	} else {
		v = (31 - (int)raw) * -149 / 128 - 68;
	}
	return adjust ? v + 25 : v;
}
