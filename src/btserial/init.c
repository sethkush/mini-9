/* os9lives -- Bluetooth Serial, the extension: puts the port in place at startup
 *
 * Runs once, as the 'INIT' of the "Bluetooth Serial" file in the Extensions
 * folder. The INIT resource is an accelerated code resource (Inside
 * Macintosh: PowerPC System Software, "Accelerated Code Resources"): a
 * routine descriptor whose one routine is the PowerPC fragment that follows
 * it, so the 68k INIT loader's JSR lands on _MixedModeMagic and Mixed Mode
 * prepares this fragment and calls InitMain natively. See
 * scripts/accel-rsrc.py.
 *
 * It does three things, and leaves nothing of its own code running:
 *
 *   1. The shared block (btserial.h), published as Gestalt 'btSP'.
 *   2. The drivers. The two PEFs are resources 'BtSD' 128 (.BtIn) and 129
 *      (.BtOut) in this file; each is copied into a system heap block that is
 *      never freed (the Code Fragment Manager runs the driver's code from it)
 *      and handed to InstallDriverFromMemory, which puts it in the unit table
 *      and sends it kInitializeCommand. Not opened: an application's
 *      OpenDriver does that, and a driver that is open when nobody is using
 *      it reads as "port in use" to applications that check (TN1119).
 *      Each driver is given a Name Registry entry of its own, under
 *      Devices:, because the Driver Loader wants a device for every driver.
 *   3. The Communications Resource Manager record that makes it a serial
 *      port: name, the two driver names, an icon. That is what the Modem
 *      control panel, ZTerm and friends list -- and Open Transport 1.1.1 and
 *      later turns every CRM serial port into an OT serial port when it
 *      scans for ports (TN1119), which is why this extension must load
 *      before Open Transport does: "Bluetooth Serial" sorts ahead of "Open
 *      Transport" in the Extensions folder.
 *
 * OPEN TRANSPORT
 * --------------
 * Nothing more is built for OT, on purpose. TN1119 ("Serial Port
 * Apocrypha"): "OT 1.1.1 (and later) will automatically register any CRM
 * serial port as an OT serial port" -- OT's own serial port scanner reads the
 * CRM and its serial module drives the port through these same drivers. What
 * that rests on, none of it checked yet on a running system:
 *   - Order. The CRM record must exist when OT scans. OT scans when it loads;
 *     this extension loads earlier by name. If OT turns out to scan before
 *     INITs run (or this file is renamed past "Open Transport"), the port is
 *     classic-only until restart; the fix would be an OT port scanner of our
 *     own ('otan' OTKrnl$pScnr, as src/btpan) that calls OTRegisterPort with
 *     kOTSerialDevice and the CRM-imported module's name.
 *   - The calls OT's serial module makes. It opens .BtOut then .BtIn and
 *     posts asynchronous reads; it may use csCodes this driver answers with
 *     controlErr (15, external clock) or that are not in Serial.h. If a port
 *     shows in the Modem control panel but will not open, the driver's
 *     Control/Status traffic (count unknown codes) is the first thing to
 *     log.
 *   - Arbitration. The OpenTpt Serial Arbitrator (OT/PPP, ARA 3) patches
 *     _Open/_Close for CRM ports, which gives classic and OT clients
 *     exclusive use; the drivers themselves need nothing for it.
 *
 * Startup time, task level: everything here is allowed. */

#include <string.h>
#include <CommResources.h>
#include <CRMSerialDevices.h>
#include <Devices.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <NameRegistry.h>
#include <Resources.h>

#include "btserial.h"

#define kDriverResType  'BtSD'
#define kInResID        128
#define kOutResID       129

void InitMain(void);

static BtSerial *Shared(void) {
	long v = 0;
	BtSerial *s;
	if (Gestalt(kBtSerialSelector, &v) == noErr && v) {
		s = (BtSerial *)v;
		return BtSerialValid(s) ? s : NULL;
	}
	s = (BtSerial *)NewPtrSysClear(sizeof(BtSerial));
	if (!s) return NULL;
	BtSerialInit(s);
	if (NewGestaltValue(kBtSerialSelector, (long)s) != noErr) {
		DisposePtr((Ptr)s);
		return NULL;
	}
	return s;
}

