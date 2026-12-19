/* os9lives -- CCMP (802.11i AES-CCM encryption)
 *
 * CCMP is the mandatory cipher for WPA2. It uses AES-128 in CCM mode
 * (Counter with CBC-MAC) to provide both confidentiality and integrity.
 *
 * Parameters fixed by 802.11i:
 *   - M = 8 (MIC is 8 bytes)
 *   - L = 2 (length field is 2 bytes, allowing payloads up to 65535)
 *   - Nonce = 13 bytes (priority 1 + A2 6 + PN 6)
 *
 * The CCMP header is 8 bytes prepended to the encrypted payload:
 *   [PN0] [PN1] [reserved] [KeyID|ExtIV] [PN2] [PN3] [PN4] [PN5]
 *
 * The 48-bit PN (Packet Number) is the replay counter and the nonce's
 * varying component. It must never repeat for a given key.
 *
 * No dynamic allocation, no OS dependency.
 *
 * Sources: IEEE 802.11i-2004, NIST SP 800-38C (CCM mode), RFC 3610.
 */

#ifndef OS9LIVES_CCMP_H
#define OS9LIVES_CCMP_H

#include <stdint.h>

#include "aes.h"

#define kCcmpHeaderLen   8
#define kCcmpMicLen      8
#define kCcmpNonceLen    13

/* Encrypt a frame payload in place, prepending the CCMP header and
 * appending the MIC.
 *
 * `hdr` is the 802.11 MAC header (used to construct the AAD and nonce).
 * `hdrLen` is 24 or 26 (QoS). `data` points to the plaintext payload;
 * on output it contains [CCMP header 8][ciphertext][MIC 8].
 * `dataCap` is the buffer capacity; it must be >= dataLen + 16.
 * `dataLen` is the plaintext length.
 * `pn` is the 48-bit packet number.
 * `keyId` is the key index (0-3).
 *
 * Returns the total output length (hdr + cipher + MIC), or 0 on failure. */
uint32_t CcmpEncrypt(const AesCtx *ctx,
                     const uint8_t *hdr, uint32_t hdrLen,
                     uint8_t *data, uint32_t dataCap, uint32_t dataLen,
                     uint64_t pn, uint8_t keyId);

/* Decrypt a frame payload in place, verifying the MIC.
 *
 * `data` points to [CCMP header 8][ciphertext][MIC 8]. On success, the
 * plaintext replaces the ciphertext and the function returns the plaintext
 * length (dataLen - kCcmpHeaderLen - kCcmpMicLen). On MIC failure or
 * any other error, returns 0.
 *
 * The PN is extracted from the CCMP header and stored in `*pnOut` if
 * non-NULL, for the caller's replay check. */
uint32_t CcmpDecrypt(const AesCtx *ctx,
                     const uint8_t *hdr, uint32_t hdrLen,
                     uint8_t *data, uint32_t dataLen,
                     uint64_t *pnOut);

#endif /* OS9LIVES_CCMP_H */
