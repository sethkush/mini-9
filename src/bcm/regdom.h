/* os9lives -- regulatory domain: country code to allowed channel mask
 *
 * 802.11g uses channels 1-14 in the 2.4 GHz band. Which channels are
 * legal depends on the regulatory domain, encoded in the SPROM as a
 * two-character country code.
 *
 * The channel mask is a 14-bit field: bit 0 = channel 1, bit 13 = channel 14.
 * A set bit means the channel is allowed.
 */

#ifndef OS9LIVES_REGDOM_H
#define OS9LIVES_REGDOM_H

#include <stdint.h>

/* Channel 1-11: US/Canada and most of the Americas. */
#define kRegdomMaskFcc     0x07FF

/* Channel 1-13: Europe, Australia, most of Asia. */
#define kRegdomMaskEtsi    0x1FFF

/* Channel 1-14: Japan (channel 14 is CCK only). */
#define kRegdomMaskMkk     0x3FFF

/* All channels — used when the country code is unknown or empty.
 * Conservative: on real hardware this should be FCC (most restrictive)
 * but during bring-up seeing all APs is more useful than compliance. */
#define kRegdomMaskAll     0x3FFF

/* Return the allowed channel mask for a two-character country code.
 * Returns channels 1 to 11 for unknown or empty codes. */
uint16_t RegdomChannelMask(const char countryCode[2]);

/* Return the number of allowed channels in a mask. */
int RegdomChannelCount(uint16_t mask);

/* Is a channel (1-14) allowed by the mask? */
int RegdomChannelAllowed(uint16_t mask, int channel);

#endif /* OS9LIVES_REGDOM_H */
