/* os9lives -- the BCM43xx 802.11 core (backplane core type 0x812)
 *
 * This is the core that matters: the MAC, the interface to the PHY and radio,
 * and the DMA engines. Everything in milestone 3 past "we found the chip"
 * happens through the registers below.
 *
 * What is here: finding the core, resetting it, enabling and suspending the
 * MAC, and the three indirect-access windows (shared memory, PHY registers,
 * radio registers). The DMA engine lives next door in dma.h; this file calls
 * into it for step 1 of the core reset. What is deliberately NOT here yet:
 * microcode upload and the PHY itself. Core init cannot be written honestly
 * before the microcode question is settled.
 *
 * Everything goes through BcmBus so the sequences run against a mock on the
 * build host. See backplane.h for why, and docs/06-bcm43xx.md for the standing
 * rule about unverified chip knowledge.
 *
 * Source: bcm-v4.sipsolutions.net /802.11/Registers, /CoreReset, /CoreInit,
 * /CoreFlags, /MAC, /ObjectMemory, /Attach. Unverified against silicon.
 */

#ifndef OS9LIVES_CORE80211_H
#define OS9LIVES_CORE80211_H

#include <stdint.h>

#include "backplane.h"
#include "hostflags.h"
#include "shm.h"

/* ------------------------------------------------------- core flags --- */
/* These live in the core-specific field of TM State Low and are passed
 * straight through to BcmCoreReset. Every one of them falls inside
 * kBcmTmslCoreFlags (0x3FFC0000) -- which is a genuine cross-check between two
 * separately-transcribed wiki pages, and a test asserts it. */

#define kBcm80211TmslGModeEnable   0x20000000UL /* select B/G PHY over A */
#define kBcm80211TmslBandwidthMask 0x00C00000UL /* NPHY only: 20 vs 40 MHz */
#define kBcm80211TmslBandwidth20   0x00400000UL
#define kBcm80211TmslBandwidth40   0x00800000UL
#define kBcm80211TmslPllRefSelect  0x00200000UL /* core rev >= 5 */
#define kBcm80211TmslMacPhyClkCtl  0x00100000UL /* MAC/PHY clock coordination */
#define kBcm80211TmslPhyReset      0x00080000UL
#define kBcm80211TmslPhyClockEnable 0x00040000UL

/* TM State High, core-specific half. Read-only capability reporting. */
#define kBcm80211TmshDualBandPhy   0x00080000UL
#define kBcm80211TmshFastClock     0x00040000UL /* core rev >= 5 */
#define kBcm80211Tmsh5GhzPhy       0x00020000UL /* core rev >= 5 */
#define kBcm80211Tmsh2GhzPhy       0x00010000UL /* core rev >= 5 */

/* ------------------------------------------------------- registers --- */
/* Offsets within the core's 4KB window. Only the ones this file uses are
 * named; the full map is in docs/06-bcm43xx.md. Width is in the name because
 * getting it wrong is silent on a mock and fatal on hardware. */

#define kBcm80211RegMacControl     0x0120  /* 32 */
#define kBcm80211RegMacCommand     0x0124  /* 32 */
#define kBcm80211RegMacIntrStatus  0x0128  /* 32 */
#define kBcm80211RegMacIntrMask    0x012C  /* 32 */

#define kBcm80211RegObjectControl  0x0160  /* 32 */
#define kBcm80211RegObjectDataLo   0x0164  /* 16 */
#define kBcm80211RegObjectDataHi   0x0166  /* 16 */

#define kBcm80211RegTxStatus0      0x0170  /* 32 -- TX status FIFO low */
#define kBcm80211RegTxStatus1      0x0174  /* 32 -- TX status FIFO high */

#define kBcm80211RegRamControl     0x0130  /* 32 -- template RAM address */
#define kBcm80211RegRamData        0x0134  /* 32 */