/* A Name Registry entry for one driver: Devices:<name>. */
static OSErr MakeEntry(const char *name, RegEntryID *entry) {
	RegEntryID root;
	OSErr err;
	RegistryEntryIDInit(&root);
	RegistryEntryIDInit(entry);
	err = RegistryCStrEntryLookup(NULL, "Devices", &root);
	if (err == noErr) {
		err = RegistryCStrEntryLookup(&root, name, entry);    /* left from before? */
		if (err != noErr) {
			err = RegistryCStrEntryCreate(&root, name, entry);
			if (err == noErr)
				(void)RegistryPropertyCreate(entry, "name", name, (RegPropertyValueSize)(strlen(name) + 1));
		}
	}
	RegistryEntryIDDispose(&root);
	return err;
}

static OSErr InstallOne(short resID, const char *entryName, ConstStr63Param fragName,
                        volatile int16_t *refOut) {
	Handle h;
	Ptr code;
	long size;
	RegEntryID entry;
	DriverRefNum ref = 0;
	OSErr err;

	h = Get1Resource(kDriverResType, resID);
	if (!h) return resNotFound;
	size = GetHandleSize(h);
	code = NewPtrSys(size);
	if (!code) { ReleaseResource(h); return memFullErr; }
	BlockMoveData(*h, code, size);
	ReleaseResource(h);

	err = MakeEntry(entryName, &entry);
	if (err != noErr) { DisposePtr(code); return err; }
	/* Unit 48 up: below that are the ROM's and the classic drivers'. An end
	 * past HighestUnitNumber lets the Device Manager grow the table. */
	err = InstallDriverFromMemory(code, size, fragName, &entry, 48, 255, &ref);
	RegistryEntryIDDispose(&entry);
	if (err != noErr) { DisposePtr(code); return err; }
	*refOut = ref;
	return noErr;
}

static StringHandle SysString(const unsigned char *p) {
	Handle h = NewHandleSys(p[0] + 1);
	if (h) BlockMoveData(p, *h, p[0] + 1);
	return (StringHandle)h;
}

static StringHandle SysCString(const char *c) {
	size_t n = strlen(c);
	Handle h;
	if (n > 255) n = 255;
	h = NewHandleSys((Size)n + 1);
	if (h) {
		**h = (char)n;
		BlockMoveData(c, *h + 1, (Size)n);
	}
	return (StringHandle)h;
}

static OSErr RegisterWithCRM(BtSerial *s) {
	CRMRecPtr rec;
	CRMSerialPtr ser;
	Handle icn;
	long resp;

	if (Gestalt(gestaltCRMAttr, &resp) != noErr || !(resp & (1L << gestaltCRMPresent)))
		return unimpErr;
	(void)InitCRM();

	ser = (CRMSerialPtr)NewPtrSysClear(sizeof(CRMSerialRecord));
	rec = (CRMRecPtr)NewPtrSysClear(sizeof(CRMRec));
	if (!ser || !rec) return memFullErr;
	ser->version = curCRMSerRecVers;
	ser->inputDriverName = SysString((const unsigned char *)kBtSerialInName);
	ser->outputDriverName = SysString((const unsigned char *)kBtSerialOutName);
	ser->name = SysCString(kBtSerialPortName);
	ser->ratedSpeed = 115200;
	ser->maxSpeed = 230400;
	if (!ser->inputDriverName || !ser->outputDriverName || !ser->name) return memFullErr;

	/* The icon a port chooser shows: the old-style ICN# (icon, then mask). */
	icn = Get1Resource('ICN#', 128);
	if (icn && GetHandleSize(icn) >= 256) {
		Handle ih = NewHandleSysClear(sizeof(CRMIconRecord));
		if (ih) {
			BlockMoveData(*icn, (*(CRMIconHandle)ih)->oldIcon, 128);
			BlockMoveData(*icn + 128, (*(CRMIconHandle)ih)->oldMask, 128);
			ser->deviceIcon = (CRMIconHandle)ih;
		}
	}
	if (icn) ReleaseResource(icn);

	rec->qType = crmType;
	rec->crmVersion = crmRecVersion;
	rec->crmDeviceType = crmSerialDevice;
	rec->crmAttributes = (long)ser;
	rec->crmRefCon = (long)s;
	CRMInstall(rec);             /* assigns crmDeviceID */
	return noErr;
}

void InitMain(void) {
	BtSerial *s = Shared();
	OSErr err;
	if (!s || s->installed) return;
	err = InstallOne(kInResID, "bluetooth-serial-in", (ConstStr63Param)"\x13" "Bluetooth Serial In", &s->inRefNum);
	if (err == noErr)
		err = InstallOne(kOutResID, "bluetooth-serial-out", (ConstStr63Param)"\x14" "Bluetooth Serial Out", &s->outRefNum);
	if (err == noErr) {
		s->installed = 1;
		err = RegisterWithCRM(s);
	}
	s->installErr = err;
}
