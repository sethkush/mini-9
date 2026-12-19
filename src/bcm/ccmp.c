/* os9lives -- CCMP (AES-CCM for 802.11); see ccmp.h
 *
 * CCM mode combines CTR encryption with CBC-MAC authentication.
 * The order is: compute CBC-MAC over AAD + plaintext, then CTR-encrypt
 * both the plaintext and the MAC. Decryption reverses: CTR-decrypt,
 * then verify the MAC.
 *
 * Source: NIST SP 800-38C / RFC 3610, with 802.11i parameters.
 */

#include <stddef.h>
#include <string.h>

#include "ccmp.h"

/* ------------------------------------------------ nonce construction -- */

/* 802.11i nonce: 1 byte priority + 6 bytes A2 (transmitter) + 6 bytes PN.
 * Priority is the QoS TID or 0 for non-QoS. */
static void buildNonce(uint8_t nonce[kCcmpNonceLen],
                       const uint8_t *hdr, uint32_t hdrLen, uint64_t pn) {
	/* Priority: QoS TID from the QoS control field, or 0. */
	if (hdrLen >= 26)
		nonce[0] = hdr[24] & 0x0F;
	else
		nonce[0] = 0;

	/* A2: transmitter address (bytes 10-15 of the MAC header). */
	memcpy(nonce + 1, hdr + 10, 6);

	/* PN, big-endian (most significant byte first). */
	nonce[7]  = (uint8_t)(pn >> 40);
	nonce[8]  = (uint8_t)(pn >> 32);
	nonce[9]  = (uint8_t)(pn >> 24);
	nonce[10] = (uint8_t)(pn >> 16);
	nonce[11] = (uint8_t)(pn >> 8);
	nonce[12] = (uint8_t)(pn);
}

/* ---------------------------------------------- AAD construction -- */

/* 802.11i AAD: the MAC header fields that are authenticated but not
 * encrypted. Frame control with mutable bits masked, addresses, sequence
 * control with sequence number masked (only fragment number authenticated).
 *
 * Returns AAD length (22 for non-QoS, 24 for QoS). */
static uint32_t buildAad(uint8_t *aad, const uint8_t *hdr, uint32_t hdrLen) {
	uint16_t fc;
	uint32_t aadLen;

	/* Frame control: mask retry, power mgmt, more data, order bits. */
	fc  = (uint16_t)(hdr[0] | ((uint16_t)hdr[1] << 8));
	fc &= (uint16_t)~(0x8800 | 0x1000 | 0x2000 | 0x0800);  /* order, PM, MD, retry */
	/* Subtype bits 4-6 are not masked for data frames. */

	aad[0] = (uint8_t)(fc & 0xFF);
	aad[1] = (uint8_t)(fc >> 8);

	/* A1, A2, A3. */
	memcpy(aad + 2, hdr + 4, 18);    /* 3 addresses = 18 bytes */

	/* Sequence control: mask the sequence number (bits 4-15), keep fragment. */
	aad[20] = hdr[22] & 0x0F;
	aad[21] = 0;

	aadLen = 22;

	/* QoS control: TID only, masked. */
	if (hdrLen >= 26) {
		aad[22] = hdr[24] & 0x0F;
		aad[23] = 0;
		aadLen = 24;
	}

	return aadLen;
}

/* -------------------------------------------- CCM block operations -- */

/* XOR a 16-byte block: dst ^= src. */
static void xorBlock(uint8_t *dst, const uint8_t *src) {
	int i;
	for (i = 0; i < 16; i++) dst[i] ^= src[i];
}

/* Build the CCM B_0 block (first CBC-MAC input).
 * Flags: Adata=1 (bit 6), M'=3 (bits 3-5, encoding M=8), L'=1 (bits 0-2, encoding L=2). */
static void buildB0(uint8_t b0[16], const uint8_t nonce[kCcmpNonceLen],
                    uint32_t payloadLen) {
	b0[0] = 0x59;   /* 0 1 011 001: Adata | M'=3 | L'=1 */
	memcpy(b0 + 1, nonce, kCcmpNonceLen);
	b0[14] = (uint8_t)(payloadLen >> 8);
	b0[15] = (uint8_t)(payloadLen);
}

