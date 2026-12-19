/* os9lives -- what FreeBSD's G PHY code expects its kernel to provide
 *
 * if_bwn_phy_g.c is FreeBSD's, compiled almost unchanged. This header stands in
 * for the kernel headers it included, and bwn_glue.c for the functions it
 * called. Nothing outside src/bwn should include this file: its macro names
 * (N, MIN, malloc) are FreeBSD's and not ours to spread. Use radio.h. */

#ifndef OS9LIVES_BWN_OS9_H
#define OS9LIVES_BWN_OS9_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Negative on purpose. bwn_phy_g_recalc_txpwr tests `cck < 0` for failure, but
 * FreeBSD's positive ENOENT (2) passes that test and is averaged in as though
 * the chip had measured a signal strength of 2. */
#undef ENOENT
#undef ENOMEM
#undef ENODEV
#undef EINVAL
#define ENOENT (-2)
#define ENOMEM (-12)
#define ENODEV (-19)
#define EINVAL (-22)

#undef MIN
#undef MAX
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#define MAX(a, b) (((a) > (b)) ? (a) : (b))

#undef abs
#define abs(x) bwn_abs(x)
static inline int bwn_abs(int x) { return x < 0 ? -x : x; }

/* A failed assertion is counted and logged, and the code carries on: there is
 * no panic worth having in a driver on a machine without memory protection. */
void bwn_kassert(const char *fmt, ...);
void bwn_printf(const char *fmt, ...);
#define KASSERT(e, msg) do { if (!(e)) bwn_kassert msg; } while (0)
#define device_printf(dev, ...) do { (void)(dev); bwn_printf(__VA_ARGS__); } while (0)
#define DPRINTF(sc, ...) do { (void)(sc); } while (0)
#define BWN_ASSERT_LOCKED(sc) do { (void)(sc); } while (0)

/* Fixed blocks from a static pool. This code runs where the Memory Manager may
 * not be called. */
#define M_DEVBUF 0
#define M_NOWAIT 0
#define M_ZERO 0
#define malloc(size, type, flags) bwn_alloc(size)
#define free(p, type) bwn_release(p)
void *bwn_alloc(size_t size);
void bwn_release(void *p);

void bwn_delay(uint32_t us);
#define DELAY(us) bwn_delay(us)

/* Milliseconds, starting well above zero -- see bwn_now_ms in bwn_glue.c. */
unsigned long bwn_now_ms(void);
#define BWN_GETTIME(v) do { (v) = bwn_now_ms(); } while (0)
struct bwn_timespec { long tv_sec; long tv_nsec; };
#define timespec bwn_timespec
#define nanouptime(ts) bwn_nanouptime(ts)
void bwn_nanouptime(struct bwn_timespec *ts);
#define ieee80211_time_before(a, b) ((long)(a) - (long)(b) < 0)

/* A doubly linked tail queue with the BSD names. */
#define TAILQ_HEAD(name, type) struct name { struct type *first, **last; }
#define TAILQ_ENTRY(type) struct { struct type *next, **prev; }
#define TAILQ_INIT(h) do { (h)->first = NULL; (h)->last = &(h)->first; } while (0)
#define TAILQ_EMPTY(h) ((h)->first == NULL)
#define TAILQ_FOREACH(v, h, f) for ((v) = (h)->first; (v); (v) = (v)->f.next)
#define TAILQ_FOREACH_SAFE(v, h, f, t) \
	for ((v) = (h)->first; (v) && ((t) = (v)->f.next, 1); (v) = (t))
#define TAILQ_INSERT_TAIL(h, e, f) do { \
	(e)->f.next = NULL; (e)->f.prev = (h)->last; \
	*(h)->last = (e); (h)->last = &(e)->f.next; } while (0)
#define TAILQ_REMOVE(h, e, f) do { \
	if ((e)->f.next) (e)->f.next->f.prev = (e)->f.prev; \
	else (h)->last = (e)->f.prev; \
	*(e)->f.prev = (e)->f.next; } while (0)

struct bwn_softc;
struct bwn_mac;

#include "if_bwnreg.h"
#include "bwn_phyvar.h"

/* Board flags, board types and chip IDs, from FreeBSD's bhnd_ids.h. */
#define BHND_BFL_PACTRL    0x0002
#define BHND_BFL_ADCDIV    0x0008
#define BHND_BFL_NOPLLDOWN 0x0020
#define BHND_BFL_FEM       0x0800
#define BHND_BFL_EXTLNA    0x1000
#define BHND_BFL_ALTIQ     0x8000
#define BHND_BOARD_BU4306    0x0416
#define BHND_BOARD_BCM94309G 0x0421
#define BHND_CHIPID_BCM4306  0x4306
#define BHND_CHIPID_BCM4320  0x4320
#define PCI_VENDOR_BROADCOM  0x14e4

