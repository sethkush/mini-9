/* os9lives -- "Restart in Mac OS X": the other half of Tiger's "Restart in
 * Mac OS 9". Finds the volume with a Mac OS X system on it (BootX in
 * System:Library:CoreServices), selects it as the startup disk the way the
 * Startup Disk control panel does (StartLib's SetSelectedStartupDevice), and
 * asks the Finder to restart, so that applications quit as usual. */
#include <string.h>
#include <Aliases.h>
#include <AppleEvents.h>
#include <CodeFragments.h>
#include <Dialogs.h>
#include <Files.h>
#include <Fonts.h>
#include <MacWindows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Processes.h>
#include <ShutDown.h>

typedef OSErr   (*SetSelFn)(UInt16);
typedef Boolean (*SelectableFn)(UInt16);

static OSErr symbolFrom(ConstStr63Param lib, ConstStr255Param name, Ptr *addr) {
	CFragConnectionID conn;
	Ptr main;
	Str255 errName;
	CFragSymbolClass cls;
	OSErr err = GetSharedLibrary(lib, kPowerPCCFragArch, kReferenceCFrag, &conn, &main, errName);
	return err != noErr ? err : FindSymbol(conn, name, addr, &cls);
}

static void message(ConstStr255Param text, ConstStr255Param detail) {
	SInt16 hit;
	StandardAlert(kAlertStopAlert, text, detail, NULL, &hit);
}

/* The first mounted volume holding System:Library:CoreServices:BootX. */
static int findOSX(short *drive, Str255 name) {
	HParamBlockRec pb;
	FSSpec spec;
	short i;
	for (i = 1; ; i++) {
		memset(&pb, 0, sizeof(pb));
		name[0] = 0;
		pb.volumeParam.ioNamePtr = name;
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb) != noErr) return 0;
		if (FSMakeFSSpec(pb.volumeParam.ioVRefNum, fsRtDirID,
		                 "\p:System:Library:CoreServices:BootX", &spec) == noErr) {
			*drive = pb.volumeParam.ioVDrvInfo;
			return 1;
		}
	}
}

static OSErr finderRestart(void) {
	OSType finder = 'MACS';
	AEAddressDesc addr;
	AppleEvent ev, reply;
	OSErr err = AECreateDesc(typeApplSignature, &finder, sizeof(finder), &addr);
	if (err != noErr) return err;
	err = AECreateAppleEvent(kAEFinderEvents, kAERestart, &addr, kAutoGenerateReturnID,
	                         kAnyTransactionID, &ev);
	if (err == noErr) {
		err = AESend(&ev, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
		AEDisposeDesc(&ev);
	}
	AEDisposeDesc(&addr);
	return err;
}

int main(void) {
	SetSelFn set;
	SelectableFn ok;
	short drive;
	Str255 vol, detail;
	AlertStdAlertParamRec p;
	SInt16 hit;
	OSErr err;

	InitGraf(&qd.thePort); InitFonts(); InitWindows(); InitMenus();
	TEInit(); InitDialogs(NULL); InitCursor();

	if (symbolFrom("\pStartLib", "\pSetSelectedStartupDevice", (Ptr *)&set) != noErr ||
	    symbolFrom("\pStartLib", "\pIsDriveSelectable", (Ptr *)&ok) != noErr) {
		message("\pThis Mac cannot choose its startup disk from Mac OS 9.", "\p");
		return 0;
	}
	if (!findOSX(&drive, vol)) {
		message("\pNo Mac OS X system was found.", "\pThe disk with Mac OS X on it must be mounted.");
		return 0;
	}
	memcpy(detail, "\pIt will start up from \xD2", 24);
	memcpy(detail + 1 + detail[0], vol + 1, vol[0]); detail[0] += vol[0];
	memcpy(detail + 1 + detail[0], "\xD3.", 2); detail[0] += 2;
	memset(&p, 0, sizeof(p));
	p.movable = false;
	p.defaultText = "\pRestart";
	p.cancelText = (StringPtr)kAlertDefaultCancelText;
	p.defaultButton = kAlertStdAlertOKButton;
	p.cancelButton = kAlertStdAlertCancelButton;
	p.position = kWindowDefaultPosition;
	StandardAlert(kAlertCautionAlert, "\pRestart this Mac in Mac OS X?", detail, &p, &hit);
	if (hit != kAlertStdAlertOKButton) return 0;

	if (!ok((UInt16)drive)) { message("\pThat disk cannot be used to start up.", "\p"); return 0; }
	if ((err = set((UInt16)drive)) != noErr) { message("\pThe startup disk could not be changed.", "\p"); return 0; }
	if (finderRestart() != noErr) ShutDwnStart();
	return 0;
}