/* Build a CTR-mode counter block A_i. */
static void buildCtr(uint8_t a[16], const uint8_t nonce[kCcmpNonceLen],
                     uint16_t counter) {
	a[0] = 0x01;    /* L'=1 */
	memcpy(a + 1, nonce, kCcmpNonceLen);
	a[14] = (uint8_t)(counter >> 8);
	a[15] = (uint8_t)(counter);
}

/* Compute the CBC-MAC over AAD + plaintext. */
static void cbcMac(const AesCtx *ctx, const uint8_t b0[16],
                   const uint8_t *aad, uint32_t aadLen,
                   const uint8_t *plain, uint32_t plainLen,
                   uint8_t mic[kCcmpMicLen]) {
	uint8_t x[16];
	uint32_t i, pos;

	/* Start with B_0. */
	memcpy(x, b0, 16);
	AesEncrypt(ctx, x);

	/* AAD: prepend 2-byte length, pad to 16-byte boundary. */
	{
		uint8_t block[16];
		memset(block, 0, 16);
		block[0] = (uint8_t)(aadLen >> 8);
		block[1] = (uint8_t)(aadLen);

		/* Copy up to 14 bytes of AAD into the first block (after the 2-byte length). */
		for (i = 0; i < aadLen && i < 14; i++)
			block[2 + i] = aad[i];
		xorBlock(x, block);
		AesEncrypt(ctx, x);

		/* Remaining AAD in 16-byte blocks. */
		pos = 14;
		while (pos < aadLen) {
			memset(block, 0, 16);
			for (i = 0; pos + i < aadLen && i < 16; i++)
				block[i] = aad[pos + i];
			xorBlock(x, block);
			AesEncrypt(ctx, x);
			pos += 16;
		}
	}

	/* Plaintext in 16-byte blocks. */
	pos = 0;
	while (pos < plainLen) {
		uint8_t block[16];
		memset(block, 0, 16);
		for (i = 0; pos + i < plainLen && i < 16; i++)
			block[i] = plain[pos + i];
		xorBlock(x, block);
		AesEncrypt(ctx, x);
		pos += 16;
	}

	/* The MIC is the first M bytes of the final CBC-MAC output. */
	memcpy(mic, x, kCcmpMicLen);
}

/* CTR-mode encryption/decryption (they are the same operation). */
static void ctrCrypt(const AesCtx *ctx, const uint8_t nonce[kCcmpNonceLen],
                     uint8_t *data, uint32_t dataLen) {
	uint16_t counter = 1;   /* A_0 is for the MIC; data starts at A_1 */
	uint32_t pos = 0;

	while (pos < dataLen) {
		uint8_t keystream[16];
		uint32_t i, chunk;

		buildCtr(keystream, nonce, counter);
		AesEncrypt(ctx, keystream);

		chunk = dataLen - pos;
		if (chunk > 16) chunk = 16;

		for (i = 0; i < chunk; i++)
			data[pos + i] ^= keystream[i];

		pos += chunk;
		counter++;
	}
}

/* Encrypt/decrypt the MIC with counter A_0. */
static void ctrMic(const AesCtx *ctx, const uint8_t nonce[kCcmpNonceLen],
                   uint8_t mic[kCcmpMicLen]) {
	uint8_t keystream[16];
	int i;

	buildCtr(keystream, nonce, 0);
	AesEncrypt(ctx, keystream);

	for (i = 0; i < kCcmpMicLen; i++)
		mic[i] ^= keystream[i];
}

/* ------------------------------------------------ CCMP header -- */

static void buildCcmpHeader(uint8_t hdr[kCcmpHeaderLen],
                            uint64_t pn, uint8_t keyId) {
	hdr[0] = (uint8_t)(pn);
	hdr[1] = (uint8_t)(pn >> 8);
	hdr[2] = 0;                      /* reserved */
	hdr[3] = (uint8_t)((keyId << 6) | 0x20);  /* ExtIV always set */
	hdr[4] = (uint8_t)(pn >> 16);
	hdr[5] = (uint8_t)(pn >> 24);
	hdr[6] = (uint8_t)(pn >> 32);
	hdr[7] = (uint8_t)(pn >> 40);
}

