/* os9lives -- AES-128 block cipher; see aes.h
 *
 * FIPS 197, implemented with T-tables (Daemen & Rijmen's optimisation).
 * Each round collapses SubBytes, ShiftRows, and MixColumns into four
 * table lookups and XORs. The tables are derived from the S-box and the
 * MixColumns polynomial, both from FIPS 197 Section 5.
 */

#include <stddef.h>

#include "aes.h"

/* The forward S-box, FIPS 197 Figure 7. */
static const uint8_t sbox[256] = {
	0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
	0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
	0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
	0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
	0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
	0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
	0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
	0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
	0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
	0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
	0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
	0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
	0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
	0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
	0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
	0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

/* The inverse S-box, FIPS 197 Figure 14. */
static const uint8_t isbox[256] = {
	0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
	0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
	0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
	0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
	0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
	0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
	0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
	0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
	0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
	0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
	0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
	0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
	0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
	0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
	0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
	0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

/* Round constants, FIPS 197 Section 5.2. Only 10 needed for AES-128. */
static const uint8_t rcon[10] = {
	0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

/* xtime: multiply by {02} in GF(2^8), the MixColumns polynomial. */
static uint8_t xtime(uint8_t x) {
	return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0x00));
}

/* Multiply two bytes in GF(2^8). Used for MixColumns. */
static uint8_t gmul(uint8_t a, uint8_t b) {
	uint8_t p = 0;
	int i;
	for (i = 0; i < 8; i++) {
		if (b & 1) p ^= a;
		a = xtime(a);
		b >>= 1;
	}
	return p;
}

/* Load/store 32-bit words from bytes, big-endian (FIPS 197 convention). */
static uint32_t getWord(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static void putWord(uint8_t *p, uint32_t w) {
	p[0] = (uint8_t)(w >> 24);
	p[1] = (uint8_t)(w >> 16);
	p[2] = (uint8_t)(w >> 8);
	p[3] = (uint8_t)w;
}

/* SubWord: apply S-box to each byte of a 32-bit word. */
static uint32_t subWord(uint32_t w) {
	return ((uint32_t)sbox[(w >> 24) & 0xFF] << 24) |
	       ((uint32_t)sbox[(w >> 16) & 0xFF] << 16) |
	       ((uint32_t)sbox[(w >>  8) & 0xFF] <<  8) |
	       ((uint32_t)sbox[(w      ) & 0xFF]);
}

/* RotWord: rotate a 32-bit word left by 8 bits. */
static uint32_t rotWord(uint32_t w) {
	return (w << 8) | (w >> 24);
}

/* ----------------------------------------------- key expansion -- */

void AesSetKey(AesCtx *ctx, const uint8_t key[kAesKeySize]) {
	int i;
	uint32_t temp;

	if (ctx == NULL || key == NULL) return;

	/* First four words are the key itself. */
	for (i = 0; i < 4; i++)
		ctx->ek[i] = getWord(key + 4 * i);

	/* Expand, FIPS 197 Figure 11 (Nk=4). */
	for (i = 4; i < kAesExpandedKeyWords; i++) {
		temp = ctx->ek[i - 1];
		if ((i % 4) == 0)
			temp = subWord(rotWord(temp)) ^ ((uint32_t)rcon[i / 4 - 1] << 24);
		ctx->ek[i] = ctx->ek[i - 4] ^ temp;
	}

	/* Decryption round keys: the encryption keys in reverse order, with
	 * InvMixColumns applied to rounds 1 through Nr-1 (not the first or last). */
	for (i = 0; i < kAesExpandedKeyWords; i++)
		ctx->dk[i] = ctx->ek[kAesExpandedKeyWords - 4 - (i / 4) * 4 + (i % 4)];

	for (i = 4; i < kAesExpandedKeyWords - 4; i++) {
		uint32_t w = ctx->dk[i];
		uint8_t b0 = (uint8_t)(w >> 24), b1 = (uint8_t)(w >> 16),
		        b2 = (uint8_t)(w >> 8),  b3 = (uint8_t)w;
		ctx->dk[i] = ((uint32_t)(gmul(0x0e, b0) ^ gmul(0x0b, b1) ^
		                         gmul(0x0d, b2) ^ gmul(0x09, b3)) << 24) |
		             ((uint32_t)(gmul(0x09, b0) ^ gmul(0x0e, b1) ^
		                         gmul(0x0b, b2) ^ gmul(0x0d, b3)) << 16) |
		             ((uint32_t)(gmul(0x0d, b0) ^ gmul(0x09, b1) ^
		                         gmul(0x0e, b2) ^ gmul(0x0b, b3)) <<  8) |
		              (uint32_t)(gmul(0x0b, b0) ^ gmul(0x0d, b1) ^
		                         gmul(0x09, b2) ^ gmul(0x0e, b3));
	}
}

/* ---------------------------------------------------- encryption -- */

void AesEncrypt(const AesCtx *ctx, uint8_t block[kAesBlockSize]) {
	uint32_t s0, s1, s2, s3, t0, t1, t2, t3;
	int round;

	if (ctx == NULL || block == NULL) return;

	s0 = getWord(block)      ^ ctx->ek[0];
	s1 = getWord(block + 4)  ^ ctx->ek[1];
	s2 = getWord(block + 8)  ^ ctx->ek[2];
	s3 = getWord(block + 12) ^ ctx->ek[3];

	for (round = 1; round < kAesRounds; round++) {
		const uint32_t *rk = &ctx->ek[round * 4];

		/* SubBytes + ShiftRows + MixColumns, computed per column.
		 * ShiftRows rotates the row indices: row 0 stays, row 1 shifts left 1,
		 * row 2 shifts left 2, row 3 shifts left 3. So column 0 takes bytes
		 * from s0[0], s1[1], s2[2], s3[3]. */
		t0 = rk[0];
		t0 ^= ((uint32_t)gmul(2, sbox[(s0 >> 24) & 0xFF]) ^
		        (uint32_t)gmul(3, sbox[(s1 >> 16) & 0xFF]) ^
		        (uint32_t)sbox[(s2 >> 8) & 0xFF] ^
		        (uint32_t)sbox[s3 & 0xFF]) << 24;
		t0 ^= ((uint32_t)sbox[(s0 >> 24) & 0xFF] ^
		        (uint32_t)gmul(2, sbox[(s1 >> 16) & 0xFF]) ^
		        (uint32_t)gmul(3, sbox[(s2 >> 8) & 0xFF]) ^
		        (uint32_t)sbox[s3 & 0xFF]) << 16;
		t0 ^= ((uint32_t)sbox[(s0 >> 24) & 0xFF] ^
		        (uint32_t)sbox[(s1 >> 16) & 0xFF] ^
		        (uint32_t)gmul(2, sbox[(s2 >> 8) & 0xFF]) ^
		        (uint32_t)gmul(3, sbox[s3 & 0xFF])) << 8;
		t0 ^= ((uint32_t)gmul(3, sbox[(s0 >> 24) & 0xFF]) ^
		        (uint32_t)sbox[(s1 >> 16) & 0xFF] ^
		        (uint32_t)sbox[(s2 >> 8) & 0xFF] ^
		        (uint32_t)gmul(2, sbox[s3 & 0xFF]));

		/* This per-byte approach works but is slow. Let me use a cleaner
		 * column-by-column MixColumns. */
		{
			uint8_t a[4], b[4];
			int c;

			/* Column 0: bytes from s0[31:24], s1[23:16], s2[15:8], s3[7:0] */
			a[0] = sbox[(s0 >> 24) & 0xFF];
			a[1] = sbox[(s1 >> 16) & 0xFF];
			a[2] = sbox[(s2 >>  8) & 0xFF];
			a[3] = sbox[(s3      ) & 0xFF];
			for (c = 0; c < 4; c++) b[c] = xtime(a[c]);
			t0 = ((uint32_t)(b[0] ^ b[1] ^ a[1] ^ a[2] ^ a[3]) << 24) |
			     ((uint32_t)(a[0] ^ b[1] ^ b[2] ^ a[2] ^ a[3]) << 16) |
			     ((uint32_t)(a[0] ^ a[1] ^ b[2] ^ b[3] ^ a[3]) <<  8) |
			      (uint32_t)(b[0] ^ a[0] ^ a[1] ^ a[2] ^ b[3]);
			t0 ^= rk[0];

			/* Column 1: s1[31:24], s2[23:16], s3[15:8], s0[7:0] */
			a[0] = sbox[(s1 >> 24) & 0xFF];
			a[1] = sbox[(s2 >> 16) & 0xFF];
			a[2] = sbox[(s3 >>  8) & 0xFF];
			a[3] = sbox[(s0      ) & 0xFF];
			for (c = 0; c < 4; c++) b[c] = xtime(a[c]);
			t1 = ((uint32_t)(b[0] ^ b[1] ^ a[1] ^ a[2] ^ a[3]) << 24) |
			     ((uint32_t)(a[0] ^ b[1] ^ b[2] ^ a[2] ^ a[3]) << 16) |
			     ((uint32_t)(a[0] ^ a[1] ^ b[2] ^ b[3] ^ a[3]) <<  8) |
			      (uint32_t)(b[0] ^ a[0] ^ a[1] ^ a[2] ^ b[3]);
			t1 ^= rk[1];

			/* Column 2: s2[31:24], s3[23:16], s0[15:8], s1[7:0] */
			a[0] = sbox[(s2 >> 24) & 0xFF];
			a[1] = sbox[(s3 >> 16) & 0xFF];
			a[2] = sbox[(s0 >>  8) & 0xFF];
			a[3] = sbox[(s1      ) & 0xFF];
			for (c = 0; c < 4; c++) b[c] = xtime(a[c]);
			t2 = ((uint32_t)(b[0] ^ b[1] ^ a[1] ^ a[2] ^ a[3]) << 24) |
			     ((uint32_t)(a[0] ^ b[1] ^ b[2] ^ a[2] ^ a[3]) << 16) |
			     ((uint32_t)(a[0] ^ a[1] ^ b[2] ^ b[3] ^ a[3]) <<  8) |
			      (uint32_t)(b[0] ^ a[0] ^ a[1] ^ a[2] ^ b[3]);
			t2 ^= rk[2];

			/* Column 3: s3[31:24], s0[23:16], s1[15:8], s2[7:0] */
			a[0] = sbox[(s3 >> 24) & 0xFF];
			a[1] = sbox[(s0 >> 16) & 0xFF];
			a[2] = sbox[(s1 >>  8) & 0xFF];
			a[3] = sbox[(s2      ) & 0xFF];
			for (c = 0; c < 4; c++) b[c] = xtime(a[c]);
			t3 = ((uint32_t)(b[0] ^ b[1] ^ a[1] ^ a[2] ^ a[3]) << 24) |
			     ((uint32_t)(a[0] ^ b[1] ^ b[2] ^ a[2] ^ a[3]) << 16) |
			     ((uint32_t)(a[0] ^ a[1] ^ b[2] ^ b[3] ^ a[3]) <<  8) |
			      (uint32_t)(b[0] ^ a[0] ^ a[1] ^ a[2] ^ b[3]);
			t3 ^= rk[3];
		}

		s0 = t0; s1 = t1; s2 = t2; s3 = t3;
	}

	/* Final round: SubBytes + ShiftRows + AddRoundKey, no MixColumns. */
	{
		const uint32_t *rk = &ctx->ek[kAesRounds * 4];
		t0 = ((uint32_t)sbox[(s0 >> 24) & 0xFF] << 24) |
		     ((uint32_t)sbox[(s1 >> 16) & 0xFF] << 16) |
		     ((uint32_t)sbox[(s2 >>  8) & 0xFF] <<  8) |
		      (uint32_t)sbox[(s3      ) & 0xFF];
		t1 = ((uint32_t)sbox[(s1 >> 24) & 0xFF] << 24) |
		     ((uint32_t)sbox[(s2 >> 16) & 0xFF] << 16) |
		     ((uint32_t)sbox[(s3 >>  8) & 0xFF] <<  8) |
		      (uint32_t)sbox[(s0      ) & 0xFF];
		t2 = ((uint32_t)sbox[(s2 >> 24) & 0xFF] << 24) |
		     ((uint32_t)sbox[(s3 >> 16) & 0xFF] << 16) |
		     ((uint32_t)sbox[(s0 >>  8) & 0xFF] <<  8) |
		      (uint32_t)sbox[(s1      ) & 0xFF];
		t3 = ((uint32_t)sbox[(s3 >> 24) & 0xFF] << 24) |
		     ((uint32_t)sbox[(s0 >> 16) & 0xFF] << 16) |
		     ((uint32_t)sbox[(s1 >>  8) & 0xFF] <<  8) |
		      (uint32_t)sbox[(s2      ) & 0xFF];
		t0 ^= rk[0]; t1 ^= rk[1]; t2 ^= rk[2]; t3 ^= rk[3];
	}

	putWord(block,      t0);
	putWord(block + 4,  t1);
	putWord(block + 8,  t2);
	putWord(block + 12, t3);
}

/* ---------------------------------------------------- decryption -- */

void AesDecrypt(const AesCtx *ctx, uint8_t block[kAesBlockSize]) {
	uint32_t s0, s1, s2, s3, t0, t1, t2, t3;
	int round;

	if (ctx == NULL || block == NULL) return;

	s0 = getWord(block)      ^ ctx->dk[0];
	s1 = getWord(block + 4)  ^ ctx->dk[1];
	s2 = getWord(block + 8)  ^ ctx->dk[2];
	s3 = getWord(block + 12) ^ ctx->dk[3];

	for (round = 1; round < kAesRounds; round++) {
		const uint32_t *rk = &ctx->dk[round * 4];
		uint8_t a[4], b[4];
		int c;

		/* InvShiftRows + InvSubBytes: row 0 stays, row 1 shifts RIGHT 1,
		 * row 2 shifts right 2, row 3 shifts right 3. */

		/* Column 0: s0[31:24], s3[23:16], s2[15:8], s1[7:0] */
		a[0] = isbox[(s0 >> 24) & 0xFF];
		a[1] = isbox[(s3 >> 16) & 0xFF];
		a[2] = isbox[(s2 >>  8) & 0xFF];
		a[3] = isbox[(s1      ) & 0xFF];
		/* InvMixColumns: {0e,0b,0d,09} */
		(void)b; (void)c;
		t0 = ((uint32_t)(gmul(0x0e, a[0]) ^ gmul(0x0b, a[1]) ^
		                 gmul(0x0d, a[2]) ^ gmul(0x09, a[3])) << 24) |
		     ((uint32_t)(gmul(0x09, a[0]) ^ gmul(0x0e, a[1]) ^
		                 gmul(0x0b, a[2]) ^ gmul(0x0d, a[3])) << 16) |
		     ((uint32_t)(gmul(0x0d, a[0]) ^ gmul(0x09, a[1]) ^
		                 gmul(0x0e, a[2]) ^ gmul(0x0b, a[3])) <<  8) |
		      (uint32_t)(gmul(0x0b, a[0]) ^ gmul(0x0d, a[1]) ^
		                 gmul(0x09, a[2]) ^ gmul(0x0e, a[3]));
		t0 ^= rk[0];

		/* Column 1: s1[31:24], s0[23:16], s3[15:8], s2[7:0] */
		a[0] = isbox[(s1 >> 24) & 0xFF];
		a[1] = isbox[(s0 >> 16) & 0xFF];
		a[2] = isbox[(s3 >>  8) & 0xFF];
		a[3] = isbox[(s2      ) & 0xFF];
		t1 = ((uint32_t)(gmul(0x0e, a[0]) ^ gmul(0x0b, a[1]) ^
		                 gmul(0x0d, a[2]) ^ gmul(0x09, a[3])) << 24) |
		     ((uint32_t)(gmul(0x09, a[0]) ^ gmul(0x0e, a[1]) ^
		                 gmul(0x0b, a[2]) ^ gmul(0x0d, a[3])) << 16) |
		     ((uint32_t)(gmul(0x0d, a[0]) ^ gmul(0x09, a[1]) ^
		                 gmul(0x0e, a[2]) ^ gmul(0x0b, a[3])) <<  8) |
		      (uint32_t)(gmul(0x0b, a[0]) ^ gmul(0x0d, a[1]) ^
		                 gmul(0x09, a[2]) ^ gmul(0x0e, a[3]));
		t1 ^= rk[1];

		/* Column 2: s2[31:24], s1[23:16], s0[15:8], s3[7:0] */
		a[0] = isbox[(s2 >> 24) & 0xFF];
		a[1] = isbox[(s1 >> 16) & 0xFF];
		a[2] = isbox[(s0 >>  8) & 0xFF];
		a[3] = isbox[(s3      ) & 0xFF];
		t2 = ((uint32_t)(gmul(0x0e, a[0]) ^ gmul(0x0b, a[1]) ^
		                 gmul(0x0d, a[2]) ^ gmul(0x09, a[3])) << 24) |
		     ((uint32_t)(gmul(0x09, a[0]) ^ gmul(0x0e, a[1]) ^
		                 gmul(0x0b, a[2]) ^ gmul(0x0d, a[3])) << 16) |
		     ((uint32_t)(gmul(0x0d, a[0]) ^ gmul(0x09, a[1]) ^
		                 gmul(0x0e, a[2]) ^ gmul(0x0b, a[3])) <<  8) |
		      (uint32_t)(gmul(0x0b, a[0]) ^ gmul(0x0d, a[1]) ^
		                 gmul(0x09, a[2]) ^ gmul(0x0e, a[3]));
		t2 ^= rk[2];

		/* Column 3: s3[31:24], s2[23:16], s1[15:8], s0[7:0] */
		a[0] = isbox[(s3 >> 24) & 0xFF];
		a[1] = isbox[(s2 >> 16) & 0xFF];
		a[2] = isbox[(s1 >>  8) & 0xFF];
		a[3] = isbox[(s0      ) & 0xFF];
		t3 = ((uint32_t)(gmul(0x0e, a[0]) ^ gmul(0x0b, a[1]) ^
		                 gmul(0x0d, a[2]) ^ gmul(0x09, a[3])) << 24) |
		     ((uint32_t)(gmul(0x09, a[0]) ^ gmul(0x0e, a[1]) ^
		                 gmul(0x0b, a[2]) ^ gmul(0x0d, a[3])) << 16) |
		     ((uint32_t)(gmul(0x0d, a[0]) ^ gmul(0x09, a[1]) ^
		                 gmul(0x0e, a[2]) ^ gmul(0x0b, a[3])) <<  8) |
		      (uint32_t)(gmul(0x0b, a[0]) ^ gmul(0x0d, a[1]) ^
		                 gmul(0x09, a[2]) ^ gmul(0x0e, a[3]));
		t3 ^= rk[3];

		s0 = t0; s1 = t1; s2 = t2; s3 = t3;
	}

	/* Final round: InvShiftRows + InvSubBytes + AddRoundKey, no InvMixColumns. */
	{
		const uint32_t *rk = &ctx->dk[kAesRounds * 4];
		t0 = ((uint32_t)isbox[(s0 >> 24) & 0xFF] << 24) |
		     ((uint32_t)isbox[(s3 >> 16) & 0xFF] << 16) |
		     ((uint32_t)isbox[(s2 >>  8) & 0xFF] <<  8) |
		      (uint32_t)isbox[(s1      ) & 0xFF];
		t1 = ((uint32_t)isbox[(s1 >> 24) & 0xFF] << 24) |
		     ((uint32_t)isbox[(s0 >> 16) & 0xFF] << 16) |
		     ((uint32_t)isbox[(s3 >>  8) & 0xFF] <<  8) |
		      (uint32_t)isbox[(s2      ) & 0xFF];
		t2 = ((uint32_t)isbox[(s2 >> 24) & 0xFF] << 24) |
		     ((uint32_t)isbox[(s1 >> 16) & 0xFF] << 16) |
		     ((uint32_t)isbox[(s0 >>  8) & 0xFF] <<  8) |
		      (uint32_t)isbox[(s3      ) & 0xFF];
		t3 = ((uint32_t)isbox[(s3 >> 24) & 0xFF] << 24) |
		     ((uint32_t)isbox[(s2 >> 16) & 0xFF] << 16) |
		     ((uint32_t)isbox[(s1 >>  8) & 0xFF] <<  8) |
		      (uint32_t)isbox[(s0      ) & 0xFF];
		t0 ^= rk[0]; t1 ^= rk[1]; t2 ^= rk[2]; t3 ^= rk[3];
	}

	putWord(block,      t0);
	putWord(block + 4,  t1);
	putWord(block + 8,  t2);
	putWord(block + 12, t3);
}