#define kBcm80211RegPhy0           0x03E6  /* 16 -- 0 powers the analog half */
#define kBcm80211RegPhyVersion     0x03E0  /* 16 */
#define kBcm80211RegRadioAddr      0x03F6  /* 16 */
#define kBcm80211RegRadioDataHi    0x03F8  /* 16 */
#define kBcm80211RegRadioDataLo    0x03FA  /* 16 */
#define kBcm80211RegPhyAddr        0x03FC  /* 16 */
#define kBcm80211RegPhyData        0x03FE  /* 16 */

/* Address-matching filter: which frames the MAC accepts, and the BSSID it
 * considers itself part of. Source: b43 b43.h, confirmed by bwn if_bwnreg.h --
 * both give 0x420/0x422/0x43C and the same two filter indices. */
#define kBcm80211RegMacFilterCtl   0x0420  /* 16 */
#define kBcm80211RegMacFilterData  0x0422  /* 16 */
#define kBcm80211RegRcmtaCount     0x043C  /* 16 */

/* Interframe spacing. Slot time is written HERE, not to SHM -- see
 * Bcm80211SetSlotTime for why that distinction cost us a bug. */
#define kBcm80211RegIfsSlot        0x0684  /* 16 */
#define kBcm80211RegIfsCtl         0x0688  /* 16 */

/* Clock-control fast powerup delay. Core rev > 4. b43 writes it with a plain
 * 16-bit register write, which settles a question this project had left open:
 * it is a normal core register, not an IHR one, so it needs no IHR enable. */
#define kBcm80211RegPowerupDelay   0x06A8  /* 16 */

/* MAC Control (0x0120) */
#define kBcm80211MacCtlGMode       0x80000000UL
#define kBcm80211MacCtlDiscardPmq  0x40000000UL
#define kBcm80211MacCtlDiscardTxSt 0x20000000UL
#define kBcm80211MacCtlTbttHold    0x10000000UL
#define kBcm80211MacCtlClosedNet   0x08000000UL
#define kBcm80211MacCtlAwake       0x04000000UL
#define kBcm80211MacCtlHwPs        0x02000000UL
#define kBcm80211MacCtlPromisc     0x01000000UL
#define kBcm80211MacCtlKeepBad     0x00800000UL
#define kBcm80211MacCtlKeepControl 0x00400000UL
#define kBcm80211MacCtlKeepBadPlcp 0x00200000UL
#define kBcm80211MacCtlBeaconPromisc 0x00100000UL
#define kBcm80211MacCtlRadioLock   0x00080000UL
#define kBcm80211MacCtlApMode      0x00040000UL
#define kBcm80211MacCtlInfraMode   0x00020000UL
#define kBcm80211MacCtlBigEndian   0x00010000UL
#define kBcm80211MacCtlGpOutMask   0x0000C000UL
#define kBcm80211MacCtlPsmDebug    0x00002000UL
#define kBcm80211MacCtlIhrEnabled  0x00000400UL
#define kBcm80211MacCtlShmUpper    0x00000200UL
#define kBcm80211MacCtlShmEnabled  0x00000100UL
#define kBcm80211MacCtlPsmJump0    0x00000004UL
#define kBcm80211MacCtlPsmRun      0x00000002UL
#define kBcm80211MacCtlEnabled     0x00000001UL

/* MAC Interrupt Status (0x0128) and Mask (0x012C). Only the bits this file
 * reasons about; the rest are in the docs. */
#define kBcm80211IntrMacSuspended  0x00000001UL
#define kBcm80211IntrBeaconTemplate 0x00000002UL
#define kBcm80211IntrTbtt          0x00000004UL
#define kBcm80211IntrGpTimer0      0x00002000UL /* PSM watchdog */
#define kBcm80211IntrDma           0x00008000UL
#define kBcm80211IntrRfDisabled    0x10000000UL /* core rev >= 10 */
#define kBcm80211IntrTxCompleted   0x20000000UL /* core rev >= 5 */
#define kBcm80211IntrPhyStatus     0x40000000UL

/* ------------------------------------------- object (shared) memory --- */
/* Object Control (0x0160): auto-increment bits, a 3-bit object selector, and a
 * 16-bit offset that addresses a 32-bit WORD, not a byte. */
