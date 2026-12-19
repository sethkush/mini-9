/* os9lives -- WEP, TKIP and their primitives; see wcrypt.h */

#include <stddef.h>
#include <string.h>

#include "wcrypt.h"

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void putLe32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------- MD5 --- */

static const uint32_t kMd5K[64] = {
	0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
	0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
	0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
	0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
	0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
	0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
	0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
	0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
};
static const uint8_t kMd5R[64] = {
	7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
	5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
	4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
	6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
};

static void md5Block(uint32_t st[4], const uint8_t *b) {
	uint32_t m[16], a = st[0], bb = st[1], c = st[2], d = st[3], f, t;
	int i, g;
	for (i = 0; i < 16; i++) m[i] = le32(b + 4 * i);
	for (i = 0; i < 64; i++) {
		if (i < 16)      { f = (bb & c) | (~bb & d); g = i; }
		else if (i < 32) { f = (d & bb) | (~d & c); g = (5 * i + 1) & 15; }
		else if (i < 48) { f = bb ^ c ^ d;          g = (3 * i + 5) & 15; }
		else             { f = c ^ (bb | ~d);       g = (7 * i) & 15; }
		t = d; d = c; c = bb;
		f += a + kMd5K[i] + m[g];
		bb += (f << kMd5R[i]) | (f >> (32 - kMd5R[i]));
		a = t;
	}
	st[0] += a; st[1] += bb; st[2] += c; st[3] += d;
}

void Md5Init(Md5Ctx *c) {
	c->state[0] = 0x67452301; c->state[1] = 0xefcdab89;
	c->state[2] = 0x98badcfe; c->state[3] = 0x10325476;
	c->count = 0;
}

void Md5Update(Md5Ctx *c, const uint8_t *p, uint32_t n) {
	uint32_t have = (uint32_t)(c->count & 63);
	c->count += n;
	while (n > 0) {
		uint32_t take = 64 - have;
		if (take > n) take = n;
		memcpy(c->buf + have, p, take);
		have += take; p += take; n -= take;
		if (have == 64) { md5Block(c->state, c->buf); have = 0; }
	}
}

void Md5Final(Md5Ctx *c, uint8_t out[16]) {
	uint8_t pad[72];
	uint64_t bits = c->count * 8;
	uint32_t have = (uint32_t)(c->count & 63), padLen = (have < 56 ? 56 : 120) - have, i;
	memset(pad, 0, sizeof(pad));
	pad[0] = 0x80;
	for (i = 0; i < 8; i++) pad[padLen + i] = (uint8_t)(bits >> (8 * i));
	Md5Update(c, pad, padLen + 8);
	for (i = 0; i < 4; i++) putLe32(out + 4 * i, c->state[i]);
}

void Md5(const uint8_t *p, uint32_t n, uint8_t out[16]) {
	Md5Ctx c;
	Md5Init(&c); Md5Update(&c, p, n); Md5Final(&c, out);
}

void HmacMd5(const uint8_t *key, uint32_t keyLen, const uint8_t *msg,
             uint32_t msgLen, uint8_t out[16]) {
	uint8_t k[64], pad[64], inner[16];
	Md5Ctx c;
	int i;
	memset(k, 0, sizeof(k));
	if (keyLen > 64) Md5(key, keyLen, k);
	else memcpy(k, key, keyLen);
	for (i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x36);
	Md5Init(&c); Md5Update(&c, pad, 64); Md5Update(&c, msg, msgLen); Md5Final(&c, inner);
	for (i = 0; i < 64; i++) pad[i] = (uint8_t)(k[i] ^ 0x5c);
	Md5Init(&c); Md5Update(&c, pad, 64); Md5Update(&c, inner, 16); Md5Final(&c, out);
}

/* ------------------------------------------------------------- RC4 --- */

void Rc4Init(Rc4Ctx *c, const uint8_t *key, uint32_t keyLen) {
	uint32_t i;
	uint8_t j = 0, t;
	for (i = 0; i < 256; i++) c->s[i] = (uint8_t)i;
	for (i = 0; i < 256; i++) {
		j = (uint8_t)(j + c->s[i] + key[i % keyLen]);
		t = c->s[i]; c->s[i] = c->s[j]; c->s[j] = t;
	}
	c->i = c->j = 0;
}

