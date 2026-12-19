/*
 * os9lives -- AirPort control strip module: the AirPort Extreme card in the
 * Control Strip, as Apple's "AirPort Control Strip" showed the AirPort card.
 *
 * Apple's module talks to Apple's driver directly (docs/airport-re/
 * control-strip.md) and only accepts "enet" ports, which ours cannot be. This
 * one goes through our WirelessAPI library (src/wirelessapi) instead, and
 * otherwise behaves as Apple's: the same icons and help text (read from
 * Apple's module file, which sits in "Control Strip Modules (Disabled)"), the
 * same menu (strings from Apple's AirPort Driver file, through the library),
 * and protected networks handed to the AirPort application ('aeSN'), which
 * asks for the password or finds it in the Keychain.
 *
 * A native module: a code fragment whose main entry point Control Strip calls
 * with each message (the cfrg in airportstrip.r; the entry is StripMain).
 * Control Strip's own services are 68k traps, called through Mixed Mode.
 */
#include <string.h>
#include <AppleEvents.h>
#include <CodeFragments.h>
#include <ControlStrip.h>
#include <Dialogs.h>
#include <Files.h>
#include <Folders.h>
#include <Fonts.h>
#include <Menus.h>
#include <MixedMode.h>
#include <Processes.h>
#include <QuickDraw.h>
#include <Resources.h>
#include <TextUtils.h>
#include <Traps.h>

/* ------------------------------------------------------- the library */

typedef long WRef;
typedef struct {                /* WirelessAPI's link quality, 52 bytes */
	UInt16 quality, signal, noise, status, mode;
	UInt8  bssid[6];
	char   ssid[34];
	UInt16 txRate;
} WLink;
typedef struct {                /* one scanned network, 50 bytes */
	UInt16 channel, noise, signal;
	UInt8  bssid[6];
	UInt16 beaconInterval, capability;
	char   ssid[34];
} WScan;

static struct {
	OSStatus (*connect)(WRef *, long);
	OSStatus (*link)(WRef, WLink *);
	OSStatus (*scan)(WRef, WScan *, long *, long, long);
	OSStatus (*authenticate)(WRef, const char *, const char *);
	OSStatus (*onOff)(WRef, Boolean);
	OSStatus (*getPrefs)(WRef, void *);
	OSErr    (*useRes)(void);
	OSErr    (*dontUseRes)(void);
	void     (*quiet)(Boolean);
	void     (*kickScan)(void);
	Boolean  (*known)(const char *);
} W;

static WRef gRef;
static int  gHaveCard;

static OSErr loadLibrary(void) {
	static const struct { const char *name; size_t off; } syms[] = {
		{ "WirelessConnect", offsetof(__typeof__(W), connect) },
		{ "WirelessGetLinkQuality", offsetof(__typeof__(W), link) },
		{ "WirelessScanMerge", offsetof(__typeof__(W), scan) },
		{ "WirelessAuthenticate", offsetof(__typeof__(W), authenticate) },
		{ "WirelessOnOff", offsetof(__typeof__(W), onOff) },
		{ "WirelessGetPrefs", offsetof(__typeof__(W), getPrefs) },
		{ "WirelessUseResFile", offsetof(__typeof__(W), useRes) },
		{ "WirelessDontUseResFile", offsetof(__typeof__(W), dontUseRes) },
		{ "o9WirelessQuiet", offsetof(__typeof__(W), quiet) },
		{ "o9WirelessKickScan", offsetof(__typeof__(W), kickScan) },
		{ "o9WirelessKnown", offsetof(__typeof__(W), known) },
	};
	CFragConnectionID conn;
	CFragSymbolClass cls;
	Ptr main, p;
	Str255 err, s;
	size_t i;
	OSErr e = GetSharedLibrary("\pWirelessAPI", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err);
	if (e != noErr) return e;
	for (i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
		s[0] = (unsigned char)strlen(syms[i].name);
		memcpy(s + 1, syms[i].name, s[0]);
		if ((e = FindSymbol(conn, s, &p, &cls)) != noErr) return e;
		*(Ptr *)((char *)&W + syms[i].off) = p;
	}
	return noErr;
}

/* ----------------------------------------- Control Strip's own services */

