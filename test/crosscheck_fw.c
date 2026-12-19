/* Cross-check: does the C parser accept what the Python packer produces?
 *
 * This is the only test in the project with a genuinely independent witness.
 * Everything in test_bringup.c builds containers with the same byte-order
 * helpers the parser uses, so a consistent misunderstanding of the format would
 * pass every one of those assertions. scripts/make-firmware.py was written
 * separately, in a different language, from the layout comment in firmware.c --
 * so if the two agree, the layout comment is probably right, and if they
 * disagree, exactly one of them is wrong and the diff says which.
 *
 * It also pins BYTE ORDER across the boundary, which is the part most likely to
 * drift: Python's struct.pack(">I") and the parser's hand-assembled be32 have no
 * code in common at all.
 *
 * Run by `make test`, which builds a synthetic container first. The payload
 * bytes are ascending from zero, so word 0 of the microcode must read as
 * 0x00010203 and not 0x03020100.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "../src/bcm/firmware.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqHex(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%08lx)\n", what, got);
	else { printf("FAIL %s: got %08lx want %08lx\n", what, got, want);
	       failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void pr(void *ctx, const char *fmt, ...) {
	va_list ap;
	(void)ctx;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

int main(int argc, char **argv) {
	static uint8_t buf[262144];
	BcmFirmware fw;
	BcmFwResult r;
	uint32_t n;
	FILE *f;

	if (argc < 2) {
		fprintf(stderr, "usage: crosscheck_fw <container>\n");
		return 2;
	}

	printf("Firmware container cross-check (Python writer vs C reader)\n\n");

	f = fopen(argv[1], "rb");
	if (f == NULL) {
		fprintf(stderr, "cannot open %s\n", argv[1]);
		return 2;
	}
	n = (uint32_t)fread(buf, 1, sizeof(buf), f);
	fclose(f);

	r = BcmFwParse(&fw, buf, n);
	eqU32("the packer's output parses", r, kBcmFwOk);
	if (r != kBcmFwOk) {
		printf("\nFAILED\n");
		return 1;
	}

	BcmFwDump(&fw, pr, NULL);

	eqU32("the claimed revision survived the round trip", fw.claimedUcodeRev,
	      410);
	eqU32("three sections", fw.sectionCount, 3);
	ok("microcode is present", BcmFwFind(&fw, kBcmFwSectionUcode) != NULL);
	ok("PCM is present", BcmFwFind(&fw, kBcmFwSectionPcm) != NULL);
	ok("initvals are present", BcmFwFind(&fw, kBcmFwSectionInitvals) != NULL);

	/* The byte-order assertion that has an independent witness. The fixture's
	 * microcode payload is bytes ascending from 0, written by Python; read back
	 * big-endian by C, word 0 must be 0x00010203. A byte-swapped reader gives
	 * 0x03020100 -- and would pass every test in test_bringup.c, because those
	 * build their fixtures with the same convention they assert. */
	{
		uint32_t w = 0;
		const BcmFwSection *s = BcmFwFind(&fw, kBcmFwSectionUcode);
		ok("microcode word 0 reads", BcmFwWord(s, 0, &w));
		eqHex("and is big-endian across the language boundary", w, 0x00010203UL);

		s = BcmFwFind(&fw, kBcmFwSectionPcm);
		ok("PCM word 0 reads", BcmFwWord(s, 0, &w));
		eqHex("and so is the PCM", w, 0x40414243UL);
	}

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
