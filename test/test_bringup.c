/* Host tests for the firmware container and the bring-up sequence.
 *
 * Two things are worth testing and they are not the same thing:
 *
 *   THE CONTAINER: that a malformed blob is refused before any of it is
 *   trusted. The upload cannot be undone, so validation has to be complete
 *   before the first chip write -- which means every refusal here is a refusal
 *   that prevents a half-loaded core.
 *
 *   THE SEQUENCE: that it STOPS. Each step depends on the previous one having
 *   worked, and on this chip a failed step leaves a core answering reads with
 *   plausible values. So the tests inject a failure at each step and assert
 *   that nothing after it ran -- which is checked by watching the mock bus,
 *   not by trusting the report.
 *
 * Byte order gets its own attention. The container stores microcode big-endian
 * and these tests run on a little-endian host, so a cast-based implementation
 * would pass every structural test while streaming byte-swapped microcode. The
 * word assertions below are against hand-computed values.
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/bringup.h"
#include "../src/bcm/core80211.h"
#include "../src/bcm/firmware.h"

static int failures;

static void ok(const char *what, int cond) {
	if (cond) printf("ok   %s\n", what);
	else { printf("FAIL %s\n", what); failures++; }
}

static void eqU32(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%lu)\n", what, got);
	else { printf("FAIL %s: got %lu want %lu\n", what, got, want); failures++; }
}

static void eqHex(const char *what, unsigned long got, unsigned long want) {
	if (got == want) printf("ok   %s (%08lx)\n", what, got);
	else { printf("FAIL %s: got %08lx want %08lx\n", what, got, want);
	       failures++; }
}

/* ------------------------------------------------- building a container --- */

/* Enough room for a header, a full section table, and small payloads. */
static uint8_t gBlob[1024];
static uint32_t gBlobLen;

static void putBe16(uint8_t *p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFF);
}
static void putBe32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFF);
}

typedef struct SecSpec { uint16_t type; uint32_t length; } SecSpec;

/* Build a well-formed container with the given sections, payloads filled with
 * a recognisable ascending pattern so a misplaced upload is visible. */
static void buildBlob(const SecSpec *specs, uint16_t count) {
	uint32_t headerTotal = kBcmFwHeaderSize + (uint32_t)count * kBcmFwSectionSize;
	uint32_t off = headerTotal;
	uint16_t i;

	memset(gBlob, 0, sizeof(gBlob));
	putBe32(gBlob + 0, kBcmFwMagic);
	putBe16(gBlob + 4, kBcmFwVersion);
	putBe16(gBlob + 6, 0);
	putBe16(gBlob + 8, 410);
	putBe16(gBlob + 10, count);

	for (i = 0; i < count; i++) {
		uint8_t *entry = gBlob + kBcmFwHeaderSize + i * kBcmFwSectionSize;
		uint32_t j;
		putBe16(entry + 0, specs[i].type);
		putBe32(entry + 4, specs[i].length);
		putBe32(entry + 8, off);
		for (j = 0; j < specs[i].length; j++)
			gBlob[off + j] = (uint8_t)(0x10 * (i + 1) + (j & 0x0F));
		off += specs[i].length;
	}
	gBlobLen = off;
}

/* ------------------------------------------------------------ the mock --- */

/* Models just enough of the core for the sequence: a register file, the
 * shared-memory words the microcode revision is read from, and switches to make
 * any one step fail. */