void Rc4Crypt(Rc4Ctx *c, uint8_t *p, uint32_t n) {
	uint8_t i = c->i, j = c->j, t;
	while (n--) {
		i++; j = (uint8_t)(j + c->s[i]);
		t = c->s[i]; c->s[i] = c->s[j]; c->s[j] = t;
		*p++ ^= c->s[(uint8_t)(c->s[i] + c->s[j])];
	}
	c->i = i; c->j = j;
}

void Rc4Skip(Rc4Ctx *c, uint32_t n) {
	uint8_t b[64];
	while (n > 0) {
		uint32_t k = n > sizeof(b) ? (uint32_t)sizeof(b) : n;
		memset(b, 0, k);
		Rc4Crypt(c, b, k);
		n -= k;
	}
}

uint32_t WCrc32(const uint8_t *p, uint32_t n) {
	static uint32_t table[256];
	static int ready;
	uint32_t c = 0xFFFFFFFFu;
	if (!ready) {
		uint32_t i, k, v;
		for (i = 0; i < 256; i++) {
			v = i;
			for (k = 0; k < 8; k++) v = (v >> 1) ^ (0xEDB88320u & (0u - (v & 1)));
			table[i] = v;
		}
		ready = 1;
	}
	while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
	return ~c;
}

/* --------------------------------------------------------- Michael --- */

static uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }
static uint32_t ror32(uint32_t v, int n) { return (v >> n) | (v << (32 - n)); }
static uint32_t xswap(uint32_t v) { return ((v & 0xFF00FF00u) >> 8) | ((v & 0x00FF00FFu) << 8); }

#define MICHAEL_BLOCK(l, r) do { \
	r ^= rol32(l, 17); l += r; \
	r ^= xswap(l);     l += r; \
	r ^= rol32(l, 3);  l += r; \
	r ^= ror32(l, 2);  l += r; } while (0)

/* Over two pieces, as if one: the pseudo header, then the MSDU. */
static void michael2(const uint8_t key[8], const uint8_t *a, uint32_t an,
                     const uint8_t *b, uint32_t bn, uint8_t mic[8]) {
	uint8_t w[4];
	uint32_t l = le32(key), r = le32(key + 4), have = 0, total = an + bn, i;
	for (i = 0; i < total; i++) {
		w[have++] = i < an ? a[i] : b[i - an];
		if (have == 4) { l ^= le32(w); MICHAEL_BLOCK(l, r); have = 0; }
	}
	/* The rest, then 0x5A, then zeros to a whole word, then one zero word. */
	w[have++] = 0x5A;
	while (have < 4) w[have++] = 0;
	l ^= le32(w); MICHAEL_BLOCK(l, r);
	MICHAEL_BLOCK(l, r);
	putLe32(mic, l); putLe32(mic + 4, r);
}

void MichaelRaw(const uint8_t key[8], const uint8_t *p, uint32_t n, uint8_t mic[8]) {
	michael2(key, p, n, NULL, 0, mic);
}

void Michael(const uint8_t key[8], const uint8_t da[6], const uint8_t sa[6],
             uint8_t priority, const uint8_t *data, uint32_t n, uint8_t mic[8]) {
	uint8_t hdr[16];
	memcpy(hdr, da, 6); memcpy(hdr + 6, sa, 6);
	hdr[12] = priority; hdr[13] = hdr[14] = hdr[15] = 0;
	michael2(key, hdr, 16, data, n, mic);
}

/* ------------------------------------------------------------ TKIP --- */

/* TKIP's S-box: the AES S-box value s at each index, as 2*s : 3*s. */
static uint16_t tkipSbox(uint8_t x) {
	static uint16_t table[256];
	static int ready;
	if (!ready) {
		/* The AES S-box, by its definition: inverse in GF(2^8), then affine. */
		uint8_t p = 1, q = 1;
		uint8_t s[256];
		int i;
		do {
			uint8_t xf;
			p = (uint8_t)(p ^ (p << 1) ^ (p & 0x80 ? 0x1B : 0));
			q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
			if (q & 0x80) q ^= 0x09;
			xf = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^
			               ((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4)));
			s[p] = (uint8_t)(xf ^ 0x63);
		} while (p != 1);
		s[0] = 0x63;
		for (i = 0; i < 256; i++) {
			uint8_t v = s[i], two = (uint8_t)((v << 1) ^ (v & 0x80 ? 0x1B : 0));
			table[i] = (uint16_t)((two << 8) | (uint8_t)(two ^ v));
		}
		ready = 1;
	}
	return table[x];
}

