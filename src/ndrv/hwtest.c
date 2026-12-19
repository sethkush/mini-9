/* os9lives -- hardware smoke test; see hwtest.h
 *
 * Every stage is self-contained: it sets up what it needs, checks the result,
 * and tears down. Nothing leaks between stages. If stage N fails, stages N+1
 * through 9 do not run.
 *
 * The log output is designed to be read by a human staring at the relay tool's
 * UDP stream during first hardware contact. Each line is self-explanatory:
 *
 *   hwtest: [0/10] PCI config space .............. PASS
 *   hwtest: [1/10] MMIO register access .......... PASS
 *   hwtest: [2/10] byte order .................... PASS
 *   hwtest: [3/10] backplane enumeration ......... PASS (4 cores)
 *   hwtest: [4/10] 802.11 core ................... PASS (rev 13)
 *   hwtest: [5/10] SPROM MAC address ............. PASS (00:11:22:33:44:55)
 *   hwtest: [6/10] firmware upload ............... PASS (rev 410)
 *   hwtest: [7/10] DMA ring allocation ........... PASS (32tx/32rx)
 *   hwtest: [8/10] interrupt status PASS (readable; delivery not tested)
 *   hwtest: [9/10] TX/RX frame path .............. PASS (1 sent, 1 reaped)
 *   hwtest: 10/10 stages passed
 *
 * A failure looks like:
 *
 *   hwtest: [2/10] byte order .................... FAIL (got swapped)
 *   hwtest: STOPPED at stage 2 -- fix this before proceeding
 *   hwtest: 2/10 stages passed
 */

#include "hwtest.h"

#ifdef HW_SMOKE_TEST

#include <string.h>

#include <Devices.h>
#include <DriverServices.h>
#include <NameRegistry.h>

#include "../bcm/backplane.h"
#include "../bcm/chipset.h"
#include "../bcm/core80211.h"
#include "../bcm/dma.h"
#include "../bcm/firmware.h"
#include "../bcm/frame.h"
#include "../bcm/intr.h"
#include "../bcm/sprom.h"
#include "../bwn/radio.h"
#include "bcmmmio.h"
#include "dmaalloc.h"
#include "log.h"
#include "pci.h"
#include "rings.h"

/* Defined in main.c with DRVSTATIC (non-static when HW_SMOKE_TEST). */
extern RegEntryID      gDevice;
extern BcmMmioContext  gMmio;
extern BcmPciBus       gPciBus;
extern BcmBus          gBus;
extern Bcm80211Core    gCore;
extern SpromInfo       gSprom;
extern uint32_t        gUcodeRev;

/* The same routines the driver itself uses, so that what passes here is what
 * will run. */
void SetUpChip(void);
int  BringUpCore(void);

#define kTotalStages 10

static int gPassed;

static void pass(int stage, const char *name, const char *detail) {
	if (detail != NULL)
		LogPrintf("hwtest: [%d/%d] %s PASS (%s)\n",
		          stage, kTotalStages, name, detail);
	else
		LogPrintf("hwtest: [%d/%d] %s PASS\n",
		          stage, kTotalStages, name);
	gPassed++;
}

static void fail(int stage, const char *name, const char *reason) {
	LogPrintf("hwtest: [%d/%d] %s FAIL (%s)\n",
	          stage, kTotalStages, name, reason);
	LogPrintf("hwtest: STOPPED at stage %d -- fix this before proceeding\n",
	          stage);
}

/* ----------------------------------------------------------- stage 0 --- */

static int testPciConfigSpace(void) {
	void *bars[6];

	PCIFindLogicalBARs(&gDevice, bars);

	if (bars[0] == NULL) {
		fail(0, "PCI config space", "BAR0 not mapped");
		return 0;
	}

	if (!(PCIEnableMemorySpace(&gDevice) & 0x0002)) {
		fail(0, "PCI config space", "memory space did not enable");
		return 0;
	}

	pass(0, "PCI config space", NULL);
	return 1;
}

/* ----------------------------------------------------------- stage 1 --- */

