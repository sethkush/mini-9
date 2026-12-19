/* os9lives -- the BCM43xx 802.11 core; see core80211.h */

#include <stddef.h>

#include "core80211.h"
#include "dma.h"

/* ---------------------------------------------------------- finding --- */

int Bcm80211FindCore(const BcmBus *bus, uint32_t maxCores, Bcm80211Core *out) {
	uint32_t i;

	if (out == NULL) return 0;
	out->found = 0;
	out->coreIndex = 0;
	out->coreAddr = 0;
	out->revision = 0;
	if (bus == NULL || bus->read32 == NULL) return 0;

	for (i = 0; i < maxCores; i++) {
		BcmCoreId id;
		uint32_t addr = BcmCoreAddress(i);

		BcmReadCoreId(bus, addr, &id);

		/* An absent core reads as the floating-bus pattern, which decodes to
		 * vendor 0xFFFF. Checking the vendor rather than the core type stops
		 * the enumeration mistaking a dead window for core type 0xFFF. */
		if (id.vendor != kBcmVendorBroadcom) continue;
		if (id.coreType != kBcmCore80211) continue;

		out->coreIndex = i;
		out->coreAddr = addr;
		out->revision = id.revision;
		out->found = 1;
		return 1;
	}
	return 0;
}

int Bcm80211IsResponding(const BcmBus *bus, uint32_t coreAddr) {
	if (bus == NULL || bus->read32 == NULL) return 0;
	return bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl)
	           != kBcm80211DeadBusValue;
}

/* ------------------------------------------------------------ reset --- */

void Bcm80211CoreReset(const BcmBus *bus, uint32_t coreAddr, uint32_t coreFlags) {
	uint32_t tmsl;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;

	/* Step 1: "if core is up, reset DMA/PIO engine".
	 *
	 * Only if the core is up. On the bring-up path the core is still held in
	 * backplane reset, and its DMA registers are not reachable -- reading them
	 * would be reading a core that has no clock.
	 *
	 * This matters more than its two lines suggest. Resetting the core with
	 * DMA still running leaves the engine pointed at host memory that is about
	 * to be reused, and Mac OS 9 has neither an IOMMU nor memory protection to
	 * catch what happens next. The failure would not look like a DMA bug; it
	 * would look like unrelated corruption somewhere else entirely.
	 *
	 * The return value is deliberately ignored. If an engine will not stop,
	 * carrying on into the backplane reset is still the best available move --
	 * that reset is the bigger hammer and will take the engine down with the
	 * core. Stopping first is what makes it orderly, not what makes it work. */
	if (BcmCoreIsEnabled(bus, coreAddr)) {
		(void)BcmDmaStopAllEngines(bus, coreAddr);
	}

	/* Step 2: reset on the backplane with PHY clock enabled and PHY held in
	 * reset, plus whatever band flags the caller passed. */
	BcmCoreReset(bus, coreAddr,
	             coreFlags | kBcm80211TmslPhyClockEnable | kBcm80211TmslPhyReset);

	/* Step 3: the PLL needs time to come up. The documented figure is 150us;
	 * FreeBSD waits 2ms here and after each step below. This happens once. */
	if (bus->delayUs) bus->delayUs(bus->ctx, kBcm80211ResetSettleUs);

	/* Step 4: the PHY comes out of reset with the clocks forced and its own
	 * clock off, and only then gets its clock. FreeBSD's bwn_reset_core order.
	 * Read-modify-write, so the band flags latched above survive. */
	tmsl = bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	tmsl &= ~(kBcm80211TmslPhyReset | kBcm80211TmslPhyClockEnable);
	tmsl |= kBcmTmslForceGClk;
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow, tmsl);
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, kBcm80211ResetSettleUs);

	tmsl &= ~kBcmTmslForceGClk;
	tmsl |= kBcm80211TmslPhyClockEnable;
	bus->write32(bus->ctx, coreAddr, kBcmRegTmStateLow, tmsl);
	(void)bus->read32(bus->ctx, coreAddr, kBcmRegTmStateLow);
	if (bus->delayUs) bus->delayUs(bus->ctx, kBcm80211ResetSettleUs);

	/* Step 5: power up the PHY's analog half. */
	if (bus->write16) bus->write16(bus->ctx, coreAddr, kBcm80211RegPhy0, 0);

	/* Step 6: enable the IHR region, which is how everything above 0x400
	 * becomes reachable, and tell the MAC which band the PHY was reset for. */
	{
		uint32_t ctl = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
		ctl &= ~kBcm80211MacCtlGMode;
		if (coreFlags & kBcm80211TmslGModeEnable) ctl |= kBcm80211MacCtlGMode;
		ctl |= kBcm80211MacCtlIhrEnabled;
		bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl, ctl);
	}
}