#define kBcm80211ObjAutoIncRead    0x02000000UL
#define kBcm80211ObjAutoIncWrite   0x01000000UL
#define kBcm80211ObjSelectMask     0x00070000UL
#define kBcm80211ObjSelectShift    16
#define kBcm80211ObjOffsetMask     0x0000FFFFUL

#define kBcm80211ObjUcodeMemory    0
#define kBcm80211ObjSharedMemory   1   /* 4096 bytes */
#define kBcm80211ObjUcodeRegs      2   /* 64 16-bit words, r0-r63 */
#define kBcm80211ObjIhr            3
#define kBcm80211ObjRcmta          4

/* ------------------------------------------------------------ waits --- */
/* Suspending the MAC can legitimately take 35ms: one maximum-MTU frame has to
 * finish going through. Polled every 10µs, per the specification. */
#define kBcm80211MacSuspendPollUs  10
#define kBcm80211MacSuspendPolls   3500

/* The PLL needs 150µs after the core comes out of backplane reset. */
#define kBcm80211ResetSettleUs     2000    /* what FreeBSD allows for it */

/* A core whose registers all read as 0xFFFFFFFF is not a core, it is a dead
 * bus. The specification says to bring the device down rather than proceed. */
#define kBcm80211DeadBusValue      0xFFFFFFFFUL

/* ------------------------------------------------------------- API --- */

typedef struct Bcm80211Core {
	uint32_t coreIndex;
	uint32_t coreAddr;
	uint8_t  revision;
	int      found;
} Bcm80211Core;

/* Walk the backplane looking for core type 0x812. Returns 1 if found. Reads
 * only ID registers, so it is safe to call before anything is reset. */
int Bcm80211FindCore(const BcmBus *bus, uint32_t maxCores, Bcm80211Core *out);

/* Is the core answering at all? False means every read came back as the
 * floating-bus pattern -- the card is gone, asleep, or behind a closed
 * address window. Worth checking before blaming a sequence. */
int Bcm80211IsResponding(const BcmBus *bus, uint32_t coreAddr);

/* The documented six-step 802.11 core reset. `coreFlags` are extra
 * core-specific bits to latch (G mode, band width); PHY reset and PHY clock
 * enable are added by this function because the specification requires them. */
void Bcm80211CoreReset(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags);

/* MAC enable / suspend. Suspend returns 1 if the MAC actually suspended
 * within the 35ms budget, 0 on timeout or on a dead bus -- callers must check,
 * because touching the FIFOs of a MAC that is still running corrupts them. */
void Bcm80211MacEnable(const BcmBus *bus, uint32_t coreAddr);
int  Bcm80211MacSuspend(const BcmBus *bus, uint32_t coreAddr);

/* Shared memory. `byteOffset` is a byte offset within the selected object;
 * odd 32-bit alignment is handled per the specification by choosing the high
 * or low half of the data register. */
uint16_t Bcm80211ObjRead16(const BcmBus *bus, uint32_t coreAddr,
                           uint32_t object, uint16_t byteOffset);
void     Bcm80211ObjWrite16(const BcmBus *bus, uint32_t coreAddr,
                            uint32_t object, uint16_t byteOffset, uint16_t val);
uint32_t Bcm80211ObjRead32(const BcmBus *bus, uint32_t coreAddr,
                           uint32_t object, uint16_t byteOffset);
void     Bcm80211ObjWrite32(const BcmBus *bus, uint32_t coreAddr,
                            uint32_t object, uint16_t byteOffset, uint32_t val);

/* Infrastructure (station of an AP) or not (IBSS), as b43_adjust_opmode:
 * the MAC Control bit that decides how frames' BSSIDs are matched. */
/* Access point: the AP and infrastructure bits, as b43 sets them. */
void Bcm80211SetApMode(const BcmBus *bus, uint32_t coreAddr);
void Bcm80211SetInfraMode(const BcmBus *bus, uint32_t coreAddr, int infra);

