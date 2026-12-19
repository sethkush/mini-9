/* os9lives -- SHA-1 and HMAC-SHA1
 *
 * SHA-1 is needed for the WPA2-PSK key derivation chain:
 *   PBKDF2-SHA1(passphrase, SSID) → PMK
 *   PRF-384(PMK, label, data) → PTK  (uses HMAC-SHA1 internally)
 *   HMAC-SHA1(KCK, EAPOL frame) → MIC
 *
 * SHA-1 is cryptographically broken for collision resistance, but WPA2-PSK
 * uses it as a PRF component where collision resistance is not the security
 * property being relied on. There is no alternative — 802.11i mandates it.
 *
 * No dynamic allocation, no OS dependency, big-endian safe.
 *
 * Source: RFC 3174 (SHA-1), RFC 2104 (HMAC), IEEE 802.11i Section 8.5.1.
 */

#ifndef OS9LIVES_SHA1_H
#define OS9LIVES_SHA1_H

#include <stdint.h>

#define kSha1DigestLen  20
#define kSha1BlockLen   64

typedef struct Sha1Ctx {
	uint32_t state[5];
	uint64_t count;
	uint8_t  buffer[kSha1BlockLen];
} Sha1Ctx;

void Sha1Init(Sha1Ctx *ctx);
void Sha1Update(Sha1Ctx *ctx, const uint8_t *data, uint32_t len);
void Sha1Final(Sha1Ctx *ctx, uint8_t digest[kSha1DigestLen]);

/* One-shot convenience. */
void Sha1Hash(const uint8_t *data, uint32_t len,
              uint8_t digest[kSha1DigestLen]);

/* HMAC-SHA1 (RFC 2104). */
void HmacSha1(const uint8_t *key, uint32_t keyLen,
              const uint8_t *data, uint32_t dataLen,
              uint8_t digest[kSha1DigestLen]);

/* 802.11i PRF-n: pseudo-random function producing `outLen` bytes.
 * Used with outLen=48 for PTK derivation (PRF-384). */
void Prf(const uint8_t *key, uint32_t keyLen,
         const char *label,
         const uint8_t *data, uint32_t dataLen,
         uint8_t *out, uint32_t outLen);

/* PBKDF2-SHA1 (IEEE 802.11i Section 8.5.1 / RFC 2898).
 * Derives a 256-bit PMK from a passphrase and SSID.
 * `iterations` is 4096 per the 802.11i spec. */
void Pbkdf2Sha1(const uint8_t *password, uint32_t passwordLen,
                const uint8_t *salt, uint32_t saltLen,
                uint32_t iterations,
                uint8_t *out, uint32_t outLen);

#endif /* OS9LIVES_SHA1_H */