static uint64_t extractPn(const uint8_t ccmpHdr[kCcmpHeaderLen]) {
	return (uint64_t)ccmpHdr[0] |
	       ((uint64_t)ccmpHdr[1] << 8) |
	       ((uint64_t)ccmpHdr[4] << 16) |
	       ((uint64_t)ccmpHdr[5] << 24) |
	       ((uint64_t)ccmpHdr[6] << 32) |
	       ((uint64_t)ccmpHdr[7] << 40);
}

/* ============================================= public interface == */

uint32_t CcmpEncrypt(const AesCtx *ctx,
                     const uint8_t *hdr, uint32_t hdrLen,
                     uint8_t *data, uint32_t dataCap, uint32_t dataLen,
                     uint64_t pn, uint8_t keyId) {
	uint8_t nonce[kCcmpNonceLen];
	uint8_t aad[24];
	uint32_t aadLen;
	uint8_t b0[16];
	uint8_t mic[kCcmpMicLen];
	uint32_t totalLen;

	if (ctx == NULL || hdr == NULL || data == NULL) return 0;
	if (hdrLen < 24) return 0;

	totalLen = kCcmpHeaderLen + dataLen + kCcmpMicLen;
	if (totalLen > dataCap) return 0;

	/* Build the nonce and AAD from the MAC header. */
	buildNonce(nonce, hdr, hdrLen, pn);
	aadLen = buildAad(aad, hdr, hdrLen);
	buildB0(b0, nonce, dataLen);

	/* Compute the MIC over the plaintext BEFORE encrypting. */
	cbcMac(ctx, b0, aad, aadLen, data, dataLen, mic);

	/* Move plaintext to make room for the CCMP header. */
	memmove(data + kCcmpHeaderLen, data, dataLen);

	/* Write the CCMP header. */
	buildCcmpHeader(data, pn, keyId);

	/* CTR-encrypt the plaintext (now at data + 8). */
	ctrCrypt(ctx, nonce, data + kCcmpHeaderLen, dataLen);

	/* CTR-encrypt the MIC with counter 0. */
	ctrMic(ctx, nonce, mic);

	/* Append the encrypted MIC. */
	memcpy(data + kCcmpHeaderLen + dataLen, mic, kCcmpMicLen);

	return totalLen;
}

uint32_t CcmpDecrypt(const AesCtx *ctx,
                     const uint8_t *hdr, uint32_t hdrLen,
                     uint8_t *data, uint32_t dataLen,
                     uint64_t *pnOut) {
	uint8_t nonce[kCcmpNonceLen];
	uint8_t aad[24];
	uint32_t aadLen;
	uint8_t b0[16];
	uint8_t mic[kCcmpMicLen], computed[kCcmpMicLen];
	uint64_t pn;
	uint32_t plainLen;

	if (ctx == NULL || hdr == NULL || data == NULL) return 0;
	if (hdrLen < 24) return 0;
	if (dataLen < kCcmpHeaderLen + kCcmpMicLen) return 0;

	plainLen = dataLen - kCcmpHeaderLen - kCcmpMicLen;

	/* Extract the PN from the CCMP header. */
	pn = extractPn(data);
	if (pnOut != NULL) *pnOut = pn;

	buildNonce(nonce, hdr, hdrLen, pn);

	/* Extract and CTR-decrypt the MIC (last 8 bytes). */
	memcpy(mic, data + kCcmpHeaderLen + plainLen, kCcmpMicLen);
	ctrMic(ctx, nonce, mic);

	/* CTR-decrypt the ciphertext. */
	ctrCrypt(ctx, nonce, data + kCcmpHeaderLen, plainLen);

	/* Compute the expected MIC over the now-decrypted plaintext. */
	aadLen = buildAad(aad, hdr, hdrLen);
	buildB0(b0, nonce, plainLen);
	cbcMac(ctx, b0, aad, aadLen, data + kCcmpHeaderLen, plainLen, computed);

	/* Constant-time comparison to prevent timing attacks. */
	{
		uint8_t diff = 0;
		int i;
		for (i = 0; i < kCcmpMicLen; i++)
			diff |= mic[i] ^ computed[i];
		if (diff != 0) return 0;
	}

	/* Move plaintext over the CCMP header. */
	memmove(data, data + kCcmpHeaderLen, plainLen);

	return plainLen;
}