typedef struct Mock {
	uint32_t regs[0x1000];
	uint16_t shm[0x800];

	/* The last object-memory control word written, so streamed writes can be
	 * routed to the right place. */
	uint32_t objCtl;
	uint32_t objOffset;
	uint32_t objSelect;
	int      objAutoInc;

	/* Every 32-bit word written to the microcode object, in order. */
	uint32_t ucodeWords[256];
	uint32_t ucodeCount;
	uint32_t pcmWords[256];
	uint32_t pcmCount;
	uint32_t pcmArmValue;
	int      pcmArmed;

	/* Failure injection. */
	int failResponding;
	int failPsmStart;

	/* What the microcode will report about itself once the PSM starts.
	 *
	 * Applied at PSM-start time rather than preloaded, and that is not a detail:
	 * step 4 clears all of shared memory, so a revision written into the mock
	 * before then is wiped by the sequence itself. Modelling it as "the
	 * microcode publishes its revision when it starts running" is both what the
	 * hardware does and the only version that survives the clear. */
	uint16_t wantRev;
	uint16_t wantPatch;

	/* Order tracking: which step's writes happened, and when. Only the three
	 * that a test actually asserts on are kept -- an unasserted counter is a
	 * claim nobody checks. */
	int      psmResetAt;
	int      ucodeAt;
	int      pcmAt;
	int      order;
} Mock;

static Mock gM;

static uint32_t mRead32(void *c, uint32_t a, uint32_t reg) {
	Mock *m = (Mock *)c;
	(void)a;

	if (m->failResponding) return 0xFFFFFFFFUL;

	/* The MAC command register is what Bcm80211IsResponding and StartPsm poll.
	 * Report MAC Suspended as soon as the PSM has been started, unless the test
	 * asked for a start failure. */
	if (reg == kBcm80211RegMacIntrStatus) {
		if (m->failPsmStart) return 0;
		return kBcm80211IntrMacSuspended;
	}

	/* Object data reads: serve shared memory, which is where the microcode
	 * revision lives. */
	if (reg == kBcm80211RegObjectDataLo || reg == kBcm80211RegObjectDataHi) {
		if (m->objSelect == kBcm80211ObjSharedMemory) {
			uint32_t widx = m->objOffset;
			uint32_t lo = (widx * 2 < 0x800) ? m->shm[widx * 2] : 0;
			uint32_t hi = (widx * 2 + 1 < 0x800) ? m->shm[widx * 2 + 1] : 0;
			if (reg == kBcm80211RegObjectDataLo) return lo;
			return hi;
		}
		return 0;
	}

	return m->regs[reg & 0xFFF];
}

static void mWrite32(void *c, uint32_t a, uint32_t reg, uint32_t v) {
	Mock *m = (Mock *)c;
	(void)a;

	m->order++;

	if (reg == kBcm80211RegObjectControl) {
		m->objCtl = v;
		m->objAutoInc = (v & kBcm80211ObjAutoIncWrite) != 0;
		m->objSelect = (v & kBcm80211ObjSelectMask) >> kBcm80211ObjSelectShift;
		m->objOffset = v & kBcm80211ObjOffsetMask;
		/* Arming the PCM load is a control write to IHR word 0x01EA. */
		if (m->objSelect == kBcm80211ObjIhr &&
		    m->objOffset == kBcm80211PcmArmOffset)
			m->pcmArmed = 1;
		return;
	}

	if (reg == kBcm80211RegObjectDataLo) {
		if (m->objSelect == kBcm80211ObjUcodeMemory) {
			if (m->ucodeCount < 256) m->ucodeWords[m->ucodeCount++] = v;
			if (!m->ucodeAt) m->ucodeAt = m->order;
			return;
		}
		if (m->objSelect == kBcm80211ObjIhr &&
		    m->objOffset == kBcm80211PcmArmOffset) {
			m->pcmArmValue = v;
			return;
		}
		if (m->objSelect == kBcm80211ObjIhr &&
		    m->objOffset == kBcm80211PcmDataOffset) {
			if (m->pcmCount < 256) m->pcmWords[m->pcmCount++] = v;
			if (!m->pcmAt) m->pcmAt = m->order;
			return;
		}
		if (m->objSelect == kBcm80211ObjSharedMemory) {
			uint32_t widx = m->objOffset;
			if (widx * 2 + 1 < 0x800) {
				m->shm[widx * 2] = (uint16_t)(v & 0xFFFF);
			}
			return;
		}
		return;
	}

	if (reg == kBcm80211RegMacControl) {
		/* PSM reset and PSM start both write MAC Control -- not MAC Command,
		 * which is what this mock originally watched and why the ordering
		 * assertion below reported a failure that was not one. */
		if (!m->psmResetAt) m->psmResetAt = m->order;

		/* Publish the revision on every MAC Control write. The last such write
		 * before the sequence reads it is the PSM start, which is exactly when
		 * real microcode would begin reporting itself -- and it has to be after
		 * step 4, which zeroes all of shared memory. */
		m->shm[0] = m->wantRev;
		m->shm[1] = m->wantPatch;
	}

	m->regs[reg & 0xFFF] = v;
}

