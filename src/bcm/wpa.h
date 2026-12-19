/* os9lives -- frame encryption and the keys it uses: CCMP, TKIP and WEP
 *
 * Sits between the 802.11 <-> Ethernet converter and the DMA rings. On
 * transmit, encrypts the payload after BcmEtherToWlan builds the 802.11
 * frame. On receive, decrypts before BcmWlanToEther strips the headers.
 *
 * Keys live in slots: one pairwise key, and four group keys indexed by the
 * key ID every protected frame carries. WEP's four default keys are the
 * group slots. Each slot has its own cipher and its own replay counter:
 *
 *   WPA2 (CCMP)         pairwise CCMP, group CCMP
 *   WPA2/WPA mixed      pairwise CCMP or TKIP, group TKIP
 *   WPA (TKIP)          pairwise TKIP, group TKIP (or, rarely, WEP)
 *   WEP                 no pairwise key; the default key `wepTx` transmits
 *
 * No dynamic allocation, no OS dependency.
 */

#ifndef OS9LIVES_WPA_H
#define OS9LIVES_WPA_H

#include <stdint.h>

#include "aes.h"
#include "ccmp.h"
#include "wcrypt.h"

enum {
	kWpaCipherNone = 0,
	kWpaCipherWep40,
	kWpaCipherWep104,
	kWpaCipherTkip,
	kWpaCipherCcmp
};

/* Why the last BcmWpaDecrypt said no. */
enum {
	kWpaFailNone = 0,
	kWpaFailNoKey,
	kWpaFailIntegrity,      /* ICV or CCMP MIC: wrong key or damage */
	kWpaFailReplay,
	kWpaFailMichael         /* TKIP: a good ICV but a bad MIC -- countermeasures */
};

typedef struct BcmKeySlot {
	uint8_t  cipher;        /* kWpaCipher*; None = empty */
	uint8_t  raw[32];       /* as installed, to spot a reinstall */
	uint8_t  rawLen;
	AesCtx   aes;
	uint64_t txPn;
	uint64_t rxPn;          /* highest accepted */
	TkipKey  tkip;
	WepKey   wep;
} BcmKeySlot;

typedef struct BcmWpaCtx {
	BcmKeySlot pair;
	BcmKeySlot group[4];
	uint8_t  gtkIndex;      /* the group key in use (WPA), for diagnostics */
	uint8_t  wepTx;         /* WEP: the default key we send with */
	uint32_t wepIv;
	int      authenticator; /* we are the AP: TKIP MIC keys the other way */
	uint8_t  lastFail;      /* kWpaFail* from the last decryption */
	uint32_t michaelFailures;

	/* Kept under the old names for the driver's statistics. */
	uint64_t txPn, rxPnLast, gtkRxPnLast;
} BcmWpaCtx;

/* Install. `key` is 5/13 bytes (WEP), 32 (TKIP: TK, then the two MIC keys) or
 * 16 (CCMP). Reinstalling the key a slot already holds keeps its counters
 * (KRACK). `rsc` is the group's starting receive counter, from the
 * handshake, or 0. */
void BcmWpaInstallPairwise(BcmWpaCtx *ctx, uint8_t cipher, const uint8_t *key, uint8_t len);
void BcmWpaInstallGroup(BcmWpaCtx *ctx, uint8_t cipher, const uint8_t *key, uint8_t len,
                        uint8_t keyIndex, uint64_t rsc);

/* Static WEP: the four default keys (len 0 = unset) and the one to send with. */
void BcmWpaSetWep(BcmWpaCtx *ctx, const WepKey keys[4], uint8_t txIndex);

/* CCMP shorthands, as before. */
void BcmWpaInstallKey(BcmWpaCtx *ctx, const uint8_t tk[16]);
void BcmWpaInstallGtk(BcmWpaCtx *ctx, const uint8_t *gtk, uint8_t gtkLen,
                      uint8_t keyIndex);

void BcmWpaClearKey(BcmWpaCtx *ctx);

/* Can we send protected unicast: a pairwise key, or a WEP key to send with. */
int BcmWpaHasKey(const BcmWpaCtx *ctx);
int BcmWpaHasGtk(const BcmWpaCtx *ctx);

/* Encrypt an 802.11 frame in place, with the pairwise key, or the group key
 * `gtkIndex` for a group frame when `group` (an AP's broadcasts), or WEP.
 * The buffer needs 20 bytes of room. Returns the new length, 0 on failure. */
uint32_t BcmWpaEncrypt(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                       uint32_t frameCap, uint32_t hdrLen);
uint32_t BcmWpaEncryptGroup(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                            uint32_t frameCap, uint32_t hdrLen);

/* Decrypt in place: the key is chosen by the frame -- pairwise for unicast
 * when there is one, else the group slot its key ID names. Returns the plain
 * length, or 0 with lastFail saying why. */
uint32_t BcmWpaDecrypt(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                       uint32_t hdrLen);
uint32_t BcmWpaDecryptGroup(BcmWpaCtx *ctx, uint8_t *frame, uint32_t frameLen,
                            uint32_t hdrLen);

#endif /* OS9LIVES_WPA_H */