/* -------------------------------------------------------------- MAC --- */

void Bcm80211MacEnable(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t ctl;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;

	ctl = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	ctl |= kBcm80211MacCtlEnabled;
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl, ctl);

	/* Write exactly the MAC Suspended bit to the interrupt status register --
	 * not a read-modify-write. The specification says "set only" this bit, and
	 * on a write-1-to-clear status register that means: acknowledge the
	 * suspended latch and leave every other pending interrupt alone. A
	 * read-modify-write here would clear every latched interrupt at once. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus,
	             kBcm80211IntrMacSuspended);

	/* Both writes reach the chip before the caller does anything else. */
	(void)bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	(void)bus->read32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus);
}

int Bcm80211MacSuspend(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t ctl;
	int i;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return 0;

	/* A dead bus reads 0xFFFFFFFF everywhere. Checked before the write,
	 * because writing MAC Control on a card that has vanished and then
	 * spinning 3500 times waiting for it to answer is a 35ms stall for
	 * nothing -- and on this OS, a 35ms stall at interrupt time is visible. */
	ctl = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	if (ctl == kBcm80211DeadBusValue) return 0;
	if (bus->read32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus)
	        == kBcm80211DeadBusValue) return 0;

	ctl &= ~kBcm80211MacCtlEnabled;
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl, ctl);

	/* Wait for the MAC to report itself suspended.
	 *
	 * Waits for the bit to be SET. The wiki says "until unset"; FreeBSD waits
	 * for it to be set, which also fits enable clearing it.
	 *
	 * The bound is the documented one: every 10µs for up to 35ms, which is how
	 * long a maximum-size frame can legitimately take to drain. */
	for (i = 0; i < kBcm80211MacSuspendPolls; i++) {
		uint32_t st = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus);

		if (st == kBcm80211DeadBusValue) return 0;
		if (st & kBcm80211IntrMacSuspended) {
			/* Re-check the control register: the specification asks for a
			 * malfunction check after the wait as well, and a card that died
			 * mid-drain can leave the status register reading plausibly. */
			return bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl)
			           != kBcm80211DeadBusValue;
		}
		if (bus->delayUs) bus->delayUs(bus->ctx, kBcm80211MacSuspendPollUs);
	}

	/* Timed out. Reported, never ignored: the caller wanted a quiet MAC and
	 * does not have one. */
	return 0;
}

/* ---------------------------------------------------- object memory --- */

/* The offset field of Object Control addresses a 32-bit word, so a byte offset
 * has to be shifted down by two. Which half of the data register carries the
 * value then depends on whether the byte offset was 32-bit aligned.
 *
 * BUT ONLY FOR SHARED MEMORY. This is the trap in the whole indirect-access
 * scheme, and this code fell into it: the byte-to-word conversion applies to
 * object 1 and to nothing else. Scratch registers are addressed by word index,
 * IHR by register number, RCMTA by slot -- for all of those the caller's value
 * IS the offset field and dividing it by four silently addresses a quarter of
 * the way into the object.
 *
 * b43 makes the same distinction (`if (routing == B43_SHM_SHARED) offset >>=
 * 2`), which is what turned this up. It had been wrong here since the object
 * accessors were written, and it went unnoticed because until now every caller
 * used shared memory.
 *
 * The failure it would have caused is worth naming: retry limits meant for
 * scratch word 6 would land in scratch word 1, and word 1 is somewhere in the
 * microcode's own register file. Not a missing setting -- a corrupted one. */
static uint32_t objControl(uint32_t object, uint16_t offset) {
	uint32_t field = (object == kBcm80211ObjSharedMemory)
	                     ? (uint32_t)(offset / 4)
	                     : (uint32_t)offset;
	return ((object << kBcm80211ObjSelectShift) & kBcm80211ObjSelectMask) |
	       (field & kBcm80211ObjOffsetMask);
}

