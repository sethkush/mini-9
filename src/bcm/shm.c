/* os9lives -- BCM43xx shared memory decoding; see shm.h */

#include <stddef.h>

#include "shm.h"

void BcmDecodeUcodeInfo(uint16_t rev, uint16_t patch,
                        uint16_t date, uint16_t time, BcmUcodeInfo *out) {
	if (out == NULL) return;

	out->revision = rev;
	out->patch = patch;
	out->rawDate = date;
	out->rawTime = time;

	/* The field widths are documented (year:4 month:4 day:8 and hour:5
	 * minute:6 second:5) but their packing order is not. Taken most
	 * significant first, which is the only order in which the widths add up
	 * to a sensible calendar: day needs the full low byte, month the next
	 * nibble, year the top one.
	 *
	 * A 4-bit year cannot hold a year. It is presumably an offset from some
	 * epoch the microcode's build system chose, and nothing here guesses
	 * which -- the raw word is kept so the log can print it and a human can
	 * recognise the pattern. Same for the 5-bit second field, which cannot
	 * count to 59 and is probably two-second granularity. */
	out->year   = (uint8_t)((date >> 12) & 0x0F);
	out->month  = (uint8_t)((date >> 8) & 0x0F);
	out->day    = (uint8_t)(date & 0xFF);

	out->hour   = (uint8_t)((time >> 11) & 0x1F);
	out->minute = (uint8_t)((time >> 5) & 0x3F);
	out->second = (uint8_t)(time & 0x1F);

	/* Does this look like microcode reporting itself, or like a core that has
	 * not been loaded -- or not been reset, or not answering at all?
	 *
	 * All-ones is the floating bus. All-zero is an SHM that has never been
	 * written. Both mean "there is no microcode here", which is a different
	 * problem from "the microcode is an unexpected revision", and worth
	 * separating before anyone goes looking for the wrong one. */
	out->plausible = (rev != 0 && rev != 0xFFFF);
}
