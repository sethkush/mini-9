/* Host tests for the SPROM decoder.
 *
 * What these can and cannot establish, stated up front because it is easy to
 * mistake a green test run for more than it is:
 *
 *   CAN: that byte extraction from 16-bit words is right, that the CRC is
 *        computed over the documented range, that revision detection dispatches
 *        to the right layout, that fields come out of the offsets the table
 *        says, that out-of-range reads are safe, and that a blank image is
 *        recognised as blank rather than decoded as garbage.
 *
 *   CANNOT: that those offsets are the offsets Broadcom used. Every one comes
 *        from a reverse-engineering wiki, unverified, and two readings of that
 *        page disagreed about the MAC address. No amount of testing on this
 *        machine can settle it. Only the card can.
 *
 * So the synthetic images below are built from the same table the decoder
 * reads. That is circular for the offsets -- deliberately, and it is why the
 * dump exists.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/sprom.c"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) {
		printf("ok   %s (%lx)\n", what, got);
	} else {
		printf("FAIL %s: got %lx want %lx\n", what, got, want);
		failures++;
	}
}

/* Build a plausible revision-3 image: fill the documented fields, then set the
 * CRC byte so the image validates. */
static void buildR3(uint16_t *w, uint32_t nwords) {
	uint32_t i;
	uint8_t crc;

	for (i = 0; i < nwords; i++) w[i] = 0;

	/* revision 3 in the low byte at 0x7E */
	w[0x7E / 2] = 0x0003;

	/* MAC 00:90:4C:11:22:33 at 0x4C.
	 *
	 * The decoder treats each 16-bit word as big-endian, so word 0x0090 yields
	 * bytes 00 then 90. Which order the card actually uses is NOT established
	 * -- see sprom.h -- so what this pins down is the decoder's stated
	 * convention, not Broadcom's. SpromDump prints both readings for exactly
	 * this reason. */
	w[0x4C / 2] = 0x0090;
	w[0x4E / 2] = 0x4C11;
	w[0x50 / 2] = 0x2233;

	w[0x5C / 2] = 0x4E5A;  /* board revision in the low byte only */
	w[0x5E / 2] = 0x16AB;  /* pa0b0, pa0b1, pa0b2 */
	w[0x60 / 2] = 0xFA46;
	w[0x62 / 2] = 0xFEBE;
	w[0x68 / 2] = 0x0048;  /* maximum power, quarter dBm */
	w[0x70 / 2] = 0x003E;  /* idle TSSI */
	w[0x76 / 2] = 0x5344;  /* country, "DS" read as bytes */
	w[0x72 / 2] = 0xBEEF;  /* boardflags */

	/* The CRC covers the first 127 bytes -- everything up to but excluding the
	 * CRC byte itself, which is byte 0x7F, the high half of the word at 0x7E.
	 * The revision is the low half of that same word and IS covered. */
	crc = SpromCrc8Msb(w, nwords, 0x7F);
	w[0x7E / 2] = (uint16_t)((crc << 8) | 0x03);
}