/* Likewise the high/low half selection: only shared memory has a byte offset
 * for it to be derived from. Every other object addresses whole entries, which
 * always arrive through the low register. */
static uint32_t objDataReg(uint32_t object, uint16_t offset) {
	if (object != kBcm80211ObjSharedMemory) return kBcm80211RegObjectDataLo;
	return (offset & 0x3) ? kBcm80211RegObjectDataHi
	                      : kBcm80211RegObjectDataLo;
}

uint16_t Bcm80211ObjRead16(const BcmBus *bus, uint32_t coreAddr,
                           uint32_t object, uint16_t byteOffset) {
	if (bus == NULL || bus->write32 == NULL || bus->read16 == NULL) return 0;

	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             objControl(object, byteOffset));
	return bus->read16(bus->ctx, coreAddr, objDataReg(object, byteOffset));
}

void Bcm80211ObjWrite16(const BcmBus *bus, uint32_t coreAddr,
                        uint32_t object, uint16_t byteOffset, uint16_t val) {
	if (bus == NULL || bus->write32 == NULL || bus->write16 == NULL) return;

	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             objControl(object, byteOffset));
	bus->write16(bus->ctx, coreAddr, objDataReg(object, byteOffset), val);
}

/* An aligned 32-bit access is one transaction. A shared-memory address halfway
 * through a word takes two, and the first one, the lower address, carries the
 * HIGH half of the value. Both as in bwn_shm_read_4 and bwn_shm_write_4. */
uint32_t Bcm80211ObjRead32(const BcmBus *bus, uint32_t coreAddr,
                           uint32_t object, uint16_t byteOffset) {
	if (bus == NULL || bus->write32 == NULL || bus->read32 == NULL) return 0;
	if (object == kBcm80211ObjSharedMemory && (byteOffset & 0x3)) {
		uint32_t hi = Bcm80211ObjRead16(bus, coreAddr, object, byteOffset);
		return (hi << 16) | Bcm80211ObjRead16(bus, coreAddr, object,
		                                      (uint16_t)(byteOffset + 2));
	}
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             objControl(object, byteOffset));
	return bus->read32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo);
}

void Bcm80211ObjWrite32(const BcmBus *bus, uint32_t coreAddr,
                        uint32_t object, uint16_t byteOffset, uint32_t val) {
	if (bus == NULL || bus->write32 == NULL) return;
	if (object == kBcm80211ObjSharedMemory && (byteOffset & 0x3)) {
		Bcm80211ObjWrite16(bus, coreAddr, object, byteOffset,
		                   (uint16_t)(val >> 16));
		Bcm80211ObjWrite16(bus, coreAddr, object, (uint16_t)(byteOffset + 2),
		                   (uint16_t)(val & 0xFFFF));
		return;
	}
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             objControl(object, byteOffset));
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo, val);
}

uint16_t Bcm80211ShmRead16(const BcmBus *bus, uint32_t coreAddr, uint16_t off) {
	return Bcm80211ObjRead16(bus, coreAddr, kBcm80211ObjSharedMemory, off);
}

void Bcm80211ShmWrite16(const BcmBus *bus, uint32_t coreAddr, uint16_t off,
                        uint16_t val) {
	Bcm80211ObjWrite16(bus, coreAddr, kBcm80211ObjSharedMemory, off, val);
}

void Bcm80211ReadUcodeInfo(const BcmBus *bus, uint32_t coreAddr,
                           BcmUcodeInfo *out) {
	uint16_t rev, patch, date, time;

	if (out == NULL) return;
	if (bus == NULL) { BcmDecodeUcodeInfo(0, 0, 0, 0, out); return; }

	rev   = Bcm80211ShmRead16(bus, coreAddr, kBcmShmUcodeRev);
	patch = Bcm80211ShmRead16(bus, coreAddr, kBcmShmUcodePatch);
	date  = Bcm80211ShmRead16(bus, coreAddr, kBcmShmUcodeDate);
	time  = Bcm80211ShmRead16(bus, coreAddr, kBcmShmUcodeTime);

	BcmDecodeUcodeInfo(rev, patch, date, time, out);
}

/* --------------------------------------------------------- host flags --- */

