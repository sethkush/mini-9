/* os9lives -- the older 802.11 ciphers: WEP and TKIP, and what they rest on
 *
 * OpenFWWF has no hardware crypto, so these run on the G4, like CCMP. All in
 * one place because they share RC4 and the CRC-32 ICV:
 *
 *   MD5, HMAC-MD5   EAPOL-Key MICs of descriptor version 1 (WPA/TKIP), and
 *                   Apple's AirPort password hash
 *   RC4             WEP and TKIP, and the version-1 key data wrapping
 *   CRC-32          the WEP/TKIP integrity check value
 *   Michael         TKIP's message integrity code
 *   TKIP key mixing phase 1 and 2: a fresh RC4 key per frame
 *
 * Frames are 802.11 frames from the frame control on, `hdrLen` bytes of
 * header (24, or 26 with QoS). Encryption works in place and needs room for
 * the growth: 8 bytes for WEP (IV and ICV), 20 for TKIP (IV, MIC, ICV).
 *
 * Sources: IEEE 802.11-2007 8.2.1 (WEP) and 8.3.2 (TKIP); RFC 1321 (MD5),
 * RFC 2104 (HMAC). No allocation, no OS dependency.
 */

#ifndef OS9LIVES_WCRYPT_H
#define OS9LIVES_WCRYPT_H

#include <stdint.h>

/* ------------------------------------------------------------- MD5 --- */

typedef struct Md5Ctx {
	uint32_t state[4];
	uint64_t count;            /* bytes */
	uint8_t  buf[64];
} Md5Ctx;

void Md5Init(Md5Ctx *c);
void Md5Update(Md5Ctx *c, const uint8_t *p, uint32_t n);
void Md5Final(Md5Ctx *c, uint8_t out[16]);
void Md5(const uint8_t *p, uint32_t n, uint8_t out[16]);
void HmacMd5(const uint8_t *key, uint32_t keyLen, const uint8_t *msg,
             uint32_t msgLen, uint8_t out[16]);

/* ------------------------------------------------------------- RC4 --- */

typedef struct Rc4Ctx {
	uint8_t s[256];
	uint8_t i, j;
} Rc4Ctx;

void Rc4Init(Rc4Ctx *c, const uint8_t *key, uint32_t keyLen);
void Rc4Skip(Rc4Ctx *c, uint32_t n);
void Rc4Crypt(Rc4Ctx *c, uint8_t *p, uint32_t n);

uint32_t WCrc32(const uint8_t *p, uint32_t n);

/* --------------------------------------------------------- Michael --- */

/* MIC over DA, SA, priority, three zeros, then the MSDU. */
void MichaelRaw(const uint8_t key[8], const uint8_t *p, uint32_t n, uint8_t mic[8]);
void Michael(const uint8_t key[8], const uint8_t da[6], const uint8_t sa[6],
             uint8_t priority, const uint8_t *data, uint32_t n, uint8_t mic[8]);

/* ------------------------------------------------------------ TKIP --- */

/* The per-frame RC4 key from the temporal key, transmitter address and TSC. */
void TkipPhase1(uint16_t ttak[5], const uint8_t tk[16], const uint8_t ta[6],
                uint32_t iv32);
void TkipPhase2(uint8_t rc4key[16], const uint8_t tk[16], const uint16_t ttak[5],
                uint16_t iv16);

/* One TKIP key: 32 bytes as delivered by the handshake -- the temporal key,
 * then the Michael key the authenticator transmits with, then the one the
 * supplicant does. `fromAuth` says which side WE are. */
typedef struct TkipKey {
	uint8_t  tk[16];
	uint8_t  txMic[8], rxMic[8];
	uint64_t txTsc;            /* next to send */
	uint64_t rxTsc;            /* highest accepted */
	int      rxAny;            /* nothing received yet: any TSC goes */
	/* Phase 1 depends only on the upper 32 bits; cached per direction. */
	uint32_t txIv32, rxIv32;
	uint8_t  rxTa[6];
	uint16_t txTtak[5], rxTtak[5];
	int      txTtakOk, rxTtakOk;
} TkipKey;

void TkipSetKey(TkipKey *k, const uint8_t key[32], int weAreAuthenticator);

typedef enum TkipResult {
	kTkipOk = 0,
	kTkipShort,
	kTkipBadIcv,               /* wrong key, or damaged: not an attack sign */
	kTkipReplay,
	kTkipBadMic                /* ICV good, MIC bad: count it (countermeasures) */
} TkipResult;

/* In place. Returns the new length, 0 if there is no room. */
uint32_t TkipEncrypt(TkipKey *k, uint8_t keyId, uint8_t *frame, uint32_t len,
                     uint32_t cap, uint32_t hdrLen);

/* In place; on kTkipOk *outLen is the plain frame (IV, MIC, ICV gone,
 * Protected bit cleared). */
TkipResult TkipDecrypt(TkipKey *k, uint8_t *frame, uint32_t len,
                       uint32_t hdrLen, uint32_t *outLen);

/* ------------------------------------------------------------- WEP --- */

typedef struct WepKey {
	uint8_t  key[13];
	uint8_t  len;              /* 5 or 13; 0 = none */
} WepKey;

/* `iv` is the 24-bit IV to use; the caller picks it (a counter). */
uint32_t WepEncrypt(const WepKey *k, uint8_t keyId, uint32_t iv, uint8_t *frame,
                    uint32_t len, uint32_t cap, uint32_t hdrLen);

/* Returns the plain length, 0 if the ICV does not check. */
uint32_t WepDecrypt(const WepKey *k, uint8_t *frame, uint32_t len, uint32_t hdrLen);

/* Apple's AirPort password -> WEP key: 13 bytes (`longKey`) or 5. The MD5
 * rounds after the first run from a zeroed state, as Apple's code does
 * (docs/airport-re/wirelessapi.md, WirelessEncrypt). */
void AppleWepHash(const char *password, uint8_t *key, int longKey);

/* The Software Base Station's key from its password, as Apple's library made
 * it (docs/airport-re/swbs.md §2): $ or 0x and 10 or 26 hex digits, or a
 * quoted 5 or 13 characters, as written; anything else through the hash to
 * 40 bits. Returns the length, 5 or 13; 0 (open) for an empty password. */
int AppleApKey(const char *password, uint8_t key[13]);

#endif /* OS9LIVES_WCRYPT_H */
