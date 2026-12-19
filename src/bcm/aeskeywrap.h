/* os9lives -- AES Key Wrap (RFC 3394)
 *
 * Used by EAPOL to decrypt the GTK (Group Transient Key) from message 3's
 * encrypted key data. The AP encrypts the GTK with the KEK using AES Key
 * Wrap; the station unwraps it with the same KEK.
 *
 * Only unwrap is needed — we never send a GTK.
 *
 * No dynamic allocation, no OS dependency.
 */

#ifndef OS9LIVES_AESKEYWRAP_H
#define OS9LIVES_AESKEYWRAP_H

#include <stdint.h>

#include "aes.h"

/* Unwrap a key that was wrapped with AES Key Wrap (RFC 3394).
 *
 * `kek` is the 16-byte Key Encryption Key (already expanded).
 * `wrapped` is the wrapped key data (n+1 64-bit blocks = (n+1)*8 bytes).
 * `wrappedLen` must be a multiple of 8 and >= 16.
 * `out` receives the unwrapped key (wrappedLen - 8 bytes).
 *
 * Returns the unwrapped key length on success, 0 on integrity failure
 * (the IV check failed — wrong KEK or corrupted data). */
uint32_t AesKeyUnwrap(const AesCtx *kek,
                      const uint8_t *wrapped, uint32_t wrappedLen,
                      uint8_t *out);

#endif /* OS9LIVES_AESKEYWRAP_H */