uint64_t Bcm80211ReadHostFlags(const BcmBus *bus, uint32_t coreAddr) {
	uint16_t lo, mid, hi;

	if (bus == NULL) return 0;
	lo  = Bcm80211ShmRead16(bus, coreAddr, kBcmShmHostFlagsLow);
	mid = Bcm80211ShmRead16(bus, coreAddr, kBcmShmHostFlagsMid);
	hi  = Bcm80211ShmRead16(bus, coreAddr, kBcmShmHostFlagsHigh);
	return BcmHostFlagsFromWords(lo, mid, hi);
}

int Bcm80211WriteHostFlags(const BcmBus *bus, uint32_t coreAddr,
                           uint64_t flags) {
	uint16_t lo, mid, hi;

	if (bus == NULL) return 0;

	/* Refuse rather than truncate. Silently dropping bits above 48 would
	 * enable some of a caller's requested workarounds and not others, which
	 * is a worse state than enabling none of them. */
	if (!BcmHostFlagsFit(flags)) return 0;

	BcmHostFlagsToWords(flags, &lo, &mid, &hi);
	Bcm80211ShmWrite16(bus, coreAddr, kBcmShmHostFlagsLow, lo);
	Bcm80211ShmWrite16(bus, coreAddr, kBcmShmHostFlagsMid, mid);
	Bcm80211ShmWrite16(bus, coreAddr, kBcmShmHostFlagsHigh, hi);
	return 1;
}

/* ------------------------------------------------- object streaming --- */

uint32_t Bcm80211ObjWriteStream(const BcmBus *bus, uint32_t coreAddr,
                                uint32_t object, uint16_t startByteOffset,
                                const uint32_t *words, uint32_t nwords) {
	uint32_t i;

	if (bus == NULL || bus->write32 == NULL || words == NULL) return 0;

	/* Program the control word once, with auto-increment-on-write set, then
	 * stream. The alternative -- a control write per word -- would triple the
	 * bus traffic of a microcode upload for no benefit, and the hardware
	 * documents the increment bit precisely so it need not be done that way. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             kBcm80211ObjAutoIncWrite |
	             ((object << kBcm80211ObjSelectShift) & kBcm80211ObjSelectMask) |
	             ((uint32_t)(startByteOffset / 4) & kBcm80211ObjOffsetMask));

	/* The full 32-bit Object Data register, not its low half. The register map
	 * describes 0x0164 as one 32-bit register while the object-memory page
	 * splits it into two 16-bit halves at 0x0164 and 0x0166; for a 32-bit
	 * object like microcode memory the wide access is the one that matches the
	 * auto-increment's step. If an upload turns out to land every other word
	 * in the wrong place, that reading is what to revisit. */
	for (i = 0; i < nwords; i++) {
		bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo, words[i]);
	}
	return nwords;
}

void Bcm80211SetApMode(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t v;
	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;
	v = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl,
	             v | kBcm80211MacCtlApMode | kBcm80211MacCtlInfraMode);
}

void Bcm80211SetInfraMode(const BcmBus *bus, uint32_t coreAddr, int infra) {
	uint32_t v;
	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return;
	v = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	v &= ~kBcm80211MacCtlApMode;
	if (infra) v |= kBcm80211MacCtlInfraMode;
	else       v &= ~kBcm80211MacCtlInfraMode;
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl, v);
}

/* --------------------------------------------------------- microcode --- */

void Bcm80211ResetPsm(const BcmBus *bus, uint32_t coreAddr) {
	if (bus == NULL || bus->write32 == NULL) return;

	/* An exact value, so the MAC cannot stay enabled across the reset. Shared
	 * memory on is what makes the uploads land at all, and these mode bits
	 * have to still be there when the microcode starts; see StartPsm. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl,
	             kBcm80211MacCtlIhrEnabled | kBcm80211MacCtlShmEnabled |
	             kBcm80211MacCtlInfraMode | kBcm80211MacCtlGMode |
	             kBcm80211MacCtlPsmJump0);
}

uint32_t Bcm80211LoadMicrocode(const BcmBus *bus, uint32_t coreAddr,
                               const uint32_t *words, uint32_t nwords) {
	return Bcm80211ObjWriteStream(bus, coreAddr, kBcm80211ObjUcodeMemory, 0,
	                              words, nwords);
}

void Bcm80211ClearUcodeMemory(const BcmBus *bus, uint32_t coreAddr) {
	uint16_t i;

	if (bus == NULL || bus->write32 == NULL) return;

	/* 64 scratch registers, by word index. */
	for (i = 0; i < 64; i++)
		Bcm80211ObjWrite16(bus, coreAddr, kBcm80211ObjUcodeRegs, i, 0);

	/* All 4096 bytes of shared memory, two at a time. Not a stream write:
	 * this is 2048 separate writes and it stays that way, because the
	 * auto-increment path would be a second code path doing the same thing
	 * during the one phase where a subtle addressing bug is invisible --
	 * everything reads back as zero either way. */
	for (i = 0; i < 4096; i += 2)
		Bcm80211ShmWrite16(bus, coreAddr, i, 0);
}

