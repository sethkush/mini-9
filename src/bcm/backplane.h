/* os9lives -- Sonics SiliconBackplane: core enumeration and reset
 *
 * A BCM43xx part is not one device but several "cores" hanging off an on-chip
 * bus: ChipCommon, the 802.11 MAC/PHY, the PCI host interface, and so on. Each
 * core owns 4KB of register space, and the last 256 bytes of that space are a
 * common control block every core has -- identification, reset, clock gating.
 * Nothing else in milestone 3 can happen until the 802.11 core has been found
 * and reset, so this comes first.
 *
 * Testability, and why it is shaped this way
 * ------------------------------------------
 * The reset sequence is an ordered series of register writes with dummy reads
 * and microsecond delays between them, and the order matters. That is precisely
 * the kind of code that is miserable to debug on hardware and trivial to check
 * against a mock -- so the register accesses go through a BcmBus of function
 * pointers rather than straight at memory. The driver supplies real ones; the
 * host tests supply a recorder and assert on the exact sequence.
 *
 * What that establishes: that we perform the sequence the specification
 * describes. What it cannot establish: that the specification is right, or that
 * the chip accepts it. See docs/06-bcm43xx.md.
 *
 * Source: bcm-v4.sipsolutions.net/Backplane and /Cores. Unverified.
 */

#ifndef OS9LIVES_BACKPLANE_H
#define OS9LIVES_BACKPLANE_H

#include <stdint.h>

/* ------------------------------------------------------ core addressing --- */

/* Cores are addressed linearly from a fixed base, 4KB apart. Only one window is
 * visible through PCI at a time: the "Backplane Address Space 0" register in
 * PCI config space (0x80) selects which. */
#define kBcmBackplaneBase   0x18000000UL
#define kBcmCoreSize        0x1000UL
#define kBcmMaxCores        16          /* generous; real parts have far fewer */

#define kBcmPciCfgBar0Window 0x80       /* PCI config offset selecting the core */

/* The wiki says to write the window register and then read it back until it
 * agrees, up to ten times, rather than assuming the write took. */
#define kBcmWindowRetries   10

static inline uint32_t BcmCoreAddress(uint32_t coreIndex);

/* --------------------------------------------- common control registers --- */
/* Offsets within a core's 4KB space. */

#define kBcmRegImState      0x0F90   /* initiator module state */
#define kBcmRegTmStateLow   0x0F98   /* target module control: reset, clocks */
#define kBcmRegTmStateHigh  0x0F9C   /* target module status */
#define kBcmRegIdLow        0x0FF8   /* backplane revision, port counts */
#define kBcmRegIdHigh       0x0FFC   /* core type, core revision, vendor */

/* TM State Low */
#define kBcmTmslReset       0x00000001UL
#define kBcmTmslReject22    0x00000002UL /* backplane rev <= 2.2 */
#define kBcmTmslReject23    0x00000004UL /* backplane rev 2.3+ */
#define kBcmTmslClock       0x00010000UL /* clock enable */
#define kBcmTmslForceGClk   0x00020000UL /* force gated clocks on */
#define kBcmTmslCoreFlags   0x3FFC0000UL /* core-specific */
#define kBcmTmslPmeEnable   0x40000000UL
#define kBcmTmslBistEnable  0x80000000UL

/* TM State High */
#define kBcmTmshSError      0x00000001UL
#define kBcmTmshIntr        0x00000002UL
#define kBcmTmshBusy        0x00000004UL
#define kBcmTmshTimeout     0x00000020UL /* backplane rev 2.3+ only */
#define kBcmTmshDma64       0x10000000UL
#define kBcmTmshGatedClkReq 0x20000000UL
#define kBcmTmshBistFailed  0x40000000UL
#define kBcmTmshBistDone    0x80000000UL

/* IM State */
#define kBcmImsInbandError  0x00020000UL
#define kBcmImsTimeout      0x00040000UL
#define kBcmImsBusy         0x01800000UL /* rev 2.3+ */
#define kBcmImsReject       0x02000000UL /* rev 2.3+ */