static uint16_t tkipS(uint16_t v) {
	uint16_t hi = tkipSbox((uint8_t)(v >> 8));
	return (uint16_t)(tkipSbox((uint8_t)v) ^ (uint16_t)((hi >> 8) | (hi << 8)));
}

static uint16_t ror16(uint16_t v) { return (uint16_t)((v >> 1) | (v << 15)); }

void TkipPhase1(uint16_t p[5], const uint8_t tk[16], const uint8_t ta[6], uint32_t iv32) {
	int i, j;
	p[0] = (uint16_t)iv32; p[1] = (uint16_t)(iv32 >> 16);
	p[2] = le16(ta); p[3] = le16(ta + 2); p[4] = le16(ta + 4);
	for (i = 0; i < 8; i++) {
		j = 2 * (i & 1);
		p[0] = (uint16_t)(p[0] + tkipS((uint16_t)(p[4] ^ le16(tk + 0 + j))));
		p[1] = (uint16_t)(p[1] + tkipS((uint16_t)(p[0] ^ le16(tk + 4 + j))));
		p[2] = (uint16_t)(p[2] + tkipS((uint16_t)(p[1] ^ le16(tk + 8 + j))));
		p[3] = (uint16_t)(p[3] + tkipS((uint16_t)(p[2] ^ le16(tk + 12 + j))));
		p[4] = (uint16_t)(p[4] + tkipS((uint16_t)(p[3] ^ le16(tk + 0 + j))) + i);
	}
}

void TkipPhase2(uint8_t rc4key[16], const uint8_t tk[16], const uint16_t ttak[5],
                uint16_t iv16) {
	uint16_t k[6];
	int i;
	for (i = 0; i < 5; i++) k[i] = ttak[i];
	k[5] = (uint16_t)(ttak[4] + iv16);
	k[0] = (uint16_t)(k[0] + tkipS((uint16_t)(k[5] ^ le16(tk + 0))));
	k[1] = (uint16_t)(k[1] + tkipS((uint16_t)(k[0] ^ le16(tk + 2))));
	k[2] = (uint16_t)(k[2] + tkipS((uint16_t)(k[1] ^ le16(tk + 4))));
	k[3] = (uint16_t)(k[3] + tkipS((uint16_t)(k[2] ^ le16(tk + 6))));
	k[4] = (uint16_t)(k[4] + tkipS((uint16_t)(k[3] ^ le16(tk + 8))));
	k[5] = (uint16_t)(k[5] + tkipS((uint16_t)(k[4] ^ le16(tk + 10))));
	k[0] = (uint16_t)(k[0] + ror16((uint16_t)(k[5] ^ le16(tk + 12))));
	k[1] = (uint16_t)(k[1] + ror16((uint16_t)(k[0] ^ le16(tk + 14))));
	k[2] = (uint16_t)(k[2] + ror16(k[1]));
	k[3] = (uint16_t)(k[3] + ror16(k[2]));
	k[4] = (uint16_t)(k[4] + ror16(k[3]));
	k[5] = (uint16_t)(k[5] + ror16(k[4]));
	rc4key[0] = (uint8_t)(iv16 >> 8);
	rc4key[1] = (uint8_t)(((iv16 >> 8) | 0x20) & 0x7F);
	rc4key[2] = (uint8_t)iv16;
	rc4key[3] = (uint8_t)((k[5] ^ le16(tk)) >> 1);
	for (i = 0; i < 6; i++) {
		rc4key[4 + 2 * i] = (uint8_t)k[i];
		rc4key[5 + 2 * i] = (uint8_t)(k[i] >> 8);
	}
}

void TkipSetKey(TkipKey *k, const uint8_t key[32], int weAreAuthenticator) {
	memset(k, 0, sizeof(*k));
	memcpy(k->tk, key, 16);
	/* Bytes 16-23: the authenticator's transmit MIC key; 24-31: the
	 * supplicant's. */
	memcpy(weAreAuthenticator ? k->txMic : k->rxMic, key + 16, 8);
	memcpy(weAreAuthenticator ? k->rxMic : k->txMic, key + 24, 8);
	k->rxAny = 1;
}