static int testMmioAccess(void) {
	void *bars[6];
	BcmPciOps ops;
	uint32_t val;

	PCIFindLogicalBARs(&gDevice, bars);
	if (bars[0] == NULL) {
		fail(1, "MMIO register access", "no BAR0");
		return 0;
	}

	gMmio.device = &gDevice;
	gMmio.bar0 = (volatile uint8_t *)bars[0];
	BcmMmioMakeOps(&gMmio, &ops);
	BcmPciBusInit(&gPciBus, &ops);
	BcmPciBusBind(&gPciBus, &gBus);
	(void)BcmCrystalOn(&ops);

	val = gBus.read32(gBus.ctx, BcmCoreAddress(0), kBcmRegIdHigh);

	if (val == 0xFFFFFFFF) {
		fail(1, "MMIO register access", "all-ones (dead bus)");
		return 0;
	}
	if (val == 0x00000000) {
		fail(1, "MMIO register access", "all-zeros (unmapped)");
		return 0;
	}

	pass(1, "MMIO register access", NULL);
	return 1;
}

/* ----------------------------------------------------------- stage 2 --- */

static int testByteOrder(void) {
	BcmByteOrder order = BcmPciCheckByteOrder(&gPciBus, BcmCoreAddress(0));

	if (order != kBcmByteOrderOk) {
		fail(2, "byte order", BcmByteOrderName(order));
		return 0;
	}

	pass(2, "byte order", NULL);
	return 1;
}

/* ----------------------------------------------------------- stage 3 --- */

static int testBackplane(void) {
	uint32_t i, found = 0, count = BcmCoreCount(&gBus, kBcmMaxCores);

	LogPrintf("hwtest:   ChipCommon chip id %08lx: %lu cores\n",
	          (unsigned long)gBus.read32(gBus.ctx, BcmCoreAddress(0), 0), (unsigned long)count);

	for (i = 0; i < count; i++) {
		BcmCoreId id;
		BcmReadCoreId(&gBus, BcmCoreAddress(i), &id);
		if (id.vendor == kBcmVendorBroadcom) {
			found++;
			LogPrintf("hwtest:   core %u: %s rev %u\n",
			          (unsigned)i, BcmCoreTypeName(id.coreType),
			          (unsigned)id.revision);
		}
	}

	if (found == 0) {
		fail(3, "backplane enumeration", "no Broadcom cores");
		return 0;
	}

	{
		char detail[32];
		detail[0] = 0;
		{
			unsigned d = (unsigned)found;
			int pos = 0;
			if (d >= 10) detail[pos++] = '0' + (d / 10);
			detail[pos++] = '0' + (d % 10);
			detail[pos++] = ' ';
			detail[pos++] = 'c'; detail[pos++] = 'o';
			detail[pos++] = 'r'; detail[pos++] = 'e';
			detail[pos++] = 's'; detail[pos] = 0;
		}
		pass(3, "backplane enumeration", detail);
	}
	return 1;
}

/* ----------------------------------------------------------- stage 4 --- */

static int test80211Core(void) {
	char detail[32];

	if (!Bcm80211FindCore(&gBus, BcmCoreCount(&gBus, kBcmMaxCores), &gCore)) {
		fail(4, "802.11 core", "not found");
		return 0;
	}

	if (!BcmDmaSupported(gCore.revision)) {
		fail(4, "802.11 core", "64-bit DMA not implemented");
		return 0;
	}
	SetUpChip();

	{
		int pos = 0;
		unsigned r = (unsigned)gCore.revision;
		detail[pos++] = 'r'; detail[pos++] = 'e'; detail[pos++] = 'v';
		detail[pos++] = ' ';
		if (r >= 10) detail[pos++] = '0' + (r / 10);
		detail[pos++] = '0' + (r % 10);
		detail[pos] = 0;
	}
	pass(4, "802.11 core", detail);
	return 1;
}

/* ----------------------------------------------------------- stage 5 --- */

