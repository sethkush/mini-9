/* os9lives -- SHA-1 based pseudorandom nonce generator
 *
 * Produces nonces for the EAPOL 4-way handshake (SNonce). The 802.11i spec
 * requires a fresh random nonce for each association; using a zero nonce is
 * a protocol violation that a strict AP may reject.
 *
 * The PRNG uses SHA-1 as its core: state is a 20-byte hash that advances
 * deterministically from the seed. On real hardware, seed from
 * DriverServices microsecond timer + MAC address + any radio noise
 * available. Call NonceStir to mix in additional entropy at any time.
 *
 * No dynamic allocation, no OS dependency.
 */

#ifndef OS9LIVES_NONCE_H
#define OS9LIVES_NONCE_H

#include <stdint.h>

#define kNonceStateLen  20  /* SHA-1 digest length */

typedef struct NonceCtx {
	uint8_t  state[kNonceStateLen];
	uint32_t counter;
	int      seeded;
} NonceCtx;

/* Initialise the PRNG from arbitrary seed bytes. */
void NonceInit(NonceCtx *ctx, const uint8_t *seed, uint32_t seedLen);

/* Produce `len` bytes of pseudorandom output. */
void NonceGenerate(NonceCtx *ctx, uint8_t *out, uint32_t len);

/* Mix additional entropy into the state without resetting the counter. */
void NonceStir(NonceCtx *ctx, const uint8_t *entropy, uint32_t len);

#endif /* OS9LIVES_NONCE_H */