/* DA and SA of a data frame, by its DS bits. */
static void addrs(const uint8_t *f, const uint8_t **da, const uint8_t **sa) {
	switch (f[1] & 3) {
	case 0: *da = f + 4;  *sa = f + 10; break;   /* IBSS */
	case 1: *da = f + 16; *sa = f + 10; break;   /* to the AP */
	case 2: *da = f + 4;  *sa = f + 16; break;   /* from the AP */
	default: *da = f + 16; *sa = f + 24; break;  /* WDS */
	}
}

static uint8_t priority(const uint8_t *f, uint32_t hdrLen) {
	return (uint8_t)(hdrLen >= 26 && (f[0] & 0x80) ? f[hdrLen - 2] & 0x0F : 0);
}

uint32_t TkipEncrypt(TkipKey *k, uint8_t keyId, uint8_t *f, uint32_t len,
                     uint32_t cap, uint32_t hdrLen) {
	const uint8_t *da, *sa;
	uint8_t *body, rc4key[16];
	uint32_t n, iv32, crc;
	uint16_t iv16;
	Rc4Ctx rc4;

	if (len < hdrLen || len + 20 > cap) return 0;
	n = len - hdrLen;
	body = f + hdrLen;
	addrs(f, &da, &sa);
	memmove(body + 8, body, n);
	Michael(k->txMic, da, sa, priority(f, hdrLen), body + 8, n, body + 8 + n);
	n += 8;

	iv16 = (uint16_t)k->txTsc;
	iv32 = (uint32_t)(k->txTsc >> 16);
	k->txTsc++;
	if (!k->txTtakOk || iv32 != k->txIv32) {
		TkipPhase1(k->txTtak, k->tk, f + 10, iv32);
		k->txIv32 = iv32; k->txTtakOk = 1;
	}
	TkipPhase2(rc4key, k->tk, k->txTtak, iv16);
	body[0] = rc4key[0]; body[1] = rc4key[1]; body[2] = rc4key[2];
	body[3] = (uint8_t)((keyId << 6) | 0x20);
	putLe32(body + 4, iv32);

	crc = WCrc32(body + 8, n);
	putLe32(body + 8 + n, crc);
	Rc4Init(&rc4, rc4key, 16);
	Rc4Crypt(&rc4, body + 8, n + 4);
	f[1] |= 0x40;
	return len + 20;
}

TkipResult TkipDecrypt(TkipKey *k, uint8_t *f, uint32_t len, uint32_t hdrLen,
                       uint32_t *outLen) {
	const uint8_t *da, *sa;
	uint8_t *body, rc4key[16], mic[8];
	uint16_t iv16, ttak[5];
	uint32_t iv32, n;
	uint64_t tsc;
	Rc4Ctx rc4;
	int i;
	uint8_t diff = 0;

	if (len < hdrLen + 20) return kTkipShort;
	body = f + hdrLen;
	if (!(body[3] & 0x20)) return kTkipShort;           /* no extended IV: not TKIP */
	iv16 = (uint16_t)((body[0] << 8) | body[2]);
	iv32 = le32(body + 4);
	tsc = ((uint64_t)iv32 << 16) | iv16;
	if (!k->rxAny && tsc <= k->rxTsc) return kTkipReplay;

	if (k->rxTtakOk && iv32 == k->rxIv32 && memcmp(k->rxTa, f + 10, 6) == 0)
		memcpy(ttak, k->rxTtak, sizeof(ttak));
	else
		TkipPhase1(ttak, k->tk, f + 10, iv32);
	TkipPhase2(rc4key, k->tk, ttak, iv16);

	n = len - hdrLen - 8;                                /* data, MIC, ICV */
	Rc4Init(&rc4, rc4key, 16);
	Rc4Crypt(&rc4, body + 8, n);
	if (WCrc32(body + 8, n - 4) != le32(body + 8 + n - 4)) return kTkipBadIcv;
	n -= 12;                                             /* the MSDU */
	addrs(f, &da, &sa);
	Michael(k->rxMic, da, sa, priority(f, hdrLen), body + 8, n, mic);
	for (i = 0; i < 8; i++) diff |= (uint8_t)(mic[i] ^ body[8 + n + i]);
	if (diff) return kTkipBadMic;

	/* Only now, with the frame proven, does the TSC and the cache move. */
	k->rxTsc = tsc; k->rxAny = 0;
	memcpy(k->rxTtak, ttak, sizeof(ttak)); k->rxIv32 = iv32;
	memcpy(k->rxTa, f + 10, 6); k->rxTtakOk = 1;
	memmove(body, body + 8, n);
	f[1] &= (uint8_t)~0x40;
	*outLen = hdrLen + n;
	return kTkipOk;
}

