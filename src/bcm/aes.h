/* os9lives -- AES-128 block cipher
 *
 * 802.11 CCMP uses AES-128 exclusively — no 192 or 256. So this implements
 * only the 128-bit key size: 10 rounds, 16-byte block, 16-byte key.
 *
 * The implementation is table-based (four 256-entry lookup tables for the
 * forward cipher, four for the inverse). The tables are 8KB total and live
 * in const/BSS, not on the heap. On a G4 this is the right trade: the
 * alternative is computing SubBytes from the GF(2^8) inverse on every call,
 * which is both slower and harder to get right.
 *
 * No dynamic allocation, no OS dependency, big-endian safe.
 *
 * Source: FIPS 197 (the AES specification). Test vectors are from NIST
 * SP 800-38A, Appendix F.
 */

#ifndef OS9LIVES_AES_H
#define OS9LIVES_AES_H

#include <stdint.h>

#define kAesBlockSize  16
#define kAesKeySize    16    /* AES-128 only */
#define kAesRounds     10
#define kAesExpandedKeyWords ((kAesRounds + 1) * 4)   /* 44 */

typedef struct AesCtx {
	uint32_t ek[kAesExpandedKeyWords];   /* encryption round keys */
	uint32_t dk[kAesExpandedKeyWords];   /* decryption round keys */
} AesCtx;

/* Expand a 16-byte key into round keys for both directions. */
void AesSetKey(AesCtx *ctx, const uint8_t key[kAesKeySize]);

/* Encrypt one 16-byte block in place. */
void AesEncrypt(const AesCtx *ctx, uint8_t block[kAesBlockSize]);

/* Decrypt one 16-byte block in place. */
void AesDecrypt(const AesCtx *ctx, uint8_t block[kAesBlockSize]);

#endif /* OS9LIVES_AES_H */