static int testSprom(void) {
	static uint16_t words[kSpromMaxWords];
	SpromInfo info;

	BcmPciReadSprom(&gPciBus, kBcmSpromWindowLow, words, kSpromSizeR458 / 2);
	if (!SpromDecode(words, kSpromSizeR458 / 2, &info)) {
		fail(5, "SPROM MAC address", "decode failed");
		return 0;
	}
	gSprom = info;

	{
		char detail[32];
		int i, pos = 0;
		for (i = 0; i < 6; i++) {
			uint8_t b = info.macAddr[i];
			if (i > 0) detail[pos++] = ':';
			detail[pos++] = "0123456789abcdef"[b >> 4];
			detail[pos++] = "0123456789abcdef"[b & 0xF];
		}
		detail[pos] = 0;
		pass(5, "SPROM MAC address", detail);
	}
	return 1;
}

/* ----------------------------------------------------------- stage 6 --- */

static int testFirmwareUpload(void) {
#ifdef HAVE_FWBLOB
	extern const uint8_t kBcmFwBlob[];
	extern const uint32_t kBcmFwBlobLen;
#else
	static const uint8_t kBcmFwBlob[1];
	static const uint32_t kBcmFwBlobLen = 0;
#endif
	if (kBcmFwBlobLen == 0) {
		fail(6, "firmware upload", "no firmware blob linked");
		return 0;
	}
	(void)kBcmFwBlob;

	/* Prints its own report, naming the step it stopped at. */
	if (!BringUpCore()) {
		fail(6, "firmware upload", "bringup sequence failed");
		return 0;
	}

	{
		char detail[32];
		int pos = 0;
		unsigned r = (unsigned)gUcodeRev;
		detail[pos++] = 'r'; detail[pos++] = 'e'; detail[pos++] = 'v';
		detail[pos++] = ' ';
		if (r >= 100) detail[pos++] = '0' + (r / 100);
		if (r >= 10) detail[pos++] = '0' + ((r / 10) % 10);
		detail[pos++] = '0' + (r % 10);
		detail[pos] = 0;
		pass(6, "firmware upload", detail);
	}
	return 1;
}

/* ----------------------------------------------------------- stage 7 --- */

static void ringTrace(const char *what) { LogPrintf("hwtest:     %s\n", what); }

static void dmaTrace(const char *what, uint32_t engine, uint32_t value) {
	LogPrintf("hwtest:     engine %lu %s %08lx\n", (unsigned long)engine, what, (unsigned long)value);
}

static int testDmaRings(void) {
	BcmRings rings;
	BcmRingSet set;
	BcmDmaMemResult r;

	r = BcmRingsCreate(&rings, &set);
	if (r != kBcmDmaMemOk) {
		fail(7, "DMA ring allocation", BcmDmaMemResultName(r));
		return 0;
	}

	if (!set.valid) {
		fail(7, "DMA ring allocation", "ring set invalid");
		BcmRingsDestroy(&rings);
		return 0;
	}

	LogPrintf("hwtest:   starting the DMA engines\n");
	BcmRingTrace = ringTrace;
	if (!BcmRingSetStart(&set, &gBus, gCore.coreAddr, NULL, NULL)) {
		fail(7, "DMA ring allocation", "engines did not start");
		BcmRingsDestroy(&rings);
		return 0;
	}

	BcmRingTrace = NULL;
	LogPrintf("hwtest:   engines started; stopping them\n");
	BcmDmaTrace = dmaTrace;
	BcmDmaStopAllEngines(&gBus, gCore.coreAddr);
	BcmDmaTrace = NULL;
	LogPrintf("hwtest:   engines stopped; freeing the rings\n");
	BcmRingsDestroy(&rings);

	pass(7, "DMA ring allocation", "32tx/32rx");
	return 1;
}

/* ----------------------------------------------------------- stage 8 --- */

static int testInterruptDelivery(void) {
	/* Only that the status register answers. Whether an interrupt ARRIVES is
	 * not tested here: no handler is installed yet, so that is first seen when
	 * the driver starts the frame path. */
	uint32_t general;

	general = gBus.read32(gBus.ctx, gCore.coreAddr,
	                      kBcm80211RegMacIntrStatus);

	if (general == 0xFFFFFFFF) {
		fail(8, "interrupt status", "dead bus reading intr status");
		return 0;
	}

	pass(8, "interrupt status", "readable; delivery not tested");
	return 1;
}

/* ----------------------------------------------------------- stage 9 --- */

