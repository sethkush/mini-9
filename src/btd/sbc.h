/* os9lives -- SBC encoder for A2DP: 44.1 kHz stereo, 16 blocks, 8 subbands,
 * SNR allocation. See sbc.c. */
#ifndef OS9LIVES_SBC_H
#define OS9LIVES_SBC_H
#include <stdint.h>

enum { kSbcFrameSamples = 128, kSbcLookahead = 72 };

typedef struct {
	float   in[2][kSbcFrameSamples + kSbcLookahead + 8];   /* input, frame start first */
	int     have;                                         /* samples in in[] */
	int     bitpool;
} SbcEnc;

void SbcInit(SbcEnc *e, int bitpool);
/* Bytes in one frame at this bitpool. */
int SbcFrameBytes(const SbcEnc *e);
/* Feed interleaved stereo 16-bit samples; returns how many were taken.
 * Whenever a frame can be made it is written to out (SbcFrameBytes bytes)
 * and *made is set; call again with the rest. */
int SbcEncode(SbcEnc *e, const int16_t *lr, int frames, uint8_t *out, int *made);
#endif