/* Object memory is read and written SIXTEEN bits at a time, through
 * bus->read16 / bus->write16 -- not read32. An earlier version of this mock
 * served shared memory only on the 32-bit path, so every microcode-revision
 * read came back as zero and four separate tests failed in a way that looked
 * like the sequence mishandling the revision. The 32-bit data register is used
 * only for the streaming uploads.
 *
 * The word index in the control register addresses a 32-bit slot; the Lo and Hi
 * halves of the data register select which 16 bits of it. So shared-memory byte
 * offset 0x0000 is word 0 / Lo and byte offset 0x0002 is word 0 / Hi: the
 * revision and its patch level. */
static uint16_t mRead16(void *c, uint32_t a, uint32_t r) {
	Mock *m = (Mock *)c;
	(void)a;

	if (m->failResponding) return 0xFFFF;

	if (r == kBcm80211RegObjectDataLo || r == kBcm80211RegObjectDataHi) {
		if (m->objSelect == kBcm80211ObjSharedMemory) {
			uint32_t idx = m->objOffset * 2 +
			               ((r == kBcm80211RegObjectDataHi) ? 1 : 0);
			return (idx < 0x800) ? m->shm[idx] : 0;
		}
		return 0;
	}

	return (uint16_t)(m->regs[r & 0xFFF] & 0xFFFF);
}

static void mWrite16(void *c, uint32_t a, uint32_t r, uint16_t v) {
	Mock *m = (Mock *)c;
	(void)a;
	m->order++;

	if (r == kBcm80211RegObjectDataLo || r == kBcm80211RegObjectDataHi) {
		if (m->objSelect == kBcm80211ObjSharedMemory) {
			uint32_t idx = m->objOffset * 2 +
			               ((r == kBcm80211RegObjectDataHi) ? 1 : 0);
			if (idx < 0x800) m->shm[idx] = v;
		}
		return;
	}

	m->regs[r & 0xFFF] = v;
}

static void mDelay(void *c, uint32_t us) { (void)c; (void)us; }

static void mockInit(BcmBus *bus) {
	memset(&gM, 0, sizeof(gM));
	memset(bus, 0, sizeof(*bus));
	bus->ctx = &gM;
	bus->read32 = mRead32;  bus->write32 = mWrite32;
	bus->read16 = mRead16;  bus->write16 = mWrite16;
	bus->delayUs = mDelay;

	/* Published when the PSM starts: revision and patch, as the firmware does. */
	gM.wantRev = 410;
	gM.wantPatch = 2160;
}

/* --------------------------------------------------- container tests --- */