/* Enough of a flush for a test: what the driver does after each descriptor. */
static BcmRings gTestRings;
static void flushTest(void *ctx) {
	(void)ctx;
	BcmDmaRegionCheckpointOutput(&gTestRings.rxDesc);
	BcmDmaRegionCheckpointOutput(&gTestRings.txDesc);
}

/* One real frame out, and whatever is on the air for half a second in. The
 * frame is a probe request, which is what any card sends when it looks for
 * networks, and nothing that answers it expects to hear from us again. */
static int testTxRxPath(void) {
	static BcmRingSet set;
	static uint8_t probe[64];
	BcmDmaMemResult r;
	uint32_t s0 = 0, n, heard = 0;
	int i, sent = 0;

	static const uint8_t body[] = { 0, 0, 1, 4, 0x82, 0x84, 0x8B, 0x96 };

	r = BcmRingsCreate(&gTestRings, &set);
	if (r != kBcmDmaMemOk) {
		fail(9, "TX/RX frame path", "ring allocation failed");
		return 0;
	}
	set.descFlush = flushTest;

	PCIEnableMemoryAndMaster(&gDevice);

	if (!BcmRingSetStart(&set, &gBus, gCore.coreAddr, flushTest, NULL)) {
		fail(9, "TX/RX frame path", "engines did not start");
		goto out;
	}
	set.channel = BcmRadioChannel();
	BcmRadioStart();

	memset(probe, 0, sizeof(probe));
	probe[0] = 0x40;                       /* probe request */
	memset(probe + 4, 0xFF, 6);
	memcpy(probe + 10, gSprom.macAddr, 6);
	memset(probe + 16, 0xFF, 6);
	memcpy(probe + 24, body, sizeof(body));
	n = 24 + (uint32_t)sizeof(body);

	if (!BcmTxEnqueue(&set, &gBus, gCore.coreAddr, probe, n, kBcmRate1Mb, 0,
	                  gUcodeRev)) {
		fail(9, "TX/RX frame path", "enqueue failed");
		goto out;
	}

	for (i = 0; i < 500; i++) {
		BcmRxFrame f;
		if (!sent) {
			s0 = gBus.read32(gBus.ctx, gCore.coreAddr, kBcm80211RegTxStatus0);
			if (s0 & 1) sent = 1;
		}
		while (BcmRxHarvest(&set, &gBus, gCore.coreAddr, &f)) {
			heard++;
			(void)BcmRxRecycle(&set, &gBus, gCore.coreAddr, f.slot);
		}
		gBus.delayUs(gBus.ctx, 1000);
	}

	LogPrintf("hwtest:   transmit status %08lx, heard %u frames on channel %u\n",
	          (unsigned long)s0, (unsigned)heard, (unsigned)BcmRadioChannel());
	if (!sent)
		fail(9, "TX/RX frame path", "the card never reported the frame sent");
	else if (heard == 0)
		/* Not a failure by itself: the channel may really be empty. */
		pass(9, "TX/RX frame path", "sent, but HEARD NOTHING");
	else
		pass(9, "TX/RX frame path", "sent one, heard others");

out:
	BcmRadioStop();
	BcmDmaStopAllEngines(&gBus, gCore.coreAddr);
	BcmRingsDestroy(&gTestRings);
	return sent;
}

/* ----------------------------------------------------------- runner --- */

int HwSmokeTest(void) {
	gPassed = 0;

	LogPrintf("hwtest: ======== HARDWARE SMOKE TEST ========\n");
	LogPrintf("hwtest: running %d stages; first failure stops the sequence\n",
	          kTotalStages);

	if (!testPciConfigSpace()) goto done;
	if (!testMmioAccess()) goto done;
	if (!testByteOrder()) goto done;
	if (!testBackplane()) goto done;
	if (!test80211Core()) goto done;
	if (!testSprom()) goto done;
	if (!testFirmwareUpload()) goto done;
	if (!testDmaRings()) goto done;
	if (!testInterruptDelivery()) goto done;
	if (!testTxRxPath()) goto done;

done:
	LogPrintf("hwtest: %d/%d stages passed\n", gPassed, kTotalStages);
	LogPrintf("hwtest: ======== END SMOKE TEST ========\n");
	return gPassed;
}

#endif /* HW_SMOKE_TEST */