int main(void) {
	uint16_t w[kSpromMaxWords];
	SpromInfo info;

	printf("SPROM decoder tests\n\n");

	/* --- byte extraction --------------------------------------------- */
	memset(w, 0, sizeof(w));
	w[0] = 0xBBAA;
	w[1] = 0xDDCC;
	eqU32("byte 0 is the low half of word 0", SpromByte(w, 2, 0), 0xAA);
	eqU32("byte 1 is the high half of word 0", SpromByte(w, 2, 1), 0xBB);
	eqU32("byte 2 is the low half of word 1", SpromByte(w, 2, 2), 0xCC);
	eqU32("byte 3 is the high half of word 1", SpromByte(w, 2, 3), 0xDD);
	eqU32("reading past the end yields the unprogrammed value",
	      SpromByte(w, 2, 4), 0xFF);
	eqU32("a NULL image reads as unprogrammed", SpromByte(NULL, 2, 0), 0xFF);

	/* --- CRC ---------------------------------------------------------- */
	{
		uint8_t a, b;
		memset(w, 0, sizeof(w));
		a = SpromCrc8Msb(w, 64, 127);
		b = SpromCrc8Reflected(w, 64, 127);
		ok("the two CRC variants differ (so trying both is not pointless)",
		   a != b);

		/* A CRC that ignored its input would be a silent disaster. */
		w[3] = 0x0001;
		ok("CRC changes when a byte changes",
		   SpromCrc8Msb(w, 64, 127) != a);
	}

	/* --- a well-formed revision 3 image -------------------------------- */
	buildR3(w, kSpromSizeR123 / 2);
	ok("decodes", SpromDecode(w, kSpromSizeR123 / 2, &info) == 1);
	eqU32("revision 3 detected", info.revision, 3);
	ok("revision came from a documented offset", info.revisionTrusted);
	ok("CRC validates as MSB-first", info.crc == kSpromCrcMsbFirst);
	ok("not reported blank", !info.blank);
	eqU32("mac[0] (decoder convention: word big-endian)", info.macAddr[0], 0x00);
	eqU32("mac[1]", info.macAddr[1], 0x90);
	eqU32("mac[2]", info.macAddr[2], 0x4C);
	eqU32("mac[3]", info.macAddr[3], 0x11);
	eqU32("mac[4]", info.macAddr[4], 0x22);
	eqU32("mac[5]", info.macAddr[5], 0x33);
	eqU32("boardflags from 0x72", info.boardFlags, 0xBEEF);

	eqU32("board revision is one byte", info.boardRev, 0x5A);
	ok("country from 0x76", strcmp(info.countryCode, "DS") == 0);
	ok("power calibration", info.pa0b0 == 0x16AB &&
	   info.pa0b1 == (int16_t)0xFA46 && info.pa0b2 == (int16_t)0xFEBE);
	eqU32("maximum power", info.maxPower, 0x48);
	eqU32("idle TSSI", (unsigned long)info.idleTssi, 0x3E);

	/* --- a corrupted image still decodes, but says so ------------------ */
	w[0x50 / 2] ^= 0x0100;
	ok("decodes despite a bad CRC", SpromDecode(w, kSpromSizeR123 / 2, &info) == 1);
	ok("bad CRC reported as matching neither variant",
	   info.crc == kSpromCrcNone);
	eqU32("fields are still decoded (bring-up needs the evidence)",
	      info.macAddr[1], 0x90);

	/* --- blank image ---------------------------------------------------- */
	memset(w, 0xFF, sizeof(w));
	ok("blank decodes", SpromDecode(w, kSpromSizeR123 / 2, &info) == 1);
	ok("blank image recognised", info.blank);
	ok("nothing is made of unprogrammed calibration", info.pa0b0 == 0 &&
	   info.maxPower == 0 && info.boardFlags == 0 && info.countryCode[0] == 0);
	ok("blank image's revision is not trusted", !info.revisionTrusted);

	/* --- revision 1 uses a different MAC offset ------------------------ */
	memset(w, 0, sizeof(w));
	w[0x7E / 2] = 0x0001;
	w[0x5C / 2] = 0x1500;   /* country code 5 in the low half of 0x5D */
	w[0x48 / 2] = 0x0201;   /* il0macaddr */
	w[0x4A / 2] = 0x0403;
	w[0x4C / 2] = 0x0605;
	{
		uint8_t crc = SpromCrc8Msb(w, kSpromSizeR123 / 2, 0x7F);
		w[0x7E / 2] = (uint16_t)((crc << 8) | 0x01);
	}
	ok("rev 1 decodes", SpromDecode(w, kSpromSizeR123 / 2, &info) == 1);
	eqU32("revision 1 detected", info.revision, 1);
	eqU32("rev 1 reads its MAC from 0x48, not 0x4C", info.macAddr[0], 0x02);
	ok("rev 1 country code 5 is Japan", strcmp(info.countryCode, "JP") == 0);
	eqU32("rev 1 MAC second byte", info.macAddr[1], 0x01);
	eqU32("rev 1 has no boardflags2", info.boardFlags2, 0);

	/* --- the real card: the mini's AirPort Extreme, BCM4306 rev 3 ---------
	 * Read under Linux from /sys/.../0001:00:12.0/ssb_sprom on Dec 11 2026
	 * (sysfs prints each word byte-swapped; these are the words). b43 found
	 * MAC 00:11:24:xx:xx:xx in it, which is also the device tree's
	 * local-mac-address. */
	{
		static const uint16_t real[64] = {
		0x4001, 0x0000, 0x004e, 0x106b, 0x4320, 0x8000, 0x0002, 0x0002,
		0x17f0, 0x1800, 0x0000, 0x0000, 0xffff, 0xffff, 0xffff, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0x0011, 0x248e, 0xc1d0, 0xffff,
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x3650, 0x10bd,
		0xfbed, 0xfe76, 0xffff, 0xffff, 0x003c, 0xffff, 0xffff, 0xffff,
		0x003e, 0x000a, 0xffff, 0x0000, 0x0000, 0x0000, 0x0000, 0xa101,
		};
		ok("real card decodes", SpromDecode(real, 64, &info) == 1);
		eqU32("real card is revision 1", info.revision, 1);
		ok("real card CRC validates", info.crc != kSpromCrcNone);
		eqU32("real card MAC 0", info.macAddr[0], 0x00);
		eqU32("real card MAC 1", info.macAddr[1], 0x11);
		eqU32("real card MAC 2", info.macAddr[2], 0x24);
		eqU32("real card MAC 3", info.macAddr[3], 0x8e);
		eqU32("real card MAC 4", info.macAddr[4], 0xc1);
		eqU32("real card MAC 5", info.macAddr[5], 0xd0);
		eqU32("real card board rev", info.boardRev, 0x50);
		eqU32("real card board flags", info.boardFlags, 0x000a);
		eqU32("real card pa0b0", (uint16_t)info.pa0b0, 0x10bd);
		eqU32("real card pa0b1", (uint16_t)info.pa0b1, 0xfbed);
		eqU32("real card pa0b2", (uint16_t)info.pa0b2, 0xfe76);
		eqU32("real card max power (quarter dBm)", info.maxPower, 0x3c);
		eqU32("real card idle TSSI", (uint8_t)info.idleTssi, 0x3e);
		ok("real card is not blank", !info.blank);
	}

	/* --- garbage revision ---------------------------------------------- */
	memset(w, 0, sizeof(w));
	w[0x7E / 2] = 0x0077;   /* no such revision */
	ok("unknown revision still decodes", SpromDecode(w, kSpromSizeR123 / 2, &info) == 1);
	ok("unknown revision is flagged as a guess", !info.revisionTrusted);

	/* --- degenerate inputs ---------------------------------------------- */
	ok("NULL words rejected", SpromDecode(NULL, 64, &info) == 0);
	ok("NULL info rejected", SpromDecode(w, 64, NULL) == 0);
	ok("zero-length rejected", SpromDecode(w, 0, &info) == 0);

	/* A short read must not walk off the end. If this ever faults, it faults
	 * here on the host rather than on a machine with no memory protection. */
	memset(w, 0x5A, sizeof(w));
	ok("a 4-word image decodes without reading past it",
	   SpromDecode(w, 4, &info) == 1);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
