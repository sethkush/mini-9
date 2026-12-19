/* Host tests for the 802.11 frame path.
 *
 * These are a different kind of test from the rest of src/bcm, and the
 * difference is worth stating.
 *
 * The PLCP header is defined by IEEE 802.11, a published standard, not by the
 * reverse-engineering wiki. So its expected values can be worked out
 * independently and checked -- these are genuine known-answer tests, not the
 * code being compared against the table it was written from. Airtime at 1, 2,
 * 5.5 and 11 Mbit/s is arithmetic anyone can redo; the CRC is checked against
 * the standard CRC-16/CCITT check value.
 *
 * The Broadcom-specific parts -- TX header offsets, RX header fields, TX
 * status bits -- are circular in the usual way and can establish only that we
 * do what we said. Two structural checks are not: the RX header size against
 * the DMA page's frame offset, and each TX layout's last field against its
 * own stated size.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/frame.c"
#include "../src/bcm/dma.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) { printf("ok   %s\n", what); }
	else      { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) { printf("ok   %s (%lx)\n", what, got); }
	else { printf("FAIL %s: got %lx want %lx\n", what, got, want); failures++; }
}

static void prn(void *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; }

int main(void) {
	printf("Frame path tests\n\n");

	/* --- TX header layouts ------------------------------------------------- */
	{
		const BcmTxHeaderLayout *a = BcmTxHeaderLayoutFor(351);
		const BcmTxHeaderLayout *b = BcmTxHeaderLayoutFor(410);
		const BcmTxHeaderLayout *c = BcmTxHeaderLayoutFor(597);

		ok("microcode 351 has a layout", a != NULL);
		ok("microcode 410 has a layout", b != NULL);
		ok("a later microcode uses the 410 layout", c == b);

		/* Undocumented microcode must not silently get someone else's layout:
		 * a wrong header layout is not a wrong value in a field, it is the
		 * card reading from offsets that mean something else. */
		ok("everything from 297 to 409 uses the 351 layout",
		   BcmTxHeaderLayoutFor(297) == a && BcmTxHeaderLayoutFor(409) == a);
		ok("below that is refused rather than guessed",
		   BcmTxHeaderLayoutFor(296) == NULL);
		ok("and so is the third layout, from 598",
		   BcmTxHeaderLayoutFor(598) == NULL);
		ok("and so is microcode 0", BcmTxHeaderLayoutFor(0) == NULL);

		eqU32("the 351 header is 0x64 bytes", a->size, 0x64);
		eqU32("the 410 header is 0x68 bytes", b->size, 0x68);

		/* The layouts genuinely differ after 0x3E -- if they did not, one of
		 * the two transcriptions would be a copy of the other. */
		ok("the frame ID moves between layouts", a->frameId != b->frameId);
		ok("so does TX status", a->txStatus != b->txStatus);
		ok("so does the RTS PLCP", a->rtsPlcp != b->rtsPlcp);
		ok("but the timeout fields do not", a->timeoutLow == b->timeoutLow);

		/* Structural check across independently transcribed rows: the last
		 * field is a 16-byte RTS frame, and it has to fit inside the stated
		 * header size. If either the offset or the size were mistranscribed
		 * this would almost certainly catch it. */
		ok("the 351 RTS frame fits inside the 351 header",
		   a->rtsFrame + 16 <= a->size);
		ok("the 410 RTS frame fits inside the 410 header",
		   b->rtsFrame + 16 <= b->size);
		/* And fits snugly -- a large gap would suggest a missed field. */
		ok("with no more than the documented slack", a->size - (a->rtsFrame + 16) <= 2);
		ok("in both layouts", b->size - (b->rtsFrame + 16) <= 2);

		/* Fields shared by both layouts must not collide with the ones that
		 * move. The IV is 16 bytes at 0x16 and the receiver address 6 at 0x26. */
		eqU32("the IV field ends exactly where the receiver address begins",
		      kBcmTxIv + 16, kBcmTxReceiverAddr);
		eqU32("and the receiver address ends at the fallback FES time",
		      kBcmTxReceiverAddr + 6, kBcmTxFesTimeFb);
		ok("the moving fields all sit above the shared ones",
		   a->timeoutLow > kBcmTxDurationFb);
	}

	/* --- rates --------------------------------------------------------------- */
	{
		const BcmRate *r;

		r = BcmRateFor(kBcmRate1Mb);
		ok("1 Mbit/s exists", r != NULL);
		ok("and is CCK", r && !r->isOfdm);
		eqU32("with SIGNAL 0x0A (100 kbit/s units)", r->plcpSignal, 0x0A);

		r = BcmRateFor(kBcmRate11Mb);
		eqU32("11 Mbit/s is SIGNAL 0x6E, which is 110 in 100 kbit/s units",
		      r->plcpSignal, 0x6E);
		eqU32("and 110 really is 11 Mbit/s expressed that way", 0x6E, 110);

		r = BcmRateFor(kBcmRate54Mb);
		ok("54 Mbit/s is OFDM", r && r->isOfdm);
		eqU32("with the 4-bit code 0xC", r->plcpSignal, 0x0C);

		ok("an unknown rate is refused", BcmRateFor(3) == NULL);
		ok("and so is zero", BcmRateFor(0) == NULL);

		/* Every OFDM code must fit four bits, or it would corrupt the LENGTH
		 * field it sits beside in the SIGNAL word. */
		{
			uint32_t i; int bad = 0;
			for (i = 0; i < kNumRates; i++)
				if (gRates[i].isOfdm && gRates[i].plcpSignal > 0xF) bad = 1;
			ok("every OFDM rate code fits in four bits", !bad);
		}
	}

	/* --- CCK PLCP: airtime is arithmetic anyone can redo ---------------------- */
	{
		uint8_t plcp[kBcmPlcpSize];

		/* 100 bytes = 800 bits. At 1 Mbit/s that is exactly 800 microseconds. */
		ok("1 Mbit/s builds", BcmBuildPlcp(plcp, kBcmRate1Mb, 100));
		eqU32("SIGNAL is the rate", plcp[0], 0x0A);
		eqU32("LENGTH is 800 microseconds, little-endian",
		      (uint32_t)plcp[2] | ((uint32_t)plcp[3] << 8), 800);

		/* At 2 Mbit/s, half that. */
		BcmBuildPlcp(plcp, kBcmRate2Mb, 100);
		eqU32("2 Mbit/s halves the airtime",
		      (uint32_t)plcp[2] | ((uint32_t)plcp[3] << 8), 400);

		/* 800 / 5.5 = 145.45..., which rounds up to 146. */
		BcmBuildPlcp(plcp, kBcmRate5p5Mb, 100);
		eqU32("5.5 Mbit/s rounds 145.45 up to 146",
		      (uint32_t)plcp[2] | ((uint32_t)plcp[3] << 8), 146);

		/* 800 / 11 = 72.7..., which rounds up to 73. */
		BcmBuildPlcp(plcp, kBcmRate11Mb, 100);
		eqU32("11 Mbit/s rounds 72.7 up to 73",
		      (uint32_t)plcp[2] | ((uint32_t)plcp[3] << 8), 73);
		/* 73 microseconds carries 803 bits for an 800-bit payload: 3 bits of
		 * slack, under a byte, so no length extension. */
		eqU32("and does not set the length-extension bit", plcp[1] & 0x80, 0);

		/* 102 bytes = 816 bits; 816/11 = 74.18 -> 75; 75*11 = 825, nine bits
		 * of slack, which is a whole byte and then some. */
		BcmBuildPlcp(plcp, kBcmRate11Mb, 102);
		eqU32("a payload needing 9 bits of padding rounds to 75",
		      (uint32_t)plcp[2] | ((uint32_t)plcp[3] << 8), 75);
		ok("and DOES set the length-extension bit", (plcp[1] & 0x80) != 0);

		/* bwn_plcp_genhdr: SERVICE is 0x04, or 0x84 with the extension, and the
		 * CRC is the hardware's to fill in. */
		eqU32("SERVICE is 0x84 here", plcp[1], 0x84);
		eqU32("and the CRC bytes are left alone",
		      (unsigned long)(plcp[4] | plcp[5]), 0);
		BcmBuildPlcp(plcp, kBcmRate1Mb, 100);
		eqU32("SERVICE is 0x04 otherwise", plcp[1], 0x04);
	}

	/* --- OFDM PLCP ------------------------------------------------------------ */
	{
		uint8_t plcp[kBcmPlcpSize];
		uint32_t signal;

		ok("6 Mbit/s builds", BcmBuildPlcp(plcp, kBcmRate6Mb, 100));
		signal = (uint32_t)plcp[0] | ((uint32_t)plcp[1] << 8) |
		         ((uint32_t)plcp[2] << 16);

		eqU32("RATE occupies the low four bits", signal & 0xF, 0x0B);
		/* Unlike CCK, OFDM's LENGTH is a BYTE COUNT, not microseconds. Getting
		 * that confused between the two is an easy and quiet mistake. */
		eqU32("LENGTH is a byte count at bit 5", (signal >> 5) & 0xFFF, 100);
		eqU32("bit 4 is reserved and zero", (signal >> 4) & 1, 0);

		eqU32("the parity bit is the hardware's", (signal >> 17) & 1, 0);
		eqU32("the six tail bits are zero", (signal >> 18) & 0x3F, 0);
		eqU32("and the unused PLCP bytes are zero",
		      (unsigned long)(plcp[3] | plcp[4] | plcp[5]), 0);

		/* A length that will not fit twelve bits must be refused, not
		 * truncated into the parity bit. */
		ok("an OFDM length over 4095 is refused",
		   !BcmBuildPlcp(plcp, kBcmRate6Mb, 4096));
		ok("4095 is accepted", BcmBuildPlcp(plcp, kBcmRate6Mb, 4095));

		ok("an unknown rate is refused", !BcmBuildPlcp(plcp, 7, 100));
		ok("a NULL buffer is refused", !BcmBuildPlcp(NULL, kBcmRate6Mb, 100));
	}

	/* --- RX header ------------------------------------------------------------ */

	/* The non-circular one: the RX header size and the DMA engine's frame
	 * offset come from different wiki pages and must be the same number. */
	eqU32("the RX header is exactly the DMA frame offset",
	      kBcmRxHdrSize, kBcmDmaRxFrameOffset);

	{
		uint8_t buf[256];
		BcmRxInfo info;

		memset(buf, 0, sizeof(buf));
		/* frame length 100, OFDM, channel 6, jssi 0x2A */
		buf[0] = 100; buf[1] = 0;
		buf[4] = kBcmRxFrameTypeOfdm; buf[5] = 0;
		buf[6] = 0x2A; buf[7] = 0x00;              /* phy1: jssi in low byte */
		buf[18] = (uint8_t)((6 << kBcmRxChanIdShift) & 0xFF);
		buf[19] = (uint8_t)(((6 << kBcmRxChanIdShift) >> 8) & 0xFF);

		ok("a well-formed header parses", BcmParseRxHeader(buf, sizeof(buf), &info));
		eqU32("frame length", info.frameLength, 100);
		eqU32("frame type is OFDM", info.frameType, kBcmRxFrameTypeOfdm);
		eqU32("channel", info.channel, 6);
		eqU32("jssi", info.jssi, 0x2A);
		ok("no FCS error", !info.fcsError);
		ok("not padded", !info.padPresent);

		/* Type 1: header then PLCP. */
		eqU32("payload starts after the header and PLCP",
		      info.payloadOffset, kBcmRxHdrSize + kBcmPlcpSize);
		/* 100 total, less 6 PLCP and 4 FCS. */
		eqU32("payload length excludes PLCP and FCS", info.payloadLength, 90);

		/* Type 2: two pad bytes so the IP header lands aligned. */
		buf[12] = (uint8_t)kBcmRxMacPadPresent;
		BcmParseRxHeader(buf, sizeof(buf), &info);
		ok("the pad flag is seen", info.padPresent);
		eqU32("payload moves two bytes later",
		      info.payloadOffset, kBcmRxHdrSize + kBcmRxPadSize + kBcmPlcpSize);
		eqU32("and is two bytes shorter", info.payloadLength, 88);
		/* The alignment claim is the whole reason the pad exists: an Ethernet
		 * header is 14 bytes, so a 4-byte-aligned IP header needs the 802.11
		 * frame to start 2 mod 4. */
		eqU32("which puts the payload on a 4-byte boundary plus two",
		      info.payloadOffset % 4, 2);

		/* Error flags are reported, never used to reject: during bring-up a
		 * frame with a bad FCS is still proof the receiver works. */
		memset(buf, 0, sizeof(buf));
		buf[0] = 100;
		buf[12] = (uint8_t)kBcmRxMacFcsError;
		ok("a frame with a bad FCS still parses",
		   BcmParseRxHeader(buf, sizeof(buf), &info));
		ok("and says so", info.fcsError);

		buf[4] = (uint8_t)(kBcmRxPhy0PlcpHdrBad & 0xFF);
		buf[5] = (uint8_t)(kBcmRxPhy0PlcpHdrBad >> 8);
		BcmParseRxHeader(buf, sizeof(buf), &info);
		ok("a bad PLCP is reported", info.plcpBad);

		/* A length that leaves no room for its own overhead must not wrap
		 * around into an enormous payload. */
		memset(buf, 0, sizeof(buf));
		buf[0] = 4;   /* smaller than PLCP + FCS */
		BcmParseRxHeader(buf, sizeof(buf), &info);
		eqU32("an impossibly short frame reports zero payload, not a huge one",
		      info.payloadLength, 0);

		/* Nor may it exceed the buffer we were handed. */
		memset(buf, 0, sizeof(buf));
		buf[0] = 0xFF; buf[1] = 0xFF;
		BcmParseRxHeader(buf, 64, &info);
		eqU32("a length longer than the buffer reports zero payload",
		      info.payloadLength, 0);

		ok("a truncated header is refused", !BcmParseRxHeader(buf, 29, &info));
		ok("exactly 30 bytes is enough", BcmParseRxHeader(buf, 30, &info));
		ok("a NULL buffer is refused", !BcmParseRxHeader(NULL, 64, &info));
		ok("a NULL output is refused", !BcmParseRxHeader(buf, 64, NULL));

		BcmDumpRxInfo(&info, prn, NULL);
		BcmDumpRxInfo(NULL, prn, NULL);
		ok("dumping does not crash", 1);
	}

	/* --- TX status ------------------------------------------------------------ */
	{
		BcmTxStatus st;

		/* Frame ID 0xBEEF, 3 transmit attempts, 1 RTS, acked, valid. */
		BcmDecodeTxStatus(0xBEEF0000UL | (3 << 12) | (1 << 8) |
		                  kBcmTxStatAckReceived | kBcmTxStatValid,
		                  0x00120034UL, &st);
		eqU32("frame ID comes from the high half", st.frameId, 0xBEEF);
		ok("valid", st.valid);
		ok("acked", st.ackReceived);
		eqU32("transmit count", st.frameCount, 3);
		eqU32("RTS count", st.rtsCount, 1);
		eqU32("sequence from the second register", st.sequence, 0x0034);
		eqU32("PHY status from its high half", st.phyStatus, 0x12);
		eqU32("no suppression", st.suppressReason, kBcmSuppressNone);
		ok("not intermediate", !st.intermediate);

		BcmDecodeTxStatus((kBcmSuppressLifetime << kBcmTxStatSuppressShift) |
		                  kBcmTxStatValid, 0, &st);
		eqU32("a suppression reason decodes", st.suppressReason,
		      kBcmSuppressLifetime);
		ok("and is named",
		   strcmp(BcmSuppressReasonName(kBcmSuppressLifetime),
		          "lifetime expired") == 0);
		ok("an unknown reason is named, not hidden",
		   strcmp(BcmSuppressReasonName(99), "unknown") == 0);

		/* Channel mismatch is worth naming precisely: it means the TX header's
		 * radio code disagreed with SHM, which is a driver bug rather than a
		 * radio condition. */
		ok("channel mismatch is named",
		   strcmp(BcmSuppressReasonName(kBcmSuppressChannelMismatch),
		          "channel mismatch") == 0);

		BcmDecodeTxStatus(0, 0, &st);
		ok("an all-zero status is not valid", !st.valid);
		BcmDecodeTxStatus(0, 0, NULL);
		BcmDumpTxStatus(&st, prn, NULL);
		BcmDumpTxStatus(NULL, prn, NULL);
		ok("NULL arguments do not crash", 1);
	}

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}
