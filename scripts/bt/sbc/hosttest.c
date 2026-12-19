/* Host check of src/btd/sbc.c: tones in, an SBC stream out, for sbcdec. */
#include <math.h>
#include <stdio.h>
#include "../../../src/btd/sbc.h"
int main(int argc, char **argv) {
	static SbcEnc e;
	static int16_t pcm[2 * 44100];
	uint8_t frame[200];
	int n, i = 0, made, nf = 0;
	FILE *f = fopen(argc > 1 ? argv[1] : "tone.sbc", "wb");
	for (n = 0; n < 44100; n++) {
		pcm[2 * n] = (int16_t)(0.4 * 32767 * sin(2 * M_PI * 1000 * n / 44100.0) + 0.2 * 32767 * sin(2 * M_PI * 3100 * n / 44100.0));
		pcm[2 * n + 1] = (int16_t)(0.5 * 32767 * sin(2 * M_PI * 440 * n / 44100.0));
	}
	SbcInit(&e, 53);
	while (i < 44100) {
		i += SbcEncode(&e, pcm + 2 * i, 44100 - i, frame, &made);
		if (made) { fwrite(frame, 1, (size_t)SbcFrameBytes(&e), f); nf++; }
	}
	fclose(f);
	fprintf(stderr, "%d frames of %d bytes\n", nf, SbcFrameBytes(&e));
	return 0;
}