static UniversalProcPtr csTrap(void) { return GetToolTrapAddress(_ControlStripDispatch); }

static short trackPopup(const Rect *r, MenuHandle m) {
	return (short)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(short))) |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))),
		0x0408, r, m);
}

static void showHelp(const Rect *r, StringPtr s) {
	(void)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(short))) |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))),
		0x040A, r, s);
}

static void modalInContext(short *item) {
	(void)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(long))) |
		DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))),
		0x040D, (ModalFilterUPP)NULL, item);
}

static Boolean stripVisible(void) {
	return (Boolean)CallUniversalProc(csTrap(),
		kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(Boolean))) |
		DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kTwoByteCode),
		0x0000);
}

/* --------------------------------------------- Apple's module file */

/* Apple's AirPort Control Strip (type 'sdev', creator '1wcs'): in Control
 * Strip Modules, or in its disabled twin -- "Control Strip Modules" plus
 * " (Disabled)" is 32 characters, one over HFS's limit, so that folder is
 * found by its prefix rather than by name. */
static int findIn(short v, long dir, FSSpec *out) {
	CInfoPBRec pb;
	Str63 name;
	short i;
	for (i = 1; i < 500; i++) {
		memset(&pb, 0, sizeof(pb));
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = v;
		pb.hFileInfo.ioDirID = dir;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) return 0;
		if (!(pb.hFileInfo.ioFlAttrib & 0x10) &&
		    pb.hFileInfo.ioFlFndrInfo.fdType == 'sdev' &&
		    pb.hFileInfo.ioFlFndrInfo.fdCreator == '1wcs')
			return FSMakeFSSpec(v, dir, name, out) == noErr;
	}
	return 0;
}

static OSErr findAppleModule(FSSpec *out) {
	static const char kPrefix[] = "Control Strip Modules";
	short v; long dir, sys;
	CInfoPBRec pb;
	Str63 name;
	short i;
	if (FindFolder(kOnSystemDisk, kControlStripModulesFolderType, kDontCreateFolder, &v, &dir) == noErr &&
	    findIn(v, dir, out)) return noErr;
	if (FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &v, &sys) != noErr) return fnfErr;
	for (i = 1; i < 500; i++) {
		memset(&pb, 0, sizeof(pb));
		pb.dirInfo.ioNamePtr = name;
		pb.dirInfo.ioVRefNum = v;
		pb.dirInfo.ioDrDirID = sys;
		pb.dirInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) break;
		if ((pb.dirInfo.ioFlAttrib & 0x10) && name[0] > sizeof(kPrefix) - 1 &&
		    memcmp(name + 1, kPrefix, sizeof(kPrefix) - 1) == 0 &&
		    findIn(v, pb.dirInfo.ioDrDirID, out)) return noErr;
	}
	return fnfErr;
}

static short openAppleModule(void) {
	FSSpec spec;
	if (findAppleModule(&spec) != noErr) return -1;
	return FSpOpenResFile(&spec, fsRdPerm);
}

/* ---------------------------------------------------------------- state */

enum { kPicOff = 130, kPicOn0 = 131, kPicBase = 138, kPicIbss = 139, kPicNoCard = 137,
       kPicFirst = 130, kPicLast = 139 };

static PicHandle gPic[kPicLast - kPicFirst + 1];
static Handle    gHelp, gQualityWords;     /* STR# 256, 257 */
static Str255    gStr[18];                 /* STR# 8100 from the AirPort Driver file */
static int       gShown = -1;              /* the picture on show */
static UInt32    gNextTickle, gNextScan;
static WLink     gLink;

static void loadResources(void) {
	short saved = CurResFile(), ref, i;
	ref = openAppleModule();
	if (ref != -1) {
		for (i = kPicFirst; i <= kPicLast; i++) {
			Handle h = Get1Resource('PICT', i);
			if (h) { DetachResource(h); gPic[i - kPicFirst] = (PicHandle)h; }
		}
		gHelp = Get1Resource('STR#', 256);
		if (gHelp) DetachResource(gHelp);
		gQualityWords = Get1Resource('STR#', 257);
		if (gQualityWords) DetachResource(gQualityWords);
		CloseResFile(ref);
	}
	UseResFile(saved);
	if (W.useRes && W.useRes() == noErr) {
		for (i = 1; i < 18; i++) GetIndString(gStr[i], 8100, i);
		W.dontUseRes();
	}
	UseResFile(saved);
}