static void testContainerAccepts(void) {
	BcmFirmware fw;
	SecSpec specs[3];

	printf("\n-- the container: a good blob --\n");

	specs[0].type = kBcmFwSectionUcode;    specs[0].length = 16;
	specs[1].type = kBcmFwSectionPcm;      specs[1].length = 8;
	specs[2].type = kBcmFwSectionInitvals; specs[2].length = 6;
	buildBlob(specs, 3);

	eqU32("a well-formed container parses",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwOk);
	ok("and is marked valid", fw.valid);
	eqU32("with three sections", fw.sectionCount, 3);
	eqU32("and the claimed microcode revision", fw.claimedUcodeRev, 410);

	ok("microcode is found", BcmFwFind(&fw, kBcmFwSectionUcode) != NULL);
	ok("PCM is found", BcmFwFind(&fw, kBcmFwSectionPcm) != NULL);
	ok("a section that is not there is not invented",
	   BcmFwFind(&fw, kBcmFwSectionBsInitvals) == NULL);

	eqU32("microcode is four words", BcmFwWordCount(BcmFwFind(&fw,
	      kBcmFwSectionUcode)), 4);

	/* THE byte-order assertion. Payload byte j of section 0 is 0x10 + (j & 15),
	 * so the first word's bytes are 10 11 12 13 and big-endian that is
	 * 0x10111213. A cast-based reader on this little-endian host would say
	 * 0x13121110 -- and would be right on the target and wrong here, which is
	 * exactly the bug this shape of test exists to prevent. */
	{
		uint32_t w = 0;
		ok("word 0 reads", BcmFwWord(BcmFwFind(&fw, kBcmFwSectionUcode), 0, &w));
		eqHex("microcode words are assembled big-endian", w, 0x10111213UL);
		ok("word 3 reads", BcmFwWord(BcmFwFind(&fw, kBcmFwSectionUcode), 3, &w));
		eqHex("and so is the last one", w, 0x1C1D1E1FUL);
		ok("word 4 is past the end and is refused",
		   !BcmFwWord(BcmFwFind(&fw, kBcmFwSectionUcode), 4, &w));
	}
}