/* ------------------------------------------------------------- WEP --- */

uint32_t WepEncrypt(const WepKey *k, uint8_t keyId, uint32_t iv, uint8_t *f,
                    uint32_t len, uint32_t cap, uint32_t hdrLen) {
	uint8_t seed[16], *body;
	uint32_t n;
	Rc4Ctx rc4;
	if (k->len == 0 || len < hdrLen || len + 8 > cap) return 0;
	n = len - hdrLen;
	body = f + hdrLen;
	memmove(body + 4, body, n);
	body[0] = (uint8_t)(iv >> 16); body[1] = (uint8_t)(iv >> 8); body[2] = (uint8_t)iv;
	body[3] = (uint8_t)(keyId << 6);
	putLe32(body + 4 + n, WCrc32(body + 4, n));
	memcpy(seed, body, 3); memcpy(seed + 3, k->key, k->len);
	Rc4Init(&rc4, seed, 3u + k->len);
	Rc4Crypt(&rc4, body + 4, n + 4);
	f[1] |= 0x40;
	return len + 8;
}

uint32_t WepDecrypt(const WepKey *k, uint8_t *f, uint32_t len, uint32_t hdrLen) {
	uint8_t seed[16], *body;
	uint32_t n;
	Rc4Ctx rc4;
	if (k->len == 0 || len < hdrLen + 8) return 0;
	body = f + hdrLen;
	n = len - hdrLen - 4;                               /* data and ICV */
	memcpy(seed, body, 3); memcpy(seed + 3, k->key, k->len);
	Rc4Init(&rc4, seed, 3u + k->len);
	Rc4Crypt(&rc4, body + 4, n);
	if (WCrc32(body + 4, n - 4) != le32(body + n)) return 0;
	memmove(body, body + 4, n - 4);
	f[1] &= (uint8_t)~0x40;
	return len - 8;
}

/* ------------------------------------------------------- Apple hash --- */

static int hexKey(const char *s, size_t n, uint8_t *out) {
	size_t i;
	if (n != 10 && n != 26) return 0;
	for (i = 0; i < n; i++) {
		char c = s[i];
		int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
		        c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		if (v < 0) return 0;
		if (i & 1) out[i / 2] |= (uint8_t)v; else out[i / 2] = (uint8_t)(v << 4);
	}
	return (int)(n / 2);
}

int AppleApKey(const char *pw, uint8_t key[13]) {
	size_t n = pw ? strlen(pw) : 0;
	int k;
	if (n == 0) return 0;
	if (pw[0] == '$' && (k = hexKey(pw + 1, n - 1, key)) != 0) return k;
	if (n > 2 && pw[0] == '0' && (pw[1] == 'x' || pw[1] == 'X') &&
	    (k = hexKey(pw + 2, n - 2, key)) != 0) return k;
	if ((n == 7 || n == 15) && pw[0] == '"' && pw[n - 1] == '"') {
		memcpy(key, pw + 1, n - 2);
		return (int)(n - 2);
	}
	AppleWepHash(pw, key, 0);
	return 5;
}

void AppleWepHash(const char *pw, uint8_t *key, int longKey) {
	static const uint8_t kSalt[16] = {
		0x16, 0xEB, 0xAD, 0x57, 0x0F, 0xF4, 0xE3, 0xDE,
		0x7D, 0x74, 0x72, 0xE8, 0xD2, 0xAB, 0xA6, 0xA7
	};
	Md5Ctx c;
	uint8_t d[16];
	int round;
	Md5Init(&c);
	Md5Update(&c, (const uint8_t *)pw, (uint32_t)strlen(pw));
	Md5Update(&c, kSalt, 16);
	Md5Final(&c, d);
	for (round = 0; round < 2; round++) {
		memset(&c, 0, sizeof(c));               /* Apple's Final zeroes; no Init */
		Md5Update(&c, d, 16);
		Md5Final(&c, d);
	}
	memcpy(key, d, longKey ? 13 : 5);
}