enum { IEEE80211_M_STA, IEEE80211_M_HOSTAP };
struct ieee80211com { int ic_opmode; };

struct bwn_softc {
	struct bwn_softc *sc_dev;   /* itself: our "device" is the softc */
	struct { uint16_t board_vendor, board_type, board_rev;
	         uint32_t board_flags; } sc_board_info;
	struct { uint16_t chip_id; uint8_t chip_rev, chip_pkg; } sc_cid;
	struct ieee80211com sc_ic;
	uint8_t sc_hwrev;
	int8_t  sc_pa0itssit;
	int16_t sc_pa0b0, sc_pa0b1, sc_pa0b2, sc_pa0maxpwr;
	uint8_t sc_cc;
};
#define bhnd_get_hwrev(dev) ((dev)->sc_hwrev)

/* The calibration values from the card's SPROM, by FreeBSD's names. */
enum { BHND_NVAR_PA0ITSSIT, BHND_NVAR_PA0B0, BHND_NVAR_PA0B1, BHND_NVAR_PA0B2,
       BHND_NVAR_PA0MAXPWR, BHND_NVAR_CC };
int bhnd_nvram_getvar_int8(struct bwn_softc *dev, int name, int8_t *out);
int bhnd_nvram_getvar_int16(struct bwn_softc *dev, int name, void *out);
int bhnd_nvram_getvar_uint8(struct bwn_softc *dev, int name, uint8_t *out);

struct bwn_phy {
	uint8_t  type, rev, analog;
	int      gmode;
	struct bwn_phy_g phy_g;
	uint16_t rf_manuf, rf_ver;
	uint8_t  rf_rev;
	int      rf_on;
	int      txpower;              /* wanted transmit power, dBm */
	int      hwpctl;
	unsigned int chan;

	uint16_t (*phy_read)(struct bwn_mac *, uint16_t);
	void     (*phy_write)(struct bwn_mac *, uint16_t, uint16_t);
	void     (*phy_maskset)(struct bwn_mac *, uint16_t, uint16_t, uint16_t);
	uint16_t (*rf_read)(struct bwn_mac *, uint16_t);
	void     (*rf_write)(struct bwn_mac *, uint16_t, uint16_t);
	int      (*use_hwpctl)(struct bwn_mac *);
};

struct bwn_mac {
	struct bwn_softc *mac_sc;
	unsigned mac_status;
#define BWN_MAC_STATUS_UNINIT 0
#define BWN_MAC_STATUS_INITED 1
	unsigned mac_flags;
#define BWN_MAC_FLAG_BADFRAME_PREEMP (1 << 0)
	int      mac_suspended;
	struct bwn_phy mac_phy;
};

uint16_t bwn_read_2(uint32_t reg);
uint32_t bwn_read_4(uint32_t reg);
void     bwn_write_2(uint32_t reg, uint16_t v);
void     bwn_write_4(uint32_t reg, uint32_t v);
#define BWN_READ_2(mac, o)     bwn_read_2(o)
#define BWN_READ_4(mac, o)     bwn_read_4(o)
#define BWN_WRITE_2(mac, o, v) bwn_write_2((o), (uint16_t)(v))
#define BWN_WRITE_4(mac, o, v) bwn_write_4((o), (v))

uint16_t bwn_shm_read_2(struct bwn_mac *, uint16_t way, uint16_t off);
uint32_t bwn_shm_read_4(struct bwn_mac *, uint16_t way, uint16_t off);
void     bwn_shm_write_2(struct bwn_mac *, uint16_t way, uint16_t off, uint16_t v);
void     bwn_shm_write_4(struct bwn_mac *, uint16_t way, uint16_t off, uint32_t v);
uint64_t bwn_hf_read(struct bwn_mac *);
void     bwn_hf_write(struct bwn_mac *, uint64_t);
void     bwn_mac_suspend(struct bwn_mac *);
void     bwn_mac_enable(struct bwn_mac *);
void     bwn_psctl(struct bwn_mac *, uint32_t flags);
int      bwn_reset_core(struct bwn_mac *, int g_mode);
void     bwn_dummy_transmission(struct bwn_mac *, int ofdm, int paon);
int      bwn_switch_channel(struct bwn_mac *, int chan);

#endif /* OS9LIVES_BWN_OS9_H */