static void testContainerRefusals(void) {
	BcmFirmware fw;
	SecSpec specs[2];

	printf("\n-- the container: every refusal prevents a half-loaded core --\n");

	specs[0].type = kBcmFwSectionUcode; specs[0].length = 16;
	specs[1].type = kBcmFwSectionPcm;   specs[1].length = 8;

	eqU32("a null blob is refused", BcmFwParse(&fw, NULL, 100), kBcmFwNoBlob);
	eqU32("a zero-length blob is refused",
	      BcmFwParse(&fw, gBlob, 0), kBcmFwNoBlob);

	buildBlob(specs, 2);
	eqU32("a blob shorter than a header is refused",
	      BcmFwParse(&fw, gBlob, kBcmFwHeaderSize - 1), kBcmFwTooSmall);

	buildBlob(specs, 2);
	putBe32(gBlob, 0x4A554E4BUL);   /* 'JUNK' */
	eqU32("a wrong magic is refused first, before any other field",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwBadMagic);

	buildBlob(specs, 2);
	putBe16(gBlob + 4, kBcmFwVersion + 1);
	eqU32("an unknown container version is refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwBadVersion);

	buildBlob(specs, 2);
	putBe16(gBlob + 10, kBcmFwMaxSections + 1);
	eqU32("too many sections is refused before the table is read",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwTooManySections);

	buildBlob(specs, 2);
	putBe16(gBlob + 10, 0);
	eqU32("zero sections means no microcode",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwNoUcode);

	/* A section running past the end. The offset is fine and the length is not,
	 * which is the direction a truncated file fails in. */
	buildBlob(specs, 2);
	putBe32(gBlob + kBcmFwHeaderSize + 4, gBlobLen);
	eqU32("a section running past the end of the blob is refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwSectionOutOfRange);

	/* The wrap case: offset + length overflows 32 bits. An implementation that
	 * added them would compute a small number and let this through, then stream
	 * from a wild pointer. */
	buildBlob(specs, 2);
	putBe32(gBlob + kBcmFwHeaderSize + 8, 0xFFFFFFF0UL);
	putBe32(gBlob + kBcmFwHeaderSize + 4, 0x20UL);
	eqU32("an offset and length that wrap 32 bits are refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwSectionOutOfRange);

	/* A section pointing into the header. Streaming the section table into the
	 * PSM as microcode is a specific way to hang the core. */
	buildBlob(specs, 2);
	putBe32(gBlob + kBcmFwHeaderSize + 8, 4);
	eqU32("a section overlapping the header is refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwSectionOverlapsHeader);

	buildBlob(specs, 2);
	putBe32(gBlob + kBcmFwHeaderSize + 4, 0);
	eqU32("an empty section is refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwEmptySection);

	/* A word-streamed section that is not a whole number of words. Three bytes
	 * plus a zero is not a smaller upload, it is a wrong one. */
	buildBlob(specs, 2);
	putBe32(gBlob + kBcmFwHeaderSize + 4, 15);
	eqU32("microcode that is not a multiple of 4 bytes is refused",
	      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwSectionNotWords);

	/* But initvals may be any length: they are variable-width records, not
	 * words, and requiring a multiple of four would reject valid blobs. */
	{
		SecSpec iv[2];
		iv[0].type = kBcmFwSectionUcode;    iv[0].length = 8;
		iv[1].type = kBcmFwSectionInitvals; iv[1].length = 6;
		buildBlob(iv, 2);
		eqU32("initvals of a non-multiple-of-4 length are fine",
		      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwOk);
	}

	/* No microcode at all. */
	{
		SecSpec nope[1];
		nope[0].type = kBcmFwSectionPcm; nope[0].length = 8;
		buildBlob(nope, 1);
		eqU32("a container with no microcode section is refused",
		      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwNoUcode);
		ok("and is left invalid", !fw.valid);
	}
}

/* ---------------------------------------------------- sequence tests --- */

static void fullFirmware(BcmFirmware *fw) {
	SecSpec specs[3];
	specs[0].type = kBcmFwSectionUcode;    specs[0].length = 16;
	specs[1].type = kBcmFwSectionPcm;      specs[1].length = 8;
	specs[2].type = kBcmFwSectionInitvals; specs[2].length = 0;
	/* Initvals need a well-formed record or Apply refuses; build with two
	 * sections and add a valid single 16-bit record by hand. */
	specs[2].length = 4;
	buildBlob(specs, 3);
	{
		/* One record: BE u16 header with bit 15 clear (16-bit) and offset
		 * 0x0100, then a BE u16 value. */
		uint32_t off = kBcmFwHeaderSize + 3 * kBcmFwSectionSize + 16 + 8;
		putBe16(gBlob + off, 0x0100);
		putBe16(gBlob + off + 2, 0x1234);
	}
	if (BcmFwParse(fw, gBlob, gBlobLen) != kBcmFwOk) {
		printf("FAIL fixture firmware did not parse\n");
		failures++;
	}
}

static void testSequenceSucceeds(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;
	unsigned i;

	printf("\n-- the sequence: a clean run --\n");

	mockInit(&bus);
	fullFirmware(&fw);
	memset(&p, 0, sizeof(p));
	p.firmware = &fw;
	p.init.coreRev = 9;

	ok("the sequence succeeds", BcmBringup(&bus, 0, &p, &rep));
	ok("and says so", rep.ok);

	for (i = 0; i < (unsigned)kBcmBringupStepCount; i++) {
		if (rep.outcome[i] != kBcmBringupDone &&
		    rep.outcome[i] != kBcmBringupSkipped) {
			printf("FAIL step %u (%s) was %s\n", i + 1,
			       BcmBringupStepName((BcmBringupStep)i),
			       BcmBringupOutcomeName((BcmBringupOutcome)rep.outcome[i]));
			failures++;
		}
	}
	printf("ok   every step is done or deliberately skipped\n");

	eqU32("four microcode words were uploaded", rep.ucodeWords, 4);
	eqU32("two PCM words were uploaded", rep.pcmWords, 2);
	eqU32("the chip's microcode revision was read", rep.ucodeRev, 410);
	eqU32("and its patch level", rep.ucodePatch, 2160);
	ok("and matches what the container claimed", !rep.revMismatch);

	/* The upload reached the mock with the right bytes in the right order. */
	eqU32("the mock saw four microcode words", gM.ucodeCount, 4);
	eqHex("the first is big-endian assembled", gM.ucodeWords[0], 0x10111213UL);
	eqHex("and the last", gM.ucodeWords[3], 0x1C1D1E1FUL);

	/* PCM: armed with the magic value before any data word. */
	ok("the PCM load was armed", gM.pcmArmed);
	eqHex("with the documented magic value", gM.pcmArmValue,
	      kBcm80211PcmArmValue);
	eqU32("and two PCM words followed", gM.pcmCount, 2);
	eqHex("big-endian too", gM.pcmWords[0], 0x20212223UL);

	/* ORDER. The microcode must reach the chip after the PSM reset, and the PCM
	 * after the microcode. A sequence that uploaded in the wrong order would
	 * still report every step done. */
	ok("the PSM was reset before the microcode upload",
	   gM.psmResetAt > 0 && gM.psmResetAt < gM.ucodeAt);
	ok("the microcode was uploaded before the PCM",
	   gM.ucodeAt > 0 && gM.ucodeAt < gM.pcmAt);
}

/* Inject a failure and assert the sequence stops there AND that the steps after
 * it left no trace on the bus. Trusting the report alone would not catch a step
 * that ran and then was marked not-reached. */
static void testSequenceStops(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;

	printf("\n-- the sequence: it stops, and nothing after it runs --\n");

	/* Step 2: the core does not answer. Nothing should be uploaded at all. */
	mockInit(&bus);
	fullFirmware(&fw);
	memset(&p, 0, sizeof(p));
	p.firmware = &fw;
	gM.failResponding = 1;

	ok("a core that does not answer fails the sequence",
	   !BcmBringup(&bus, 0, &p, &rep));
	eqU32("at the responding check", rep.failedStep,
	      kBcmBringupCheckResponding);
	eqU32("and no microcode reached the chip", gM.ucodeCount, 0);
	eqU32("nor any PCM", gM.pcmCount, 0);
	eqU32("the upload step is marked not-reached, not failed",
	      rep.outcome[kBcmBringupUploadUcode], kBcmBringupNotReached);
	eqU32("and so is core init", rep.outcome[kBcmBringupCoreInit],
	      kBcmBringupNotReached);

	/* Step 7: the PSM never reports itself. The uploads DID happen, so this
	 * checks the other direction -- that earlier steps are still marked done
	 * and the later ones are not reached. */
	mockInit(&bus);
	fullFirmware(&fw);
	gM.failPsmStart = 1;

	ok("a PSM that never starts fails the sequence",
	   !BcmBringup(&bus, 0, &p, &rep));
	eqU32("at the PSM start", rep.failedStep, kBcmBringupStartPsm);
	eqU32("the microcode upload is still marked done",
	      rep.outcome[kBcmBringupUploadUcode], kBcmBringupDone);
	eqU32("but the revision read was never reached",
	      rep.outcome[kBcmBringupReadUcodeRev], kBcmBringupNotReached);
	eqU32("and core init was not reached",
	      rep.outcome[kBcmBringupCoreInit], kBcmBringupNotReached);

	/* Step 8, the check that matters: the PSM starts but reports revision 0,
	 * meaning no microcode is actually running. This is the failure that every
	 * step before it is incapable of detecting. */
	mockInit(&bus);
	fullFirmware(&fw);
	gM.wantRev = 0; gM.wantPatch = 0;

	ok("a microcode revision of zero fails the sequence",
	   !BcmBringup(&bus, 0, &p, &rep));
	eqU32("at the revision read", rep.failedStep, kBcmBringupReadUcodeRev);
	ok("and it is NOT reported as a dead bus", !rep.busDead);
	eqU32("core init was not reached",
	      rep.outcome[kBcmBringupCoreInit], kBcmBringupNotReached);

	/* The other shape of the same step: all-ones, which is a dead bus and not a
	 * firmware problem at all. Reported distinctly because the next move is
	 * completely different. */
	mockInit(&bus);
	fullFirmware(&fw);
	gM.wantRev = 0xFFFF; gM.wantPatch = 0xFFFF;

	ok("an all-ones revision also fails", !BcmBringup(&bus, 0, &p, &rep));
	eqU32("at the same step", rep.failedStep, kBcmBringupReadUcodeRev);
	ok("but is reported as a DEAD BUS, not as bad firmware", rep.busDead);
}

static void testSequenceRefusals(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;

	printf("\n-- the sequence: unvalidated firmware never reaches the chip --\n");

	mockInit(&bus);
	memset(&p, 0, sizeof(p));

	ok("no firmware at all is refused", !BcmBringup(&bus, 0, &p, &rep));
	eqU32("with nothing written to the chip", gM.order, 0);

	/* An UNVALIDATED firmware struct -- the field is set but valid is 0. This is
	 * the case the contract exists for: BcmBringup does not parse, so a caller
	 * that skipped BcmFwParse must be refused rather than accommodated. */
	mockInit(&bus);
	memset(&fw, 0, sizeof(fw));
	fw.blob = gBlob;
	fw.blobLen = gBlobLen;
	fw.sectionCount = 1;
	fw.sections[0].type = kBcmFwSectionUcode;
	fw.sections[0].length = 16;
	fw.sections[0].data = gBlob;
	fw.valid = 0;
	p.firmware = &fw;

	ok("a firmware that was never validated is refused",
	   !BcmBringup(&bus, 0, &p, &rep));
	eqU32("and still nothing was written", gM.order, 0);

	/* A container without PCM is legal: the step is skipped, not failed. */
	{
		SecSpec only[1];
		only[0].type = kBcmFwSectionUcode; only[0].length = 8;
		buildBlob(only, 1);
		mockInit(&bus);
		eqU32("a container with only microcode parses",
		      BcmFwParse(&fw, gBlob, gBlobLen), kBcmFwOk);
		p.firmware = &fw;
		ok("and the sequence still succeeds", BcmBringup(&bus, 0, &p, &rep));
		eqU32("with the PCM step skipped rather than failed",
		      rep.outcome[kBcmBringupUploadPcm], kBcmBringupSkipped);
		eqU32("and the initvals step skipped too",
		      rep.outcome[kBcmBringupApplyInitvals], kBcmBringupSkipped);
		eqU32("no PCM words were written", gM.pcmCount, 0);
		ok("and the PCM load was never armed", !gM.pcmArmed);
	}
}

/* The radio's hooks note how far the sequence had got when they ran. */
static int gHookUcode[3], gHookCalls, gHookFail;
static int hookAttach(void *c) { (void)c; gHookUcode[0] = (int)gM.ucodeCount;
                                 gHookCalls++; return gHookFail != 1; }
static void hookGpio(void *c) { (void)c; gHookUcode[1] = (int)gM.ucodeCount;
                                gHookCalls++; }
static int hookInit(void *c) { (void)c; gHookUcode[2] = gM.regs[0x100] == 0x1234;
                               gHookCalls++; return gHookFail != 2; }

static void testRadioHooks(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;

	printf("\n-- the radio's place in the sequence --\n");
	mockInit(&bus);
	fullFirmware(&fw);
	memset(&p, 0, sizeof(p));
	p.firmware = &fw;
	p.attachRadio = hookAttach;
	p.initGpio = hookGpio;
	p.initRadio = hookInit;
	ok("it succeeds", BcmBringup(&bus, 0, &p, &rep));
	eqU32("every hook ran", (unsigned long)gHookCalls, 3);
	eqU32("the radio is identified before the microcode",
	      (unsigned long)gHookUcode[0], 0);
	eqU32("the pins are set up after it", (unsigned long)gHookUcode[1], 4);
	ok("and the radio after the initial values", gHookUcode[2]);
	ok("the MAC is left for BcmRadioStart",
	   !(gM.regs[kBcm80211RegMacControl] & kBcm80211MacCtlEnabled));

	gHookFail = 1;
	mockInit(&bus);
	ok("an unknown radio stops it", !BcmBringup(&bus, 0, &p, &rep));
	eqU32("there", rep.failedStep, kBcmBringupAttachRadio);
	eqU32("before any microcode", gM.ucodeCount, 0);
	gHookFail = 2;
	mockInit(&bus);
	ok("so does a radio that fails to start", !BcmBringup(&bus, 0, &p, &rep));
	eqU32("there", rep.failedStep, kBcmBringupInitRadio);

	/* Real firmware, but with a transmit header we do not know. */
	p.attachRadio = NULL; p.initGpio = NULL; p.initRadio = NULL;
	mockInit(&bus);
	gM.wantRev = 666;
	ok("revision 666 is refused", !BcmBringup(&bus, 0, &p, &rep));
	ok("as unsupported, not as missing", rep.revUnsupported && !rep.busDead);
}

static void testRevMismatch(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;

	printf("\n-- a container that lies about its revision --\n");

	mockInit(&bus);
	fullFirmware(&fw);
	memset(&p, 0, sizeof(p));
	p.firmware = &fw;

	/* The container claims 410; make the chip report 351. */
	gM.wantRev = 351; gM.wantPatch = 126;

	ok("the sequence still succeeds -- the chip is the authority",
	   BcmBringup(&bus, 0, &p, &rep));
	eqU32("the chip's revision is what is recorded", rep.ucodeRev, 351);
	ok("and the disagreement is flagged, because it would select the"
	   " wrong TX header layout", rep.revMismatch);
}

/* A card with no power -- as the slot may be on wake from a real sleep --
 * answers every read with all-ones and keeps no write. Bring-up must give up
 * in bounded time: the driver runs it at wake, and a poll that never ends
 * there freezes the whole Mac. A read past the limit means some loop is
 * unbounded; it then returns 0 so that the run can end and be reported. */
static unsigned long gDeadReads;
enum { kDeadReadLimit = 2000000 };
static uint32_t deadRead32(void *c, uint32_t a, uint32_t r) {
	(void)c; (void)a; (void)r;
	return ++gDeadReads > kDeadReadLimit ? 0 : 0xFFFFFFFFUL;
}
static uint16_t deadRead16(void *c, uint32_t a, uint32_t r) {
	(void)c; (void)a; (void)r;
	return ++gDeadReads > kDeadReadLimit ? 0 : 0xFFFF;
}
static void deadWrite32(void *c, uint32_t a, uint32_t r, uint32_t v) {
	(void)c; (void)a; (void)r; (void)v;
}
static void deadWrite16(void *c, uint32_t a, uint32_t r, uint16_t v) {
	(void)c; (void)a; (void)r; (void)v;
}

static void testDeadCard(void) {
	BcmBus bus;
	BcmFirmware fw;
	BcmBringupParams p;
	BcmBringupReport rep;

	printf("\n-- a card with no power (wake from a real sleep) --\n");
	mockInit(&bus);
	bus.read32 = deadRead32; bus.write32 = deadWrite32;
	bus.read16 = deadRead16; bus.write16 = deadWrite16;
	fullFirmware(&fw);
	memset(&p, 0, sizeof(p));
	p.firmware = &fw;
	p.init.coreRev = 9;
	gDeadReads = 0;

	ok("bring-up fails", !BcmBringup(&bus, 0, &p, &rep));
	ok("in bounded time: no loop polled without end",
	   gDeadReads <= kDeadReadLimit);
	printf("    (%lu reads before giving up, at step %d)\n", gDeadReads,
	       (int)rep.failedStep);
}

int main(void) {
	printf("Firmware container and bring-up sequence tests\n");

	testDeadCard();

	testContainerAccepts();
	testContainerRefusals();
	testSequenceSucceeds();
	testSequenceStops();
	testSequenceRefusals();
	testRevMismatch();
	testRadioHooks();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
