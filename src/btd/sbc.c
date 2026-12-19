/*
 * os9lives -- SBC encoder (A2DP's mandatory codec) for os9lives Bluetooth.
 *
 * 44.1 kHz, stereo, 16 blocks, 8 subbands, SNR bit allocation, as in the A2DP
 * specification's SBC chapter. The analysis filterbank is the reference
 * decoder's own synthesis, measured (sbcbasis.h): each subband sample is the
 * input correlated with that subband's waveform, so what a sink decodes is
 * the input again (64 dB SNR through sbcdec at bitpool 53, tested with
 * scripts/bt/sbc). Floating point: the G4 has time to spare.
 */
#include <string.h>
#include "sbc.h"
#include "sbcbasis.h"

enum { kBlocks = 16, kSb = 8 };

void SbcInit(SbcEnc *e, int bitpool) {
	memset(e, 0, sizeof(*e));
	e->bitpool = bitpool;
}

int SbcFrameBytes(const SbcEnc *e) {
	return 4 + (4 * kSb * 2) / 8 + (kBlocks * e->bitpool + 7) / 8;
}

static uint8_t Crc8(uint8_t c, uint32_t v, int n) {
	while (n--) {
		int top = (c >> 7) & 1, b = (int)((v >> n) & 1);
		c = (uint8_t)(c << 1);
		if (top ^ b) c ^= 0x1D;
	}
	return c;
}

typedef struct { uint8_t *p; uint32_t acc; int n; } Writer;
static void Put(Writer *w, uint32_t v, int n) {
	while (n--) {
		w->acc = (w->acc << 1) | ((v >> n) & 1);
		if (++w->n == 8) { *w->p++ = (uint8_t)w->acc; w->acc = 0; w->n = 0; }
	}
}
static void Flush(Writer *w) { if (w->n) { *w->p++ = (uint8_t)(w->acc << (8 - w->n)); w->acc = 0; w->n = 0; } }

/* SNR allocation for two channels sharing the bitpool (A2DP 12.6.3). */
static void SbcAllocate(const int sf[2][kSb], int bitpool, int bits[2][kSb]) {
	int c, s, mx = 0, bitcount = 0, slicecount = 0, bitslice;
	for (c = 0; c < 2; c++) for (s = 0; s < kSb; s++) if (sf[c][s] > mx) mx = sf[c][s];
	bitslice = mx + 1;
	for (;;) {
		bitslice--;
		bitcount += slicecount;
		slicecount = 0;
		for (c = 0; c < 2; c++)
			for (s = 0; s < kSb; s++) {
				if (sf[c][s] > bitslice + 1 && sf[c][s] < bitslice + 16) slicecount++;
				else if (sf[c][s] == bitslice + 1) slicecount += 2;
			}
		if (bitcount + slicecount >= bitpool) break;
	}
	if (bitcount + slicecount == bitpool) { bitcount += slicecount; bitslice--; }
	for (c = 0; c < 2; c++)
		for (s = 0; s < kSb; s++) {
			int b = sf[c][s] - bitslice;
			bits[c][s] = sf[c][s] < bitslice + 2 ? 0 : (b > 16 ? 16 : b);
		}
	for (s = 0; s < kSb && bitcount < bitpool; s++)
		for (c = 0; c < 2 && bitcount < bitpool; c++) {
			if (bits[c][s] >= 2 && bits[c][s] < 16) { bits[c][s]++; bitcount++; }
			else if (sf[c][s] == bitslice + 1 && bitpool > bitcount + 1) { bits[c][s] = 2; bitcount += 2; }
		}
	for (s = 0; s < kSb && bitcount < bitpool; s++)
		for (c = 0; c < 2 && bitcount < bitpool; c++)
			if (bits[c][s] < 16) { bits[c][s]++; bitcount++; }
}

static void MakeFrame(SbcEnc *e, uint8_t *out) {
	static float smp[2][kBlocks][kSb];
	int sf[2][kSb], bits[2][kSb], c, b, s, i;
	uint8_t h1 = (2 << 6) | (3 << 4) | (2 << 2) | (1 << 1) | 1;   /* 44.1k, 16 blocks, stereo, SNR, 8 sb */
	uint8_t crc = 0x0F;
	Writer w;
	for (c = 0; c < 2; c++)
		for (b = 0; b < kBlocks; b++) {
			const float *x = e->in[c] + b * kSb;
			for (s = 0; s < kSb; s++) {
				const float *a = kSbcAnalysis[s];
				float acc = 0;
				for (i = 0; i < 80; i++) acc += x[i] * a[i];
				smp[c][b][s] = acc;
			}
		}
	for (c = 0; c < 2; c++)
		for (s = 0; s < kSb; s++) {
			float m = 0;
			int x = 0;
			for (b = 0; b < kBlocks; b++) { float v = smp[c][b][s] < 0 ? -smp[c][b][s] : smp[c][b][s]; if (v > m) m = v; }
			while (x < 15 && m >= (float)(2 << x)) x++;
			sf[c][s] = x;
		}
	SbcAllocate(sf, e->bitpool, bits);
	out[0] = 0x9C; out[1] = h1; out[2] = (uint8_t)e->bitpool;
	crc = Crc8(crc, h1, 8);
	crc = Crc8(crc, (uint32_t)e->bitpool, 8);
	w.p = out + 4; w.acc = 0; w.n = 0;
	for (c = 0; c < 2; c++)
		for (s = 0; s < kSb; s++) { Put(&w, (uint32_t)sf[c][s], 4); crc = Crc8(crc, (uint32_t)sf[c][s], 4); }
	out[3] = crc;
	for (b = 0; b < kBlocks; b++)
		for (c = 0; c < 2; c++)
			for (s = 0; s < kSb; s++) {
				int n = bits[c][s];
				long lv, q;
				if (!n) continue;
				lv = (1L << n) - 1;
				q = (long)((smp[c][b][s] / (float)(2 << sf[c][s]) + 1.0f) * (float)lv / 2.0f);
				if (q < 0) q = 0;
				if (q > lv) q = lv;
				Put(&w, (uint32_t)q, n);
			}
	Flush(&w);
}

int SbcEncode(SbcEnc *e, const int16_t *lr, int frames, uint8_t *out, int *made) {
	enum { kNeed = kSbcFrameSamples + kSbcLookahead };
	int taken = 0;
	*made = 0;
	while (taken < frames) {
		e->in[0][e->have] = lr[2 * taken];
		e->in[1][e->have] = lr[2 * taken + 1];
		e->have++; taken++;
		if (e->have == kNeed) {
			MakeFrame(e, out);
			memmove(e->in[0], e->in[0] + kSbcFrameSamples, kSbcLookahead * sizeof(float));
			memmove(e->in[1], e->in[1] + kSbcFrameSamples, kSbcLookahead * sizeof(float));
			e->have = kSbcLookahead;
			*made = 1;
			break;
		}
	}
	return taken;
}
