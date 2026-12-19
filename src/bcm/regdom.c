/* os9lives -- regulatory domain; see regdom.h */

#include <stddef.h>

#include "regdom.h"

typedef struct RegdomEntry {
	char     code[2];
	uint16_t mask;
} RegdomEntry;

static const RegdomEntry kTable[] = {
	/* FCC: channels 1-11 */
	{{'U','S'}, kRegdomMaskFcc},
	{{'C','A'}, kRegdomMaskFcc},
	{{'M','X'}, kRegdomMaskFcc},
	{{'B','R'}, kRegdomMaskFcc},
	{{'C','O'}, kRegdomMaskFcc},
	{{'T','W'}, kRegdomMaskFcc},

	/* ETSI: channels 1-13 */
	{{'G','B'}, kRegdomMaskEtsi},
	{{'D','E'}, kRegdomMaskEtsi},
	{{'F','R'}, kRegdomMaskEtsi},
	{{'E','S'}, kRegdomMaskEtsi},
	{{'I','T'}, kRegdomMaskEtsi},
	{{'N','L'}, kRegdomMaskEtsi},
	{{'S','E'}, kRegdomMaskEtsi},
	{{'N','O'}, kRegdomMaskEtsi},
	{{'F','I'}, kRegdomMaskEtsi},
	{{'D','K'}, kRegdomMaskEtsi},
	{{'A','T'}, kRegdomMaskEtsi},
	{{'C','H'}, kRegdomMaskEtsi},
	{{'B','E'}, kRegdomMaskEtsi},
	{{'I','E'}, kRegdomMaskEtsi},
	{{'P','T'}, kRegdomMaskEtsi},
	{{'A','U'}, kRegdomMaskEtsi},
	{{'N','Z'}, kRegdomMaskEtsi},
	{{'I','N'}, kRegdomMaskEtsi},
	{{'S','G'}, kRegdomMaskEtsi},
	{{'K','R'}, kRegdomMaskEtsi},
	{{'C','N'}, kRegdomMaskEtsi},
	{{'H','K'}, kRegdomMaskEtsi},

	/* MKK: channels 1-14 */
	{{'J','P'}, kRegdomMaskMkk},
};

#define kTableSize (sizeof(kTable) / sizeof(kTable[0]))

/* An unknown country gets channels 1 to 11, which are legal everywhere. */
uint16_t RegdomChannelMask(const char countryCode[2]) {
	unsigned i;

	if (countryCode == NULL) return kRegdomMaskFcc;
	if (countryCode[0] == 0 || countryCode[1] == 0) return kRegdomMaskFcc;

	for (i = 0; i < kTableSize; i++) {
		if (kTable[i].code[0] == countryCode[0] &&
		    kTable[i].code[1] == countryCode[1])
			return kTable[i].mask;
	}

	return kRegdomMaskFcc;
}

int RegdomChannelCount(uint16_t mask) {
	int count = 0;
	while (mask) {
		count += (mask & 1);
		mask >>= 1;
	}
	return count;
}

int RegdomChannelAllowed(uint16_t mask, int channel) {
	if (channel < 1 || channel > 14) return 0;
	return (mask >> (channel - 1)) & 1;
}