/* Convenience wrappers for the shared-memory object, which is what almost
 * every caller wants. */
uint16_t Bcm80211ShmRead16(const BcmBus *bus, uint32_t coreAddr, uint16_t off);
void     Bcm80211ShmWrite16(const BcmBus *bus, uint32_t coreAddr, uint16_t off,
                            uint16_t val);

/* Read the microcode's self-report out of SHM. Only meaningful after the
 * microcode has been loaded and the PSM started -- before that, SHM has
 * nothing in it and `plausible` will be clear, which is the honest answer
 * rather than a revision of zero presented as fact. */
void Bcm80211ReadUcodeInfo(const BcmBus *bus, uint32_t coreAddr,
                           BcmUcodeInfo *out);

/* Host flags, read and written as one 48-bit value across three SHM words.
 * The write refuses a value that does not fit rather than dropping the top:
 * a lost workaround bit is a subtle radio fault, not an obvious one. Returns
 * 1 if written. */
uint64_t Bcm80211ReadHostFlags(const BcmBus *bus, uint32_t coreAddr);
int      Bcm80211WriteHostFlags(const BcmBus *bus, uint32_t coreAddr,
                                uint64_t flags);

/* Stream 32-bit words into an object-memory region, using the hardware's
 * auto-increment so the control word is programmed once rather than per word.
 * Returns the number of words written. */
uint32_t Bcm80211ObjWriteStream(const BcmBus *bus, uint32_t coreAddr,
                                uint32_t object, uint16_t startByteOffset,
                                const uint32_t *words, uint32_t nwords);

/* ------------------------------------------------------- microcode --- */

/* The upload sequence, assembled from the wiki rather than from a driver.
 *
 * The CoreInit page's individual steps are marked "(to be detailed)", which is
 * easy to read as "not documented" -- but the step LIST itself names the
 * register and the exact bits for each step, and those bits are all in the
 * MAC Control table. Combined with object selector 0 being "Microcode Memory",
 * that is the whole sequence:
 *
 *   step 4: reset the PSM   -- MAC Control = modes | PSM Jump 0
 *   step 5: load microcode  -- stream into object memory 0
 *   step 6: start the PSM   -- MAC Control: clear Jump 0, set PSM Run
 *   step 7: wait up to one second for MAC Suspended in the interrupt status
 *
 * Step 4 writes an exact value, and the mode bits in it (IHR, shared memory,
 * station, G mode) must survive step 6. An earlier version left shared memory
 * and G mode out and overwrote the rest; FreeBSD keeps all four on.
 *
 * THE PCM GAP IS NOW CLOSED. It used to say here that nothing documents which
 * object or offset the PCM microcode goes to, so Bcm80211LoadPcm took both
 * from the caller. Reading the drivers answered it: object 3 (IHR), a 32-bit
 * write of 0x00004000 to word offset 0x01EA to arm the load, then every PCM
 * word to 0x01EB with NO auto-increment -- 0x01EB is a port, not an address.
 *
 * Both b43 (b43_upload_microcode) and FreeBSD's bwn agree exactly, including
 * the magic 0x00004000. They are not fully independent -- bwn descends from
 * b43 -- so this is one source and a corroborating fork, not two witnesses.
 * It is still far better than the guess it replaces. */

/* Put the PSM into reset. */
void Bcm80211ResetPsm(const BcmBus *bus, uint32_t coreAddr);

/* Zero the microcode's scratch registers and the whole of shared memory,
 * which both drivers do between resetting the PSM and uploading. Skipping it
 * leaves whatever the last firmware wrote in SHM, and the new microcode reads
 * SHM expecting the driver's values -- so stale ones are worse than zeros. */
void Bcm80211ClearUcodeMemory(const BcmBus *bus, uint32_t coreAddr);

/* Stream microcode into object memory 0 at offset 0. */
uint32_t Bcm80211LoadMicrocode(const BcmBus *bus, uint32_t coreAddr,
                               const uint32_t *words, uint32_t nwords);