static void str(StringPtr out, int i, const char *fallback) {
	if (gStr[i][0]) memcpy(out, gStr[i], gStr[i][0] + 1);
	else { out[0] = (unsigned char)strlen(fallback); memcpy(out + 1, fallback, out[0]); }
}

static int radioOff(void)  { return (gLink.status & 0x4000) != 0; }
static int connected(void) { return (gLink.status & 0x000F) == 1 && !radioOff(); }

static void readLink(void) {
	memset(&gLink, 0, sizeof(gLink));
	if (!gHaveCard || W.link(gRef, &gLink) != noErr) gLink.status = 0x1000;
	gLink.ssid[33] = 0;
}

/* Apple's choice of picture, control-strip.md §3.2. */
static int pictureFor(void) {
	unsigned q = gLink.quality;
	if (!gHaveCard || (gLink.status & 0x1000)) return kPicNoCard;
	if (radioOff()) return kPicOff;
	if ((gLink.status & 0x8000) || gLink.mode == 2) return kPicBase;
	if ((gLink.status & 0xF) == 1 && (gLink.mode == 3 || gLink.mode == 4)) return kPicIbss;
	if ((gLink.status & 0xF) != 1 || q == 0) return kPicOn0;
	return q <= 2 ? 132 : q <= 9 ? 133 : q <= 15 ? 134 : q <= 25 ? 135 : 136;
}

static short width(void) { return gPic[kPicOn0 - kPicFirst] ? 96 : 39; }

static void draw(const Rect *status, GrafPtr port) {
	GrafPtr saved;
	PicHandle pic;
	Rect r;
	int id = pictureFor();
	GetPort(&saved);
	if (port) SetPort(port);
	pic = gPic[id - kPicFirst];
	if (pic == NULL && id != kPicNoCard) pic = gPic[kPicOn0 - kPicFirst];
	if (pic) {
		Rect f = (**pic).picFrame;
		r.left = status->left;
		r.top = status->top + ((status->bottom - status->top) - (f.bottom - f.top)) / 2;
		r.right = r.left + (f.right - f.left);
		r.bottom = r.top + (f.bottom - f.top);
		DrawPicture(pic, &r);
	} else {
		/* Apple's module file is missing: just the name. */
		MoveTo(status->left + 4, status->bottom - 4);
		DrawString("\pAirPort");
	}
	gShown = id;
	SetPort(saved);
}

/* -------------------------------------------- the AirPort application */

static int findApp(ProcessSerialNumber *psn) {
	ProcessInfoRec info;
	psn->highLongOfPSN = 0; psn->lowLongOfPSN = kNoProcess;
	while (GetNextProcess(psn) == noErr) {
		memset(&info, 0, sizeof(info));
		info.processInfoLength = sizeof(info);
		if (GetProcessInformation(psn, &info) == noErr && info.processSignature == '1wna') return 1;
	}
	return 0;
}

static OSErr appSpec(FSSpec *spec) {
	DTPBRec dt;
	HParamBlockRec vol;
	short i;
	Str255 name;
	for (i = 1; ; i++) {
		memset(&vol, 0, sizeof(vol));
		vol.volumeParam.ioVolIndex = i;
		vol.volumeParam.ioNamePtr = name;
		if (PBHGetVInfoSync(&vol) != noErr) return fnfErr;
		memset(&dt, 0, sizeof(dt));
		dt.ioVRefNum = vol.volumeParam.ioVRefNum;
		if (PBDTGetPath(&dt) != noErr) continue;
		dt.ioNamePtr = name;
		dt.ioIndex = 0;
		dt.ioFileCreator = '1wna';
		if (PBDTGetAPPLSync(&dt) == noErr)
			return FSMakeFSSpec(vol.volumeParam.ioVRefNum, dt.ioAPPLParID, name, spec);
	}
}

/* Bring the application forward, launching it if need be; with an Apple
 * event of class 'aeAP' (0: none) that it handles as Apple's strip sent it. */