/* ID Low: the backplane revision lives in the top nibble. */
#define kBcmIdLowSbRevMask  0xF0000000UL
#define kBcmIdLowSbRevShift 28
#define kBcmSbRev22OrLess   0
#define kBcmSbRev23         1

/* ID High. The core-type mask has a hole in it -- bits 12-14 belong to the
 * revision's high part -- which is why it is 0x8FF0 and not 0xFFF0. Getting
 * that wrong yields a core type that looks almost right. */
#define kBcmIdHighVendorMask 0xFFFF0000UL
#define kBcmIdHighVendorShift 16
#define kBcmIdHighCoreMask   0x00008FF0UL
#define kBcmIdHighCoreShift  4
#define kBcmIdHighRevHiMask  0x00007000UL
#define kBcmIdHighRevLoMask  0x0000000FUL

/* "BC" in ASCII, which is a reassuring sign the value survived transcription. */
#define kBcmVendorBroadcom   0x4243

/* Core types. Only the ones this project might meet. */
#define kBcmCoreChipCommon   0x800
#define kBcmCorePci          0x804
#define kBcmCoreMips         0x805
#define kBcmCore80211        0x812
#define kBcmCoreMips3302     0x816
#define kBcmCoreUsb20Host    0x819
#define kBcmCoreUsb20Dev     0x81A
#define kBcmCoreGigEthernet  0x81F
#define kBcmCorePcie         0x820

typedef struct BcmCoreId {
	uint16_t vendor;
	uint16_t coreType;
	uint8_t  revision;
} BcmCoreId;

/* Split an ID High value into its fields. Pure arithmetic, no I/O. */
void BcmDecodeCoreId(uint32_t idHigh, BcmCoreId *out);

/* A printable name for a core type, or "unknown" -- for logs, where an
 * unrecognised core is information rather than an error. */
const char *BcmCoreTypeName(uint16_t coreType);

/* ------------------------------------------------------------------ bus --- */

/* Everything that touches the chip goes through here, so that the sequences
 * below can be run against a mock. `delayUs` must actually delay: the reset
 * sequence's 1µs waits are load-bearing, not decoration.
 *
 * The 16-bit accessors are separate on purpose rather than being synthesised
 * from read32/write32. Most of the 802.11 core -- the whole IHR region, every
 * PHY and radio register -- is 16-bit, and on memory-mapped I/O a 32-bit read
 * of a pair of 16-bit registers is not the same transaction as two 16-bit
 * reads. Registers with read side effects, and write-only halves, both punish
 * the assumption. Only backplane.c may assume read32 alone. */
typedef struct BcmBus {
	void   *ctx;
	uint32_t (*read32)(void *ctx, uint32_t coreAddr, uint32_t reg);
	void     (*write32)(void *ctx, uint32_t coreAddr, uint32_t reg, uint32_t val);
	uint16_t (*read16)(void *ctx, uint32_t coreAddr, uint32_t reg);
	void     (*write16)(void *ctx, uint32_t coreAddr, uint32_t reg, uint16_t val);
	void     (*delayUs)(void *ctx, uint32_t us);
} BcmBus;

/* Read a core's identification. */
void BcmReadCoreId(const BcmBus *bus, uint32_t coreAddr, BcmCoreId *out);

/* How many cores the chip has, from ChipCommon, as Linux's ssb does
 * (drivers/ssb/scan.c). Never probe a slot at or past this: on the mini's
 * BCM4306 a read of an empty slot hangs the Mac (2026-12-12). At most max. */
uint32_t BcmCoreCount(const BcmBus *bus, uint32_t max);

/* Is the core out of reset and clocked? */
int BcmCoreIsEnabled(const BcmBus *bus, uint32_t coreAddr);

/* Put a core into reset. `coreFlags` are the core-specific bits (kBcmTmslCoreFlags)
 * that the caller wants held during reset. */
void BcmCoreDisable(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags);

/* Take a core out of reset, per the documented sequence. */
void BcmCoreReset(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags);

/* -------------------------------------------------------------- inlines --- */

static inline uint32_t BcmCoreAddress(uint32_t coreIndex) {
	return (uint32_t)(kBcmBackplaneBase + (uint32_t)coreIndex * kBcmCoreSize);
}

#endif /* OS9LIVES_BACKPLANE_H */