/* PCM load destination. See the note above. */
#define kBcm80211PcmArmOffset  0x01EA
#define kBcm80211PcmArmValue   0x00004000UL
#define kBcm80211PcmDataOffset 0x01EB

/* Stream PCM microcode to its documented destination. Returns words written. */
uint32_t Bcm80211LoadPcm(const BcmBus *bus, uint32_t coreAddr,
                         const uint32_t *words, uint32_t nwords);

/* The same two uploads, taking BIG-ENDIAN BYTES instead of host-order words.
 *
 * These exist because the firmware container stores microcode as big-endian
 * bytes (see firmware.h) and there is no safe way to reach the word functions
 * above from it. Casting the blob to uint32_t* would need 4-byte alignment the
 * container does not promise, and would silently byte-swap every word on a
 * little-endian host -- so the entire host test suite would exercise different
 * bytes from the target, which is the wrong way round for catching a byte-order
 * bug.
 *
 * Chunking through the word functions is not an alternative either, at least
 * for PCM: Bcm80211LoadPcm arms the load before streaming, and arming once per
 * chunk would restart the load part-way through. So the conversion happens
 * here, one word at a time, in the same loop that writes it.
 *
 * `nbytes` must be a multiple of 4; a remainder is refused rather than rounded,
 * because a partial trailing word is a truncated blob and streaming three bytes
 * plus a zero is not a smaller upload, it is a wrong one. Returns words written.
 */
uint32_t Bcm80211LoadMicrocodeBE(const BcmBus *bus, uint32_t coreAddr,
                                 const uint8_t *bytes, uint32_t nbytes);
uint32_t Bcm80211LoadPcmBE(const BcmBus *bus, uint32_t coreAddr,
                           const uint8_t *bytes, uint32_t nbytes);

/* Start the PSM and wait, bounded, for the microcode to report itself by
 * raising MAC Suspended. Returns 1 if it did. A microcode that never raises it
 * has either not started or is not the microcode we think it is; either way
 * the caller must not proceed. */
int Bcm80211StartPsm(const BcmBus *bus, uint32_t coreAddr);

/* One second, polled every 100µs -- the documented budget. */
#define kBcm80211PsmStartPollUs 100
#define kBcm80211PsmStartPolls  10000

/* --------------------------------------- things the wiki did not say --- */
/* Everything below was marked "not documented" until the driver sources were
 * read. Each carries its citation, because a test asserts these steps stay
 * undocumented until something real backs them. */

/* Scratch memory (object 2), addressed by WORD INDEX -- see the warning in
 * shm.h. These are thin wrappers, but named ones, so a caller cannot pass a
 * scratch index to a shared-memory function without it reading oddly. */
uint16_t Bcm80211ScratchRead16(const BcmBus *bus, uint32_t coreAddr,
                               uint16_t wordIndex);
void     Bcm80211ScratchWrite16(const BcmBus *bus, uint32_t coreAddr,
                                uint16_t wordIndex, uint16_t val);

/* Template RAM, through the 0x0130/0x0134 address/data pair. Offset must be a
 * multiple of 4; a misaligned one is refused rather than truncated.
 * Returns 1 if written. Source: b43_ram_write / bwn_ram_write. */
int Bcm80211RamWrite32(const BcmBus *bus, uint32_t coreAddr,
                       uint16_t byteOffset, uint32_t val);

/* Address filter slots. */
#define kBcm80211FilterSelf  0x0000  /* our own MAC address */
#define kBcm80211FilterBssid 0x0003  /* the BSS we have joined */

/* Program one filter slot with a six-byte address. NULL means the all-zero
 * address, which is how both drivers clear a slot. The 0x0020 that gets OR-ed
 * into the slot number is not explained anywhere -- it is copied faithfully
 * from two drivers that agree on it, and named as unexplained in the source
 * rather than quietly folded into the constants above. */
void Bcm80211MacFilterSet(const BcmBus *bus, uint32_t coreAddr,
                          uint16_t slot, const uint8_t *addr);