static OSErr toApp(OSType event, const char *text) {
	ProcessSerialNumber psn;
	AppleEvent ae = { typeNull, NULL }, reply = { typeNull, NULL };
	AEAddressDesc target = { typeNull, NULL };
	LaunchParamBlockRec lp;
	AEDesc params = { typeNull, NULL };
	FSSpec spec;
	OSErr err;
	int running = findApp(&psn);

	if (event) {
		if (running)
			err = AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &target);
		else {
			OSType sig = '1wna';
			err = AECreateDesc(typeApplSignature, &sig, sizeof(sig), &target);
		}
		if (err == noErr)
			err = AECreateAppleEvent('aeAP', event, &target, kAutoGenerateReturnID, kAnyTransactionID, &ae);
		if (err == noErr && text)
			err = AEPutParamPtr(&ae, keyDirectObject, typeChar, text, (Size)strlen(text));
		AEDisposeDesc(&target);
		if (err != noErr) { AEDisposeDesc(&ae); return err; }
	}
	if (running) {
		err = SetFrontProcess(&psn);
		if (event) err = AESend(&ae, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
	} else {
		if ((err = appSpec(&spec)) == noErr) {
			memset(&lp, 0, sizeof(lp));
			lp.launchBlockID = extendedBlock;
			lp.launchEPBLength = extendedBlockLen;
			lp.launchControlFlags = launchContinue | launchNoFileFlags;
			lp.launchAppSpec = &spec;
			if (event && AECoerceDesc(&ae, typeAppParameters, &params) == noErr) {
				HLock(params.dataHandle);
				lp.launchAppParameters = (AppParametersPtr)*params.dataHandle;
			}
			err = LaunchApplication(&lp);
			AEDisposeDesc(&params);
		}
	}
	AEDisposeDesc(&ae);
	return err;
}

/* One of Apple's alerts from its module file: 8102 join failed, 8104 the
 * application, 8105 wrong password. */
static void alert(short id) {
	short saved = CurResFile(), ref = openAppleModule(), item = 0;
	DialogPtr d;
	if (ref == -1) return;
	d = GetNewDialog(id, NULL, (WindowPtr)-1);
	if (d) {
		(void)SetDialogDefaultItem(d, 1);
		ShowWindow(GetDialogWindow(d));
		while (item != 1) modalInContext(&item);
		DisposeDialog(d);
	}
	CloseResFile(ref);
	UseResFile(saved);
}

/* ------------------------------------------------------------- the menu */

enum { kCmdNone, kCmdOpen, kCmdJoin, kCmdOther, kCmdPower, kCmdCreate };
#define kMaxNets 24
static WScan gNets[kMaxNets];
static short gCmd[64];
static short gNet[64];

static short append(MenuHandle m, ConstStr255Param text, short cmd, short net) {
	short i;
	AppendMenu(m, "\p ");
	i = CountMenuItems(m);
	SetMenuItemText(m, i, text);
	if (i < 64) { gCmd[i] = cmd; gNet[i] = net; }
	return i;
}

static void separator(MenuHandle m) {
	short i;
	AppendMenu(m, "\p(-");
	i = CountMenuItems(m);
	if (i < 64) gCmd[i] = kCmdNone;
}

