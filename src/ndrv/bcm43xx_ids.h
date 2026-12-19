/* os9lives -- candidate PCI IDs for the AirPort Extreme card
 *
 * IMPORTANT: this table is a starting hypothesis, not a confirmed fact. The
 * exact chip in a given Mac mini G4 depends on which AirPort Extreme card
 * revision is fitted (A1010 / A1026 / A1027 / A1095), and Apple shipped more
 * than one over the model's life. Phase 1 of the roadmap is to run
 * src/probe against the actual machine and replace this guesswork with the
 * device ID and Open Firmware node name that the hardware actually reports.
 *
 * Until then the driver matches broadly and logs what it finds, rather than
 * asserting a single ID and silently failing to load.
 */

#ifndef OS9LIVES_BCM43XX_IDS_H
#define OS9LIVES_BCM43XX_IDS_H

#include <stdint.h>

#define kVendorBroadcom 0x14E4

typedef struct BcmDeviceID {
	uint16_t    device;
	const char *chip;
	const char *note;
} BcmDeviceID;

/* Most likely first. The two strong candidates for this machine are BCM4306
 * (the original 2003 AirPort Extreme) and BCM4318 (the later, cheaper part
 * fitted to mid-life G4 machines). Both are wireless-core revision 5, which
 * matters because that is the revision OpenFWWF supports -- if the card turns
 * out to be one of these two we can avoid extracting Broadcom's proprietary
 * firmware blob entirely.
 */
static const BcmDeviceID kBcmCandidates[] = {
	{ 0x4318, "BCM4318", "802.11g, core rev 5, OpenFWWF-supported" },
	{ 0x4320, "BCM4306", "802.11g, core rev 5, OpenFWWF-supported" },
	{ 0x4324, "BCM4309", "802.11a/b/g, core rev 5" },
	{ 0x4325, "BCM4306/3", "802.11b/g, core rev 5" },
	{ 0x4312, "BCM4311", "802.11g, core rev 5, OpenFWWF-supported" },
	{ 0x4319, "BCM4318/3", "802.11a/b/g" },
	{ 0x4301, "BCM4301", "802.11b only, older core -- would need v3 firmware" },
	{ 0x4306, "BCM4306/2", "802.11g" },
	/* The 802.11n parts below are listed only so the probe can tell us
	 * plainly that we are out of scope, rather than misreporting them. */
	{ 0x4328, "BCM4321", "802.11n -- NOT a target, no OpenFWWF support" },
	{ 0x4329, "BCM4321", "802.11n -- NOT a target" },
	{ 0x432A, "BCM4321", "802.11n -- NOT a target" },
};

#define kBcmCandidateCount (sizeof(kBcmCandidates) / sizeof(kBcmCandidates[0]))

static inline const char *BcmChipName(uint16_t device) {
	unsigned i;
	for (i = 0; i < kBcmCandidateCount; i++) {
		if (kBcmCandidates[i].device == device) return kBcmCandidates[i].chip;
	}
	return "unknown Broadcom part";
}

static inline const char *BcmChipNote(uint16_t device) {
	unsigned i;
	for (i = 0; i < kBcmCandidateCount; i++) {
		if (kBcmCandidates[i].device == device) return kBcmCandidates[i].note;
	}
	return "not in candidate table -- cross-reference bcm-v4.sipsolutions.net";
}

#endif /* OS9LIVES_BCM43XX_IDS_H */