/* Write the MAC address and BSSID where the microcode expects them: both
 * filter slots, and template RAM at offset 0x20 as twelve consecutive bytes.
 * Either address may be NULL, meaning all-zero. */
void Bcm80211SetMacAddress(const BcmBus *bus, uint32_t coreAddr,
                           const uint8_t *mac, const uint8_t *bssid);

/* Slot time, in microseconds. 9 short, 20 long.
 *
 * This one corrected an actual mistake. The obvious reading of the wiki is
 * that slot time goes to SHM 0x0010, and that is what this driver used to do.
 * b43 writes hardware register 0x0684 with 510 + slot_time and has the SHM
 * write commented out, with a note that changing SHM 0x0010 hurts the transmit
 * rate on BCM4311 and that the register reads as 0 initially. So the SHM write
 * was not merely redundant, it was harmful on a sibling of our chip. */
void Bcm80211SetSlotTime(const BcmBus *bus, uint32_t coreAddr, uint16_t us);
#define kBcm80211SlotTimeBias  510
#define kBcm80211SlotTimeShort 9
#define kBcm80211SlotTimeLong  20

/* Plain short and long retry limits, in scratch. Values above 15 overflow the
 * chip's 4-bit counter and are clamped. Source: b43_set_retry_limits. */
void Bcm80211SetRetryLimits(const BcmBus *bus, uint32_t coreAddr,
                            uint16_t shortRetry, uint16_t longRetry);

/* Clear the hardware key table.
 *
 * The key table is reached through a pointer the microcode leaves in SHM
 * 0x0056, as a WORD address -- so it is doubled to get a byte offset. Getting
 * that wrong writes 800 bytes of zeros into the first half of shared memory,
 * over the host flags and the rate tables, which is why this function reads
 * the pointer itself rather than accepting one.
 *
 * Returns the number of key slots cleared, 0 if the pointer looked wrong.
 * Source: b43_security_init, key_write, b43_clear_keys. */
#define kBcm80211KeySize        16
#define kBcm80211GroupKeys      8    /* 4 in newer microcode; same total */
#define kBcm80211PairwiseKeys   50
uint32_t Bcm80211ClearKeys(const BcmBus *bus, uint32_t coreAddr);

/* The PHY Version register.
 *
 * A DIRECT core register at 0x03E0, not one reached through the PHY address
 * and data pair below -- which is why it has its own accessor rather than
 * being a Bcm80211PhyRead(0x3E0). Reading it through the indirect window would
 * address PHY register 0x3E0, an entirely different thing that on most PHYs
 * does not exist. */
uint16_t Bcm80211PhyVersionRead(const BcmBus *bus, uint32_t coreAddr);

/* PHY and radio indirect registers. */
uint16_t Bcm80211PhyRead(const BcmBus *bus, uint32_t coreAddr, uint16_t reg);
void     Bcm80211PhyWrite(const BcmBus *bus, uint32_t coreAddr, uint16_t reg,
                          uint16_t val);
uint32_t Bcm80211RadioRead(const BcmBus *bus, uint32_t coreAddr, uint16_t reg);

/* Read a radio register as a full 32 bits, high half then low half.
 *
 * Needed for the radio ID, which is the one radio register that is 32 bits
 * wide -- Bcm80211RadioRead above returns only the low half despite its return
 * type, because every other radio register is 16 bits.
 *
 * THE ADDRESS IS LATCHED TWICE, once before each half. The wiki does not say
 * whether that is required; b43 does it. Doing it costs one MMIO write and is
 * correct under both readings -- if the address latch is consumed by a data
 * read, the second write is mandatory, and if it is not, the second write sets
 * it to the value it already holds. Omitting it is only correct under one of
 * the two, which is not a bet worth taking on a register we get one chance to
 * read before every later decision depends on it. */
uint32_t Bcm80211RadioRead32(const BcmBus *bus, uint32_t coreAddr,
                             uint16_t reg);
void     Bcm80211RadioWrite(const BcmBus *bus, uint32_t coreAddr, uint16_t reg,
                            uint16_t val);

#endif /* OS9LIVES_CORE80211_H */