static void click(const Rect *status) {
	static WScan scan[32];
	MenuHandle m;
	Str255 s;
	UInt8 prefs[512];
	long n = 32, i, j, nets = 0;
	short item, hit;

	memset(gCmd, 0, sizeof(gCmd));
	readLink();
	m = NewMenu(31377, "\p");
	if (m == NULL) return;

	if (!gHaveCard) {
		str(s, 14, "No AirPort card is installed");
		DisableMenuItem(m, append(m, s, kCmdNone, 0));
	} else {
		str(s, radioOff() ? 5 : 4, radioOff() ? "AirPort: Off" : "AirPort: On");
		item = append(m, s, kCmdNone, 0);
		SetItemStyle(m, item, italic);
		DisableMenuItem(m, item);
		separator(m);
		str(s, 10, "Open AirPort");
		append(m, s, kCmdOpen, 0);
		if (!radioOff()) {
			separator(m);
			W.quiet(true);
			if (W.scan(gRef, scan, &n, 1, 0) != noErr) n = 0;
			W.quiet(false);
			for (i = 0; i < n && nets < kMaxNets; i++) {
				if (scan[i].ssid[0] == 0 || (scan[i].capability & 0x0002)) continue;
				for (j = 0; j < nets; j++) if (strcmp(gNets[j].ssid, scan[i].ssid) == 0) break;
				if (j < nets) continue;
				gNets[nets] = scan[i];
				s[0] = (unsigned char)strlen(scan[i].ssid);
				memcpy(s + 1, scan[i].ssid, s[0]);
				item = append(m, s, kCmdJoin, (short)nets);
				if (connected() && gLink.mode != 4 && strcmp(gLink.ssid, scan[i].ssid) == 0)
					SetItemMark(m, item, sdevMenuItemMark);
				nets++;
			}
			if (connected() && gLink.mode != 4 && gLink.ssid[0]) {   /* one the scan missed */
				for (j = 0; j < nets; j++) if (strcmp(gNets[j].ssid, gLink.ssid) == 0) break;
				if (j == nets) {
					s[0] = (unsigned char)strlen(gLink.ssid);
					memcpy(s + 1, gLink.ssid, s[0]);
					item = append(m, s, kCmdNone, 0);
					SetItemMark(m, item, sdevMenuItemMark);
					nets++;
				}
			}
			if (nets == 0) {
				str(s, 6, "No AirPort Networks in Range");
				DisableMenuItem(m, append(m, s, kCmdNone, 0));
			}
			memset(prefs, 0, sizeof(prefs));
			if (W.getPrefs(gRef, prefs) == noErr && prefs[2]) {
				str(s, 7, "Other\xC9");
				append(m, s, kCmdOther, 0);
			}
			/* Computer to computer: Apple's section, then Create Network. */
			{
				long first = nets, k;
				for (i = 0; i < n && nets < kMaxNets; i++) {
					if (scan[i].ssid[0] == 0 || !(scan[i].capability & 0x0002)) continue;
					for (k = first; k < nets; k++) if (strcmp(gNets[k].ssid, scan[i].ssid) == 0) break;
					if (k < nets) continue;
					if (nets == first) {
						separator(m);
						str(s, 17, "Computer to Computer networks");
						item = append(m, s, kCmdNone, 0);
						SetItemStyle(m, item, italic);
						DisableMenuItem(m, item);
					}
					gNets[nets] = scan[i];
					s[0] = (unsigned char)strlen(scan[i].ssid);
					memcpy(s + 1, scan[i].ssid, s[0]);
					item = append(m, s, kCmdJoin, (short)nets);
					if (connected() && gLink.mode == 4 && strcmp(gLink.ssid, scan[i].ssid) == 0)
						SetItemMark(m, item, sdevMenuItemMark);
					nets++;
				}
				if (connected() && gLink.mode == 4 && gLink.ssid[0]) {   /* our own */
					for (k = first; k < nets; k++) if (strcmp(gNets[k].ssid, gLink.ssid) == 0) break;
					if (k == nets) {
						if (nets == first) {
							separator(m);
							str(s, 17, "Computer to Computer networks");
							item = append(m, s, kCmdNone, 0);
							SetItemStyle(m, item, italic);
							DisableMenuItem(m, item);
						}
						s[0] = (unsigned char)strlen(gLink.ssid);
						memcpy(s + 1, gLink.ssid, s[0]);
						item = append(m, s, kCmdNone, 0);
						SetItemMark(m, item, sdevMenuItemMark);
					}
				}
				str(s, 15, "Create Network\xC9");
				append(m, s, kCmdCreate, 0);
			}
		}
		separator(m);
		str(s, radioOff() ? 1 : 2, radioOff() ? "Turn AirPort On" : "Turn AirPort Off");
		append(m, s, kCmdPower, 0);
	}

	hit = trackPopup(status, m);
	DisposeMenu(m);
	if (hit <= 0 || hit >= 64) return;

	switch (gCmd[hit]) {
	case kCmdOpen:
		if (toApp(0, NULL) != noErr) alert(8104);
		break;
	case kCmdOther:
		if (toApp('aeCN', NULL) != noErr) alert(8104);
		break;
	case kCmdCreate:
		if (toApp('aeIB', NULL) != noErr) alert(8104);
		break;
	case kCmdPower:
		W.quiet(true);
		(void)W.onOff(gRef, radioOff());
		W.quiet(false);
		break;
	case kCmdJoin: {
		const WScan *e = &gNets[gNet[hit]];
		OSStatus err;
		if ((e->capability & 0x0010) && !W.known(e->ssid)) {
			if (toApp('aeSN', e->ssid) != noErr) alert(8104);
			break;
		}
		W.quiet(true);
		err = W.authenticate(gRef, e->ssid, NULL);
		W.quiet(false);
		if (err == -3152) alert(8105);
		else if (err != noErr) alert(8102);
		break;
	}
	}
	gNextTickle = 0;
}