uint32_t Bcm80211LoadPcm(const BcmBus *bus, uint32_t coreAddr,
                         const uint32_t *words, uint32_t nwords) {
	uint32_t i;

	if (bus == NULL || bus->write32 == NULL || words == NULL) return 0;

	/* Arm the load. One 32-bit write of a magic value to IHR word 0x01EA;
	 * neither driver explains what 0x00004000 means and neither does this
	 * comment, because inventing a meaning would be worse than admitting
	 * we copied it.
	 *
	 * Deliberately NOT Bcm80211ObjWrite32: that helper takes a BYTE offset and
	 * divides by four to get the word address the control register wants.
	 * 0x01EA is already a word address -- b43 passes it straight to
	 * shm_control_word with no shift -- so going through the helper would
	 * arm at word 0x7A. Both numbers look equally plausible in a register
	 * dump, which is exactly why this is spelled out. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             ((uint32_t)kBcm80211ObjIhr << kBcm80211ObjSelectShift) |
	             (uint32_t)kBcm80211PcmArmOffset);
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo,
	             kBcm80211PcmArmValue);

	/* Then every word to 0x01EB, WITHOUT auto-increment -- 0x01EB is a
	 * FIFO port, not the first address of a region. Setting the
	 * auto-increment bit here would walk the offset forward through the IHR
	 * space and scribble over real hardware registers, so the control word
	 * is programmed once, plainly, and the data register is written
	 * repeatedly. That is why this does not go through
	 * Bcm80211ObjWriteStream. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             ((uint32_t)kBcm80211ObjIhr << kBcm80211ObjSelectShift) |
	             (uint32_t)kBcm80211PcmDataOffset);

	for (i = 0; i < nwords; i++)
		bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo, words[i]);

	return nwords;
}

/* --------------------------------- the big-endian byte-stream variants --- */

/* Assemble one big-endian word from bytes. Explicit rather than a cast, for the
 * reasons given in the header: alignment is not promised, and a cast would make
 * every host test exercise the byte order the target does not have. */
static uint32_t beWord(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

uint32_t Bcm80211LoadMicrocodeBE(const BcmBus *bus, uint32_t coreAddr,
                                 const uint8_t *bytes, uint32_t nbytes) {
	uint32_t nwords, i;

	if (bus == NULL || bus->write32 == NULL || bytes == NULL) return 0;
	if (nbytes == 0 || (nbytes % 4) != 0) return 0;
	nwords = nbytes / 4;

	/* Same control-word setup as Bcm80211ObjWriteStream: auto-increment on
	 * write, object 0, starting at word 0. Written here rather than reusing that
	 * function because the words have to be converted inside the streaming
	 * loop, and splitting the setup from the loop would leave the control word
	 * programmed by one function and depended on by another. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             kBcm80211ObjAutoIncWrite |
	             ((uint32_t)kBcm80211ObjUcodeMemory << kBcm80211ObjSelectShift));

	for (i = 0; i < nwords; i++)
		bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo,
		             beWord(bytes + i * 4));

	return nwords;
}

uint32_t Bcm80211LoadPcmBE(const BcmBus *bus, uint32_t coreAddr,
                           const uint8_t *bytes, uint32_t nbytes) {
	uint32_t nwords, i;

	if (bus == NULL || bus->write32 == NULL || bytes == NULL) return 0;
	if (nbytes == 0 || (nbytes % 4) != 0) return 0;
	nwords = nbytes / 4;

	/* Arm, then stream to the port. Identical to Bcm80211LoadPcm and for the
	 * identical reasons -- including that the data offset gets NO
	 * auto-increment, because 0x01EB is a port and walking it forward would
	 * scribble across the IHR register space. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             ((uint32_t)kBcm80211ObjIhr << kBcm80211ObjSelectShift) |
	             (uint32_t)kBcm80211PcmArmOffset);
	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo,
	             kBcm80211PcmArmValue);

	bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectControl,
	             ((uint32_t)kBcm80211ObjIhr << kBcm80211ObjSelectShift) |
	             (uint32_t)kBcm80211PcmDataOffset);

	for (i = 0; i < nwords; i++)
		bus->write32(bus->ctx, coreAddr, kBcm80211RegObjectDataLo,
		             beWord(bytes + i * 4));

	return nwords;
}

int Bcm80211StartPsm(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t ctl;
	int i;

	if (bus == NULL || bus->read32 == NULL || bus->write32 == NULL) return 0;

	/* Clear every latched interrupt first, so that what we wait for below is
	 * this run's report and not one left over. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus, 0xFFFFFFFFUL);

	/* Release the jump and run, keeping the modes ResetPsm set. */
	ctl = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacControl);
	ctl &= ~kBcm80211MacCtlPsmJump0;
	bus->write32(bus->ctx, coreAddr, kBcm80211RegMacControl,
	             ctl | kBcm80211MacCtlPsmRun);

	for (i = 0; i < kBcm80211PsmStartPolls; i++) {
		uint32_t st = bus->read32(bus->ctx, coreAddr, kBcm80211RegMacIntrStatus);

		if (st == kBcm80211DeadBusValue) return 0;
		if (st & kBcm80211IntrMacSuspended) return 1;
		if (bus->delayUs) bus->delayUs(bus->ctx, kBcm80211PsmStartPollUs);
	}
	return 0;
}

/* ------------------------------------------------------ PHY / radio --- */

uint16_t Bcm80211PhyVersionRead(const BcmBus *bus, uint32_t coreAddr) {
	if (bus == NULL || bus->read16 == NULL) return 0;
	return bus->read16(bus->ctx, coreAddr, kBcm80211RegPhyVersion);
}

uint16_t Bcm80211PhyRead(const BcmBus *bus, uint32_t coreAddr, uint16_t reg) {
	if (bus == NULL || bus->read16 == NULL || bus->write16 == NULL) return 0;

	bus->write16(bus->ctx, coreAddr, kBcm80211RegPhyAddr, reg);
	return bus->read16(bus->ctx, coreAddr, kBcm80211RegPhyData);
}

void Bcm80211PhyWrite(const BcmBus *bus, uint32_t coreAddr, uint16_t reg,
                      uint16_t val) {
	if (bus == NULL || bus->write16 == NULL) return;

	bus->write16(bus->ctx, coreAddr, kBcm80211RegPhyAddr, reg);
	bus->write16(bus->ctx, coreAddr, kBcm80211RegPhyData, val);
}

/* Radio access returns 32 bits because some radios answer in two halves, but
 * only the low half is read here. Speculatively reading the high register on a
 * radio that does not use it means touching a register whose behaviour we have
 * not established, during bring-up, on a machine with no way to recover from a
 * bus hang. When a radio that needs the high half turns up, this is where it
 * goes -- gated on the radio ID, not read unconditionally. */
uint32_t Bcm80211RadioRead(const BcmBus *bus, uint32_t coreAddr, uint16_t reg) {
	if (bus == NULL || bus->read16 == NULL || bus->write16 == NULL) return 0;

	bus->write16(bus->ctx, coreAddr, kBcm80211RegRadioAddr, reg);
	return bus->read16(bus->ctx, coreAddr, kBcm80211RegRadioDataLo);
}

uint32_t Bcm80211RadioRead32(const BcmBus *bus, uint32_t coreAddr,
                             uint16_t reg) {
	uint32_t hi, lo;

	if (bus == NULL || bus->read16 == NULL || bus->write16 == NULL) return 0;

	/* High half first, then low. The order matters only in that it must match
	 * how the value is reassembled; it is stated here so the two cannot drift
	 * apart. See the header on why the address is written twice. */
	bus->write16(bus->ctx, coreAddr, kBcm80211RegRadioAddr, reg);
	hi = bus->read16(bus->ctx, coreAddr, kBcm80211RegRadioDataHi);

	bus->write16(bus->ctx, coreAddr, kBcm80211RegRadioAddr, reg);
	lo = bus->read16(bus->ctx, coreAddr, kBcm80211RegRadioDataLo);

	return (hi << 16) | lo;
}

void Bcm80211RadioWrite(const BcmBus *bus, uint32_t coreAddr, uint16_t reg,
                        uint16_t val) {
	if (bus == NULL || bus->write16 == NULL) return;

	bus->write16(bus->ctx, coreAddr, kBcm80211RegRadioAddr, reg);
	bus->write16(bus->ctx, coreAddr, kBcm80211RegRadioDataLo, val);
}

/* ------------------------------------------------- scratch and RAM --- */

uint16_t Bcm80211ScratchRead16(const BcmBus *bus, uint32_t coreAddr,
                               uint16_t wordIndex) {
	return Bcm80211ObjRead16(bus, coreAddr, kBcm80211ObjUcodeRegs, wordIndex);
}

void Bcm80211ScratchWrite16(const BcmBus *bus, uint32_t coreAddr,
                            uint16_t wordIndex, uint16_t val) {
	Bcm80211ObjWrite16(bus, coreAddr, kBcm80211ObjUcodeRegs, wordIndex, val);
}

int Bcm80211RamWrite32(const BcmBus *bus, uint32_t coreAddr,
                       uint16_t byteOffset, uint32_t val) {
	if (bus == NULL || bus->write32 == NULL) return 0;

	/* Both drivers assert on a misaligned offset. Refusing is the same
	 * judgement made non-fatal: on a machine with no memory protection an
	 * assert is a reboot, and a dropped template write is recoverable. */
	if ((byteOffset & 0x3) != 0) return 0;

	/* No byte swap here. b43 swaps the value when MAC Control's Big Endian
	 * bit is set; bwn prints "TODO: need swap" and does not. Neither driver
	 * ever SETS that bit, and neither do we -- so on our path the bit is
	 * clear and the swap does not apply. If bring-up ever finds it set, this
	 * is the function that has to care. */
	bus->write32(bus->ctx, coreAddr, kBcm80211RegRamControl, byteOffset);
	bus->write32(bus->ctx, coreAddr, kBcm80211RegRamData, val);
	return 1;
}

/* ------------------------------------------------ address filtering --- */

void Bcm80211MacFilterSet(const BcmBus *bus, uint32_t coreAddr,
                          uint16_t slot, const uint8_t *addr) {
	static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
	int i;

	if (bus == NULL || bus->write16 == NULL) return;
	if (addr == NULL) addr = zero;

	/* The 0x0020 is unexplained. b43 and bwn both OR it into the slot number
	 * with no comment; it is presumably a "this is an address slot" selector
	 * within a wider control space. Copied, not understood. */
	bus->write16(bus->ctx, coreAddr, kBcm80211RegMacFilterCtl,
	             (uint16_t)(slot | 0x0020));

	/* Three 16-bit writes, each packing two address bytes low-first. This is
	 * NOT affected by the host's byte order: the bytes are assembled here in
	 * C and the bus layer swaps the resulting 16-bit value as it swaps
	 * everything else. */
	for (i = 0; i < 6; i += 2) {
		uint16_t data = (uint16_t)addr[i];
		data |= (uint16_t)((uint16_t)addr[i + 1] << 8);
		bus->write16(bus->ctx, coreAddr, kBcm80211RegMacFilterData, data);
	}
}

void Bcm80211SetMacAddress(const BcmBus *bus, uint32_t coreAddr,
                           const uint8_t *mac, const uint8_t *bssid) {
	static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
	uint8_t pair[12];
	int i;

	if (bus == NULL) return;
	if (mac == NULL)   mac = zero;
	if (bssid == NULL) bssid = zero;

	Bcm80211MacFilterSet(bus, coreAddr, kBcm80211FilterBssid, bssid);
	Bcm80211MacFilterSet(bus, coreAddr, kBcm80211FilterSelf, mac);

	for (i = 0; i < 6; i++) {
		pair[i]     = mac[i];
		pair[6 + i] = bssid[i];
	}

	/* Twelve bytes into template RAM at 0x20, as three 32-bit words with the
	 * bytes packed low-first within each word. */
	for (i = 0; i < 12; i += 4) {
		uint32_t word = (uint32_t)pair[i];
		word |= (uint32_t)pair[i + 1] << 8;
		word |= (uint32_t)pair[i + 2] << 16;
		word |= (uint32_t)pair[i + 3] << 24;
		Bcm80211RamWrite32(bus, coreAddr, (uint16_t)(0x20 + i), word);
	}
}

/* ---------------------------------------------- timing and retries --- */

void Bcm80211SetSlotTime(const BcmBus *bus, uint32_t coreAddr, uint16_t us) {
	if (bus == NULL || bus->write16 == NULL) return;

	/* 510 + slot time, into 0x0684. Deliberately NOT SHM 0x0010 -- see the
	 * header. The bias is not explained by either driver; it is presumably
	 * the register counting from some fixed base. */
	bus->write16(bus->ctx, coreAddr, kBcm80211RegIfsSlot,
	             (uint16_t)(kBcm80211SlotTimeBias + us));
}

void Bcm80211SetRetryLimits(const BcmBus *bus, uint32_t coreAddr,
                            uint16_t shortRetry, uint16_t longRetry) {
	/* Clamped because the counter is four bits wide in hardware. Silently,
	 * because there is no sensible alternative: refusing would leave the
	 * chip on whatever the previous firmware set. */
	if (shortRetry > kBcmRetryLimitMax) shortRetry = kBcmRetryLimitMax;
	if (longRetry  > kBcmRetryLimitMax) longRetry  = kBcmRetryLimitMax;

	Bcm80211ScratchWrite16(bus, coreAddr, kBcmScratchShortRetry, shortRetry);
	Bcm80211ScratchWrite16(bus, coreAddr, kBcmScratchLongRetry, longRetry);
}

/* ------------------------------------------------------------ keys --- */

uint32_t Bcm80211ClearKeys(const BcmBus *bus, uint32_t coreAddr) {
	uint32_t ktp, count, i;
	uint16_t j;

	if (bus == NULL || bus->write32 == NULL || bus->read32 == NULL) return 0;

	/* The microcode publishes the key table's location as a WORD address. */
	ktp = Bcm80211ShmRead16(bus, coreAddr, kBcmShmKeyTablePtr);
	ktp *= 2;

	/* A pointer of zero means the microcode has not published one -- either
	 * it is not running or it is not a firmware that does hardware crypto.
	 * Clearing from zero would zero the host flags, the rate tables and the
	 * microcode's own revision. Refuse.
	 *
	 * The upper bound matters just as much: the table has to fit inside the
	 * 4096-byte shared memory, and a garbage pointer near the top would
	 * otherwise have us writing past the end of the object. */
	count = kBcm80211GroupKeys + kBcm80211PairwiseKeys;
	if (ktp == 0) return 0;
	if (ktp + count * kBcm80211KeySize > 4096) return 0;

	/* Each slot is 16 bytes of key material plus one word in the key
	 * index/algorithm block. Algorithm 0 is "none". */
	for (i = 0; i < count; i++) {
		uint32_t off = ktp + i * kBcm80211KeySize;
		for (j = 0; j < kBcm80211KeySize; j += 2)
			Bcm80211ShmWrite16(bus, coreAddr, (uint16_t)(off + j), 0);
		Bcm80211ShmWrite16(bus, coreAddr,
		                   (uint16_t)(kBcmShmKeyIndexAlgo + i * 2),
		                   (uint16_t)(i << 4));   /* algorithm 0: none */
	}

	/* The transmitter address each pairwise key belongs to: two words a slot,
	 * addressed by word. */
	for (i = 0; i < kBcm80211PairwiseKeys; i++) {
		Bcm80211ObjWrite32(bus, coreAddr, kBcm80211ObjRcmta,
		                   (uint16_t)(i * 2), 0);
		Bcm80211ObjWrite16(bus, coreAddr, kBcm80211ObjRcmta,
		                   (uint16_t)(i * 2 + 1), 0);
	}

	/* Tell the hardware how many receive-match transmitter address slots
	 * back the pairwise keys. */
	if (bus->write16)
		bus->write16(bus->ctx, coreAddr, kBcm80211RegRcmtaCount,
		             kBcm80211PairwiseKeys);

	return count;
}