/* -------------------------------------------------------------- help */

static void help(const Rect *status) {
	Str255 s, word;
	short which, i;
	if (gHelp == NULL) return;
	which = !gHaveCard ? 4 : radioOff() ? 2 : connected() ? 1 : 3;
	{
		/* STR# entries from a detached handle */
		unsigned char *p = (unsigned char *)*gHelp + 2;
		short count = *(short *)*gHelp;
		if (which > count) return;
		for (i = 1; i < which; i++) p += p[0] + 1;
		memcpy(s, p, p[0] + 1);
	}
	if (which == 1 && gQualityWords) {
		unsigned q = gLink.quality;
		short w = q > 25 ? 1 : q > 15 ? 2 : q > 9 ? 3 : q > 0 ? 4 : 5;
		unsigned char *p = (unsigned char *)*gQualityWords + 2;
		short count = *(short *)*gQualityWords;
		word[0] = 0;
		if (w <= count) { for (i = 1; i < w; i++) p += p[0] + 1; memcpy(word, p, p[0] + 1); }
		for (i = 1; i < s[0]; i++)
			if (s[i] == '^' && s[i + 1] == '0') {
				unsigned char out[256];
				short a = i - 1, b = s[0] - (i + 1);
				if (a + word[0] + b > 255) break;
				memcpy(out + 1, s + 1, a);
				memcpy(out + 1 + a, word + 1, word[0]);
				memcpy(out + 1 + a + word[0], s + i + 2, b);
				out[0] = (unsigned char)(a + word[0] + b);
				memcpy(s, out, out[0] + 1);
				break;
			}
	}
	showHelp(status, s);
}

/* ------------------------------------------------------------- entry */

long StripMain(long message, long params, Rect *status, GrafPtr port);
long StripMain(long message, long params, Rect *status, GrafPtr port) {
	(void)params;
	switch (message) {
	case sdevInitModule:
		if (loadLibrary() != noErr) return -1;          /* no library: no module */
		gHaveCard = W.connect(&gRef, 0) == noErr;
		loadResources();
		readLink();
		return 0;
	case sdevCloseModule:
		return 0;
	case sdevFeatures:
		return (1L << sdevWantMouseClicks) | (1L << sdevDontAutoTrack) | (1L << sdevHasCustomHelp);
	case sdevGetDisplayWidth:
		return width();
	case sdevPeriodicTickle: {
		UInt32 now = TickCount();
		long result = 0;
		if ((long)(now - gNextTickle) < 0) return 0;
		gNextTickle = now + 60;
		if (!gHaveCard) {
			gHaveCard = W.connect(&gRef, 0) == noErr;
			if (gHaveCard) result |= 1L << sdevResizeDisplay;
		}
		readLink();
		if (pictureFor() != gShown) {
			if (stripVisible() && status) draw(status, port);
			result |= 1L << sdevHelpStateChange;
		}
		if (gHaveCard && !radioOff() && !connected() && (long)(now - gNextScan) >= 0) {
			gNextScan = now + 30 * 60;
			W.kickScan();       /* so the menu opens on fresh results */
		}
		return result;
	}
	case sdevDrawStatus:
		if (status) draw(status, port);
		return 0;
	case sdevMouseClick:
		if (status) click(status);
		return 0;
	case sdevSaveSettings:
		return 0;
	case sdevShowBalloonHelp:
		if (status) help(status);
		return 0;
	}
	return 0;
}
