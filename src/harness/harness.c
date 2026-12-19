/* os9lives -- ethernet harness (Mac OS 9 side)
 *
 * The one thing the user starts on the Mac. It sits in Startup Items, shows its
 * IP address in a window, and does what harnessctl asks over the built-in
 * Ethernet: takes files, installs and removes them, restarts the machine,
 * replaces itself, starts the card a stage at a time while sending the driver's
 * log as it is written, and reports on the driver. See protocol.h for the wire
 * format.
 *
 * It is an ordinary cooperative application and has to behave like one: every
 * pass of the main loop goes through WaitNextEvent. An earlier version sat in a
 * blocking receive, which starved the Finder -- including when the Finder was
 * trying to restart the Mac.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <AppleEvents.h>
#include <CodeFragments.h>
#include <Devices.h>
#include <Events.h>
#include <Files.h>
#include <Folders.h>
#include <Gestalt.h>
#include <LowMem.h>
#include <Fonts.h>
#include <MacWindows.h>
#include <Multiprocessing.h>
#include <MachineExceptions.h>
#include <Menus.h>
#include <MixedMode.h>
#include <NameRegistry.h>
#include <PCI.h>
#include <Video.h>
#include <Patches.h>
#include <Power.h>
#include <Timer.h>
#include <CursorDevices.h>
#include "../common/nvfix.h"
#include "../bcm/dhcp.h"
#include "../bcm/wificfg.h"
#include <OSUtils.h>
#include <OpenTransport.h>
#include <OpenTptInternet.h>
#include <OpenTptLinks.h>
#include <NetworkSetup.h>
#include <USB.h>
#include <stddef.h>
#include <Processes.h>
#include <Quickdraw.h>
#include <ShutDown.h>
#include <Sound.h>
#include "../btmic/btmic.h"
#include <SpeechSynthesis.h>
#include <CommResources.h>
#include <CRMSerialDevices.h>
#include <Serial.h>
#include <ToolUtils.h>

#include "../common/ringread.h"
#include "../ndrv/log.h"
#include "../bcm/bcmctl.h"
#include "protocol.h"

static Boolean gDisplayOff;
static OSErr displayPower(Boolean on);
/* "keys": the key events the harness got while in front, for testing
 * keyboards from afar (what a person would have typed into it). */
static char gKeyRec[512];
static unsigned gKeyRecLen;
static void displaySetSticky(Boolean on);
static unsigned long gDispQuietSince;

static const char kBuild[] = __DATE__ " " __TIME__;

static Boolean gQuit;
static unsigned long gRestartAt;     /* TickCount to act at; 0 = not asked */
static Boolean gRestartAsked;
static int gRestartPhase;          /* see restartStep and onQuit */
static unsigned long gCrashAt;       /* TickCount to crash at; 0 = not asked */
static uint8_t gCrashHow;

/* ------------------------------------------------------------- window --- */

static WindowPtr gWindow;
static char gIpText[40] = "waiting for the network...";
static char gLast[120] = "nothing yet";
static unsigned long gRequests;

/* Start-up: see doStart. */
static char gDied[16];          /* stage named by a flag left from the last boot */
static char gLastStart[80];
static char gDiedTail[1600];    /* the end of the start log, from the last boot */
static void startLogReadTail(void);
static Boolean gAwake;
/* False: the harness stops telling the Power Manager the Mac is in use, so
 * Energy Saver's idle sleep can happen ('power stay off'). Not kept
 * across restarts, so a restart always brings the safe default back. */
static Boolean gStayAwake = true;

static const char *stageName(unsigned st) {
	static const char *const n[] = { "none", "hwtest", "chip", "core", "frames" };
	return st <= kBcmStageCount ? n[st] : "?";
}


static void drawLine(short y, const char *label, const char *text) {
	Str255 s;
	size_t n;

	MoveTo(14, y);
	n = strlen(label);
	s[0] = (unsigned char)n; memcpy(s + 1, label, n);
	DrawString(s);
	MoveTo(110, y);
	n = strlen(text);
	if (n > 250) n = 250;
	s[0] = (unsigned char)n; memcpy(s + 1, text, n);
	DrawString(s);
}

static void drawWindow(void) {
	char t[64];

	SetPort((GrafPtr)gWindow);
	EraseRect(&gWindow->portRect);
	TextFont(kFontIDGeneva);
	TextSize(18); TextFace(bold);
	drawLine(32, "IP address", "");
	MoveTo(130, 32);
	{
		Str255 s;
		s[0] = (unsigned char)strlen(gIpText);
		memcpy(s + 1, gIpText, s[0]);
		DrawString(s);
	}
	TextSize(10); TextFace(normal);
	sprintf(t, "UDP port %d", kHarnessPort);
	drawLine(56, "Listening", t);
	sprintf(t, "%lu", gRequests);
	drawLine(72, "Requests", t);
	drawLine(88, "Last", gLast);
	drawLine(104, "Build", kBuild);
	drawLine(126, "", "Leave this running. Everything else happens over Ethernet.");
}

static void note(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(gLast, sizeof(gLast), fmt, ap);
	va_end(ap);
	if (gWindow) drawWindow();
}

/* ------------------------------------------------------------- answers --- */

static EndpointRef gEp = kOTInvalidEndpointRef;
static InetAddress gFrom;
/* The second way in: raw Ethernet frames, EtherType kHarnessEtherType, on the
 * built-in port. Open Transport lets this run beside TCP/IP whatever port
 * TCP/IP is using, so the harness stays reachable while TCP/IP is on WiFi.
 * Each answer goes back the way its request came. */
static EndpointRef  gEnet = kOTInvalidEndpointRef;
static int          gFromEnet;          /* the request came in by Ethernet */
static T8022Address gFromHw;

/* Send one packet to whoever sent the request being handled (or, for the
 * log stream, to the peer saved with it). */
static void sendTo(int enet, InetAddress *in, T8022Address *hw,
                   UInt8 *buf, UInt32 len) {
	TUnitData ud;
	memset(&ud, 0, sizeof(ud));
	ud.udata.buf = buf;
	ud.udata.len = len;
	if (enet) {
		if (gEnet == kOTInvalidEndpointRef) return;
		hw->fSAP = kHarnessEtherType;
		ud.addr.buf = (UInt8 *)hw;
		ud.addr.len = k8022BasicAddressLength;
		(void)OTSndUData(gEnet, &ud);
	} else {
		if (gEp == kOTInvalidEndpointRef) return;
		ud.addr.buf = (UInt8 *)in;
		ud.addr.len = sizeof(*in);
		(void)OTSndUData(gEp, &ud);
	}
}

static struct {
	InetAddress from;
	int      enet;              /* and if by Ethernet, from whom */
	UInt8    hw[6];
	uint32_t seq, tag;
	int      have;
} gDone;                    /* the request gText and gStatus answer */

static char     gText[49152];
static uint32_t gTextLen;
static uint32_t gStatus;

static void say(const char *fmt, ...) {
	va_list ap;
	int n;
	uint32_t room = (uint32_t)sizeof(gText) - gTextLen;

	if (room < 2) return;
	va_start(ap, fmt);
	n = vsnprintf(gText + gTextLen, room, fmt, ap);
	va_end(ap);
	if (n > 0) gTextLen += (uint32_t)n < room ? (uint32_t)n : room - 1;
}

static void failed(const char *what, long err) {
	gStatus = kHarnErr;
	if (err != 0) say("%s (error %ld)\n", what, err);
	else          say("%s\n", what);
}

static void answer(uint32_t seq, uint32_t offset) {
	uint8_t p[kHarnessMaxPacket];
	uint32_t n;

	if (offset > gTextLen) offset = gTextLen;
	n = gTextLen - offset;
	if (n > kHarnessChunk) n = kHarnessChunk;

	HarnPut32(p, gStatus);
	HarnPut32(p + 4, seq);
	HarnPut32(p + 8, n + 4);
	HarnPut32(p + 12, gTextLen);
	memcpy(p + 16, gText + offset, n);

	sendTo(gFromEnet, &gFrom, &gFromHw, p, 16 + n);
}

/* --------------------------------------------------------------- files --- */

static const unsigned char kStaging[] = "\pos9lives-staging";
static const unsigned char kTemp[]    = "\pos9lives-temp";
#define kOldPrefix "os9lives-old-"

static short    gFile;
static Boolean  gFileOpen;
static uint32_t gFileSize;

/* Everything transient lives in Preferences. The application's own directory is
 * Startup Items, where the Finder would try to open it at the next boot. */
static OSErr prefsFolder(short *v, long *d) {
	return FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, v, d);
}

static OSErr stagingSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = prefsFolder(&v, &d);
	if (err != noErr) return err;
	return FSMakeFSSpec(v, d, kStaging, spec);
}

static void closeFile(void) {
	if (gFileOpen) FSClose(gFile);
	gFileOpen = false;
}

static void doBegin(const uint8_t *p, uint32_t n) {
	FSSpec spec;
	OSErr err;

	if (n < 4) { failed("bad request", 0); return; }
	closeFile();
	err = stagingSpec(&spec);
	if (err == fnfErr) err = FSpCreate(&spec, 'os9l', 'BINA', smSystemScript);
	if (err == noErr)  err = FSpOpenDF(&spec, fsRdWrPerm, &gFile);
	if (err != noErr) { failed("cannot create the staging file", err); return; }
	gFileOpen = true;
	gFileSize = HarnGet32(p);
	/* Claim the space now: a full disk is better found before than after. */
	err = SetEOF(gFile, (long)gFileSize);
	if (err != noErr) { closeFile(); failed("not enough disk space", err); return; }
	note("receiving %lu bytes", (unsigned long)gFileSize);
}

static void doData(const uint8_t *p, uint32_t n) {
	uint32_t off;
	long count;
	OSErr err;

	if (!gFileOpen || n < 4) { failed("no transfer in progress", 0); return; }
	off = HarnGet32(p);
	count = (long)(n - 4);
	if (off > gFileSize || (uint32_t)count > gFileSize - off) {
		failed("data beyond the end of the file", 0);
		return;
	}
	err = SetFPos(gFile, fsFromStart, (long)off);
	if (err == noErr) err = FSWrite(gFile, &count, p + 4);
	if (err != noErr) failed("write failed", err);
}

/* Let the rest of the Mac run during a long check or copy: without this the
 * whole machine freezes for as long as a big file takes, which for a CD image
 * is minutes. No events are taken, so nothing meant for us is lost. */
static long gMinStack = 0x7FFFFFFF;  /* least StackSpace() seen, for ping */
static unsigned long gInstalls;      /* installs completed since launch */

static void yieldNow(void) {
	static UInt32 last;
	EventRecord ev;
	long s = StackSpace();
	if (s < gMinStack) gMinStack = s;
	if (TickCount() - last < 6) return;
	(void)WaitNextEvent(0, &ev, 0, NULL);
	last = TickCount();
}

static uint8_t gIoBuf[65536];

static OSErr crcRange(short ref, long off, uint32_t n, uint32_t *crc) {
	uint8_t *b = gIoBuf;
	const long cap = sizeof(gIoBuf);
	OSErr err = SetFPos(ref, fsFromStart, off);
	*crc = 0;
	while (err == noErr && n > 0) {
		long want = n > (uint32_t)cap ? cap : (long)n, got = want;
		err = FSRead(ref, &got, b);
		if (got != want) return err != noErr ? err : eofErr;
		*crc = HarnCrc(*crc, b, (uint32_t)got);
		n -= (uint32_t)got;
		yieldNow();
	}
	return err;
}

static void doEnd(const uint8_t *p, uint32_t n) {
	uint32_t crc = 0;
	OSErr err;

	if (!gFileOpen || n < 8) { failed("no transfer in progress", 0); return; }
	err = crcRange(gFile, 0, gFileSize, &crc);
	closeFile();
	if (err != noErr) { failed("cannot read the file back", err); return; }
	if (HarnGet32(p) != gFileSize || HarnGet32(p + 4) != crc) {
		failed("checksum mismatch: the file arrived damaged", 0);
		return;
	}
	say("received %lu bytes, checksum good\n", (unsigned long)gFileSize);
}

static OSErr copyRange(short from, long off, uint32_t n, short to) {
	uint8_t *b = gIoBuf;
	const long cap = sizeof(gIoBuf);
	OSErr err = SetFPos(from, fsFromStart, off);
	while (err == noErr && n > 0) {
		long want = n > (uint32_t)cap ? cap : (long)n, got = want;
		err = FSRead(from, &got, b);
		if (got != want) return err != noErr ? err : eofErr;
		err = FSWrite(to, &got, b);
		if (err == noErr && got != want) err = dskFulErr;
		n -= (uint32_t)want;
		yieldNow();
	}
	return err;
}

/* Write one fork and read it back. */
static OSErr putFork(const FSSpec *spec, int rsrc, short from, long off,
                     uint32_t n) {
	short to;
	long eof = -1;
	uint32_t a = 0, b = 1;
	OSErr err = rsrc ? FSpOpenRF(spec, fsRdWrPerm, &to)
	                 : FSpOpenDF(spec, fsRdWrPerm, &to);
	if (err != noErr) return err;
	err = copyRange(from, off, n, to);
	if (err == noErr) err = GetEOF(to, &eof);
	if (err == noErr && (uint32_t)eof != n) err = ioErr;
	if (err == noErr) err = crcRange(from, off, n, &a);
	if (err == noErr) err = crcRange(to, 0, n, &b);
	if (err == noErr && a != b) err = ioErr;
	{
		OSErr cerr = FSClose(to);
		if (err == noErr) err = cerr;
	}
	return err;
}

/* Move a file that is in use out of the way. A running application and a loaded
 * driver cannot be deleted but can be renamed and moved; left where it was, an
 * old copy of this program would start up alongside the new one. */
static OSErr setAside(FSSpec *spec) {
	short v; long d;
	Str255 name;
	FSSpec dir, moved;
	char t[32];
	OSErr err;

	sprintf(t, kOldPrefix "%lu", (unsigned long)(TickCount() % 100000000UL));
	name[0] = (unsigned char)strlen(t);
	memcpy(name + 1, t, name[0]);

	err = prefsFolder(&v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, "\p", &dir);
	if (err == noErr) err = FSpRename(spec, name);
	if (err != noErr) return err;
	(void)FSMakeFSSpec(spec->vRefNum, spec->parID, name, &moved);
	err = FSpCatMove(&moved, &dir);
	if (err != noErr) (void)FSpRename(&moved, spec->name);
	return err;
}

static void deleteOldCopies(void) {
	short v; long d; short i;
	CInfoPBRec pb;
	Str255 name;

	if (prefsFolder(&v, &d) != noErr) return;
	for (i = 1; ; ) {
		memset(&pb, 0, sizeof(pb));
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = v;
		pb.hFileInfo.ioDirID = d;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) return;
		if (!(pb.hFileInfo.ioFlAttrib & ioDirMask) &&
		    name[0] > strlen(kOldPrefix) &&
		    memcmp(name + 1, kOldPrefix, strlen(kOldPrefix)) == 0 &&
		    HDelete(v, d, name) == noErr)
			continue;                     /* the next file now has this index */
		i++;
	}
}

/* Where 'INST' and 'RMOV' put things. MacsBug Preferences is created if
 * missing; the others always exist. */
static OSErr targetFolder(uint8_t where, short *v, long *d, const char **name) {
	OSErr err;
	switch (where) {
	case 'E': *name = "Extensions";
	          return FindFolder(kOnSystemDisk, kExtensionFolderType, kCreateFolder, v, d);
	case 'S': *name = "Startup Items";
	          return FindFolder(kOnSystemDisk, kStartupFolderType, kCreateFolder, v, d);
	case 'C': *name = "Control Panels";
	          return FindFolder(kOnSystemDisk, kControlPanelFolderType, kDontCreateFolder, v, d);
	case 'Y': *name = "the System Folder";
	          return FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, v, d);
	case 'M': {
		static const unsigned char kMxbg[] = "\pMacsBug Preferences";
		CInfoPBRec pb;
		long sub;
		*name = "MacsBug Preferences";
		err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, v, d);
		if (err != noErr) return err;
		memset(&pb, 0, sizeof(pb));
		pb.dirInfo.ioNamePtr = (StringPtr)kMxbg;
		pb.dirInfo.ioVRefNum = *v;
		pb.dirInfo.ioDrDirID = *d;
		err = PBGetCatInfoSync(&pb);
		if (err == noErr && (pb.dirInfo.ioFlAttrib & ioDirMask)) {
			*d = pb.dirInfo.ioDrDirID;
			return noErr;
		}
		err = DirCreate(*v, *d, kMxbg, &sub);
		if (err == noErr) *d = sub;
		return err;
	}
	case 'T': *name = "Control Strip Modules";
	          return FindFolder(kOnSystemDisk, kControlStripModulesFolderType, kDontCreateFolder, v, d);
	default:  *name = "?";
	          return paramErr;
	}
}

/* A folder named by a path from a volume, "Music:Installers:Logic": the volume
 * must exist, any folder after it that doesn't is created. */
static OSErr pathFolder(const uint8_t *p, uint32_t n, short *v, long *d) {
	HParamBlockRec vp;
	CInfoPBRec pb;
	Str255 name;
	uint32_t i = 0, j;
	OSErr err;

	while (n > 0 && p[n - 1] == ':') n--;
	for (j = 0; j < n && p[j] != ':'; j++) ;
	if (j == 0 || j > 27) return bdNamErr;
	name[0] = (unsigned char)(j + 1);
	memcpy(name + 1, p, j);
	name[j + 1] = ':';
	memset(&vp, 0, sizeof(vp));
	vp.volumeParam.ioNamePtr = name;
	vp.volumeParam.ioVolIndex = -1;           /* by name */
	err = PBHGetVInfoSync(&vp);
	if (err != noErr) return err;
	*v = vp.volumeParam.ioVRefNum;
	*d = fsRtDirID;
	for (i = j + 1; i < n; i = j + 1) {
		long sub;
		for (j = i; j < n && p[j] != ':'; j++) ;
		if (j == i || j - i > 31) return bdNamErr;
		name[0] = (unsigned char)(j - i);
		memcpy(name + 1, p + i, j - i);
		memset(&pb, 0, sizeof(pb));
		pb.dirInfo.ioNamePtr = name;
		pb.dirInfo.ioVRefNum = *v;
		pb.dirInfo.ioDrDirID = *d;
		err = PBGetCatInfoSync(&pb);
		if (err == noErr) {
			if (!(pb.dirInfo.ioFlAttrib & ioDirMask)) return dirNFErr;
			*d = pb.dirInfo.ioDrDirID;
			continue;
		}
		if (err != fnfErr) return err;
		err = DirCreate(*v, *d, name, &sub);
		if (err != noErr) return err;
		*d = sub;
	}
	return noErr;
}

static void doInstall(const uint8_t *p, uint32_t n) {
	FSSpec src, tmp, dst;
	short ref, v; long d, size = 0, count = 128;
	uint8_t h[128];
	uint32_t dataLen, rsrcLen, rsrcOff;
	OSType type, creator;
	Str63 name;
	char cname[64];
	OSErr err;
	uint8_t where = n > 0 ? p[0] : 'E';
	const char *folder;

	closeFile();
	err = stagingSpec(&src);
	if (err == noErr) err = FSpOpenDF(&src, fsRdPerm, &ref);
	if (err != noErr) { failed("nothing has been sent", err); return; }

	err = GetEOF(ref, &size);
	if (err == noErr) err = FSRead(ref, &count, h);
	dataLen = HarnGet32(h + 83);
	rsrcLen = HarnGet32(h + 87);
	rsrcOff = 128 + ((dataLen + 127) & ~127UL);
	if (err != noErr || h[0] != 0 || h[1] < 1 || h[1] > 31 ||
	    dataLen > (uint32_t)size || rsrcLen > (uint32_t)size ||
	    rsrcOff + rsrcLen > (uint32_t)size) {
		FSClose(ref);
		failed("not a complete MacBinary file", err);
		return;
	}
	memcpy(name, h + 1, (size_t)h[1] + 1);
	memcpy(cname, name + 1, name[0]); cname[name[0]] = 0;
	type = HarnGet32(h + 65);
	creator = HarnGet32(h + 69);

	if (where == 'P') {
		static char pathText[64];
		uint32_t k = n - 1 > sizeof(pathText) - 1 ? sizeof(pathText) - 1 : n - 1;
		memcpy(pathText, p + 1, k); pathText[k] = 0;
		folder = pathText;
		err = pathFolder(p + 1, n - 1, &v, &d);
	} else {
		err = targetFolder(where, &v, &d, &folder);
	}
	if (err != noErr) { FSClose(ref); failed("no such folder", err); return; }

	/* Build it complete under another name and check it, so that a failure at
	 * any point leaves the working copy where it was. */
	if (FSMakeFSSpec(v, d, kTemp, &tmp) == noErr) (void)FSpDelete(&tmp);
	err = FSpCreate(&tmp, creator, type, smSystemScript);
	if (err == noErr) err = putFork(&tmp, 0, ref, 128, dataLen);
	if (err == noErr && rsrcLen > 0)
		err = putFork(&tmp, 1, ref, (long)rsrcOff, rsrcLen);
	FSClose(ref);
	if (err != noErr) {
		(void)FSpDelete(&tmp);
		failed("writing the new copy failed; the old one is untouched", err);
		return;
	}

	if (FSMakeFSSpec(v, d, name, &dst) == noErr) {
		err = FSpDelete(&dst);
		if (err != noErr) err = setAside(&dst);
		if (err != noErr) {
			(void)FSpDelete(&tmp);
			failed("cannot replace the old copy", err);
			return;
		}
	}
	err = FSpRename(&tmp, name);
	if (err != noErr) { failed("cannot rename the new copy", err); return; }
	{
		/* The Finder flags MacBinary carries: hasBundle above all, without
		 * which an application shows the generic icon and not its own. The
		 * ones that describe a particular desktop (inited, on desk) are left
		 * for this Finder to set. */
		FInfo fi;
		if (FSMakeFSSpec(v, d, name, &dst) == noErr && FSpGetFInfo(&dst, &fi) == noErr) {
			UInt16 f = (UInt16)(h[73] << 8 | h[101]);
			fi.fdFlags = (UInt16)(f & ~(kHasBeenInited | kIsOnDesk | kIsShared));
			(void)FSpSetFInfo(&dst, &fi);
		}
	}
	(void)FlushVol(NULL, v);
	(void)FSpDelete(&src);

	gInstalls++;
	say("installed \"%s\" in %s: %lu + %lu bytes, read back and checked\n", cname,
	    folder,
	    (unsigned long)dataLen, (unsigned long)rsrcLen);
	note("installed %s", cname);
}

/* ------------------------------------------------------------- restart --- */

/* Ask the Finder, which closes everything and flushes the disk. Only if that
 * gets nowhere, do it directly. */
/* Silent restarts: the startup chime plays at the speaker volume in
 * parameter RAM (byte 8, low three bits). Just before the harness restarts
 * the Mac it saves that byte and zeroes the volume bits; once it is running
 * again it writes the byte back. The byte waits in a file in Preferences.
 * Restarts from the Special menu still chime. */
static const unsigned char kVolFile[] = "\pos9lives-volume";
static OSErr xpram(int write, uint8_t addr, uint16_t count, uint8_t *buf);


/* An older harness left the speaker volume in a file before restarting, to
 * put back afterwards. Now that Mac OS's NVRAM saves stick, putting it back
 * could bring the startup chime back, so the file is only removed. */
static void restoreVolume(void) {
	short v; long d;
	FSSpec spec;
	if (prefsFolder(&v, &d) == noErr && FSMakeFSSpec(v, d, kVolFile, &spec) == noErr)
		(void)FSpDelete(&spec);
}

/* Restarting through the Finder alone left the Mac at the desktop with no
 * harness (2026-12-16, twice): the Finder quits every application, the
 * harness first, and when another one then holds the restart up, it is
 * cancelled, with nothing left to try again. So: the disks flushed, every
 * other application asked to quit and given 20 s, and only then the Finder
 * asked (nothing is left to hold it up); if the Mac is still running 30 s
 * later, the Shutdown Manager directly. */
static int quitOthers(Boolean ask) {
	ProcessSerialNumber psn = { 0, kNoProcess }, me;
	ProcessInfoRec info;
	Str255 name;
	int left = 0;
	(void)GetCurrentProcess(&me);
	while (GetNextProcess(&psn) == noErr) {
		Boolean same = false;
		memset(&info, 0, sizeof(info));
		info.processInfoLength = sizeof(info);
		info.processName = name;
		if (GetProcessInformation(&psn, &info) != noErr) continue;
		if (SameProcess(&psn, &me, &same) == noErr && same) continue;
		if (info.processType != 'APPL' || info.processSignature == 'MACS') continue;
		left++;
		if (ask) {
			AEDesc target;
			AppleEvent ev, reply;
			if (AECreateDesc(typeProcessSerialNumber, (Ptr)&psn, sizeof(psn), &target) == noErr) {
				if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target,
				                       kAutoGenerateReturnID, kAnyTransactionID, &ev) == noErr) {
					(void)AESend(&ev, &reply, kAENoReply, kAENormalPriority,
					             kAEDefaultTimeout, NULL, NULL);
					AEDisposeDesc(&ev);
				}
				AEDisposeDesc(&target);
			}
			note("restart: asked %.*s to quit", name[0], (char *)name + 1);
		}
	}
	return left;
}

static unsigned long gRestartQuitBy;
static int gChimeByte = -1;           /* PRAM byte 8 when the restart was asked */

static void restartStep(void) {
	if (gRestartAt == 0 || (long)(TickCount() - gRestartAt) < 0) return;

	if (!gRestartAsked) {                 /* phase 0: everyone else quits */
		gRestartAsked = true;
		gRestartPhase = 1;
		note("restarting");
		{	/* the chime as it is now: Startup Chime Volume writes byte 8 again
			 * when it quits, and must not turn the chime back on */
			uint8_t b;
			if (xpram(0, 8, 1, &b) == noErr) gChimeByte = b;
		}
		(void)FlushVol(NULL, 0);
		(void)quitOthers(true);
		gRestartQuitBy = TickCount() + 20 * 60;
		gRestartAt = TickCount() + 30;
		return;
	}
	if (gRestartPhase == 1) {             /* wait for them, at most 20 s */
		int left = quitOthers(false);
		if (left > 0 && (long)(TickCount() - gRestartQuitBy) < 0) { gRestartAt = TickCount() + 30; return; }
		if (left > 0) note("restart: %d application(s) did not quit", left);
		gRestartPhase = 2;
	}
	if (gRestartPhase == 2) {             /* the Finder, as Special > Restart */
		OSType finder = 'MACS';
		AEDesc target;
		AppleEvent ev, reply;
		OSErr err;
		gRestartPhase = 3;
		gRestartAt = TickCount() + 30 * 60;
		err = AECreateDesc(typeApplSignature, (Ptr)&finder, sizeof(finder), &target);
		if (err == noErr) {
			err = AECreateAppleEvent('FNDR', 'rest', &target,
			                         kAutoGenerateReturnID, kAnyTransactionID, &ev);
			AEDisposeDesc(&target);
		}
		if (err == noErr) {
			err = AESend(&ev, &reply, kAENoReply | kAECanInteract,
			             kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
			AEDisposeDesc(&ev);
		}
		if (err != noErr) gRestartAt = TickCount();
		return;
	}
	(void)FlushVol(NULL, 0);              /* still here: directly */
	if (gChimeByte >= 0) {
		uint8_t b, want = (uint8_t)gChimeByte;
		if (xpram(0, 8, 1, &b) == noErr && b != want) (void)xpram(1, 8, 1, &want);
	}
	ShutDwnStart();
}

/* -------------------------------------------------------------- driver --- */

static short   gDriver;
static Boolean gDriverOpen;

static Boolean openDriver(void) {
	if (!gDriverOpen)
		gDriverOpen = OpenDriver("\p.BCM43xx", &gDriver) == noErr;
	return gDriverOpen;
}

static OSErr driverCall(int status, short code, void *param) {
	CntrlParam pb;
	memset(&pb, 0, sizeof(pb));
	pb.ioCRefNum = gDriver;
	pb.csCode = code;
	*(void **)pb.csParam = param;
	return status ? PBStatusSync((ParmBlkPtr)&pb) : PBControlSync((ParmBlkPtr)&pb);
}

static void refreshIp(void) {
	static unsigned long next;
	InetInterfaceInfo info;
	char t[40];

	if ((long)(TickCount() - next) < 0) return;
	next = TickCount() + 120;
	if (OTInetGetInterfaceInfo(&info, kDefaultInetInterface) == noErr &&
	    info.fAddress != 0)
		sprintf(t, "%lu.%lu.%lu.%lu", (unsigned long)(info.fAddress >> 24) & 255,
		        (unsigned long)(info.fAddress >> 16) & 255,
		        (unsigned long)(info.fAddress >> 8) & 255,
		        (unsigned long)info.fAddress & 255);
	else
		strcpy(t, "waiting for the network...");
	if (strcmp(t, gIpText) != 0) {
		/* TCP/IP moved (another port, or a new lease). A UDP endpoint bound
		 * before the move stops answering, so close it; the main loop opens a
		 * fresh one within three seconds. Not on the first reading. */
		if (gIpText[0] != 0 && gEp != kOTInvalidEndpointRef) {
			OTCloseProvider(gEp);
			gEp = kOTInvalidEndpointRef;
		}
		strcpy(gIpText, t);
		drawWindow();
	}
}

/* Different every time this program starts, so that "it came back" is a fact
 * rather than an inference from uptime -- which, just after a boot, can be
 * higher in the new session than it was in the old one. */
static unsigned long gSession;

/* Every file open anywhere on the Mac, by walking the FCBs the documented way.
 * A leak of fork refnums (ours or anyone's) shows up as this number climbing. */
static long countOpenFiles(void) {
	FCBPBRec pb;
	Str63 name;
	long n = 0;
	for (;;) {
		memset(&pb, 0, sizeof(pb));
		pb.ioNamePtr = name;
		pb.ioVRefNum = 0;                 /* every volume */
		pb.ioFCBIndx = (short)(n + 1);
		if (PBGetFCBInfoSync((FCBPBPtr)&pb) != noErr) break;
		if (++n > 30000) break;
	}
	return n;
}

static void doPing(void) {
	long powr = 0;
	if (gSession == 0) {
		unsigned long now = 0;
		GetDateTime(&now);
		gSession = (now ^ (TickCount() << 16)) | 1;
	}
	say("os9lives-harness version %d\nbuild: %s\nuptime: %lu\nip: %s\nsession: %lu\n"
	    "free: app %ld, system heap %ld, temporary %ld\n",
	    kHarnessVersion, kBuild, (unsigned long)(TickCount() / 60), gIpText,
	    gSession, (long)FreeMem(), (long)FreeMemSys(), (long)TempFreeMem());
	/* FreeMem is the free space in the application zone as it stands; main
	 * now calls MaxApplZone, so that is the whole partition less what is used. */
	say("heap: largest block %ld, stack now %ld, least stack %ld\n",
	    (long)MaxBlock(), (long)StackSpace(),
	    gMinStack == 0x7FFFFFFF ? -1L : gMinStack);
	say("files: open %ld, installs %lu, staging open %d\n",
	    countOpenFiles(), gInstalls, (int)gFileOpen);
	say("raw ethernet: %s (EtherType %04x)%s\n",
	    gEnet != kOTInvalidEndpointRef ? "open" : "not open",
	    (unsigned)kHarnessEtherType, gFromEnet ? ", this request came that way" : "");
	say("power manager: %s\n", Gestalt(gestaltPowerMgrAttr, &powr) == noErr
	    ? "present" : "absent");
}

static void doStatus(void) {
	static const char *const kState[] = { "idle", "scanning", "authenticating",
	                                      "associating", "associated" };
	BcmStsState st;
	OSErr err;
	char ssid[33];

	doPing();
	if (gDied[0]) {
		say("previous start: DIED during stage %s (found at launch)\n", gDied);
		if (gDiedTail[0])
			say("its last log lines, saved to disk as they were written:\n%s%s",
			    gDiedTail, gDiedTail[strlen(gDiedTail) - 1] == '\n' ? "" : "\n");
	}
	if (gLastStart[0]) say("last start: %s\n", gLastStart);
	say("sleep: %s\n", !gStayAwake ? "idle sleep allowed ('power stay off')"
	                  : gAwake ? "prevented by the harness"
	                           : "NOT prevented (no Power Manager); set Energy Saver to Never");
	{
		/* MacsBug's crash log, if a crash has written one: see docs/08. */
		short v, ref; long d, eof = 0;
		FSSpec spec;
		if (FindFolder(kOnSystemDisk, kDesktopFolderType, kDontCreateFolder, &v, &d) == noErr &&
		    FSMakeFSSpec(v, d, "\pStdLog", &spec) == noErr &&
		    FSpOpenDF(&spec, fsRdPerm, &ref) == noErr) {
			(void)GetEOF(ref, &eof);
			FSClose(ref);
			say("crash log: %ld bytes (fetch \"Desktop Folder:StdLog\")\n", eof);
		}
	}
	if (!openDriver()) { say("driver: NOT LOADED\n"); return; }
	{
		BcmStsStage sg;
		memset(&sg, 0, sizeof(sg));
		if (driverCall(1, kBcmStsGetStage, &sg) == noErr) {
			if (sg.done == 0) say("card: not started\n");
			else say("card: started through %s\n", stageName(sg.done));
			if (sg.failed) say("card: stage %s FAILED\n", stageName(sg.failed));
		}
	}
	memset(&st, 0, sizeof(st));
	err = driverCall(1, kBcmStsGetState, &st);
	if (err != noErr) { say("driver: loaded, status failed (%d)\n", (int)err); return; }
	say("driver: loaded\nwifi: %s\nlink: %s\npassphrase: %s\nnetworks: %lu\n",
	    st.mlmeState < 5 ? kState[st.mlmeState] : "?", st.linkUp ? "up" : "down",
	    st.havePmk ? "set" : "none", (unsigned long)st.bssCount);
	if (st.mlmeState == 4) {
		if (st.ssidLen > 32) st.ssidLen = 32;
		memcpy(ssid, st.ssid, st.ssidLen); ssid[st.ssidLen] = 0;
		say("ssid: %s\nchannel: %u\nrate: %u.%u Mbit/s\nsignal: %d dBm\n", ssid,
		    (unsigned)st.channel, (unsigned)st.txRate / 2,
		    (st.txRate & 1) ? 5 : 0, (int)st.rssi);
	}
}

static void logLine(void *ctx, const char *line, uint32_t n) {
	(void)ctx;
	say("%.*s\n", (int)n, line);
}

/* The driver publishes addresses on its Name Registry node: the log ring, and
 * the start-up entry point. */
static void *findProp(const char *name) {
	void *value = NULL;
	RegEntryID e;
	RegEntryIter it;
	Boolean done = false;

	if (RegistryEntryIterateCreate(&it) != noErr) return NULL;
	while (RegistryEntryIterate(&it, kRegIterContinue, &e, &done) == noErr &&
	       !done) {
		RegPropertyValueSize size = sizeof(value);
		if (RegistryPropertyGet(&e, name, &value, &size) == noErr &&
		    value != NULL) break;
		value = NULL;
	}
	RegistryEntryIterateDispose(&it);
	return value;
}

static LogRing *findRing(void) { return (LogRing *)findProp(kLogProperty); }

static void doLog(const uint8_t *p, uint32_t n) {
	static RingReader rr;
	static int have;

	if (!have) {
		LogRing *ring = findRing();
		if (ring == NULL) { failed("no driver log: the driver is not loaded", 0); return; }
		RingReaderInit(&rr, ring);
		have = 1;
	}
	if (n > 0 && p[0] == 'A') RingReaderInit(&rr, rr.ring);
	if (!RingReaderValid(&rr)) { have = 0; failed("the driver log is not valid", 0); return; }
	RingReaderDrain(&rr, logLine, NULL);
	RingReaderFlush(&rr, logLine, NULL);
}

/* Needs no driver: this is how we learn which AirPort card is fitted. */
static void doCards(void) {
	RegEntryID e;
	RegEntryIter it;
	Boolean done = false;
	int n = 0;

	if (RegistryEntryIterateCreate(&it) != noErr) {
		failed("cannot search the Name Registry", 0);
		return;
	}
	while (RegistryEntryIterate(&it, kRegIterContinue, &e, &done) == noErr && !done) {
		UInt32 ven = 0, dev = 0, cls = 0, rev = 0;
		char name[64];
		RegPropertyValueSize size = sizeof(ven);

		if (RegistryPropertyGet(&e, "vendor-id", &ven, &size) != noErr) continue;
		size = sizeof(dev); (void)RegistryPropertyGet(&e, "device-id", &dev, &size);
		size = sizeof(cls); (void)RegistryPropertyGet(&e, "class-code", &cls, &size);
		size = sizeof(rev); (void)RegistryPropertyGet(&e, "revision-id", &rev, &size);
		memset(name, 0, sizeof(name));
		size = sizeof(name) - 1;
		if (RegistryPropertyGet(&e, "name", name, &size) != noErr) strcpy(name, "?");
		say("%04lx:%04lx rev %02lx class %06lx  %s%s\n", (unsigned long)ven,
		    (unsigned long)dev, (unsigned long)rev, (unsigned long)cls, name,
		    ven == 0x14E4 ? "   <- Broadcom" : "");
		n++;
	}
	RegistryEntryIterateDispose(&it);
	say("%d devices\n", n);
}

static int scanAndList(BcmStsBssList *list) {
	BcmCtlScanReq req;
	BcmStsState st;
	EventRecord ev;
	unsigned long end = TickCount() + 10 * 60;
	OSErr err;

	memset(&req, 0, sizeof(req));
	err = driverCall(0, kBcmCtlScan, &req);
	if (err != noErr) { failed("the driver refused to scan", err); return 0; }
	do {
		(void)WaitNextEvent(0, &ev, 6, NULL);
		(void)driverCall(0, kBcmCtlPoll, NULL);
		if (driverCall(1, kBcmStsGetState, &st) != noErr) break;
	} while (st.mlmeState == 1 && (long)(TickCount() - end) < 0);
	if (st.mlmeState == 1) { failed("the scan never finished", 0); return 0; }

	memset(list, 0, sizeof(*list));
	err = driverCall(1, kBcmStsGetBssList, list);
	if (err != noErr) { failed("cannot read the scan results", err); return 0; }
	return 1;
}

static void join(const BcmStsBssEntry *e) {
	BcmCtlJoinReq req;
	OSErr err;

	if (!e->joinable) {
		failed("this driver cannot join that kind of network", 0);
		say("security: %s\n", e->security);
		return;
	}
	memcpy(req.bssid, e->bssid, 6);
	err = driverCall(0, kBcmCtlJoin, &req);
	if (err != noErr) failed("the driver refused to join", err);
	else say("joining on channel %u; watch \"status\"\n", (unsigned)e->channel);
}

/* ------------------------------------------------------ network setup --- */

/* TCP/IP's "Connect via" lives in the Network Setup database. The library
 * (fragment "CfgOpenTpt") is loaded at run time, not linked, so a Mac
 * without it still launches the harness. */
typedef OSStatus (*NsOpenDbFn)(CfgDatabaseRef *);
typedef OSStatus (*NsCloseDbFn)(CfgDatabaseRef *);
typedef OSStatus (*NsCurAreaFn)(CfgDatabaseRef, CfgAreaID *);
typedef OSStatus (*NsCountFn)(CfgDatabaseRef, CfgAreaID, CfgEntityClass,
                              CfgEntityType, ItemCount *);
typedef OSStatus (*NsListFn)(CfgDatabaseRef, CfgAreaID, CfgEntityClass,
                             CfgEntityType, ItemCount *, CfgEntityRef[],
                             CfgEntityInfo[]);
typedef OSStatus (*NsOpenPrefsFn)(CfgDatabaseRef, const CfgEntityRef *,
                                  Boolean, CfgEntityAccessID *);
typedef OSStatus (*NsClosePrefsFn)(CfgEntityAccessID);
typedef OSStatus (*NsGetPrefsFn)(CfgEntityAccessID, OSType, void *, ByteCount);
typedef OSStatus (*NsSizeFn)(CfgEntityAccessID, OSType, ByteCount *);
typedef OSStatus (*NsSetPrefsFn)(CfgEntityAccessID, OSType, const void *,
                                 ByteCount);
typedef OSStatus (*NsBeginFn)(CfgDatabaseRef, CfgAreaID, CfgAreaID *);
typedef OSStatus (*NsCommitFn)(CfgDatabaseRef, CfgAreaID, CfgAreaID);
typedef OSStatus (*NsAbortFn)(CfgDatabaseRef, CfgAreaID);
typedef OSStatus (*NsAreaFn)(CfgDatabaseRef, CfgAreaID);
typedef OSStatus (*NsTocCountFn)(CfgEntityAccessID, ItemCount *);
typedef OSStatus (*NsTocFn)(CfgEntityAccessID, ItemCount *, CfgPrefsHeader[]);

static struct {
	int loaded;
	NsOpenDbFn open; NsCloseDbFn close; NsCurAreaFn area;
	NsCountFn count; NsListFn list;
	NsOpenPrefsFn openP; NsClosePrefsFn closeP;
	NsGetPrefsFn get; NsSizeFn size; NsSetPrefsFn set;
	NsBeginFn begin; NsCommitFn commit; NsAbortFn abort;
	NsAreaFn openArea, closeArea;
	NsTocCountFn tocCount; NsTocFn toc;
} gNs;

static OSErr nsLoad(void) {
	CFragConnectionID conn;
	Ptr main;
	Str255 errName;
	OSErr err;
	static const struct { const char *name; size_t off; } syms[] = {
#define NS_SYM(n, f) { n, offsetof(__typeof__(gNs), f) }
		NS_SYM("OTCfgOpenDatabase", open),
		NS_SYM("OTCfgCloseDatabase", close),
		NS_SYM("OTCfgGetCurrentArea", area),
		NS_SYM("OTCfgGetEntitiesCount", count),
		NS_SYM("OTCfgGetEntitiesList", list),
		NS_SYM("OTCfgOpenPrefs", openP),
		NS_SYM("OTCfgClosePrefs", closeP),
		NS_SYM("OTCfgGetPrefs", get),
		NS_SYM("OTCfgGetPrefsSize", size),
		NS_SYM("OTCfgSetPrefs", set),
		NS_SYM("OTCfgBeginAreaModifications", begin),
		NS_SYM("OTCfgCommitAreaModifications", commit),
		NS_SYM("OTCfgAbortAreaModifications", abort),
		NS_SYM("OTCfgOpenArea", openArea),
		NS_SYM("OTCfgCloseArea", closeArea),
		NS_SYM("OTCfgGetPrefsTOCCount", tocCount),
		NS_SYM("OTCfgGetPrefsTOC", toc),
#undef NS_SYM
	};
	size_t i;

	if (gNs.loaded) return noErr;
	err = GetSharedLibrary((ConstStr63Param)"\pCfgOpenTpt", kPowerPCCFragArch, kReferenceCFrag,
	                       &conn, &main, errName);
	if (err != noErr) return err;
	for (i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
		Str255 s;
		Ptr addr;
		CFragSymbolClass cls;
		s[0] = (unsigned char)strlen(syms[i].name);
		memcpy(s + 1, syms[i].name, s[0]);
		err = FindSymbol(conn, s, &addr, &cls);
		if (err != noErr) return err;
		*(Ptr *)((char *)&gNs + syms[i].off) = addr;
	}
	gNs.loaded = 1;
	return noErr;
}

/* Find the TCP/IP entity of the active set. */
static OSStatus nsActiveOf(CfgDatabaseRef db, CfgAreaID area, OSType type,
                           CfgEntityRef *tcp, CfgEntityInfo *tcpInfo);
static OSStatus nsActiveTcp(CfgDatabaseRef db, CfgAreaID area,
                            CfgEntityRef *tcp, CfgEntityInfo *tcpInfo) {
	return nsActiveOf(db, area, kOTCfgTypeTCPv4, tcp, tcpInfo);
}

/* Find the active set's entity of this type: TCP/IP, AppleTalk. */
static OSStatus nsActiveOf(CfgDatabaseRef db, CfgAreaID area, OSType type,
                           CfgEntityRef *tcp, CfgEntityInfo *tcpInfo) {
	ItemCount n = 0, i, j;
	CfgEntityRef *refs;
	OSStatus err;
	int found = 0;

	err = gNs.count(db, area, kOTCfgClassSetOfSettings, kOTCfgTypeSetOfSettings, &n);
	if (err != noErr) return err;
	if (n == 0) return -1;
	refs = (CfgEntityRef *)NewPtrClear((Size)(n * sizeof(CfgEntityRef)));
	if (refs == NULL) return memFullErr;
	err = gNs.list(db, area, kOTCfgClassSetOfSettings, kOTCfgTypeSetOfSettings,
	               &n, refs, NULL);
	for (i = 0; err == noErr && i < n && !found; i++) {
		CfgEntityAccessID acc;
		CfgSetsStruct st;
		ByteCount sz = 0;
		CfgSetsVector *v;
		if (gNs.openP(db, &refs[i], false, &acc) != noErr) continue;
		if (gNs.get(acc, kOTCfgSetsStructPref, &st, sizeof(st)) == noErr &&
		    (st.fFlags & kOTCfgSetsFlagActiveMask) &&
		    gNs.size(acc, kOTCfgSetsVectorPref, &sz) == noErr && sz >= 4 &&
		    (v = (CfgSetsVector *)NewPtrClear((Size)sz)) != NULL) {
			if (gNs.get(acc, kOTCfgSetsVectorPref, v, sz) == noErr) {
				for (j = 0; j < v->fCount; j++) {
					CfgSetsElement *e = &v->fElements[j];
					if ((char *)(e + 1) > (char *)v + sz) break;
					if (e->fEntityInfo.fClass == kOTCfgClassNetworkConnection &&
					    e->fEntityInfo.fType == type) {
						*tcp = e->fEntityRef;
						tcp->fLoc = area;
						*tcpInfo = e->fEntityInfo;
						found = 1;
						break;
					}
				}
			}
			DisposePtr((Ptr)v);
		}
		gNs.closeP(acc);
	}
	DisposePtr((Ptr)refs);
	if (err != noErr) return err;
	return found ? noErr : -2;
}

/* A port or module name in the interfaces pref: Pascal or C string. */
static void nsName(char *out, const UInt8 *f, size_t cap) {
	size_t n;
	if (f[0] > 0 && f[0] < cap && f[1] >= ' ') {           /* Pascal */
		n = f[0];
		memcpy(out, f + 1, n);
	} else {
		for (n = 0; n < cap && f[n] != 0; n++) out[n] = (char)f[n];
	}
	out[n] = 0;
}

/* TCP/IP's active interfaces pref, read and optionally rewritten. With
 * newPath non-NULL the port and module are replaced in the same string format
 * the pref already uses. `what` names the step that failed. */
typedef struct {
	char  name[64];             /* the configuration's user-visible name */
	UInt8 method;               /* kOTCfgDHCPConfig etc. */
	char  path[40], module[40];
	UInt8 raw[72];
	UInt32 size;
} NsTcpInfo;

static OSStatus nsTcp(NsTcpInfo *out, const char *newPath, const char *newModule,
                      const char **what) {
	CfgDatabaseRef db = NULL;
	CfgAreaID area = 0, wArea = 0;
	CfgEntityRef tcp;
	CfgEntityInfo info;
	CfgEntityAccessID acc;
	UInt8 buf[512];
	ByteCount sz = 0;
	OSStatus err;
	UInt8 *part;

	*what = "Network Setup Library (CfgOpenTpt) not available";
	if ((err = nsLoad()) != noErr) return err;
	*what = "OTCfgOpenDatabase";
	if ((err = gNs.open(&db)) != noErr) return err;
	*what = "OTCfgGetCurrentArea";
	if ((err = gNs.area(db, &area)) != noErr) goto out;
	*what = "OTCfgOpenArea";
	if ((err = gNs.openArea(db, area)) != noErr) { area = 0; goto out; }
	*what = "no active TCP/IP configuration found";
	if ((err = nsActiveTcp(db, area, &tcp, &info)) != noErr) goto out;
	*what = "reading the TCP/IP interfaces pref";
	if ((err = gNs.openP(db, &tcp, false, &acc)) != noErr) goto out;
	err = gNs.size(acc, kOTCfgTCPInterfacesPref, &sz);
	if (err == noErr && (sz > sizeof(buf) || sz < 11 + 1 + 72)) err = -3;
	if (err == noErr) err = gNs.get(acc, kOTCfgTCPInterfacesPref, buf, sz);
	gNs.closeP(acc);
	if (err != noErr) goto out;
	part = buf + 11 + 1 + buf[11];              /* after the zone string */
	if (part + 72 > buf + sz) { err = -4; goto out; }

	memset(out, 0, sizeof(*out));
	memcpy(out->name, info.fName + 1, info.fName[0] < 63 ? info.fName[0] : 63);
	out->method = buf[2];
	nsName(out->path, part, 36);
	nsName(out->module, part + 36, 32);
	memcpy(out->raw, part, 72);
	out->size = (UInt32)sz;

	if (newPath != NULL) {
		int isPascal = part[0] > 0 && part[0] < 36 && part[1] >= ' ';
		size_t lp = strlen(newPath), lm = strlen(newModule);
		if (lp > 31) lp = 31;
		if (lm > 31) lm = 31;
		memset(part, 0, 68);
		if (isPascal) {
			part[0] = (UInt8)lp;  memcpy(part + 1, newPath, lp);
			part[36] = (UInt8)lm; memcpy(part + 37, newModule, lm);
		} else {
			memcpy(part, newPath, lp);
			memcpy(part + 36, newModule, lm);
		}
		*what = "OTCfgBeginAreaModifications";
		if ((err = gNs.begin(db, area, &wArea)) != noErr) goto out;
		*what = "writing the TCP/IP interfaces pref";
		tcp.fLoc = wArea;
		err = gNs.openP(db, &tcp, true, &acc);
		if (err == noErr) {
			err = gNs.set(acc, kOTCfgTCPInterfacesPref, buf, sz);
			/* The user-visible port name the control panel shows ('port',
			 * a Pascal string): "AirPort" for our module, as from the menu. */
			if (err == noErr) {
				UInt8 pn[256];
				ByteCount psz = 0;
				if (gNs.size(acc, 'port', &psz) == noErr && psz > 0 && psz <= sizeof(pn) &&
				    gNs.get(acc, 'port', pn, psz) == noErr) {
					const char *u = strcmp(newModule, "radio") == 0 ? "AirPort" :
					                strcmp(newPath, "enet0") == 0 ? "Ethernet" : NULL;
					/* Exactly the string's length: Apple's AirPort app
					 * refuses the whole configuration ("No TCP/IP
					 * configuration is selected") if 'port' is any longer
					 * than its Pascal string. */
					if (u != NULL) {
						memset(pn, 0, sizeof(pn));
						pn[0] = (UInt8)strlen(u); memcpy(pn + 1, u, pn[0]);
						(void)gNs.set(acc, 'port', pn, (ByteCount)pn[0] + 1);
					}
				}
			}
			gNs.closeP(acc);
		}
		if (err == noErr) {
			*what = "OTCfgCommitAreaModifications";
			err = gNs.commit(db, area, wArea);
		} else (void)gNs.abort(db, area);
	}
out:
	if (area != 0) gNs.closeArea(db, area);
	gNs.close(&db);
	return err;
}

/* A switch away from the built-in port is a trial until "tcpip keep". The
 * flag file holds the port to go back to; finding it at launch means the Mac
 * restarted (or crashed) before the switch was confirmed, so the harness puts
 * TCP/IP back BEFORE opening a TCP/IP endpoint of its own. */
static const unsigned char kTcpTrial[] = "\pos9lives-tcpip-trial";

static OSErr tcpTrialSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = prefsFolder(&v, &d);
	if (err != noErr) return err;
	return FSMakeFSSpec(v, d, kTcpTrial, spec);
}

static OSErr tcpTrialWrite(const char *path, const char *module, int boots) {
	FSSpec spec;
	short ref;
	char line[80];
	long n;
	OSErr err = tcpTrialSpec(&spec);
	if (err != noErr && err != fnfErr) return err;
	(void)FSpCreate(&spec, 'OS9L', 'TEXT', smSystemScript);
	if ((err = FSpOpenDF(&spec, fsWrPerm, &ref)) != noErr) return err;
	n = snprintf(line, sizeof(line), "%s %s %d\n", path, module, boots);
	(void)SetEOF(ref, 0);
	err = FSWrite(ref, &n, line);
	FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
	return err;
}

static void tcpTrialClear(void) {
	FSSpec spec;
	if (tcpTrialSpec(&spec) == noErr) { (void)FSpDelete(&spec); (void)FlushVol(NULL, spec.vRefNum); }
}

static void tcpTrialRevertAtLaunch(void) {
	FSSpec spec;
	short ref;
	char line[80] = {0}, path[40] = {0}, module[40] = {0};
	long n = sizeof(line) - 1;
	int boots = 0;
	NsTcpInfo t;
	const char *what;
	OSStatus err;

	if (tcpTrialSpec(&spec) != noErr) return;
	if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return;
	(void)FSRead(ref, &n, line);
	FSClose(ref);
	if (sscanf(line, "%35s %35s %d", path, module, &boots) < 1) { tcpTrialClear(); return; }
	if (module[0] == 0) strcpy(module, path);
	if (boots > 0) {            /* a trial meant to survive this many launches */
		(void)tcpTrialWrite(path, module, boots - 1);
		note("TCP/IP trial: kept for this boot; reverts at the next launch");
		return;
	}
	err = nsTcp(&t, path, module, &what);
	tcpTrialClear();
	note(err == noErr ? "TCP/IP trial not confirmed: back on %s" :
	                    "TCP/IP trial revert failed: %s", err == noErr ? path : what);
}

/* The WiFi port's name: OT names it ("enet1"...) after its module, "radio";
 * "bcmwl" on older installs. */
static const char *wifiPort(void) {
	static OTPortRecord rec;
	OTItemCount i;
	for (i = 0; OTGetIndexedPort(&rec, i); i++)
		if (strcmp(rec.fModuleName, "radio") == 0 || strcmp(rec.fModuleName, "bcmwl") == 0)
			return rec.fPortName;
	return "radio";
}

/* I_LIST on a stream through our module: the same walk of module names that
 * crashed OT when TCP/IP plumbed onto a module with a misaligned module_info. */
static void doOtList(void) {
	struct { char l_name[32]; } mods[8];
	struct { SInt32 sl_nmods; void *sl_modlist; } lst;
	OSStatus err, n;
	EndpointRef ep;
	int i;

	ep = OTOpenEndpoint(OTCreateConfiguration(wifiPort()), 0, NULL, &err);
	if (err != noErr) { failed("opening the WiFi port", err); return; }
	n = OTIoctl(ep, ('A' << 8) | 22, NULL);
	say("I_LIST count: %ld\n", (long)n);
	if (n > 0) {
		memset(mods, 0, sizeof(mods));
		lst.sl_nmods = n > 8 ? 8 : n;
		lst.sl_modlist = mods;
		err = OTIoctl(ep, ('A' << 8) | 22, &lst);
		say("I_LIST: %ld\n", (long)err);
		for (i = 0; i < lst.sl_nmods; i++) say("  module %d: %.31s\n", i, mods[i].l_name);
	}
	OTCloseProvider(ep);
}

/* "tcpip": ports and TCP/IP's active configuration.
 * "tcpip set <path> [module]": change the port TCP/IP uses. Anything but the
 *   built-in port starts a trial (see kTcpTrial).
 * "tcpip keep": confirm the trial. */
/* Every pref of the active entity of this type, with its size and bytes. */
static void nsDump(OSType type) {
	CfgDatabaseRef db = NULL;
	CfgAreaID area = 0;
	CfgEntityRef ent;
	CfgEntityInfo info;
	CfgEntityAccessID acc;
	CfgPrefsHeader toc[40];
	ItemCount n = 0, i;
	static UInt8 buf[2048];
	OSStatus err;
	if ((err = nsLoad()) != noErr) { failed("Network Setup Library", err); return; }
	if ((err = gNs.open(&db)) != noErr) { failed("OTCfgOpenDatabase", err); return; }
	if ((err = gNs.area(db, &area)) != noErr || (err = gNs.openArea(db, area)) != noErr) {
		failed("the current area", err); gNs.close(&db); return;
	}
	if ((err = nsActiveOf(db, area, type, &ent, &info)) != noErr) failed("no active entity", err);
	else if ((err = gNs.openP(db, &ent, false, &acc)) != noErr) failed("open prefs", err);
	else {
		n = sizeof(toc) / sizeof(toc[0]);
		err = gNs.toc(acc, &n, toc);
		if (err != noErr) failed("OTCfgGetPrefsTOC", err);
		for (i = 0; err == noErr && i < n; i++) {
			ByteCount sz = 0, k;
			OSType t = toc[i].fType;
			if (gNs.size(acc, t, &sz) != noErr) continue;
			say("'%c%c%c%c' %4lu:", (char)(t >> 24), (char)(t >> 16), (char)(t >> 8), (char)t, (unsigned long)sz);
			if (sz <= sizeof(buf) && gNs.get(acc, t, buf, sz) == noErr)
				for (k = 0; k < sz && k < 96; k++) say(" %02x", buf[k]);
			say("\n");
		}
		gNs.closeP(acc);
	}
	gNs.closeArea(db, area);
	gNs.close(&db);
}

static void doTcpip(const char *args) {
	OTPortRecord port;
	OTItemCount idx;
	NsTcpInfo t;
	const char *what;
	OSStatus err;
	uint32_t k;

	if (args[0] == 0) {
		for (idx = 0; OTGetIndexedPort(&port, idx); idx++)
			say("port %-12s module %-12s device %u flags %08lx info %08lx\n",
			    port.fPortName, port.fModuleName,
			    (unsigned)OTGetDeviceTypeFromPortRef(port.fRef),
			    (unsigned long)port.fPortFlags, (unsigned long)port.fInfoFlags);
	}
	if (strcmp(args, "keep") == 0) { tcpTrialClear(); say("trial confirmed\n"); return; }
	if (strcmp(args, "dump") == 0) { nsDump(kOTCfgTypeTCPv4); return; }
	if ((err = nsTcp(&t, NULL, NULL, &what)) != noErr) { failed(what, err); return; }
	say("TCP/IP config \"%s\": method %u (3 = DHCP), port \"%s\", module \"%s\", %lu bytes\n",
	    t.name, (unsigned)t.method, t.path, t.module, (unsigned long)t.size);
	if (args[0] == 0) {
		say("raw path/module:");
		for (k = 0; k < 72; k++) say("%s%02x", k == 36 ? " | " : " ", t.raw[k]);
		say("\n");
	}
	if (strncmp(args, "set ", 4) == 0) {
		char np[40] = {0}, nm[40] = {0}, opt[16] = {0};
		int boots;
		if (sscanf(args + 4, "%31s %31s %15s", np, nm, opt) < 1) { failed("usage: tcpip set <port> [module [boot]]", 0); return; }
		if (nm[0] == 0) strcpy(nm, np);
		boots = strcmp(opt, "boot") == 0 ? 1 : 0;
		if (strcmp(np, "enet0") != 0) {
			if ((err = tcpTrialWrite(t.path, t.module, boots)) != noErr) {
				failed("could not write the trial flag; not switching", err); return;
			}
		} else tcpTrialClear();
		if ((err = nsTcp(&t, np, nm, &what)) != noErr) { failed(what, err); return; }
		say("TCP/IP now set to port \"%s\" module \"%s\"%s\n", np, nm,
		    strcmp(np, "enet0") != 0 ? (boots ? " -- a trial that survives one restart"
		                                      : " -- a trial until \"tcpip keep\"") : "");
	}
}

/* "atalk": AppleTalk's active configuration -- its port, on or off, address.
 * "atalk set <port>": move it to that OT port ("radio" = AirPort), as the
 * AppleTalk control panel does: the port ref in 'atpf', the device type in
 * 'ptfm', the name it shows in 'port'. Offsets into 'atpf' (raw, the header's
 * struct has pointers and power alignment): fPort 4, DDP at 84 (its fSize at
 * 86, fLoadType 92, fNode 93, fNetwork 94, zone 128). */
static void doAtalk(const char *args) {
	CfgDatabaseRef db = NULL;
	CfgAreaID area = 0, wArea = 0;
	CfgEntityRef ent;
	CfgEntityInfo info;
	CfgEntityAccessID acc;
	static UInt8 pf[1024];
	UInt8 pn[64];
	ByteCount sz = 0, psz = 0;
	UInt16 dev = 0;
	UInt32 portRef;
	OTPortRecord rec;
	OTItemCount i;
	const char *portName = "?";
	OSStatus err;

	if ((err = nsLoad()) != noErr) { failed("Network Setup Library not available", err); return; }
	if ((err = gNs.open(&db)) != noErr) { failed("OTCfgOpenDatabase", err); return; }
	if ((err = gNs.area(db, &area)) != noErr || (err = gNs.openArea(db, area)) != noErr) {
		failed("the current area", err); gNs.close(&db); return;
	}
	if ((err = nsActiveOf(db, area, kOTCfgTypeAppleTalk, &ent, &info)) != noErr) {
		failed("no active AppleTalk configuration", err); goto out;
	}
	if ((err = gNs.openP(db, &ent, false, &acc)) != noErr) { failed("open prefs", err); goto out; }
	err = gNs.size(acc, kOTCfgATalkGeneralPref, &sz);
	if (err == noErr && (sz > sizeof(pf) || sz < 170)) err = -3;
	if (err == noErr) err = gNs.get(acc, kOTCfgATalkGeneralPref, pf, sz);
	memset(pn, 0, sizeof(pn));
	if (gNs.size(acc, 'port', &psz) != noErr || psz > sizeof(pn) || gNs.get(acc, 'port', pn, psz) != noErr) psz = 0;
	(void)gNs.get(acc, kOTCfgATalkPortDeviceTypePref, &dev, sizeof(dev));
	gNs.closeP(acc);
	if (err != noErr) { failed("reading 'atpf'", err); goto out; }
	if ((pf[86] << 8 | pf[87]) == 0 || pf[84] != 0 || pf[85] != 1) {
		failed("'atpf' is not laid out as expected", (pf[84] << 8 | pf[85])); goto out;
	}
	portRef = (UInt32)pf[4] << 24 | (UInt32)pf[5] << 16 | (UInt32)pf[6] << 8 | pf[7];
	for (i = 0; OTGetIndexedPort(&rec, i); i++)
		if (rec.fRef == portRef) { portName = rec.fPortName; break; }
	say("AppleTalk config \"%.*s\": port %08lx (%s), shown as \"%.*s\", device type %u, %s, net %u node %u, zone \"%.*s\"\n",
	    (int)info.fName[0], (const char *)info.fName + 1, (unsigned long)portRef, portName,
	    psz ? (int)pn[0] : 0, (const char *)pn + 1, (unsigned)dev,
	    pf[92] ? "active" : "inactive", (unsigned)(pf[94] << 8 | pf[95]), (unsigned)pf[93],
	    pf[128] < 33 ? (int)pf[128] : 0, (const char *)pf + 129);

	if (strcmp(args, "dump") == 0) goto out;
	if (strcmp(args, "on") == 0 || strcmp(args, "off") == 0) {
		pf[92] = args[1] == 'n' ? 0xFF : 0;       /* kOTCfgATalkActive / Inactive */
		if ((err = gNs.begin(db, area, &wArea)) != noErr) { failed("OTCfgBeginAreaModifications", err); goto out; }
		ent.fLoc = wArea;
		err = gNs.openP(db, &ent, true, &acc);
		if (err == noErr) { err = gNs.set(acc, kOTCfgATalkGeneralPref, pf, sz); gNs.closeP(acc); }
		if (err == noErr) err = gNs.commit(db, area, wArea);
		else (void)gNs.abort(db, area);
		if (err != noErr) { failed("writing AppleTalk's prefs", err); goto out; }
		say("AppleTalk now %s\n", args);
	}
	if (strncmp(args, "set ", 4) == 0) {
		const char *want = args + 4;
		for (i = 0; OTGetIndexedPort(&rec, i); i++)
			if (strcmp(rec.fPortName, want) == 0) break;
		if (strcmp(rec.fPortName, want) != 0) { failed("no such OT port", 0); goto out; }
		portRef = rec.fRef;
		pf[4] = (UInt8)(portRef >> 24); pf[5] = (UInt8)(portRef >> 16);
		pf[6] = (UInt8)(portRef >> 8);  pf[7] = (UInt8)portRef;
		dev = OTGetDeviceTypeFromPortRef(portRef);
		{
			const char *u = strcmp(rec.fModuleName, "radio") == 0 ? "AirPort" : rec.fPortName;
			if (strcmp(want, "enet0") == 0) u = "Ethernet";
			memset(pn, 0, sizeof(pn));
			pn[0] = (UInt8)strlen(u); memcpy(pn + 1, u, pn[0]);
		}
		if ((err = gNs.begin(db, area, &wArea)) != noErr) { failed("OTCfgBeginAreaModifications", err); goto out; }
		ent.fLoc = wArea;
		err = gNs.openP(db, &ent, true, &acc);
		if (err == noErr) {
			err = gNs.set(acc, kOTCfgATalkGeneralPref, pf, sz);
			if (err == noErr) err = gNs.set(acc, kOTCfgATalkPortDeviceTypePref, &dev, sizeof(dev));
			if (err == noErr && psz) err = gNs.set(acc, 'port', pn, (ByteCount)pn[0] + 1);   /* exact, as Apple's apps write it */
			gNs.closeP(acc);
		}
		if (err == noErr) err = gNs.commit(db, area, wArea);
		else (void)gNs.abort(db, area);
		if (err != noErr) { failed("writing AppleTalk's prefs", err); goto out; }
		say("AppleTalk now on %s (%08lx), device type %u\n", want, (unsigned long)portRef, (unsigned)dev);
	}
out:
	gNs.closeArea(db, area);
	gNs.close(&db);
	if (strcmp(args, "dump") == 0) nsDump(kOTCfgTypeAppleTalk);
}

/* "ui shot": the main screen, raw, into Preferences:os9lives-shot -- header
 * 'O9SH', width, height, rowBytes, depth (4 x 2 bytes), then 256 x RGB
 * (8-bit) of the colour table when depth <= 8, then the rows. Fetch it and
 * convert on the other end (scripts/os9shot.py).
 * "ui click X Y [double]": move the mouse there and click, as a hand would:
 * the pointer and button go through the Cursor Device Manager.
 * "ui move X Y", "ui type [cmd] TEXT" ('\r' Return, '\e' Escape, '\t' Tab). */
/* The pointer is moved and the button pressed through the Cursor Device
 * Manager, on the first cursor device (the mouse): as a mouse driver reports
 * them, so the menu code's own "is the button still down" sees it too. */
static CursorDevicePtr gCrsrDev;

/* Not in the link library: called through the 0xAADB trap, selector in D0,
 * Pascal arguments on the stack. */
static OSErr crsrCall(long sel, ProcInfoType info, void *a1, long a2, long a3) {
	UniversalProcPtr trap = NGetTrapAddress(0xAADB, ToolTrap);
	switch (sel) {
	case 1:  return (OSErr)CallUniversalProc(trap, info, sel, a1, a2, a3);
	default: return (OSErr)CallUniversalProc(trap, info, sel, a1);
	}
}

#define kCrsrOneArg (kD0DispatchedPascalStackBased | RESULT_SIZE(SIZE_CODE(sizeof(OSErr))) | \
	DISPATCHED_STACK_ROUTINE_SELECTOR_SIZE(kFourByteCode) | \
	DISPATCHED_STACK_ROUTINE_PARAMETER(1, SIZE_CODE(sizeof(void *))))
#define kCrsrMoveTo (kCrsrOneArg | \
	DISPATCHED_STACK_ROUTINE_PARAMETER(2, SIZE_CODE(sizeof(long))) | \
	DISPATCHED_STACK_ROUTINE_PARAMETER(3, SIZE_CODE(sizeof(long))))

/* Looked up every time: the Bluetooth host disposes its pointer device and
 * makes a new one when the mouse reconnects, and a remembered one would
 * then be freed memory (clicks went nowhere). */
static void crsrInit(void) {
	gCrsrDev = NULL;
	(void)crsrCall(0xB, kCrsrOneArg, &gCrsrDev, 0, 0);   /* NextDevice: the first */
}

static void uiMouseTo(short x, short y) {
	crsrInit();
	if (gCrsrDev != NULL) (void)crsrCall(1, kCrsrMoveTo, gCrsrDev, x, y);    /* MoveTo */
}

static void uiButton(int down) {
	crsrInit();
	if (gCrsrDev != NULL) (void)crsrCall(down ? 4 : 5, kCrsrOneArg, gCrsrDev, 0, 0);
}

static void uiWait(long ticks) {
	unsigned long end = TickCount() + (unsigned long)ticks;
	EventRecord ev;
	while ((long)(TickCount() - end) < 0) (void)WaitNextEvent(0, &ev, 1, NULL);
}

static void uiKey(char ch, short modifiers) {
	static const struct { char c; UInt8 code; } codes[] = {
		{ '\r', 0x24 }, { 27, 0x35 }, { '\t', 0x30 }, { ' ', 0x31 }, { 8, 0x33 } };
	EvQElPtr q = NULL;
	UInt8 code = 0;
	unsigned i;
	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) if (codes[i].c == ch) code = codes[i].code;
	if (PPostEvent(keyDown, (UInt32)code << 8 | (UInt8)ch, &q) == noErr && q) q->evtQModifiers = modifiers;
	uiWait(2);
	q = NULL;
	if (PPostEvent(keyUp, (UInt32)code << 8 | (UInt8)ch, &q) == noErr && q) q->evtQModifiers = modifiers;
	uiWait(2);
}

/* "ui drag X1 Y1 X2 Y2": press at the first point, move to the second, let
 * go -- for pop-up menus and the menu bar, which track the mouse in a loop of
 * their own until the button comes up, so nothing here runs meanwhile. A
 * Time Manager task does the move and the release; just before releasing it
 * copies the screen, so the open menu is in the shot. */
static struct {
	TMTask tm;
	short x, y;
	long holdMs;
	int step;
	volatile int done;
	Ptr screen, copy;
	long bytes;
} gDrag;

static pascal void dragTick(TMTaskPtr t) {
	(void)t;
	switch (gDrag.step++) {
	case 0:  uiMouseTo(gDrag.x, gDrag.y); PrimeTime((QElemPtr)&gDrag.tm, gDrag.copy ? gDrag.holdMs : 50); break;
	case 1:  if (gDrag.copy) BlockMoveData(gDrag.screen, gDrag.copy, gDrag.bytes);
	         PrimeTime((QElemPtr)&gDrag.tm, 100); break;
	default: uiButton(0);
	         gDrag.done = 1; break;
	}
}

static void writeShot(const UInt8 *base) {
	GDHandle gd = GetMainDevice();
	PixMapHandle pm;
	FSSpec spec;
	short v, ref;
	long d, n;
	UInt16 hdr[6];
	const UInt8 *row;
	int w, h, rb, depth, y;
	OSErr err;
	if (gd == NULL) { failed("no main device", 0); return; }
	pm = (**gd).gdPMap;
	w = (**pm).bounds.right - (**pm).bounds.left;
	h = (**pm).bounds.bottom - (**pm).bounds.top;
	rb = (**pm).rowBytes & 0x3FFF;
	depth = (**pm).pixelSize;
	if (base == NULL) base = (const UInt8 *)(**pm).baseAddr;
	{
		if ((err = prefsFolder(&v, &d)) != noErr ||
		    ((err = FSMakeFSSpec(v, d, "\pos9lives-shot", &spec)) != noErr && err != fnfErr)) {
			failed("Preferences folder", err); return;
		}
		(void)FSpCreate(&spec, 'OS9L', 'O9SH', smSystemScript);
		if ((err = FSpOpenDF(&spec, fsWrPerm, &ref)) != noErr) { failed("open", err); return; }
		(void)SetEOF(ref, 0);
		hdr[0] = 'O9'; hdr[1] = 'SH'; hdr[2] = (UInt16)w; hdr[3] = (UInt16)h; hdr[4] = (UInt16)rb; hdr[5] = (UInt16)depth;
		n = sizeof(hdr); err = FSWrite(ref, &n, hdr);
		if (err == noErr && depth <= 8) {
			UInt8 clut[768];
			CTabHandle ct = (**pm).pmTable;
			int i;
			memset(clut, 0, sizeof(clut));
			for (i = 0; ct && i <= (**ct).ctSize && i < 256; i++) {
				clut[i * 3]     = (UInt8)((**ct).ctTable[i].rgb.red >> 8);
				clut[i * 3 + 1] = (UInt8)((**ct).ctTable[i].rgb.green >> 8);
				clut[i * 3 + 2] = (UInt8)((**ct).ctTable[i].rgb.blue >> 8);
			}
			n = sizeof(clut); err = FSWrite(ref, &n, clut);
		}
		row = base;
		for (y = 0; err == noErr && y < h; y++) {
			n = (long)(w * depth + 7) / 8;
			err = FSWrite(ref, &n, row + (long)y * rb);
		}
		FSClose(ref);
		(void)FlushVol(NULL, spec.vRefNum);
		if (err != noErr) { failed("writing the shot", err); return; }
		say("screen %dx%d, %d bits: Preferences:os9lives-shot\n", w, h, depth);
	}
}

/* Press at (x1,y1), move to (x2,y2), release -- the move and release from a
 * Time Manager task, because whatever was pressed (a menu, a button, a
 * checkbox) tracks the mouse in a loop of its own until the button comes up,
 * and nothing else runs meanwhile, this harness included. With shot, the
 * screen is copied just before the release. */
static void uiPress(int x1, int y1, int x2, int y2, int shot, long holdMs) {
	GDHandle gd = GetMainDevice();
	PixMapHandle pm = (**gd).gdPMap;
	Handle buf = NULL;
	OSErr e2;
	unsigned long until;
	memset(&gDrag, 0, sizeof(gDrag));
	gDrag.x = (short)x2; gDrag.y = (short)y2;
	gDrag.holdMs = holdMs > 0 ? holdMs : 700;
	gDrag.screen = (**pm).baseAddr;
	gDrag.bytes = (long)((**pm).rowBytes & 0x3FFF) * ((**pm).bounds.bottom - (**pm).bounds.top);
	if (shot) {
		buf = TempNewHandle(gDrag.bytes, &e2);
		if (buf != NULL) { HLock(buf); gDrag.copy = *buf; }
	}
	uiMouseTo((short)x1, (short)y1);
	uiWait(6);
	gDrag.tm.tmAddr = NewTimerUPP(dragTick);
	InsTime((QElemPtr)&gDrag.tm);
	PrimeTime((QElemPtr)&gDrag.tm, shot ? 500 : 150);
	uiButton(1);
	until = TickCount() + 600 + (unsigned long)(gDrag.holdMs * 60 / 1000);
	while (!gDrag.done && TickCount() < until) uiWait(2);
	RmvTime((QElemPtr)&gDrag.tm);
	DisposeTimerUPP(gDrag.tm.tmAddr);
	if (!gDrag.done) { uiButton(0); failed("the release never ran", 0); }
	else if (gDrag.copy) writeShot((const UInt8 *)gDrag.copy);
	else say("pressed at %d,%d, released at %d,%d\n", x1, y1, x2, y2);
	if (buf != NULL) DisposeHandle(buf);
}

static void doUi(const char *args) {
	if (strcmp(args, "shot") == 0) { writeShot(NULL); return; }
	if (strncmp(args, "drag ", 5) == 0) {
		int x1, y1, x2, y2;
		long hold = 0;
		if (sscanf(args + 5, "%d %d %d %d %ld", &x1, &y1, &x2, &y2, &hold) < 4) { failed("usage: ui drag X1 Y1 X2 Y2 [HOLD-MS]", 0); return; }
		uiPress(x1, y1, x2, y2, 1, hold);
		return;
	}
	if (strncmp(args, "click ", 6) == 0 || strncmp(args, "move ", 5) == 0) {
		int x = 0, y = 0;
		char extra[16] = {0};
		int click = args[0] == 'c';
		if (sscanf(args + (click ? 6 : 5), "%d %d %15s", &x, &y, extra) < 2) { failed("usage: ui click X Y", 0); return; }
		uiMouseTo((short)x, (short)y);
		uiWait(6);
		if (click) {
			int times = strcmp(extra, "double") == 0 ? 2 : 1, t;
			for (t = 0; t < times; t++) uiPress(x, y, x, y, 0, 0);
		}
		say("%s %d,%d\n", click ? "clicked" : "moved to", x, y);
		return;
	}
	if (strncmp(args, "type ", 5) == 0) {
		const char *t = args + 5;
		short mods = 0;
		if (strncmp(t, "cmd ", 4) == 0) { mods = cmdKey; t += 4; }
		for (; *t; t++) {
			char ch = *t;
			if (ch == '\\' && t[1]) {
				t++;
				ch = *t == 'r' ? '\r' : *t == 'e' ? 27 : *t == 't' ? '\t' : *t == 'b' ? 8 : *t;
			}
			uiKey(ch, mods);
		}
		say("typed\n");
		return;
	}
	if (strncmp(args, "front ", 6) == 0) {
		ProcessSerialNumber psn = { 0, kNoProcess };
		ProcessInfoRec info;
		Str255 name;
		size_t want = strlen(args + 6);
		while (GetNextProcess(&psn) == noErr) {
			memset(&info, 0, sizeof(info));
			info.processInfoLength = sizeof(info);
			info.processName = name;
			if (GetProcessInformation(&psn, &info) != noErr) continue;
			if (name[0] == want && memcmp(name + 1, args + 6, want) == 0) {
				OSErr err = SetFrontProcess(&psn);
				if (err != noErr) failed("SetFrontProcess", err);
				else say("%s is in front\n", args + 6);
				return;
			}
		}
		failed("no such process", 0);
		return;
	}
	failed("usage: ui shot | click X Y [double] | drag X1 Y1 X2 Y2 | move X Y | type [cmd] TEXT | front NAME", 0);
}

/* ---------------------------------------------------------------- USB --- */

/* USB Manager calls, loaded at run time like Network Setup so that a Mac
 * without them still launches the harness. */
typedef OSStatus (*UsbNextFn)(USBDeviceRef *, CFragConnectionID *, UInt16, UInt16, UInt16);
typedef OSStatus (*UsbDevDescFn)(USBDeviceRef *, USBDeviceDescriptor *, UInt32);
typedef OSStatus (*UsbIfDescFn)(USBInterfaceRef *, USBInterfaceDescriptor *, UInt32);
typedef OSStatus (*UsbReqFn)(USBPB *);
typedef OSStatus (*UsbConnFn)(USBDeviceRef *, CFragConnectionID *);

static struct {
	int loaded;
	UsbNextFn next; UsbDevDescFn devDesc; UsbIfDescFn ifDesc; UsbReqFn request, reset;
	UsbConnFn connId;
} gUsb;

static OSErr symbolFrom(const char *lib, const char *name, Ptr *addr) {
	CFragConnectionID conn;
	Ptr main;
	Str255 errName, s, l;
	CFragSymbolClass cls;
	OSErr err;
	l[0] = (unsigned char)strlen(lib); memcpy(l + 1, lib, l[0]);
	err = GetSharedLibrary(l, kPowerPCCFragArch, kReferenceCFrag, &conn, &main, errName);
	if (err != noErr) return err;
	s[0] = (unsigned char)strlen(name); memcpy(s + 1, name, s[0]);
	return FindSymbol(conn, s, addr, &cls);
}

static OSErr usbLoad(void) {
	OSErr err;
	if (gUsb.loaded) return noErr;
	if ((err = symbolFrom("USBManagerLib", "USBGetNextDeviceByClass", (Ptr *)&gUsb.next)) != noErr) return err;
	if ((err = symbolFrom("USBManagerLib", "USBGetDeviceDescriptor", (Ptr *)&gUsb.devDesc)) != noErr) return err;
	if ((err = symbolFrom("USBManagerLib", "USBGetInterfaceDescriptor", (Ptr *)&gUsb.ifDesc)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBDeviceRequest", (Ptr *)&gUsb.request)) != noErr) return err;
	if (symbolFrom("USBServicesLib", "USBResetDevice", (Ptr *)&gUsb.reset) != noErr) gUsb.reset = NULL;
	if (symbolFrom("USBManagerLib", "USBGetDriverConnectionID", (Ptr *)&gUsb.connId) != noErr) gUsb.connId = NULL;
	gUsb.loaded = 1;
	return noErr;
}

static uint16_t le16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static void usbDone(USBPB *pb) { pb->usbRefcon = 1; }

/* "wapi [scan | join SSID [PASSWORD]]": the AirPort application's library
 * (WirelessAPI), called as the application calls it. */
typedef long (*WapiFn)(long, long, long, long, long);
static OSErr wapiSym(CFragConnectionID conn, const char *n, WapiFn *f, CFragSymbolClass *cls) {
	Str255 s;
	s[0] = (unsigned char)strlen(n); memcpy(s + 1, n, s[0]);
	return FindSymbol(conn, s, (Ptr *)f, cls);
}
static void doWapi(const char *args) {
	CFragConnectionID conn;
	Ptr main;
	Str255 errName;
	CFragSymbolClass cls;
	OSErr err;
	WapiFn f;
	long h = 0, r;
	static unsigned char buf[50 * 32];
	unsigned char *q = buf;

	if (strncmp(args, "frag ", 5) == 0) {          /* any fragment, by name */
		Str63 nm;
		size_t l = strlen(args + 5);
		if (l > 63) l = 63;
		nm[0] = (unsigned char)l; memcpy(nm + 1, args + 5, l);
		err = GetSharedLibrary(nm, kPowerPCCFragArch, kReferenceCFrag, &conn, &main, errName);
		errName[errName[0] + 1] = 0;
		say("%s: error %d %s\n", args + 5, err, err ? (char *)errName + 1 : "");
		return;
	}
	err = GetSharedLibrary((ConstStr63Param)"\pWirelessAPI", kPowerPCCFragArch, kReferenceCFrag,
	                       &conn, &main, errName);
	if (err != noErr) {
		errName[errName[0] + 1] = 0;
		say("WirelessAPI does not load: error %d, %s\n", err, (char *)errName + 1);
		gStatus = kHarnErr;
		return;
	}
#define SYM(n) (wapiSym(conn, n, &f, &cls) == noErr ? f : NULL)
	if ((f = SYM("WirelessAPIVersion")) != NULL) say("version %08lx\n", (unsigned long)f(0,0,0,0,0));
	if ((f = SYM("WirelessConnect")) == NULL) {
		long cnt = 0, i;
		Str255 sn;
		Ptr a;
		(void)CountSymbols(conn, &cnt);
		say("no WirelessConnect (error %d); %ld symbols, main %p:\n",
		    wapiSym(conn, "WirelessConnect", &f, &cls), cnt, main);
		for (i = 0; i < cnt && i < 60; i++)
			if (GetIndSymbol(conn, i, sn, &a, &cls) == noErr) { sn[sn[0] + 1] = 0; say(" %s", (char *)sn + 1); }
		say("\n");
		gStatus = kHarnErr;
		return;
	}
	r = f((long)&h, 0, 0, 0, 0);
	say("WirelessConnect %ld, handle %ld\n", r, h);
	if (r != 0) return;
	if (strncmp(args, "join ", 5) == 0) {
		char ssid[40], *pw;
		strncpy(ssid, args + 5, sizeof(ssid) - 1); ssid[sizeof(ssid) - 1] = 0;
		pw = strchr(ssid, ' ');
		if (pw) *pw++ = 0;
		if ((f = SYM("WirelessAuthenticate")) != NULL) say("WirelessAuthenticate %ld\n", f(h, (long)ssid, (long)pw, 0, 0));
	}
	/* Software Base Station, the radio half: "ap SSID [KEY]" on channel 6,
	 * "apoff". The gateway (DHCP, NAT) is the app's SWAPEnable, not this. */
	if (strncmp(args, "ap ", 3) == 0) {
		char ssid[40], *key;
		strncpy(ssid, args + 3, sizeof(ssid) - 1); ssid[sizeof(ssid) - 1] = 0;
		key = strchr(ssid, ' ');
		if (key) *key++ = 0;
		if ((f = SYM("WirelessAPEnable")) != NULL) say("WirelessAPEnable %ld\n", f(h, (long)ssid, (long)key, 6, 0));
	}
	if (strncmp(args, "ibss ", 5) == 0) {     /* a computer-to-computer network */
		char ssid[40], *key;
		strncpy(ssid, args + 5, sizeof(ssid) - 1); ssid[sizeof(ssid) - 1] = 0;
		key = strchr(ssid, ' ');
		if (key) *key++ = 0;
		if ((f = SYM("WirelessCreateIBSS")) != NULL) say("WirelessCreateIBSS %ld\n", f(h, (long)ssid, (long)key, 6, 0));
	}
	/* The whole Software Base Station, as the app's Start does it: name and
	 * password into the AirPort prefs (28, 60; channel 92; 95 "set up"),
	 * then SWAPPossible and SWAPEnable -- the gateway included. */
	if (strncmp(args, "swap ", 5) == 0) {
		char ssid[40], *pw;
		static UInt8 prefs[512];
		unsigned long reason = 0;
		WapiFn g, s2;
		strncpy(ssid, args + 5, sizeof(ssid) - 1); ssid[sizeof(ssid) - 1] = 0;
		pw = strchr(ssid, ' ');
		if (pw) *pw++ = 0;
		if ((g = SYM("WirelessGetPrefs")) != NULL && (s2 = SYM("WirelessSetPrefs")) != NULL) {
			memset(prefs, 0, sizeof(prefs));
			(void)g(h, (long)prefs, 0, 0, 0);
			memset(prefs + 28, 0, 64);
			memcpy(prefs + 28, ssid, strlen(ssid) > 32 ? 32 : strlen(ssid));
			if (pw) memcpy(prefs + 60, pw, strlen(pw) > 32 ? 32 : strlen(pw));
			prefs[92] = 0; prefs[93] = 6; prefs[95] = 1;
			say("WirelessSetPrefs %ld\n", s2(h, (long)prefs, 0, 0, 0));
			memset(prefs + 60, 0, 32);
		}
		if ((f = SYM("WirelessSWAPPossible")) != NULL)
			say("WirelessSWAPPossible %ld, reason %lu\n", f(h, 0, (long)&reason, 1, 0), reason);
		if ((f = SYM("WirelessSWAPEnable")) != NULL) say("WirelessSWAPEnable %ld\n", f(h, 0, 0, 0, 0));
	}
	if (strcmp(args, "swapoff") == 0 && (f = SYM("WirelessSWAPDisable")) != NULL)
		say("WirelessSWAPDisable %ld\n", f(h, 0, 0, 0, 0));
	if (strcmp(args, "apoff") == 0 && (f = SYM("WirelessAPDisable")) != NULL)
		say("WirelessAPDisable %ld\n", f(h, 0, 0, 0, 0));
	if ((f = SYM("WirelessStatus")) != NULL) {
		unsigned long fl = 0; unsigned char ap = 0;
		r = f(h, (long)&fl, (long)&ap, 0, 0);
		say("WirelessStatus %ld: flags %04lx ap %u\n", r, fl, ap);
	}
	if ((f = SYM("WirelessGetLinkQuality")) != NULL) {
		memset(buf, 0, 52);
		r = f(h, (long)buf, 0, 0, 0);
		say("WirelessGetLinkQuality %ld: quality %u signal %u noise %u status %04x mode %u ssid \"%.32s\" rate %u\n",
		    r, (q[0] << 8) | q[1], (q[2] << 8) | q[3], (q[4] << 8) | q[5], (q[6] << 8) | q[7],
		    (q[8] << 8) | q[9], (char *)q + 16, (q[50] << 8) | q[51]);
	}
	if ((f = SYM("WirelessGetConfig")) != NULL) {
		memset(buf, 0, 64);
		r = f(h, (long)buf, 0, 0, 0);
		say("WirelessGetConfig %ld: %02x:%02x:%02x:%02x:%02x:%02x\n", r, q[2], q[3], q[4], q[5], q[6], q[7]);
	}
	if (strcmp(args, "scan") == 0 && (f = SYM("WirelessScanMerge")) != NULL) {
		long n = 32, i;
		r = f(h, (long)buf, (long)&n, 2, 5);
		say("WirelessScanMerge %ld: %ld\n", r, n);
		for (i = 0; i < n; i++, q += 50)
			say("  ch %2u signal %3u cap %04x  %.32s\n", (q[0] << 8) | q[1], (q[4] << 8) | q[5],
			    (q[14] << 8) | q[15], (char *)q + 16);
	}
	if ((f = SYM("WirelessDisconnect")) != NULL) (void)f(h, 0, 0, 0, 0);
#undef SYM
}

/* "usb": every device and interface the USB Manager knows.
 * "usb proto <ref> <interface> <0|1>": HID SET_PROTOCOL (0 boot, 1 report). */
static void doUsb(const char *args) {
	USBDeviceRef ref = 0;
	CFragConnectionID conn;
	OSErr err;
	int n = 0;

	if ((err = usbLoad()) != noErr) { failed("USB Manager not available", err); return; }

	/* "usb req REF BM REQ VALUE INDEX LEN": one control request to a device
	 * (all hex but LEN); prints what comes back for an IN request. E.g.
	 * GET_STATUS: 80 0 0 0 2; SET_FEATURE remote wakeup: 0 3 1 0 0. */
	/* "usb reset REF": USBResetDevice, as the hub does for a new device. */
	if (strncmp(args, "reset ", 6) == 0) {
		static USBPB pb;
		EventRecord ev;
		unsigned long end;
		if (!gUsb.reset) { failed("no USBResetDevice", 0); return; }
		memset(&pb, 0, sizeof(pb));
		pb.pbLength = sizeof(pb);
		pb.pbVersion = kUSBCurrentPBVersion;
		pb.usbReference = (USBReference)strtoul(args + 6, NULL, 16);
		pb.usbCompletion = usbDone;
		err = gUsb.reset(&pb);
		if (err < 0) { failed("USBResetDevice", err); return; }
		end = TickCount() + 300;
		while (pb.usbRefcon == 0 && (long)(TickCount() - end) < 0)
			(void)WaitNextEvent(0, &ev, 1, NULL);
		say("USBResetDevice: queued %d, %s, status %d\n", (int)err,
		    pb.usbRefcon ? "completed" : "no completion in 5 s", (int)pb.usbStatus);
		return;
	}
	if (strncmp(args, "req ", 4) == 0) {
		static USBPB pb;
		static UInt8 buf[64];
		unsigned long r, bm, rq, val, idx;
		unsigned len, i;
		EventRecord ev;
		unsigned long end;
		char t[240];
		if (sscanf(args + 4, "%lx %lx %lx %lx %lx %u", &r, &bm, &rq, &val, &idx, &len) != 6 || len > 64) {
			failed("usage: usb req REF BM REQ VALUE INDEX LEN [OUT DATA BYTES]", 0); return;
		}
		memset(&pb, 0, sizeof(pb));
		memset(buf, 0, sizeof(buf));
		if (!(bm & 0x80)) {     /* OUT: hex bytes after LEN are the data, e.g. SET_REPORT */
			const char *q = args + 4; int k;
			char *e;
			for (k = 0; k < 6; k++) { while (*q == ' ') q++; while (*q && *q != ' ') q++; }
			for (i = 0; i < len; i++) { unsigned long v = strtoul(q, &e, 16); if (e == q) break; buf[i] = (UInt8)v; q = e; }
		}
		pb.pbLength = sizeof(pb);
		pb.pbVersion = kUSBCurrentPBVersion;
		pb.usbReference = (USBReference)r;
		pb.usbCompletion = usbDone;
		pb.usb.cntl.BMRequestType = (UInt8)bm;
		pb.usb.cntl.BRequest = (UInt8)rq;
		pb.usb.cntl.WValue = (USBRqValue)val;
		pb.usb.cntl.WIndex = (USBRqIndex)idx;
		pb.usbReqCount = len;
		pb.usbBuffer = len ? buf : NULL;
		err = gUsb.request(&pb);
		if (err < 0) { failed("USBDeviceRequest", err); return; }
		end = TickCount() + 120;
		while (pb.usbRefcon == 0 && (long)(TickCount() - end) < 0)
			(void)WaitNextEvent(0, &ev, 1, NULL);
		if (pb.usbRefcon == 0) { failed("no completion in 2 s", 0); return; }
		sprintf(t, "status %d, %lu byte(s):", (int)pb.usbStatus, (unsigned long)pb.usbActCount);
		for (i = 0; i < pb.usbActCount && i < 64; i++) sprintf(t + strlen(t), " %02x", buf[i]);   /* all of buf */
		strcat(t, "\n");
		say(t);
		return;
	}
	if (strncmp(args, "proto ", 6) == 0) {
		static USBPB pb;
		unsigned long r; unsigned ifc, proto;
		EventRecord ev;
		unsigned long end;
		if (sscanf(args + 6, "%lx %u %u", &r, &ifc, &proto) != 3) {
			failed("usage: usb proto <ref hex> <interface> <0|1>", 0); return;
		}
		memset(&pb, 0, sizeof(pb));
		pb.pbLength = sizeof(pb);
		pb.pbVersion = kUSBCurrentPBVersion;
		pb.usbReference = (USBReference)r;
		pb.usbCompletion = usbDone;
		pb.usbRefcon = 0;
		pb.usb.cntl.BMRequestType = 0x21;   /* host to device, class, interface */
		pb.usb.cntl.BRequest = 0x0B;        /* SET_PROTOCOL */
		pb.usb.cntl.WValue = (USBRqValue)proto;
		pb.usb.cntl.WIndex = (USBRqIndex)ifc;
		pb.usbReqCount = 0;
		pb.usbBuffer = NULL;
		err = gUsb.request(&pb);
		/* A positive result means queued: the completion brings the status. */
		if (err < 0) { failed("USBDeviceRequest", err); return; }
		end = TickCount() + 120;
		while (pb.usbRefcon == 0 && (long)(TickCount() - end) < 0)
			(void)WaitNextEvent(0, &ev, 1, NULL);
		if (pb.usbRefcon == 0) { failed("no completion in 2 s", 0); return; }
		if (pb.usbStatus != noErr) { failed("SET_PROTOCOL failed", pb.usbStatus); return; }
		say("SET_PROTOCOL %u on interface %u of %08lx: done\n", proto, ifc, r);
		return;
	}

	while (gUsb.next(&ref, &conn, kUSBAnyClass, kUSBAnySubClass, kUSBAnyProtocol) == noErr &&
	       n++ < 64) {
		USBDeviceDescriptor dd;
		USBInterfaceDescriptor id;
		USBDeviceRef r2 = ref;
		memset(&dd, 0, sizeof(dd));
		memset(&id, 0, sizeof(id));
		if (gUsb.devDesc(&r2, &dd, sizeof(dd)) == noErr && dd.descType == 1)
			say("%08lx device %04x:%04x class %u/%u/%u\n", (unsigned long)ref,
			    le16(dd.vendor), le16(dd.product), dd.deviceClass,
			    dd.deviceSubClass, dd.protocol);
		else if (r2 = ref, gUsb.ifDesc(&r2, &id, sizeof(id)) == noErr)
			say("%08lx interface %u class %u/%u/%u endpoints %u\n", (unsigned long)ref,
			    id.interfaceNumber, id.interfaceClass, id.interfaceSubClass,
			    id.interfaceProtocol, id.numEndpoints);
		else
			say("%08lx (no descriptor)\n", (unsigned long)ref);
	}
	say("%d found\n", n);
}

static void doOtDhcp(const char *port);
static void doHttp(const char *args);
static void doTcpSend(const char *args);
static void doSerial(const char *args);

/* ---------------------------------------------------------- Bluetooth --- */

/* "record list": the sound input devices. "record SECS [RATE [SIZE]]":
 * record from the headset's sound input as an application would (SPBOpenDevice,
 * SPBRecord); says what came, and saves it as Preferences
 * "os9lives-record.raw" (the samples as the device gave them). */
static void doRecord(const char *arg) {
	Str255 name;
	short i, n = 0;
	long ref = 0, secs, rate = 22050, size = 8, bytes;
	OSErr e;
	Ptr buf;
	SPB spb;
	if (strncmp(arg, "list", 4) == 0) {
		for (i = 1; SPBGetIndexedDevice(i, name, NULL) == noErr; i++) {
			name[name[0] + 1] = 0;
			say("input %d: %s\n", i, (char *)name + 1);
			n++;
		}
		say("%d input devices\n", n);
		return;
	}
	secs = strtol(arg, (char **)&arg, 10);
	if (*arg) rate = strtol(arg, (char **)&arg, 10);
	if (*arg) size = strtol(arg, (char **)&arg, 10);
	if (secs < 1 || secs > 20 || (size != 8 && size != 16)) { failed("usage: record SECS [RATE [SIZE]] (1-20 s, 8 or 16 bit)", 0); return; }
	{       /* the headset's sound input: the name .BtMic is signed in under (Gestalt btMc, src/btmic/btmic.h) */
		long v = 0;
		BtMic *m;
		if (Gestalt(kBtMicMagic, &v) != noErr || !v || (m = (BtMic *)v)->magic != kBtMicMagic || !m->name[0]) { failed("no headset is a sound input (Bluetooth panel: Use for sound input)", 0); return; }
		BlockMoveData(m->name, name, m->name[0] + 1);
	}
	if ((e = SPBOpenDevice(name, siWritePermission, &ref)) != noErr) { failed("SPBOpenDevice", e); return; }
	{
		UnsignedFixed r = (UnsignedFixed)rate << 16;
		short sz = (short)size, one = 1;
		OSErr e1 = SPBSetDeviceInfo(ref, siSampleRate, &r);
		OSErr e2 = SPBSetDeviceInfo(ref, siSampleSize, &sz);
		OSErr e3 = SPBSetDeviceInfo(ref, siTwosComplementOnOff, &one);
		if (e1 || e2 || e3) say("set rate %d, size %d, twos %d\n", e1, e2, e3);
	}
	bytes = secs * rate * (size / 8);
	if ((buf = NewPtrClear(bytes)) == NULL) { (void)SPBCloseDevice(ref); failed("no memory", MemError()); return; }
	memset(&spb, 0, sizeof(spb));
	spb.inRefNum = ref; spb.count = bytes; spb.bufferLength = bytes; spb.bufferPtr = buf;
	{
		unsigned long t0 = TickCount();
		long peak = 0, k, mean, root = 0;
		double sum = 0;
		/* Asynchronous, yielding meanwhile, as a recording dialog does: btd
		 * has to run to call the headset. */
		spb.error = 0;
		e = SPBRecord(&spb, true);
		if (e == noErr) {
			EventRecord ev;
			while (spb.error > 0 && TickCount() - t0 < (unsigned long)(secs + 10) * 60) (void)WaitNextEvent(0, &ev, 1, NULL);
			if (spb.error > 0) (void)SPBStopRecording(ref);
			e = spb.error;
		}
		for (k = 0; k < (long)spb.count; k += size / 8) {
			long v = size == 16 ? *(short *)(buf + k) : (signed char)buf[k];
			if (v < 0) v = -v;
			if (v > peak) peak = v;
			sum += (double)v * v;
		}
		mean = spb.count ? (long)(sum / (spb.count / (size / 8))) : 0;
		while ((root + 1) * (root + 1) <= mean) root++;            /* the rms, no libm */
		say("recorded %lu of %ld bytes in %lu ticks: %d; peak %ld, rms %ld (%ld-bit, %ld Hz, twos)\n",
		    (unsigned long)spb.count, bytes, TickCount() - t0, e, peak, root, size, rate);
	}
	(void)SPBCloseDevice(ref);
	{
		short vRef, fref; long dir; FSSpec fs;
		if (FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &vRef, &dir) == noErr &&
		    (FSMakeFSSpec(vRef, dir, "\pos9lives-record.raw", &fs), FSpCreate(&fs, 'OS9L', 'BINA', smSystemScript), FSpOpenDF(&fs, fsWrPerm, &fref)) == noErr) {
			long c = (long)spb.count;
			(void)SetEOF(fref, 0); (void)FSWrite(fref, &c, buf); FSClose(fref);
		}
	}
	DisposePtr(buf);
}

/* "sdevfile PATH [default] [loud]": an AIFF (16-bit stereo 44.1 kHz, as
 * the test signals scripts/bt/audiotest.py makes) played through the
 * Bluetooth sound output ('sdev' 'o9bt'), or with "default" through
 * whatever the Sound control panel chose. PATH is a full Mac path. The
 * channel's volume is left at unity; "loud" also puts the default output
 * volume at full while it plays. */
static void sdevFile(const char *arg) {
	char path[256], *sp;
	Str255 pp;
	FSSpec spec;
	short ref;
	long len, got, off = 0, frames;
	Handle data;
	OSErr e;
	int useDefault = strstr(arg, " default") != NULL, loud = strstr(arg, " loud") != NULL;
	strncpy(path, arg, sizeof(path) - 1); path[sizeof(path) - 1] = 0;
	if ((sp = strstr(path, " default")) != NULL) *sp = 0;
	if ((sp = strstr(path, " loud")) != NULL) *sp = 0;
	pp[0] = (unsigned char)strlen(path); memcpy(pp + 1, path, pp[0]);
	if ((e = FSMakeFSSpec(0, 0, pp, &spec)) != noErr) { failed("no such file", e); return; }
	if ((e = FSpOpenDF(&spec, fsRdPerm, &ref)) != noErr) { failed("cannot open it", e); return; }
	(void)GetEOF(ref, &len);
	data = TempNewHandle(len, &e);
	if (!data) data = NewHandle(len);
	if (!data) { FSClose(ref); failed("no memory for the file", len); return; }
	HLock(data);
	got = len;
	e = FSRead(ref, &got, *data);
	FSClose(ref);
	if (e != noErr || got != len) { DisposeHandle(data); failed("reading it", e); return; }
	{       /* FORM AIFF: find SSND */
		unsigned char *b = (unsigned char *)*data;
		long i = 12;
		while (i + 8 <= len) {
			long ck = (long)HarnGet32(b + i + 4);
			if (memcmp(b + i, "SSND", 4) == 0) { off = i + 16 + (long)HarnGet32(b + i + 8); break; }
			i += 8 + ((ck + 1) & ~1L);
		}
		if (!off || memcmp(b, "FORM", 4) || memcmp(b + 8, "AIFF", 4)) { DisposeHandle(data); failed("not an AIFF", 0); return; }
	}
	frames = (len - off) / 4;
	{
		ComponentDescription cd;
		Component comp = NULL;
		ExtSoundHeader h;
		SndChannelPtr ch = NULL;
		SndCommand cmd;
		unsigned long t0;
		long dv = -1;
		memset(&cd, 0, sizeof(cd));
		cd.componentType = 'sdev'; cd.componentSubType = 'o9bt';
		if (!useDefault && (comp = FindNextComponent(NULL, &cd)) == NULL) { DisposeHandle(data); say("no Bluetooth sound output registered\n"); return; }
		memset(&h, 0, sizeof(h));
		h.samplePtr = (Ptr)*data + off;
		h.numChannels = 2; h.sampleRate = rate44khz; h.encode = extSH;
		h.numFrames = (unsigned long)frames; h.sampleSize = 16; h.baseFrequency = kMiddleC;
		e = useDefault ? SndNewChannel(&ch, sampledSynth, initStereo, NULL)
		               : SndNewChannel(&ch, kUseOptionalOutputDevice, (long)comp, NULL);
		if (e) { DisposeHandle(data); failed("SndNewChannel", e); return; }
		(void)GetDefaultOutputVolume(&dv);
		if (loud) (void)SetDefaultOutputVolume(0x01000100);
		cmd.cmd = volumeCmd; cmd.param1 = 0; cmd.param2 = 0x01000100;
		(void)SndDoImmediate(ch, &cmd);
		t0 = TickCount();
		cmd.cmd = bufferCmd; cmd.param1 = 0; cmd.param2 = (long)&h;
		e = SndDoCommand(ch, &cmd, false);
		(void)SndDisposeChannel(ch, false);          /* waits for the sound to end */
		if (loud) (void)SetDefaultOutputVolume(dv);
		say("played %ld frames (%ld.%02ld s) through %s: %d, took %lu ticks; default volume %08lx\n",
		    frames, frames / 44100, frames % 44100 * 100 / 44100, useDefault ? "the default output" : "Bluetooth Audio",
		    e, TickCount() - t0, dv);
	}
	DisposeHandle(data);
}

/* "bt": the mini's internal Bluetooth module (05ac:1000 in HID proxy mode).
 *   bt              list Apple Bluetooth-looking devices
 *   bt hci          ask the proxy-mode module to switch to HCI mode (the
 *                   request BlueZ's hid2hci --method=csr sends); it drops off
 *                   the bus and comes back with another product ID
 *   bt open [REF]   configure the HCI-mode device (05ac:8204 on the mini), find
 *                   its event pipe; REF is its deviceRef from the Name Registry
 *                   (Devices:device-tree:pci:usb:hub:interface), since a device
 *                   no driver claimed is not in USBGetNextDeviceByClass's list
 *   bt cmd HEX...   send one HCI command (opcode low, high, length, params)
 *                   and print the events that come back within 1.5 s
 *   bt scan [S]     inquiry for S seconds (devices in pairing mode), background
 *   bt pair ADDR [PIN]  page ADDR, authenticate with PIN (default 0000), take
 *                   the link key; background: follow with "bt log"
 *   bt keep         Write Stored Link Key for the fresh pairing (a module write)
 *   bt log | stop   the background work's log; stop it
 * Read-only use: commands that read. A CSR warm reset (bt cmd 00 fc 13 c2 02
 * 00 09 00 01 00 02 40 00 00 00 00 00 00 00 00 00 00) returns the module to
 * its boot mode, HID proxy. */
static struct {
	int loaded;
	UsbReqFn findIf, setConfig, newIfRef, configIf, findPipe, intRead, abortPipe;
	USBDeviceRef dev;
	USBInterfaceRef iface;
	USBPipeRef pipe;
} gBt;

static OSErr btLoad(void) {
	OSErr err;
	if (gBt.loaded) return noErr;
	if ((err = usbLoad()) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBFindNextInterface", (Ptr *)&gBt.findIf)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBSetConfiguration", (Ptr *)&gBt.setConfig)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBNewInterfaceRef", (Ptr *)&gBt.newIfRef)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBConfigureInterface", (Ptr *)&gBt.configIf)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBFindNextPipe", (Ptr *)&gBt.findPipe)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBIntRead", (Ptr *)&gBt.intRead)) != noErr) return err;
	if ((err = symbolFrom("USBServicesLib", "USBAbortPipeByReference", (Ptr *)&gBt.abortPipe)) != noErr) return err;
	gBt.loaded = 1;
	return noErr;
}

static void btInitPB(USBPB *pb, USBReference ref) {
	memset(pb, 0, sizeof(*pb));
	pb->pbLength = sizeof(*pb);
	pb->pbVersion = kUSBCurrentPBVersion;
	pb->usbReference = ref;
	pb->usbCompletion = usbDone;
}

/* Run an asynchronous USB call to completion (or `ticks`), events pumped. */
static OSStatus btRun(UsbReqFn fn, USBPB *pb, unsigned long ticks) {
	EventRecord ev;
	unsigned long end;
	OSStatus err;
	pb->usbRefcon = 0;
	err = fn(pb);
	if (err < 0) return err;
	end = TickCount() + ticks;
	while (pb->usbRefcon == 0 && (long)(TickCount() - end) < 0)
		(void)WaitNextEvent(0, &ev, 1, NULL);
	if (pb->usbRefcon == 0) return 1;       /* still pending */
	return pb->usbStatus;
}

/* An Apple device that looks like the Bluetooth module: 05ac:1000 (proxy),
 * 05ac:8xxx, or class 0xE0. */
static int btFind(int hciOnly, USBDeviceRef *out, USBDeviceDescriptor *dd) {
	USBDeviceRef ref = 0;
	CFragConnectionID conn;
	int n = 0;
	while (gUsb.next(&ref, &conn, kUSBAnyClass, kUSBAnySubClass, kUSBAnyProtocol) == noErr && n++ < 64) {
		USBDeviceRef r2 = ref;
		uint16_t v, p;
		memset(dd, 0, sizeof(*dd));
		if (gUsb.devDesc(&r2, dd, sizeof(*dd)) != noErr || dd->descType != 1) continue;
		v = le16(dd->vendor); p = le16(dd->product);
		if (dd->deviceClass == 0xE0 || (v == 0x05ac && (p & 0xF000) == 0x8000 && p != 0x8005 && p != 0x8001) ||
		    (!hciOnly && v == 0x05ac && p == 0x1000)) {
			/* After the module restarts the list can keep a stale reference
			 * to it, with no driver behind it: skip those. */
			CFragConnectionID c = 0;
			USBDeviceRef r3 = ref;
			if (gUsb.connId && (gUsb.connId(&r3, &c) != noErr || c == 0)) continue;
			*out = ref;
			return 1;
		}
	}
	return 0;
}

static void btHex(const char *what, const uint8_t *b, uint32_t n) {
	uint32_t i;
	say("%s", what);
	for (i = 0; i < n; i++) say(" %02x", b[i]);
	say("\n");
}

/* The event pipe's read stays queued across calls and requests: aborting
 * one leaves the pipe dead (configuring the interface again revives it). */
static USBPB    gBtRd;
static int      gBtRdPending;
static uint8_t  gBtPkt[64];
static uint8_t  gBtEv[512];
static uint32_t gBtHave;
static uint16_t gBtMaxPacket = 16;

static OSStatus btPipes(int verbose);

/* One whole HCI event into out (its length), or 0 if none came by `end`. */
static uint32_t btEvent(uint8_t *out, unsigned long end) {
	EventRecord e;
	OSStatus err;
	for (;;) {
		if (gBtHave >= 2 && gBtHave >= 2u + gBtEv[1]) {
			uint32_t n = 2u + gBtEv[1];
			memcpy(out, gBtEv, n);
			memmove(gBtEv, gBtEv + n, gBtHave - n);
			gBtHave -= n;
			return n;
		}
		if (!gBt.pipe) return 0;
		if (!gBtRdPending) {
			btInitPB(&gBtRd, gBt.pipe);
			gBtRd.usbBuffer = gBtPkt;
			gBtRd.usbReqCount = gBtMaxPacket;   /* one packet a read */
			err = gBt.intRead(&gBtRd);
			if (err < 0) { say("event read refused (%ld)\n", (long)err); gBt.pipe = 0; return 0; }
			gBtRdPending = 1;
		}
		while (gBtRd.usbRefcon == 0 && (long)(TickCount() - end) < 0)
			(void)WaitNextEvent(0, &e, 1, NULL);
		if (gBtRd.usbRefcon == 0) return 0;
		gBtRdPending = 0;
		if (gBtRd.usbStatus != noErr) {
			say("event pipe error %ld: configuring it again\n", (long)gBtRd.usbStatus);
			(void)btPipes(0);
			return 0;
		}
		if (gBtHave + gBtRd.usbActCount > sizeof(gBtEv)) gBtHave = 0;   /* lost sync: drop */
		memcpy(gBtEv + gBtHave, gBtPkt, gBtRd.usbActCount);
		gBtHave += gBtRd.usbActCount;
	}
}

/* Send one HCI command (opcode, length, parameters already in b). */
static OSStatus btSend(const uint8_t *b, uint32_t n) {
	static USBPB pb;
	btInitPB(&pb, gBt.dev);
	pb.usb.cntl.BMRequestType = 0x20;   /* host to device, class, device */
	pb.usb.cntl.BRequest = 0;
	pb.usbBuffer = (void *)b;
	pb.usbReqCount = n;
	return btRun(gUsb.request, &pb, 120);
}

static OSStatus btSend2(uint16_t op, const uint8_t *par, uint8_t n) {
	static uint8_t b[260];
	b[0] = (uint8_t)op; b[1] = (uint8_t)(op >> 8); b[2] = n;
	if (n) memcpy(b + 3, par, n);
	return btSend(b, 3u + n);
}

/* ---- background work: "bt scan" and "bt pair", run from the main loop;
 * "bt log" shows what happened. */
static char     gBtLog[4000];
static uint32_t gBtLogLen;
static unsigned long gBtT0;

static void btLog(const char *fmt, ...) {
	va_list ap;
	int n;
	if (gBtLogLen > sizeof(gBtLog) - 200) gBtLogLen = 0;     /* wrap */
	n = snprintf(gBtLog + gBtLogLen, sizeof(gBtLog) - gBtLogLen, "%5.1f ",
	             (double)(TickCount() - gBtT0) / 60.0);
	if (n > 0) gBtLogLen += (uint32_t)n;
	va_start(ap, fmt);
	n = vsnprintf(gBtLog + gBtLogLen, sizeof(gBtLog) - gBtLogLen, fmt, ap);
	va_end(ap);
	if (n > 0) gBtLogLen += (uint32_t)n;
	if (gBtLogLen >= sizeof(gBtLog)) gBtLogLen = sizeof(gBtLog) - 1;
}

enum { kBtIdle, kBtScan, kBtConnect, kBtAuth, kBtDone };
static struct {
	int state;
	unsigned long deadline;
	uint8_t addr[6];        /* little-endian, as HCI carries it */
	char pin[17];
	uint16_t handle;
	int haveHandle, haveKey;
	uint8_t key[16], keyType;
	uint8_t keyAddr[6];
} gBp;

static void btAddrText(char *t, const uint8_t *a) {
	sprintf(t, "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
}

static int btParseAddr(const char *s, uint8_t *a) {
	unsigned v[6];
	int i;
	if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return 0;
	for (i = 0; i < 6; i++) a[5 - i] = (uint8_t)v[i];
	return 1;
}

static void btFinish(const char *why) {
	if (gBp.haveHandle) {
		uint8_t d[3];
		d[0] = (uint8_t)gBp.handle; d[1] = (uint8_t)(gBp.handle >> 8); d[2] = 0x13;
		(void)btSend2(0x0406, d, 3);          /* Disconnect, remote user ended */
		gBp.haveHandle = 0;
	}
	btLog("%s\n", why);
	gBp.state = kBtIdle;
}

/* One event for the background work. */
static void btHandle(const uint8_t *e, uint32_t n) {
	char t[20];
	uint8_t r[23];
	switch (e[0]) {
	case 0x01:      /* Inquiry Complete */
		if (gBp.state == kBtScan) { gBp.state = kBtIdle; btLog("scan done (status %u)\n", e[2]); }
		return;
	case 0x02: {    /* Inquiry Result: n x (addr 6, psrm, 2 reserved, class 3, clock 2) */
		unsigned k, cnt = e[2];
		for (k = 0; k < cnt && 3 + 14 * (k + 1) <= n; k++) {
			const uint8_t *q = e + 3 + 6 * k;
			const uint8_t *c = e + 3 + 9 * cnt + 3 * k;
			btAddrText(t, q);
			btLog("found %s class %02x%02x%02x%s\n", t, c[2], c[1], c[0],
			      (c[1] & 0x1F) == 5 ? (c[0] & 0x40 ? " (keyboard)" : c[0] & 0x80 ? " (mouse)" : " (HID)") : "");
		}
		return;
	}
	case 0x03:      /* Connection Complete: status, handle, addr, link, encryption */
		if (gBp.state != kBtConnect) break;
		if (e[2] != 0) { btFinish("connection failed"); btLog("  status %u (4 = page timeout: not in range or not in pairing mode)\n", e[2]); return; }
		gBp.handle = (uint16_t)(e[3] | (e[4] << 8)) & 0x0FFF;
		gBp.haveHandle = 1;
		btLog("connected, handle %u; asking for authentication\n", gBp.handle);
		r[0] = (uint8_t)gBp.handle; r[1] = (uint8_t)(gBp.handle >> 8);
		(void)btSend2(0x0411, r, 2);
		gBp.state = kBtAuth;
		return;
	case 0x05:      /* Disconnection Complete */
		btLog("disconnected (reason %u)\n", n > 5 ? e[5] : 0);
		gBp.haveHandle = 0;
		if (gBp.state == kBtConnect || gBp.state == kBtAuth) btFinish("pairing ended by disconnection");
		return;
	case 0x06:      /* Authentication Complete */
		if (gBp.state != kBtAuth) break;
		if (e[2] == 0 && gBp.haveKey) {
			btFinish("PAIRED: link key held; \"bt keep\" stores it in the module");
			gBp.state = kBtDone;
		} else {
			btLog("authentication status %u (5 = wrong PIN, 6 = no key)\n", e[2]);
			btFinish("pairing failed");
		}
		return;
	case 0x16:      /* PIN Code Request */
		memcpy(r, e + 2, 6);
		r[6] = (uint8_t)strlen(gBp.pin);
		memset(r + 7, 0, 16);
		memcpy(r + 7, gBp.pin, r[6]);
		(void)btSend2(0x040D, r, 23);
		btLog("PIN asked for: answered \"%s\" (a keyboard wants it typed on it, then Return)\n", gBp.pin);
		return;
	case 0x17:      /* Link Key Request: we have none, so a PIN pairing follows */
		(void)btSend2(0x040C, e + 2, 6);
		btLog("link key asked for: none given\n");
		return;
	case 0x18:      /* Link Key Notification: addr, key, type */
		memcpy(gBp.keyAddr, e + 2, 6);
		memcpy(gBp.key, e + 8, 16);
		gBp.keyType = n > 24 ? e[24] : 0;
		gBp.haveKey = 1;
		btAddrText(t, gBp.keyAddr);
		btLog("link key for %s (type %u) received\n", t, gBp.keyType);
		return;
	case 0x0F:      /* Command Status */
		if (e[2] != 0) btLog("command %02x%02x refused, status %u\n", e[5], e[4], e[2]);
		if (e[2] != 0 && (gBp.state == kBtConnect || gBp.state == kBtScan)) btFinish("stopped");
		return;
	case 0x0E:      /* Command Complete */
		if (n > 5 && e[5] != 0) btLog("command %02x%02x status %u\n", e[4], e[3], e[5]);
		return;
	}
	{
		uint32_t i;
		char h[100];
		int k = 0;
		for (i = 0; i < n && i < 30; i++) k += sprintf(h + k, " %02x", e[i]);
		btLog("event%s\n", h);
	}
}

/* From the main loop: drain events while background work runs. */
static void btTick(void) {
	static uint8_t e[300];
	uint32_t n;
	if (gBp.state != kBtScan && gBp.state != kBtConnect && gBp.state != kBtAuth) return;
	while ((n = btEvent(e, TickCount())) != 0) btHandle(e, n);
	if ((gBp.state == kBtConnect || gBp.state == kBtAuth || gBp.state == kBtScan) &&
	    (long)(TickCount() - gBp.deadline) >= 0)
		btFinish("timed out");
}

/* (Re)configure the open interface and find its event pipe. An aborted
 * interrupt read leaves the pipe dead; configuring again gives fresh pipes. */
static OSStatus btPipes(int verbose) {
	static USBPB pb;
	OSStatus err;
	if (gBtRdPending && gBt.pipe) {
		EventRecord e;
		unsigned long t = TickCount() + 30;
		btInitPB(&pb, gBt.pipe);
		(void)gBt.abortPipe(&pb);
		while (gBtRd.usbRefcon == 0 && (long)(TickCount() - t) < 0) (void)WaitNextEvent(0, &e, 1, NULL);
	}
	gBtRdPending = 0;
	gBtHave = 0;
	btInitPB(&pb, gBt.iface);
	pb.usbOther = 0;
	err = btRun(gBt.configIf, &pb, 120);
	if (err != noErr) { failed("USBConfigureInterface", err); return err; }
	if (verbose) say("interface configured: %u pipes\n", pb.usbOther);
	btInitPB(&pb, gBt.iface);
	pb.usbFlags = kUSBIn;
	pb.usbClassType = kUSBInterrupt;
	err = btRun(gBt.findPipe, &pb, 120);
	if (err != noErr) { failed("USBFindNextPipe (interrupt in)", err); gBt.pipe = 0; return err; }
	gBt.pipe = pb.usbReference;
	gBtMaxPacket = pb.usb.cntl.WValue && pb.usb.cntl.WValue <= sizeof(gBtPkt) ? pb.usb.cntl.WValue : 16;
	if (verbose) say("event pipe %08lx, max packet %u\n", (unsigned long)gBt.pipe, pb.usb.cntl.WValue);
	return noErr;
}

static void doBt(const char *args) {
	static USBPB pb;
	static uint8_t buf[300], ev[300];
	USBDeviceDescriptor dd;
	USBDeviceRef ref;
	OSStatus err;

	if ((err = btLoad()) != noErr) { failed("USB Services not available", err); return; }

	if (args[0] == 0) {
		USBDeviceRef r = 0;
		CFragConnectionID conn;
		int n = 0, found = 0;
		while (gUsb.next(&r, &conn, kUSBAnyClass, kUSBAnySubClass, kUSBAnyProtocol) == noErr && n++ < 64) {
			USBDeviceRef r2 = r;
			memset(&dd, 0, sizeof(dd));
			if (gUsb.devDesc(&r2, &dd, sizeof(dd)) != noErr || dd.descType != 1) continue;
			if (le16(dd.vendor) != 0x05ac && dd.deviceClass != 0xE0) continue;
			say("%08lx %04x:%04x class %u/%u/%u release %04x\n", (unsigned long)r, le16(dd.vendor),
			    le16(dd.product), dd.deviceClass, dd.deviceSubClass, dd.protocol, le16(dd.devRel));
			found++;
		}
		say("%d Apple/wireless devices; open: dev %08lx pipe %08lx\n", found,
		    (unsigned long)gBt.dev, (unsigned long)gBt.pipe);
		return;
	}
	if (strcmp(args, "hci") == 0) {
		if (!btFind(0, &ref, &dd) || le16(dd.product) != 0x1000) { failed("no 05ac:1000 (proxy mode) device", 0); return; }
		btInitPB(&pb, ref);
		pb.usb.cntl.BMRequestType = 0x40;   /* host to device, vendor, device */
		pb.usb.cntl.BRequest = 0;
		pb.usb.cntl.WValue = 0;             /* 0: HCI */
		pb.usb.cntl.WIndex = 0;
		err = btRun(gUsb.request, &pb, 120);
		/* The device may go away before it answers: an error here is normal. */
		say("switch request to %08lx: status %ld; give it a few seconds, then \"bt\"\n",
		    (unsigned long)ref, (long)err);
		gBt.dev = 0; gBt.pipe = 0; gBt.iface = 0;
		gBtRdPending = 0; gBtHave = 0; gBp.state = kBtIdle;
		return;
	}
	if (strncmp(args, "open", 4) == 0) {
		uint16_t cfg, ifn;
		unsigned long given;
		/* A device no driver claimed is not in USBGetNextDeviceByClass's list:
		 * take its deviceRef from the Name Registry ("registry find interface"). */
		if (sscanf(args + 4, "%lx", &given) == 1) ref = (USBDeviceRef)given;
		else if (!btFind(1, &ref, &dd)) { failed("no HCI-mode device listed: bt open <deviceRef from the registry>", 0); return; }
		gBt.dev = ref;
		btInitPB(&pb, ref);
		pb.usbClassType = 0xE0; pb.usbSubclass = 0; pb.usbProtocol = 0;
		pb.usbOther = 0xFF;
		err = btRun(gBt.findIf, &pb, 120);
		if (err != noErr) { failed("USBFindNextInterface", err); return; }
		cfg = pb.usb.cntl.WValue; ifn = pb.usb.cntl.WIndex;
		say("interface %u in configuration %u: class %u/%u/%u\n", ifn, cfg,
		    pb.usbClassType, pb.usbSubclass, pb.usbProtocol);
		btInitPB(&pb, ref);
		pb.usb.cntl.WValue = cfg;
		err = btRun(gBt.setConfig, &pb, 120);
		if (err != noErr) { failed("USBSetConfiguration", err); return; }
		say("configuration %u set: %u interfaces\n", cfg, pb.usbOther);
		btInitPB(&pb, ref);
		pb.usb.cntl.WIndex = ifn;
		err = btRun(gBt.newIfRef, &pb, 120);
		if (err != noErr) { failed("USBNewInterfaceRef", err); return; }
		gBt.iface = pb.usbReference;
		(void)btPipes(1);
		return;
	}
	if (strncmp(args, "cmd ", 4) == 0) {
		const char *p = args + 4;
		uint32_t n = 0, events = 0, k2;
		unsigned long end;
		unsigned v;
		int k;
		if (!gBt.pipe) { failed("bt open first", 0); return; }
		if (gBp.state != kBtIdle && gBp.state != kBtDone) { failed("a scan or pairing is running (bt log)", 0); return; }
		while (sscanf(p, "%x%n", &v, &k) == 1 && n < sizeof(buf)) { buf[n++] = (uint8_t)v; p += k; }
		if (n < 3 || buf[2] != n - 3) { failed("give opcode-low opcode-high length params...", (long)n); return; }
		err = btSend(buf, n);
		if (err != noErr) { failed("sending the command", err); return; }
		btHex("sent:", buf, n);
		end = TickCount() + 90;
		while (events < 12 && (k2 = btEvent(ev, end)) != 0) {
			btHex("event:", ev, k2);
			events++;
			/* Command Complete / failed Command Status for our opcode, or a
			 * CSR BCCMD reply, ends it. */
			if ((ev[0] == 0xFF && buf[0] == 0x00 && buf[1] == 0xFC) ||
			    (ev[0] == 0x0E && k2 >= 5 && ev[3] == buf[0] && ev[4] == buf[1]) ||
			    (ev[0] == 0x0F && k2 >= 6 && ev[4] == buf[0] && ev[5] == buf[1] && ev[2] != 0)) break;
		}
		if (events == 0) say("no event in 1.5 s\n");
		return;
	}
	if (strncmp(args, "scan", 4) == 0) {
		int secs = 10;
		uint8_t q[5] = { 0x33, 0x8B, 0x9E, 0, 0 };   /* general inquiry access code */
		if (!gBt.pipe) { failed("bt open first", 0); return; }
		(void)sscanf(args + 4, "%d", &secs);
		if (secs < 2) secs = 2;
		if (secs > 60) secs = 60;
		q[3] = (uint8_t)((secs * 100 + 127) / 128);
		gBtLogLen = 0; gBtT0 = TickCount();
		gBp.state = kBtScan;
		gBp.deadline = TickCount() + (unsigned long)(secs + 5) * 60;
		err = btSend2(0x0401, q, 5);
		if (err != noErr) { gBp.state = kBtIdle; failed("Inquiry", err); return; }
		say("scanning for %d s (devices must be in pairing mode); \"bt log\" for results\n", secs);
		return;
	}
	if (strncmp(args, "pair ", 5) == 0) {
		char pin[40] = "0000";
		char a2[24];
		uint8_t c[13];
		if (!gBt.pipe) { failed("bt open first", 0); return; }
		if (sscanf(args + 5, "%23s %16s", a2, pin) < 1 || !btParseAddr(a2, gBp.addr)) {
			failed("bt pair AA:BB:CC:DD:EE:FF [PIN, default 0000]", 0); return;
		}
		strncpy(gBp.pin, pin, 16); gBp.pin[16] = 0;
		gBp.haveKey = 0; gBp.haveHandle = 0;
		gBtLogLen = 0; gBtT0 = TickCount();
		memcpy(c, gBp.addr, 6);
		c[6] = 0x18; c[7] = 0xCC;            /* DM1 DH1 DM3 DH3 DM5 DH5 */
		c[8] = 0x01; c[9] = 0x00;            /* page scan repetition R1, reserved */
		c[10] = 0; c[11] = 0;                /* clock offset unknown */
		c[12] = 0x01;                        /* role switch allowed */
		gBp.state = kBtConnect;
		gBp.deadline = TickCount() + 90UL * 60;
		btAddrText(a2, gBp.addr);
		btLog("paging %s, PIN \"%s\"\n", a2, gBp.pin);
		err = btSend2(0x0405, c, 13);
		if (err != noErr) { gBp.state = kBtIdle; failed("Create Connection", err); return; }
		say("pairing with %s in the background; \"bt log\" to follow it\n", a2);
		return;
	}
	if (strcmp(args, "keep") == 0) {
		/* Write Stored Link Key: one key into the module's link-key store. */
		uint8_t w[23];
		uint32_t k2;
		char t[20];
		if (gBp.state != kBtDone || !gBp.haveKey) { failed("no fresh pairing to keep", 0); return; }
		w[0] = 1;
		memcpy(w + 1, gBp.keyAddr, 6);
		memcpy(w + 7, gBp.key, 16);
		err = btSend2(0x0C11, w, 23);
		if (err != noErr) { failed("Write Stored Link Key", err); return; }
		k2 = btEvent(ev, TickCount() + 90);
		btAddrText(t, gBp.keyAddr);
		if (k2 >= 7 && ev[0] == 0x0E && ev[5] == 0)
			say("link key for %s stored (%u written)\n", t, ev[6]);
		else { btHex("unexpected:", ev, k2); failed("not stored", 0); }
		return;
	}
	if (strcmp(args, "log") == 0) {
		say("%.*s", (int)gBtLogLen, gBtLog);
		say("[state %d]\n", gBp.state);
		return;
	}
	if (strcmp(args, "stop") == 0) { btFinish("stopped by request"); say("stopped\n"); return; }
	failed("bt [hci | open [REF] | cmd HEX... | scan [S] | pair ADDR [PIN] | keep | log | stop]", 0);
}

/* "say voices" | "say stop" | "say busy" | "say [voice] text": the Speech
 * Manager, loaded at run time (SpeechLib, from the Extensions folder) so the
 * harness still starts without it. The voice is the first word when it names
 * an installed voice (case ignored; '_' for a space, as in Bad_News). */
static struct {
	int loaded;
	OSErr (*count)(short *);
	OSErr (*ind)(short, VoiceSpec *);
	OSErr (*desc)(const VoiceSpec *, VoiceDescription *, long);
	OSErr (*newChan)(VoiceSpec *, SpeechChannel *);
	OSErr (*dispose)(SpeechChannel);
	OSErr (*speak)(SpeechChannel, const void *, unsigned long);
	OSErr (*stop)(SpeechChannel);
	short (*busy)(void);
} gSp;

static OSErr speechLoad(void) {
	OSErr err;
	if (gSp.loaded) return noErr;
	if ((err = symbolFrom("SpeechLib", "CountVoices", (Ptr *)&gSp.count)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "GetIndVoice", (Ptr *)&gSp.ind)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "GetVoiceDescription", (Ptr *)&gSp.desc)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "NewSpeechChannel", (Ptr *)&gSp.newChan)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "DisposeSpeechChannel", (Ptr *)&gSp.dispose)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "SpeakText", (Ptr *)&gSp.speak)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "StopSpeech", (Ptr *)&gSp.stop)) != noErr) return err;
	if ((err = symbolFrom("SpeechLib", "SpeechBusy", (Ptr *)&gSp.busy)) != noErr) return err;
	gSp.loaded = 1;
	return noErr;
}

static int voiceNameIs(const unsigned char *name, const char *word, size_t len) {
	size_t i;
	if (name[0] != len) return 0;
	for (i = 0; i < len; i++) {
		char a = (char)name[1 + i], b = word[i] == '_' ? ' ' : word[i];
		if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
		if (a != b) return 0;
	}
	return 1;
}

static void doSay(const char *args) {
	static SpeechChannel chan;
	static char text[300];
	static VoiceDescription d;
	VoiceSpec spec, *use = NULL;
	short n = 0, i;
	OSErr err;
	const char *sp;

	if ((err = speechLoad()) != noErr) { failed("Speech Manager not available", err); return; }
	if (strcmp(args, "busy") == 0) { say("speech busy: %d\n", (int)gSp.busy()); return; }
	if (strcmp(args, "stop") == 0) {
		if (chan) gSp.stop(chan);
		say("stopped\n");
		return;
	}
	if ((err = gSp.count(&n)) != noErr) { failed("CountVoices", err); return; }
	if (strcmp(args, "voices") == 0 || args[0] == 0) {
		say("%d voices:\n", (int)n);
		for (i = 1; i <= n; i++) {
			if (gSp.ind(i, &spec) != noErr || gSp.desc(&spec, &d, sizeof(d)) != noErr) continue;
			say("  %-16.*s %s, age %d\n", d.name[0], (const char *)d.name + 1,
			    d.gender == 1 ? "male" : d.gender == 2 ? "female" : "neuter", (int)d.age);
		}
		return;
	}
	/* First word a voice? */
	sp = strchr(args, ' ');
	if (sp) {
		for (i = 1; i <= n; i++) {
			if (gSp.ind(i, &spec) != noErr || gSp.desc(&spec, &d, sizeof(d)) != noErr) continue;
			if (voiceNameIs(d.name, args, (size_t)(sp - args))) { use = &spec; args = sp + 1; break; }
		}
	}
	if (chan) { gSp.stop(chan); gSp.dispose(chan); chan = NULL; }
	if ((err = gSp.newChan(use, &chan)) != noErr) { chan = NULL; failed("NewSpeechChannel", err); return; }
	strncpy(text, args, sizeof(text) - 1);      /* must outlive the call: speech is asynchronous */
	text[sizeof(text) - 1] = 0;
	if ((err = gSp.speak(chan, text, strlen(text))) != noErr) { failed("SpeakText", err); return; }
	if (use) say("speaking as %.*s (busy %d)\n", d.name[0], (const char *)d.name + 1, (int)gSp.busy());
	else say("speaking in the default voice (busy %d)\n", (int)gSp.busy());
}

/* ------------------------------------------------------- sleep probe --- */

/* Why a sleep does not happen: what the Power Manager says the machine can do,
 * the sleep queue (who gets asked), and a queue entry of our own that records
 * every message it is sent. 68k traps run from a tiny 68k routine, as xpram. */
enum {
	kTrapProcInfo = kCStackBased | RESULT_SIZE(SIZE_CODE(4)) |
	                STACK_ROUTINE_PARAMETER(1, SIZE_CODE(4))
};

static long trap68k(uint16_t loadD0, uint16_t trap, void *a0) {
	/* move.l 4(sp),a0; moveq #n,d0 (or nop); trap; rts */
	uint16_t code[6] = { 0x206F, 0x0004, loadD0, trap, 0x4E75, 0x4E71 };
	UniversalProcPtr upp;
	long r;
	Ptr m = NewPtrSys(sizeof(code));
	if (m == NULL) return memFullErr;
	BlockMove(code, m, sizeof(code));
	(void)FlushCodeCacheRange(m, sizeof(code));
	upp = NewRoutineDescriptor((ProcPtr)m, kTrapProcInfo, kM68kISA);
	if (upp == NULL) { DisposePtr(m); return memFullErr; }
	r = (long)CallUniversalProc(upp, kTrapProcInfo, a0);
	DisposeRoutineDescriptor(upp);
	DisposePtr(m);
	return r;
}

#define kSleepLogMax 32
static SleepQRec gSleepRec;
static Boolean gSleepRecIn;
static volatile UInt32 gSleepLogN;
static volatile UInt32 gSleepLog[kSleepLogMax][2];   /* message, ticks */

static long SleepProbe(long message, SleepQRecPtr rec) {
	UInt32 i = gSleepLogN;
	(void)rec;
	if (i < kSleepLogMax) {
		gSleepLog[i][0] = (UInt32)message;
		gSleepLog[i][1] = (UInt32)TickCount();
		gSleepLogN = i + 1;
	}
	return 0;   /* never refuse */
}

static void sleepProbeRemove(void) {
	if (gSleepRecIn) {
		(void)trap68k(0x4E71, 0xA48A, &gSleepRec);   /* _SleepQRemove */
		gSleepRecIn = false;
	}
}

static int okPtr(UInt32 v) {
	return v >= 0x1000 && (v & 1) == 0 && v < (UInt32)LMGetMemTop() - 16;
}

static void powerInfo(void) {
	static const char *const bits[] = {
		"wakeupTimer", "sharedModem", "procCycling", "mustCycle", "reducedSpeed",
		"dynSpeed", "scsiDiskMode", "batteryTime", "wakeOnRing", "dimming",
		"startupTimer", "chargeNotify", "dimSuspend", "wakeOnNet", "wakeOnLid",
		"pciPowerOff", "deepSleep", "SLEEP", "serverMode", "ups"
	};
	long f = trap68k(0x7001, 0xA09E, NULL);   /* PMFeatures */
	long ad = trap68k(0x7021, 0xA09E, NULL);  /* IsAutoSlpControlDisabled */
	UInt32 base = *(UInt32 *)0x0D18;            /* PMgrBase */
	unsigned i;

	say("PMFeatures 0x%08lx:", (unsigned long)f);
	for (i = 0; i < 20; i++) if (f & (1L << i)) say(" %s", bits[i]);
	say("\nauto-sleep control disabled: %ld\nPMgrBase 0x%08lx\n", ad, (unsigned long)base);
	{   /* the idle timer: Energy Saver's timeout and the last of each activity */
		typedef OSErr (*LastActFn)(ActivityInfo *);
		typedef UInt8 (*SleepToFn)(void);
		Ptr f = NULL, g = NULL; int k;
		static const char *const kAct[4] = { "overall", "user", "network", "disk" };
		if (symbolFrom("PowerMgrLib", "GetSleepTimeout", &g) != noErr || !g) (void)symbolFrom("InterfaceLib", "GetSleepTimeout", &g);
		if (symbolFrom("PowerMgrLib", "GetLastActivity", &f) != noErr || !f) (void)symbolFrom("InterfaceLib", "GetLastActivity", &f);
		if (g) { UInt8 t = ((SleepToFn)g)(); say("sleep timeout: %u x 15 s (%u min)\n", t, t / 4); }
		else say("sleep timeout: GetSleepTimeout not found\n");
		if (f) for (k = 0; k < 4; k++) {
			ActivityInfo ai; OSErr e;
			ai.ActivityType = (short)k; ai.ActivityTime = 0;
			e = ((LastActFn)f)(&ai);
			say("last %s activity: %s%lu s ago\n", kAct[k], e ? "(error) " : "", (unsigned long)((TickCount() - ai.ActivityTime) / 60));
		}
		else say("GetLastActivity not found\n");
	}
	say("probe: %s, %lu message(s)\n", gSleepRecIn ? "in the sleep queue" : "not installed",
	    (unsigned long)gSleepLogN);
	for (i = 0; i < gSleepLogN && i < kSleepLogMax; i++)
		say("  msg %lu at tick %lu\n", (unsigned long)gSleepLog[i][0],
		    (unsigned long)gSleepLog[i][1]);

	/* The queue header: a longword in the Power Manager's globals from which
	 * the links lead to our own entry, which was appended last. */
	if (gSleepRecIn && okPtr(base)) {
		UInt32 off, head = 0;
		for (off = 0; off < 0x1000 && !head; off += 2) {
			UInt32 v = *(UInt32 *)(base + off), q = v;
			int hops = 0;
			if (!okPtr(v)) continue;
			while (okPtr(q) && hops++ < 64 && q != (UInt32)&gSleepRec)
				q = *(UInt32 *)q;
			if (q == (UInt32)&gSleepRec) { head = v; say("queue head at PMgrBase+0x%lx\n", (unsigned long)off); }
		}
		for (i = 0; head && i < 64; i++) {
			SleepQRec *r = (SleepQRec *)head;
			UInt32 upp = (UInt32)r->sleepQProc, code = upp;
			int isa = -1;
			if (okPtr(upp) && *(UInt16 *)upp == 0xAAFE) {
				isa = *(UInt8 *)(upp + 17);
				code = *(UInt32 *)(upp + 20);
				if (isa == 1 && okPtr(code)) code = *(UInt32 *)code;   /* TVector */
			}
			say("  entry 0x%08lx type %d flags 0x%04x proc 0x%08lx %s code 0x%08lx%s\n",
			    (unsigned long)head, r->sleepQType, (unsigned)(UInt16)r->sleepQFlags,
			    (unsigned long)upp, isa == 1 ? "ppc" : isa == 0 ? "68k" : "raw",
			    (unsigned long)code, head == (UInt32)&gSleepRec ? " (ours)" : "");
			head = (UInt32)r->sleepQLink;
			if (!okPtr(head)) break;
		}
	}
}

static void powerWatch(void) {
	if (gSleepRecIn) { gSleepLogN = 0; say("already watching; log cleared\n"); return; }
	memset(&gSleepRec, 0, sizeof(gSleepRec));
	gSleepRec.sleepQType = sleepQType;
	gSleepRec.sleepQProc = NewSleepQUPP(SleepProbe);
	gSleepLogN = 0;
	if (gSleepRec.sleepQProc == NULL) { failed("no memory", memFullErr); return; }
	(void)trap68k(0x4E71, 0xA28A, &gSleepRec);   /* _SleepQInstall */
	gSleepRecIn = true;
	say("sleep probe installed; messages: 1 request 2 demand 3 wake 4 revoke 5 deny 6 now\n");
}

/* The Power Manager's device power handlers (NativePowerMgrLib 2.54): the list
 * heads are PMgrBase+0x308 (and +0x30c), each entry 0x58 bytes: +0 link, +4
 * handler, +8 flags (bit 0: a native driver, called by refNum at +0x24), +0xc
 * refCon, +0x14 RegEntryID, +0x28 name. A sleep request goes to every entry;
 * any one answering kPowerMgtRequestDenied (-13010) stops the sleep. */
static void powerHandlers(void) {
	UInt32 base = *(UInt32 *)0x0D18;
	int list, i;
	if (!okPtr(base)) { failed("no PMgrBase", 0); return; }
	for (list = 0; list < 2; list++) {
		UInt32 e = *(UInt32 *)(base + 0x308 + 4 * list);
		say("list +0x%x:\n", 0x308 + 4 * list);
		for (i = 0; okPtr(e) && i < 64; i++) {
			char name[0x31], path[256];
			RegEntryID id;
			memcpy(name, (char *)e + 0x28, 0x30);
			name[0x30] = 0;
			memcpy(&id, (char *)e + 0x14, sizeof(id));
			path[0] = 0;
			if (RegistryCStrEntryToPath(&id, path, sizeof(path)) != noErr) strcpy(path, "?");
			{
				UInt32 reg[5] = { 0 };
				RegPropertyValueSize sz = sizeof(reg);
				if (path[0] != '?' && RegistryPropertyGet(&id, "reg", reg, &sz) == noErr && sz >= 4) {
					size_t l = strlen(path);
					snprintf(path + l, sizeof(path) - l, " [dev %lx fn %lx]",
					         (unsigned long)((reg[0] >> 11) & 0x1f), (unsigned long)((reg[0] >> 8) & 7));
				}
			}
			say("  %-12s flags 0x%lx proc 0x%08lx ref %d  %s\n", name,
			    (unsigned long)*(UInt32 *)(e + 8), (unsigned long)*(UInt32 *)(e + 4),
			    *(short *)(e + 0x24), path);
			e = *(UInt32 *)e;
		}
	}
}

typedef OSStatus (*PwrHandlerFn)(UInt32 message, void *param, UInt32 refCon, RegEntryID *entry);

/* Ask each handler, as a sleep would: kSleepRequest, then kSleepRevoke to
 * every one asked (what the Power Manager does when one refuses). */
static void powerAsk(void) {
	UInt32 base = *(UInt32 *)0x0D18, e;
	int i;
	if (!okPtr(base)) { failed("no PMgrBase", 0); return; }
	e = *(UInt32 *)(base + 0x308);
	for (i = 0; okPtr(e) && i < 64; i++, e = *(UInt32 *)e) {
		char name[0x31];
		UInt32 param = 0;
		OSStatus r1, r2;
		PwrHandlerFn fn = (PwrHandlerFn)*(UInt32 *)(e + 4);
		memcpy(name, (char *)e + 0x28, 0x30);
		name[0x30] = 0;
		if ((*(UInt32 *)(e + 8) & 1) || !okPtr((UInt32)fn)) { say("  %-12s skipped (native driver)\n", name); continue; }
		r1 = fn(kSleepRequest, &param, *(UInt32 *)(e + 0xc), (RegEntryID *)(e + 0x14));
		param = 0;
		r2 = fn(kSleepRevoke, &param, *(UInt32 *)(e + 0xc), (RegEntryID *)(e + 0x14));
		say("  %-12s request %ld, revoke %ld%s\n", name, (long)r1, (long)r2,
		    r1 == kPowerMgtRequestDenied ? "   <-- REFUSES SLEEP" : "");
	}
}

/* The ROM's PCI check before sleep (GatherPCIPowerOffData): every entry with
 * AAPL,slot-name that has a driver,AAPL,MacOS,PowerPC property must have a
 * power handler, or sleep turns into doze with "a device installed which does
 * not support sleep". */
static void powerSlots(void) {
	static const char *const props[] = { "AAPL,slot-name", "AAPL,skip-slot-name-check" };
	UInt32 base = *(UInt32 *)0x0D18;
	int k;
	for (k = 0; k < 2; k++) {
		RegEntryIter it;
		RegEntryID e;
		Boolean done = false;
		if (RegistryEntryIterateCreate(&it) != noErr) { failed("iterate", 0); return; }
		for (;;) {
			char path[256], slot[64];
			RegPropertyValueSize sz;
			Boolean hasDrv, hasHandler = false;
			UInt32 h;
			if (RegistryEntrySearch(&it, kRegIterContinue, &e, &done, props[k], NULL, 0) != noErr || done) break;
			path[0] = 0; slot[0] = 0;
			(void)RegistryCStrEntryToPath(&e, path, sizeof(path));
			sz = sizeof(slot) - 1;
			if (k == 0 && RegistryPropertyGet(&e, "AAPL,slot-name", slot, &sz) == noErr) slot[sz] = 0;
			hasDrv = RegistryPropertyGetSize(&e, "driver,AAPL,MacOS,PowerPC", &sz) == noErr;
			for (h = okPtr(base) ? *(UInt32 *)(base + 0x308) : 0; okPtr(h); h = *(UInt32 *)h)
				if (RegistryEntryIDCompare(&e, (RegEntryID *)(h + 0x14))) { hasHandler = true; break; }
			say("  %s [%s]: rom driver %s, power handler %s%s\n", path, k ? "skip-check" : slot,
			    hasDrv ? "yes" : "no", hasHandler ? "yes" : "no",
			    hasDrv && !hasHandler ? "   <-- BLOCKS SLEEP" : "");
			RegistryEntryIDDispose(&e);
		}
		RegistryEntryIterateDispose(&it);
	}
}

/* The ROM's record of its last PCI power-off check (GatherPCIPowerOffData,
 * state at TOC+0x1774 in NativePowerMgrLib): +4 aux-current limit, +0x14 time
 * base, +0x18 bit 0 = all devices can be powered off, +0x1c count, +0x20 list,
 * +0x28 aux total, +0x2c longest delay. Each 0x124-byte record: +0 link, +4
 * info (+0 1, +4 RegEntryID, +0x14 flags, +0x18 delay, +0x1c aux, ...). */
static void powerPci(void) {
	CFragConnectionID conn;
	Ptr main, addr;
	Str255 err;
	CFragSymbolClass cls;
	UInt32 toc, st, r, now;
	int i;
	toc = 0;
	if (GetSharedLibrary("\pNativePowerMgrLib", kPowerPCCFragArch, kFindCFrag, &conn, &main, err) == noErr &&
	    FindSymbol(conn, "\pIsPCIPowerOffDisabled", &addr, &cls) == noErr)
		toc = ((UInt32 *)addr)[1];
	if (toc == 0) {
		/* Its TOC holds the globals pointer at +0x1d60 and itself at +0x3a0. */
		UInt32 pm = *(UInt32 *)0x0D18, a, lim = (UInt32)LMGetMemTop() - 0x2000;
		for (a = 0x3000; a < lim; a += 4)
			if (*(UInt32 *)a == pm && a >= 0x1d60 && *(UInt32 *)(a - 0x1d60 + 0x3a0) == a - 0x1d60) {
				toc = a - 0x1d60; break;
			}
	}
	if (toc == 0) { failed("NativePowerMgrLib data not found", 0); return; }
	st = toc + 0x1774;
	GetDateTime(&now);
	say("TOC 0x%08lx state 0x%08lx; now %lu\n", (unsigned long)toc, (unsigned long)st, (unsigned long)now);
	for (i = 0; i < 0x30; i += 4) say("  +%02x %08lx\n", i, (unsigned long)*(UInt32 *)(st + i));
	for (r = *(UInt32 *)(st + 0x20), i = 0; okPtr(r) && i < 32; r = *(UInt32 *)r, i++) {
		char path[256] = "?";
		int j;
		(void)RegistryCStrEntryToPath((RegEntryID *)(r + 8), path, sizeof(path));
		say("  dev %s\n   ", path);
		for (j = 0x18; j < 0x60; j += 4) say(" %08lx", (unsigned long)*(UInt32 *)(r + j));
		say("\n");
	}
}

/* The ROM's power plugin (parcel via-pmu-99) shuts the I/O chip down with
 * KeyLargo values (Linux keylargo_shutdown). The mini's chip is Intrepid,
 * where the same FCR3 bits stop PLLs 1-3 and FCR1's low bits are USB2: the Mac
 * hangs before the CPU sleeps. Rewrite TurnOffKeyLargoIO's constants to
 * Linux's intrepid_shutdown (FCR0 &= ~0x70, FCR1 &= ~0x009A3400, FCR3 &=
 * ~0xF600, nothing set, MBCR and FCR2 untouched), and skip the original-AirPort
 * slot GPIOs, which the mini doesn't have. Patched in RAM; gone at restart. */
static const struct { UInt16 off; UInt32 was, now; } kIntrepid[] = {
	{ 0x19bc, 0x3ca010cc, 0x38a00000 },   /* FCR0 set 0x10CC0000 -> 0      */
	{ 0x19d0, 0x3fac0114, 0x3ba00070 },   /* FCR0 clear 0x01138070 -> 0x70 */
	{ 0x19d8, 0x3b601000, 0x3b600000 },   /* MBCR set 0x1000 -> 0          */
	{ 0x19e4, 0x3980346a, 0x39803400 },   /* FCR1 clear 0x2D9A346A ...     */
	{ 0x19ec, 0x3f0c2d9a, 0x3f0c009a },   /*   ... -> 0x009A3400           */
	{ 0x1a48, 0x3860346a, 0x38603400 },   /* (other model) 0x6D9A346A ...  */
	{ 0x1a4c, 0x3c636d9a, 0x3c63009a },   /*   ... -> 0x009A3400           */
	{ 0x1a5c, 0x3f800200, 0x3b800000 },   /* FCR2 set 0x02000000 -> 0      */
	{ 0x1a60, 0x3b600002, 0x3b600000 },   /* FCR2 clear 2 (IOBUS) -> 0     */
	{ 0x1aa0, 0x3920000e, 0x39200000 },   /* FCR3 set PLL shutdowns -> 0   */
	{ 0x1aa8, 0x3920001e, 0x39200000 },
	{ 0x1ac0, 0x61230080, 0x61230000 },
	{ 0x1acc, 0x61230081, 0x61230000 },
	{ 0x1ae0, 0x418a000c, 0x4800000c },   /* always the 0xFF00 path ...    */
	{ 0x1aec, 0x3920ff00, 0x3920f600 },   /*   FCR3 clear -> 0xF600        */
	{ 0x23e8, 0x4bfff4f5, 0x60000000 },   /* skip AirPort-slot GPIOs off   */
};

/* Bisection aid: 'power skip pmu|io|cpu on|off' drops one step of the power
 * plugin's sleep (P99SleepCore): the PMU sleep command (+0x2348), the I/O
 * chip shutdown (+0x23e4) or the CPU sleep, MPCpuPlugin(12, 3) (+0x2404). */
static const struct { const char *name; UInt16 off; UInt32 orig, skip; } kSkip[] = {
	{ "pmu", 0x2348, 0x4bffe1f5, 0x38600000 },
	{ "io",  0x23e4, 0x4bfff5b9, 0x60000000 },
	{ "cpu", 0x2404, 0x4800b4d5, 0x38600000 },
};

static void powerSkip(const char *what) {
	static const UInt32 sig[8] = { 0x7c0802a6, 0x7d800026, 0xbf01ffe0, 0x90010008,
	                               0x91810004, 0x9421ffa0, 0x38800038, 0x90810038 };
	UInt32 a, lim = (UInt32)LMGetMemTop() - 0x4000, base = 0, *w;
	unsigned i;
	int on = strstr(what, " on") != NULL;
	for (a = 0x3000; a < lim; a += 4)
		if (*(UInt32 *)a == sig[0] && memcmp((void *)a, sig, sizeof(sig)) == 0) { base = a - 0x199c; break; }
	if (!base) { failed("power plugin not found", 0); return; }
	for (i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); i++) {
		if (strncmp(what, kSkip[i].name, strlen(kSkip[i].name)) != 0) continue;
		w = (UInt32 *)(base + kSkip[i].off);
		if (*w != kSkip[i].orig && *w != kSkip[i].skip) { failed("unexpected code", (long)*w); return; }
		*w = on ? kSkip[i].skip : kSkip[i].orig;
		MakeDataExecutable(w, 4);
	}
	for (i = 0; i < sizeof(kSkip) / sizeof(kSkip[0]); i++)
		say("%s: %s\n", kSkip[i].name,
		    *(UInt32 *)(base + kSkip[i].off) == kSkip[i].skip ? "SKIPPED" : "runs");
}

static void powerIntrepid(void) {
	static const UInt32 sig[8] = { 0x7c0802a6, 0x7d800026, 0xbf01ffe0, 0x90010008,
	                               0x91810004, 0x9421ffa0, 0x38800038, 0x90810038 };
	UInt32 a, lim = (UInt32)LMGetMemTop() - 0x4000, base = 0, n = 0;
	unsigned i, done = 0, already = 0;
	for (a = 0x3000; a < lim; a += 4)
		if (*(UInt32 *)a == sig[0] && memcmp((void *)a, sig, sizeof(sig)) == 0 &&
		    (*(UInt32 *)(a + 0x20) == 0x3ca010cc || *(UInt32 *)(a + 0x20) == 0x38a00000)) {
			base = a - 0x199c; n++;
		}
	if (n != 1) { say("found the power plugin %lu times; not patching\n", (unsigned long)n); failed("not found", 0); return; }
	for (i = 0; i < sizeof(kIntrepid) / sizeof(kIntrepid[0]); i++) {
		UInt32 w = *(UInt32 *)(base + kIntrepid[i].off);
		if (w == kIntrepid[i].now) already++;
		else if (w != kIntrepid[i].was) {
			say("unexpected 0x%08lx at +0x%x; not patching\n", (unsigned long)w, kIntrepid[i].off);
			failed("mismatch", 0); return;
		}
	}
	for (i = 0; i < sizeof(kIntrepid) / sizeof(kIntrepid[0]); i++) {
		UInt32 *w = (UInt32 *)(base + kIntrepid[i].off);
		if (*w != kIntrepid[i].now) { *w = kIntrepid[i].now; done++; }
	}
	MakeDataExecutable((void *)(base + 0x199c), 0x23ec - 0x199c);
	say("power plugin code at 0x%08lx: %u patched, %u already; Intrepid shutdown in place until restart\n",
	    (unsigned long)base, done, already);
	note("power plugin patched for Intrepid");
}

/* One PMU command through the power plugin's own entry: send n bytes,
 * the reply (if any) into rb. Returns the plugin's result, -1 if no entry. */
typedef struct { short cmd, len; void *send, *recv; } PmuCmd;
typedef OSStatus (*PmuIoFn)(PmuCmd *);
static PmuIoFn gPmuIo;
static Boolean pmuFind(void);
static long pmuDo(int c, const UInt8 *sb, int n, UInt8 *rb) {
	static PmuCmd cmd;
	static UInt8 s[16], r[32];
	long res;
	if (!pmuFind()) return -1;
	memcpy(s, sb, n);
	memset(r, 0, sizeof(r));
	cmd.cmd = (short)c; cmd.len = (short)n; cmd.send = s; cmd.recv = r;
	res = gPmuIo(&cmd);
	if (rb) memcpy(rb, r, 8);
	return res;
}

/* The PMU's wake-up timer, the way Tiger's ApplePMU sets it on this Mac
 * (putMachineToSleep: command 0x80 with the PMU clock + delay; verified
 * 2026-12-16, Tiger woke on it, "Wake event 0040"). OS 9's own
 * GetWakeupTimer reads back a fixed value here (PMU 0x88 is not a faithful
 * read on firmware 55), so nothing can be checked after the write.
 * Returns 0, or why not. */
#define kPmuWakeTimer 0x40
static const char *pmuArmWake(long secs, unsigned long *when) {
	UInt8 b[8], rb[8];
	unsigned long rtc, t;
	if (!pmuFind()) return "power plugin PMU entry not found";
	if (pmuDo(0x38, b, 0, rb) != noErr) return "reading the PMU clock";
	rtc = ((unsigned long)rb[0] << 24) | ((unsigned long)rb[1] << 16) | (rb[2] << 8) | rb[3];
	if (rtc < 0xC0000000UL) return "the PMU clock reads wrong";
	/* Wake-event mask: this PMU (firmware 55) reads 0x20 and ignores set
	 * and clear; Tiger's "Wake event 0040" is the wake cause, not a mask
	 * bit. Ask anyway, as Linux would. */
	b[0] = 0x04; b[1] = 0x00; b[2] = kPmuWakeTimer;
	(void)pmuDo(0x8F, b, 3, rb);
	t = rtc + (unsigned long)secs;
	b[0] = t >> 24; b[1] = t >> 16; b[2] = t >> 8; b[3] = t;
	if (pmuDo(0x80, b, 4, rb) != noErr) return "setting the PMU wake time";
	if (when) *when = t;
	return 0;
}

/* 'power timer N|off': arm the PMU wake-up timer N seconds ahead (or clear
 * it), without sleeping. */
static void powerTimer(const char *arg) {
	UInt8 b[8], rb[8];
	unsigned long when = 0;
	const char *why;
	if (strcmp(arg, "off") == 0) {
		say("PMU wake time cleared: %ld\n", pmuDo(0x82, b, 0, rb));
		return;
	}
	why = pmuArmWake(atol(arg), &when);
	if (why) { failed(why, 0); return; }
	b[0] = 0x03; pmuDo(0x8F, b, 1, rb);
	say("PMU wake timer armed for clock %lu (in %ld s), wake events %02x%02x\n",
	    when, atol(arg), rb[0], rb[1]);
}

/* 'power sleep-wake N': arm the wake-up timer N seconds ahead, then ask
 * the Finder to sleep, as Special > Sleep does. */
static void powerSleepWake(long secs) {
	WakeupTime wt;
	unsigned long now, when = 0;
	OSType finder = 'MACS';
	AEDesc target;
	AppleEvent ev, reply;
	OSErr err;
	const char *why;
	/* N = 0: no timer at all (wake by Wake-on-LAN, a key, the button).
	 * Otherwise OS 9's SetWakeupTimer first, then the PMU alarm (0x80, as
	 * Tiger sets it) last. The order matters: SetWakeupTimer reaches the
	 * PMU too, and with OS 9's timer off it cleared the alarm armed just
	 * before it, so the Mac slept (light pulsing) until a key or the button
	 * woke it (2026-12-16; the sleeps that woke on the alarm had both set).
	 * "os9" after N is accepted and ignored: OS 9's timer is always set. */
	GetDateTime(&now);
	wt.wakeTime = now + (unsigned long)secs;
	wt.wakeEnabled = secs > 0;
	wt.filler = 0;
	(void)trap68k(0x7017, 0xA09E, &wt);            /* SetWakeupTimer (or clear it) */
	if (secs > 0) {
		if (secs < 30) secs = 30;
		why = pmuArmWake(secs, &when);
		if (why) { failed(why, 0); return; }
		say("wake timer armed (OS 9's, then the PMU alarm): clock %lu, in %ld s\n", when, secs);
	} else {
		UInt8 b[4];
		(void)pmuDo(0x82, b, 0, NULL);               /* no PMU alarm */
		say("no wake timer: wake it by Wake-on-LAN, a key or the button\n");
	}
	err = AECreateDesc(typeApplSignature, (Ptr)&finder, sizeof(finder), &target);
	if (err == noErr) {
		err = AECreateAppleEvent('FNDR', 'slep', &target, kAutoGenerateReturnID,
		                         kAnyTransactionID, &ev);
		AEDisposeDesc(&target);
	}
	if (err == noErr) {
		err = AESend(&ev, &reply, kAENoReply | kAECanInteract, kAENormalPriority,
		             kAEDefaultTimeout, NULL, NULL);
		AEDisposeDesc(&ev);
	}
	if (err != noErr) failed("asking the Finder to sleep", err);
	else { say("asked the Finder to sleep\n"); note("sleep requested, wake timer %ld s", secs); }
}

/* 'power cpup SEL SUB': MPCpuPlugin(SEL, SUB) through MPLibrary, as the
 * power plugin calls it. -13013 means the ROM's 7447A guard refused it. */
typedef OSStatus (*CpuPluginFn)(UInt32 sel, UInt32 a1, UInt32 a2, UInt32 a3, UInt32 a4);
static void powerCpup(UInt32 sel, UInt32 sub) {
	CFragConnectionID conn;
	Ptr main, addr;
	Str255 err;
	CFragSymbolClass cls;
	if (GetSharedLibrary("\pMPLibrary", kPowerPCCFragArch, kFindCFrag, &conn, &main, err) != noErr &&
	    GetSharedLibrary("\pMPLibrary", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err) != noErr) {
		failed("MPLibrary not found", 0); return;
	}
	if (FindSymbol(conn, "\pMPCpuPlugin", &addr, &cls) != noErr) { failed("no MPCpuPlugin", 0); return; }
	say("MPCpuPlugin(%lu, %lu) = %ld\n", (unsigned long)sel, (unsigned long)sub,
	    (long)((CpuPluginFn)(void *)addr)(sel, sub, 0, 0, 0));
}

/* The power plugin's flag byte (its TOC+0x324) that decides whether it calls
 * MPCpuPlugin(12, 3) to put the CPU to sleep, and the code around it. */
static void powerPlugFlags(void) {
	static const char anchor[] = "via-pmu-99\0thermal-info\0\n.i2c-uni-n";
	UInt32 a, lim = (UInt32)LMGetMemTop() - 0x4000, data = 0, n = 0, i;
	for (a = 0x3000; a < lim; a++)
		if (*(char *)a == 'v' && memcmp((void *)a, anchor, sizeof(anchor) - 1) == 0) {
			data = a - 0x9d3; n++;
			say("copy at 0x%08lx: CPU-sleep flag (data+0x648) = %u; +0x640:", (unsigned long)data,
			    *(UInt8 *)(data + 0x648));
			for (i = 0x640; i < 0x660; i += 4) say(" %08lx", (unsigned long)*(UInt32 *)(data + i));
			say("\n");
		}
	say("%lu copies\n", (unsigned long)n);
}

/* 'power send N MSG': send handler N of the Power Manager's list (as numbered
 * by 'power handlers', from 0) one message: 2 sleep demand, 3 wake up. One
 * device at a time, to find the one that hangs a real sleep. */
static void powerSend(const char *args) {
	UInt32 base = *(UInt32 *)0x0D18, e;
	char *end;
	long idx = strtol(args, &end, 0), msg = strtol(end, NULL, 0);
	int i;
	if (!okPtr(base)) { failed("no PMgrBase", 0); return; }
	if (msg != kSleepDemand && msg != kSleepWakeUp) { failed("message must be 2 or 3", msg); return; }
	e = *(UInt32 *)(base + 0x308);
	for (i = 0; okPtr(e) && i < idx; i++) e = *(UInt32 *)e;
	if (!okPtr(e)) { failed("no such handler", idx); return; }
	{
		char name[0x31];
		UInt32 param = 0;
		PwrHandlerFn fn = (PwrHandlerFn)*(UInt32 *)(e + 4);
		OSStatus r;
		memcpy(name, (char *)e + 0x28, 0x30);
		name[0x30] = 0;
		if ((*(UInt32 *)(e + 8) & 1) || !okPtr((UInt32)fn)) { failed("native-driver entry; not called", 0); return; }
		r = fn((UInt32)msg, &param, *(UInt32 *)(e + 0xc), (RegEntryID *)(e + 0x14));
		say("%ld %s: %s -> %ld\n", idx, name, msg == kSleepDemand ? "sleep demand" : "wake up", (long)r);
	}
}

/* 'power mask HEX': the handlers whose bit is set (numbered as by 'power
 * handlers', from 0) get no sleep or wake messages in a real sleep; every
 * call to every handler is logged ('power mask log'). To bisect a hang
 * during sleep without guessing the Power Manager's order. */
static int gResetAtWake = -1;   /* 'power mask resetat K' */

static void pmuRestartNow(void) {
	static PmuCmd cmd;
	static UInt8 buf[8];
	cmd.cmd = 0xD0; cmd.len = 0; cmd.send = buf; cmd.recv = buf;
	if (gPmuIo) gPmuIo(&cmd);
	for (;;) { }
}

enum { kMaskMax = 32, kMaskLogMax = 128 };
static struct { UInt32 entry, orig; Boolean masked; } gMask[kMaskMax];
static int gMaskN;
static struct { UInt8 idx, msg; SInt16 result; UInt32 ticks; } gMaskLog[kMaskLogMax];
static int gMaskLogN;

/* 'power pcikeep HEX': for those handlers' devices, save the PCI config
 * header (0x00-0x3f) at sleep and write it back at wake before the driver
 * gets its wake message: in a real sleep the Intrepid's own PCI functions
 * (USB) lose it, and the ROM only restores devices it expects to lose power. */
static UInt32 gPciKeepMask, gPciSaved[kMaskMax][16], gPciRestored[kMaskMax];

static void pciSave(int i, RegEntryID *reg) {
	int o;
	for (o = 0; o < 16; o++) ExpMgrConfigReadLong(reg, (LogicalAddress)(o * 4), &gPciSaved[i][o]);
}

static void pciRestore(int i, RegEntryID *reg) {
	int o;
	UInt32 v;
	ExpMgrConfigReadLong(reg, (LogicalAddress)4, &v);
	gPciRestored[i] = v;   /* the command/status word as found at wake */
	for (o = 15; o >= 1; o--)   /* command register (offset 4) last */
		if (o != 2) ExpMgrConfigWriteLong(reg, (LogicalAddress)(o * 4), gPciSaved[i][o]);
}

static Boolean isSleepOrWake(UInt32 msg) {
	return msg == 2 || msg == 3 || msg == 13 || msg == 15 || msg == 19 || msg == 27 || msg == 28;
}

/* Wake breadcrumbs in the PMU clock ('power mask crumb on'). A freeze at
 * wake loses RAM, the disk and the log; the clock, on its battery, keeps
 * going through a cord pull. Before handler i gets its wake message the
 * clock is moved to the true time + (i+1) * kCrumbStep; after the last wake
 * call it is put back. A Mac that froze in handler i comes back with its
 * clock that far ahead, which tells which handler hung (2026-12-16, for the
 * Bluetooth wake freezes). Nothing is moved while asleep, so the wake alarm
 * still fires on time. */
#define kCrumbStep 10000000UL
static int gQuiet2;   /* 'power mask quiet2 on': bus 2's interrupts off from the display's wake to USB's */
static int gCrumbOn, gCrumbCur, gWakeCalls, gMaskWrapped, gCrumbBus2 = -1;
static UInt32 gCrumbBar, gCrumbVal;
static int gCrumbSnap;    /* 'crumb on snap': only with the Bluetooth wake bits on (the cell clock is on) */
static UInt32 gSnapAddr;  /* 'crumb on+sf=ADDR': the driver's sleep snapshot word */
static UInt32 gSleepRtc;  /* 'crumb on+time': the clock at the last sleep call; the value is seconds asleep */
/* With the step comes a value: bus 2's (usb@1a, Bluetooth) state, once its
 * handler has woken it, as (value * 15) seconds, which a few seconds of
 * clock drift do not spoil. 16 bits: HcInterruptStatus & 0x7f, port 1's
 * change bits (16-20) and CCS/PES/PSS, and MIE. */
static UInt32 le32(UInt32 a) { UInt32 v = *(volatile UInt32 *)a; __asm__ volatile ("eieio");
	return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24); }
static UInt32 bus2Snap(void) {
	UInt32 st = le32(gCrumbBar + 0x0c), en = le32(gCrumbBar + 0x10), p = le32(gCrumbBar + 0x54);
	return (st & 0x7f) | (((p >> 16) & 0x1f) << 7) | ((p & 7) << 12) | ((en >> 31) << 15);
}
/* 'crumb on+fcr': instead, FCR3's top half (the Intrepid's bus 2 port wake
 * enables and status), for the Bluetooth wake freeze in the display's wake. */
static UInt32 gCrumbLastVal[kMaskMax + 1];
static UInt32 fcrSnap(void) { return ((le32(0x8000003C) & 0xff) << 8) | ((le32(0x80000044) >> 16) & 0xff); }   /* FCR1 low byte (USB2 PMI, pads, cell), FCR3 port 5 wake bits */
static UInt32 rtcGet(void) {
	UInt8 b[4], rb[8];
	if (pmuDo(0x38, b, 0, rb) != noErr) return 0;
	return ((UInt32)rb[0] << 24) | ((UInt32)rb[1] << 16) | ((UInt32)rb[2] << 8) | rb[3];
}
static void rtcSet(UInt32 t) {
	UInt8 b[4], rb[8];
	b[0] = (UInt8)(t >> 24); b[1] = (UInt8)(t >> 16); b[2] = (UInt8)(t >> 8); b[3] = (UInt8)t;
	(void)pmuDo(0x30, b, 4, rb);
}
/* The KeyLargo/Intrepid watchdog (Apple's KeyLargoWatchDogTimer): when the
 * 18.432 MHz counter passes the compare value with the enable set, the Mac
 * resets. Armed at the start of a wake (with breadcrumbs on) and disarmed
 * when the wake is through, so a wake that hangs restarts the Mac by itself
 * instead of waiting for the cord. Apple only uses it on PMU type 0x0C; this
 * mini's is 0x0E, so 'power watchdog test' first. */
#define kKLBase 0x80000000UL
#define kMpic 0x80040000UL
static void klPut(UInt32 off, UInt32 v) {
	*(volatile UInt32 *)(kKLBase + off) = (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24);
	__asm__ volatile ("eieio; sync");
}
static int gWatchdogAtWake;
static void watchdog(UInt32 secs) {
	if (secs) {
		UInt32 lo = le32(kKLBase + 0x15038), hi = le32(kKLBase + 0x1503C);
		unsigned long long t = ((unsigned long long)hi << 32 | lo) + (unsigned long long)secs * 18432000ULL;
		klPut(0x15030, (UInt32)t);
		klPut(0x15034, (UInt32)(t >> 32));
	}
	klPut(0x15048, secs ? 1 : 0);
}
/* 'power mpic [mask N|unmask N]': the OpenPIC's sources that are unmasked
 * or active (vector/priority register: bit 31 mask, 30 activity, 22 sense
 * level, 16-19 priority), and the GPIO extint registers (0x58 + n). */
static void powerMpic(const char *a) {
	UInt32 n = ((le32(kMpic + 0x1000) >> 16) & 0x7ff) + 1, i;
	if (strncmp(a, "mask ", 5) == 0 || strncmp(a, "unmask ", 7) == 0) {
		Boolean m = a[0] == 'm';
		i = strtoul(a + (m ? 5 : 7), NULL, 0);
		if (i < n) {
			UInt32 v = le32(kMpic + 0x10000 + i * 0x20);
			klPut(0x40000 + 0x10000 + i * 0x20, m ? (v | 0x80000000UL) : (v & ~0x80000000UL));
			say("source %lu: %08lx -> %08lx\n", (unsigned long)i, (unsigned long)v,
			    (unsigned long)le32(kMpic + 0x10000 + i * 0x20));
		}
		return;
	}
	say("OpenPIC: %lu sources; CPU 0 task priority %lx\n", (unsigned long)n,
	    (unsigned long)le32(kMpic + 0x20080));
	for (i = 0; i < n && i < 128; i++) {
		UInt32 v = le32(kMpic + 0x10000 + i * 0x20);
		if (!(v & 0x80000000UL) || (v & 0x40000000UL) || i == 47 || i == 48)
			say("  %3lu: %08lx%s%s, priority %lu, vector %lx\n", (unsigned long)i, (unsigned long)v,
			    v & 0x80000000UL ? " masked" : "", v & 0x40000000UL ? " ACTIVE" : "",
			    (unsigned long)((v >> 16) & 15), (unsigned long)(v & 0xff));
	}
	say("GPIO extint 0-15:");
	for (i = 0; i < 16; i++) say(" %02x", *(volatile UInt8 *)(kKLBase + 0x58 + i));
	say("\n");
}

static void powerWatchdog(const char *a) {
	UInt32 lo = le32(kKLBase + 0x15038), hi = le32(kKLBase + 0x1503C);
	if (strncmp(a, "test", 4) == 0) {
		say("watchdog armed for 5 s, not disarmed: the Mac should restart (counter %08lx%08lx)\n",
		    (unsigned long)hi, (unsigned long)lo);
		watchdog(5);
		return;
	}
	if (strncmp(a, "wake", 4) == 0) gWatchdogAtWake = (int)strtol(a + 4, NULL, 0);
	else watchdog((UInt32)strtoul(a, NULL, 0));
	say("watchdog: counter %08lx%08lx, compare %08lx%08lx, enable %lx; at wake %d s\n",
	    (unsigned long)hi, (unsigned long)lo, (unsigned long)le32(kKLBase + 0x15034),
	    (unsigned long)le32(kKLBase + 0x15030), (unsigned long)le32(kKLBase + 0x15048), gWatchdogAtWake);
}

/* 'crumb on+mpic': during the wake, a Time Manager task every 300 ms puts
 * into the clock how many times it has run (6 bits), the lowest interrupt
 * source the OpenPIC shows active (7 bits) and how many are active (6 bits):
 * if the display's wake hangs, this tells whether interrupts still run and
 * which source is stuck. 19 bits fit (10^7 / 15). */
static TMTask gCrumbTm;
static volatile int gCrumbTmOn, gCrumbTicks, gInCrumb;
static UInt32 mpicSnap(void) {
	UInt32 n = ((le32(kMpic + 0x1000) >> 16) & 0x7ff) + 1, i, first = 127, cnt = 0;
	if (n > 124) n = 124;
	for (i = 0; i < n; i++) {
		UInt32 v = le32(kMpic + 0x10000 + i * 0x20);
		if ((v & 0x40000000) && !(v & 0x80000000)) { if (first == 127) first = i; cnt++; }
	}
	return (UInt32)(gCrumbTicks > 63 ? 63 : gCrumbTicks) | (first << 6) | ((cnt > 63 ? 63 : cnt) << 13);
}
/* 'crumb on+uni': Uni-N's clock-stop state before each wake handler, to
 * compare a wake that hangs in the display's handler with one that does not.
 * bits 0-5 STATUS0 49/45/32/USB2/USB1/USB0, 6 STATUS0 timer, 7-8 STATUS0
 * AGPDEL/EXTAGP, 9 STATUS1 PCI0, 10 AGP, 11-13 USB2PCI/USB1PCI/USB0PCI,
 * 14 PCI1, 15-16 POWER_MGT, 17-18 HWINIT_STATE. */
static UInt32 uniSnap(void) {
	volatile UInt32 *u = (volatile UInt32 *)0xf8000000;
	UInt32 s0 = u[0x150 / 4], s1 = u[0x160 / 4], pm = u[0x30 / 4], hw = u[0x70 / 4];
	return (s0 & 0x3f) | (((s0 >> 15) & 1) << 6) | (((s0 >> 20) & 3) << 7) |
	       (((s1 >> 1) & 1) << 9) | (((s1 >> 2) & 1) << 10) | (((s1 >> 5) & 7) << 11) |
	       (((s1 >> 9) & 1) << 14) | ((pm & 3) << 15) | ((hw & 3) << 17);
}
static volatile UInt32 gTrVal;
/* 'crumb on+gpu': the Radeon's PCI configuration at each wake step, read
 * through the display handler's own entry (config reads are safe on a chip
 * without power). bits 0-2 command (IO/mem/master), 3 config reads all ones,
 * 4 vendor ATI, 5 BAR0 set, 6 BAR2 (registers) set, 7-8 PMCSR power state,
 * 9 a power capability was found, 10-17 status high byte. */
static UInt32 gpuSnap(int k) {
	static RegEntryID e;
	static int have;
	RegEntryID *reg = &e;
	UInt32 id = 0, cmd = 0, b0 = 0, b2 = 0, cap = 0, pm = 0, v = 0;
	int n;
	(void)k;
	if (!have) {                 /* the Radeon's own PCI node, as sleepfix finds it */
		RegistryEntryIDInit(&e);
		if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:ATY,RockHopper2Parent", &e) != noErr)
			return 0x7ffff;
		have = 1;
	}
	ExpMgrConfigReadLong(reg, (LogicalAddress)0, &id);
	ExpMgrConfigReadLong(reg, (LogicalAddress)4, &cmd);
	ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &b0);
	ExpMgrConfigReadLong(reg, (LogicalAddress)0x18, &b2);
	if (id == 0xffffffffUL) return 8;
	v = (cmd & 7) | (((id & 0xffff) == 0x1002) << 4) | ((b0 != 0) << 5) | ((b2 != 0) << 6) | (((cmd >> 24) & 0xff) << 10);
	if (cmd & 0x100000) {                           /* capabilities list */
		ExpMgrConfigReadLong(reg, (LogicalAddress)0x34, &cap);
		cap &= 0xfc;
		for (n = 0; cap && n < 8; n++) {
			UInt32 h = 0;
			ExpMgrConfigReadLong(reg, (LogicalAddress)cap, &h);
			if ((h & 0xff) == 1) {
				ExpMgrConfigReadLong(reg, (LogicalAddress)(cap + 4), &pm);
				v |= ((pm & 3) << 7) | (1 << 9);
				break;
			}
			cap = (h >> 8) & 0xfc;
		}
	}
	return v;
}     /* 'crumb on+trace': the traced handler's last import */
static void crumb(int k);
static pascal void crumbTick(TMTaskPtr tp) {
	(void)tp;
	if (!gCrumbTmOn) return;
	gCrumbTicks++;
	if (!gInCrumb && gCrumbCur > 0) crumb(gCrumbCur);
	PrimeTime((QElemPtr)&gCrumbTm, 300);
}

static void crumb(int k) {            /* k: 0 = the true time */
	UInt32 t;
	gInCrumb = 1;
	t = rtcGet();
	if (t < 0xC0000000UL) { gInCrumb = 0; return; }
	t -= (UInt32)gCrumbCur * kCrumbStep + gCrumbVal * 15;
	gCrumbVal = 0;
	if (k > 0 && gCrumbSnap == 4) gCrumbVal = *(volatile UInt32 *)gSnapAddr & 0xffff;
	else if (k > 0 && gCrumbSnap == 3) gCrumbVal = gSleepRtc && t > gSleepRtc ? (t - gSleepRtc > 0xffff ? 0xffff : t - gSleepRtc) : 0;
	else if (k > 0 && gCrumbSnap == 2) gCrumbVal = fcrSnap();
	else if (k > 0 && gCrumbSnap == 6) gCrumbVal = uniSnap();
	else if (k > 0 && gCrumbSnap == 7) gCrumbVal = gTrVal;
	else if (k > 0 && gCrumbSnap == 9) gCrumbVal = gpuSnap(k);
	else if (k > 0 && gCrumbSnap == 8) {      /* PMU pending interrupt flags (0x78; reading clears them) */
		UInt8 rb[8];
		static UInt32 first;
		long res = pmuDo(0x78, rb, 0, rb);
		UInt32 now = res == noErr ? rb[0] : 0xff;
		if (k == 1) first = now;
		gCrumbVal = (first << 8) | now | ((UInt32)(k == 1 ? 0 : 1) << 16);
	}
	else if (k > 0 && gCrumbBus2 >= 0 && k > gCrumbBus2 + 1 && gCrumbBar && gCrumbSnap) gCrumbVal = bus2Snap();
	if (k > 0 && k <= kMaskMax) gCrumbLastVal[k] = gCrumbVal;
	if (k > 0 && gCrumbSnap == 5) { gCrumbVal = mpicSnap(); gCrumbLastVal[k] = gCrumbVal; }
	rtcSet(t + (UInt32)k * kCrumbStep + gCrumbVal * 15);
	gCrumbCur = k;
	gInCrumb = 0;
}


/* 'power mask trace N': during handler N's wake, which of its imports
 * (DriverServicesLib, NameRegistryLib, ...) it called last and how often,
 * in the clock with 'crumb on+trace' (value: import index | calls << 7) and
 * in RAM for 'power mask trace' after a good wake. Its data section's import
 * slots (TVector addresses, near its TOC) are pointed at wrappers that note
 * the call and go on to the import. For the display's wake that hangs. */
#define kTrMax 128
static struct { UInt32 slot, orig; UInt32 calls; char name[32]; } gTr[kTrMax];
static int gTrN, gTrIdx = -1;
static volatile int gTrOn, gTrLast = -1;
static UInt8 gTrSeq[256];
static volatile UInt32 gTrSeqN;
typedef long long (*TrFn)(long, long, long, long, long, long, long, long);
static void trNote(int n) {
	if (!gTrOn) return;
	gTr[n].calls++;
	gTrSeq[gTrSeqN++ & 255] = (UInt8)n;
	if (n != gTrLast || (gTr[n].calls & 0x3ff) == 0) {
		gTrLast = n;
		gTrVal = (UInt32)n | ((gTr[n].calls > 0xfff ? 0xfff : gTr[n].calls) << 7);
		if (gCrumbOn && gCrumbSnap == 7 && !gInCrumb && gCrumbCur > 0) crumb(gCrumbCur);
	}
}
#define TRW(n) static long long TrW##n(long a, long b, long c, long d, long e, long f, long g, long h) \
	{ trNote(n); return ((TrFn)gTr[n].orig)(a, b, c, d, e, f, g, h); }
#define TRW8(n) TRW(n##0) TRW(n##1) TRW(n##2) TRW(n##3) TRW(n##4) TRW(n##5) TRW(n##6) TRW(n##7)
TRW(0) TRW(1) TRW(2) TRW(3) TRW(4) TRW(5) TRW(6) TRW(7)
TRW8(1) TRW8(2) TRW8(3) TRW8(4) TRW8(5) TRW8(6) TRW8(7)
TRW8(8) TRW8(9) TRW8(10) TRW8(11) TRW8(12) TRW8(13) TRW8(14) TRW8(15)
#define TRP8(n) (void *)TrW##n##0, (void *)TrW##n##1, (void *)TrW##n##2, (void *)TrW##n##3, \
	(void *)TrW##n##4, (void *)TrW##n##5, (void *)TrW##n##6, (void *)TrW##n##7
static void *const gTrW[kTrMax] = { (void *)TrW0, (void *)TrW1, (void *)TrW2, (void *)TrW3,
	(void *)TrW4, (void *)TrW5, (void *)TrW6, (void *)TrW7,
	TRP8(1), TRP8(2), TRP8(3), TRP8(4), TRP8(5), TRP8(6), TRP8(7),
	TRP8(8), TRP8(9), TRP8(10), TRP8(11), TRP8(12), TRP8(13), TRP8(14), TRP8(15) };

static void trOff(void) {
	int i;
	gTrOn = 0;
	for (i = 0; i < gTrN; i++) *(UInt32 *)gTr[i].slot = gTr[i].orig;
	gTrN = 0; gTrIdx = -1;
}

static void trInstall(int k) {
	static const char *const libs[] = { "DriverServicesLib", "NameRegistryLib", "VideoServicesLib",
		"PCILib", "DriverLoaderLib", "ATIUtilsLib", NULL };
	UInt32 tv, toc, a, lo, hi;
	int li;
	trOff();
	if (k < 0 || k >= gMaskN) { failed("run 'power mask' first; no such handler", k); return; }
	tv = gMask[k].orig;
	if (!okPtr(tv)) { failed("handler has no TVector", k); return; }
	toc = ((UInt32 *)tv)[1];
	lo = (toc - 0x400) & ~3UL; hi = toc;   /* its own import slots, just below its TOC */
	for (li = 0; libs[li] && gTrN < kTrMax; li++) {
		CFragConnectionID conn; Ptr main; Str255 errName, sn; Str63 ln;
		long cnt = 0, i; Ptr addr; CFragSymbolClass cls;
		ln[0] = (UInt8)strlen(libs[li]); memcpy(ln + 1, libs[li], ln[0]);
		if (GetSharedLibrary(ln, kPowerPCCFragArch, kFindCFrag, &conn, &main, errName) != noErr &&
		    GetSharedLibrary(ln, kPowerPCCFragArch, kReferenceCFrag, &conn, &main, errName) != noErr) continue;
		(void)CountSymbols(conn, &cnt);
		say("%s: %ld exports; ", libs[li], cnt);
		for (i = 0; i < cnt && gTrN < kTrMax; i++) {
			if (GetIndSymbol(conn, i, sn, &addr, &cls) != noErr || cls != kTVectorCFragSymbol) continue;
			for (a = lo; a < hi && gTrN < kTrMax; a += 4) {
				int dup = 0, q;
				if (!okPtr(a) || *(UInt32 *)a != (UInt32)addr) continue;
				for (q = 0; q < gTrN; q++) if (gTr[q].slot == a) dup = 1;
				if (dup) continue;
				gTr[gTrN].slot = a; gTr[gTrN].orig = (UInt32)addr; gTr[gTrN].calls = 0;
				memcpy(gTr[gTrN].name, sn + 1, sn[0] < 31 ? sn[0] : 31); gTr[gTrN].name[sn[0] < 31 ? sn[0] : 31] = 0;
				gTrN++;
			}
		}
	}
	for (li = 0; li < gTrN; li++) *(UInt32 *)gTr[li].slot = (UInt32)gTrW[li];
	gTrIdx = k;
	say("handler %d (TOC %08lx): %d import slots traced\n", k, (unsigned long)toc, gTrN);
	for (li = 0; li < gTrN; li++) say("  %2d %s %+ld%s", li, gTr[li].name, (long)(gTr[li].slot - toc), (li & 3) == 3 ? "\n" : "");
	say("\n");
}

static void trShow(void) {
	UInt32 i, n = gTrSeqN, from = n > 256 ? n - 256 : 0;
	int k;
	say("trace of handler %d, %lu calls at the last wake:\n", gTrIdx, (unsigned long)n);
	for (k = 0; k < gTrN; k++) if (gTr[k].calls) say("  %2d %-28s %lu\n", k, gTr[k].name, (unsigned long)gTr[k].calls);
	say("last calls:");
	for (i = from; i < n; i++) say(" %d", gTrSeq[i & 255]);
	say("\n");
}


/* 'power mask nk on': at the start of handler 9's wake (the display), a
 * 1 ms DelayForHardware of our own between two breadcrumbs (values 1 then
 * 2, with the Radeon's palette lock MMIO 0x14 low byte << 4 and
 * PAD_CTLR_STRENGTH bit 31 << 12). A hung wake stuck on value 1 means the
 * NanoKernel's timer was dead there, before ATI's code ran. */
static int gNk;
static UInt32 gNkRegs = 0x90000000UL;   /* RockHopper2_A AAPL,address[2] */
typedef OSStatus (*DelayHwFn)(UInt32 hi, UInt32 lo);
static DelayHwFn gDelayHw;
static UInt32 gNkAbs[2];
static UInt32 nkRegsVal(void) {
	UInt32 r14 = le32(gNkRegs + 0x14), r168 = le32(gNkRegs + 0x168);
	return ((r14 & 0xff) << 4) | ((r168 >> 31) << 12);
}
static int nkSetup(void) {
	Ptr a = NULL;
	if (gDelayHw) return 1;
	if (symbolFrom("DriverServicesLib", "DelayForHardware", &a) != noErr || !a) return 0;
	gDelayHw = (DelayHwFn)a;
	gNkAbs[0] = 0; gNkAbs[1] = 41667;   /* ~1 ms of timebase (bus / 4) */
	return 1;
}
static void nkDelay(void) {             /* DelayForHardware takes a relative AbsoluteTime */
	gDelayHw(gNkAbs[0], gNkAbs[1]);
}


/* 'power mask ati on': the ATI driver (ROM ndrv ATY,RockHopper2) calls two
 * outside routines from its wake (accelerator at G+0x1BC, ATI Resource
 * Manager at G+0x1C8, called (info, refcon, msg)). Wrap them so each call
 * during handler 9's wake leaves a breadcrumb in step 10 (trace mode):
 * 0x100|msg before the accelerator's, 0x200|msg after; 0x300|msg before the
 * Resource Manager's, 0x400|msg after. */
typedef long (*AtiCbFn)(void *info, UInt32 refcon, UInt32 msg);
static UInt32 gAtiG;
static AtiCbFn gAtiOrig[2];
static int gAtiOn, gInDisp;
static UInt32 gAtiCalls[2];
static void atiCrumb(UInt32 v) {
	if (gInDisp && gCrumbOn && gPmuIo) { gTrVal = v; crumb(10); }
}
static UInt32 tbLow(void) { UInt32 t; __asm__ volatile ("mftb %0" : "=r"(t)); return t; }

/* ATI Resource Manager's wake (msg 10): its imports are swapped for wrappers
 * while it runs, so the last one called is known (gResMark), and its state
 * just before is put in the clock (step 10, bit 15 set). Codes: 1
 * DelayForHardware, 2 DurationToAbsolute (| arg << 8), 3 UpTime, 4/5
 * AGPGetStatus in/out, 6/7 AGPCommitMemory, 8/9 AGPDecommitMemory. */
static volatile UInt32 gResMark, gResTb;
static volatile int gInResWake;
static UInt32 gResToc, gResCtx;
typedef UInt32 (*Gen8)(UInt32, UInt32, UInt32, UInt32, UInt32, UInt32, UInt32, UInt32);
static void atiCrumb(UInt32 v);
static UInt32 gResLastCrumb, gResPreLast, gResHist[32], gResHistN;
static void resMark(UInt32 m) {
	gResMark = m;
	if (m != gResLastCrumb) {
		gResLastCrumb = m;
		if (gResHistN < 32) gResHist[gResHistN++] = m;
	}
}
#define RESW(name, slot, pre, post) \
	static Gen8 gOrig_##name; \
	static UInt32 W_##name(UInt32 a, UInt32 b, UInt32 c, UInt32 d, UInt32 e, UInt32 f, UInt32 g, UInt32 h) { \
		UInt32 r; resMark(pre); r = gOrig_##name(a, b, c, d, e, f, g, h); if (post) resMark(post); return r; }
/* client resume procs (ctx+0x120 + i*0xA0, called proc(8, idx, refcon, x)):
 * marks 0x10+i on entry, 0x40+i on return */
#define kCliMax 27
static Gen8 gCliOrig[kCliMax];
static UInt32 gCliTv[kCliMax];
static UInt32 gWakeSum;   /* sleep summary of this wake (14 bits), carried in the client crumbs */
static UInt32 cliCall(int i, UInt32 a, UInt32 b, UInt32 c, UInt32 d, UInt32 e, UInt32 f, UInt32 g, UInt32 h) {
	UInt32 r;
	if (gResHistN < 32) gResHist[gResHistN++] = 0x10 + i;
	atiCrumb(((UInt32)(i + 1) << 14) | gWakeSum);
	r = gCliOrig[i](a, b, c, d, e, f, g, h);
	if (gResHistN < 32) gResHist[gResHistN++] = 0x40 + i;
	atiCrumb(((UInt32)(i + 4) << 14) | gWakeSum);
	return r;
}
#define CLI(n) static UInt32 C_##n(UInt32 a, UInt32 b, UInt32 c, UInt32 d, UInt32 e, UInt32 f, UInt32 g, UInt32 h) { return cliCall(n, a, b, c, d, e, f, g, h); }
CLI(0) CLI(1) CLI(2) CLI(3) CLI(4) CLI(5) CLI(6) CLI(7) CLI(8) CLI(9) CLI(10) CLI(11) CLI(12) CLI(13)
CLI(14) CLI(15) CLI(16) CLI(17) CLI(18) CLI(19) CLI(20) CLI(21) CLI(22) CLI(23) CLI(24) CLI(25) CLI(26)
static void * const gCliW[kCliMax] = { (void *)C_0, (void *)C_1, (void *)C_2, (void *)C_3, (void *)C_4, (void *)C_5, (void *)C_6,
	(void *)C_7, (void *)C_8, (void *)C_9, (void *)C_10, (void *)C_11, (void *)C_12, (void *)C_13, (void *)C_14, (void *)C_15,
	(void *)C_16, (void *)C_17, (void *)C_18, (void *)C_19, (void *)C_20, (void *)C_21, (void *)C_22, (void *)C_23, (void *)C_24,
	(void *)C_25, (void *)C_26 };
static void cliSwap(int on) {
	int i;
	if (!gResCtx) return;
	for (i = 0; i < kCliMax; i++) {
		UInt32 *pp = (UInt32 *)(gResCtx + 0x120 + i * 0xA0);
		if (on) { gCliTv[i] = 0; if (*pp) { gCliOrig[i] = (Gen8)*pp; gCliTv[i] = *pp; *pp = (UInt32)gCliW[i]; } }
		else if (gCliTv[i] && *pp == (UInt32)gCliW[i]) *pp = gCliTv[i];
	}
}
RESW(dfh, 0x7F64, 1, 0)
RESW(d2a, 0x7FAC, 2 | ((b & 0xff) << 8), 0)
RESW(upt, 0x7FC4, 3, 0)
RESW(agps, 0x7F3C, 4, 5)
RESW(agpc, 0x7F48, 6, 7)
RESW(agpd, 0x7F40, 8, 9)
static const struct { UInt32 slot; Gen8 *orig; void *w; } gResW[] = {
	{ 0x7F64, &gOrig_dfh, (void *)W_dfh }, { 0x7FAC, &gOrig_d2a, (void *)W_d2a }, { 0x7FC4, &gOrig_upt, (void *)W_upt },
	{ 0x7F3C, &gOrig_agps, (void *)W_agps }, { 0x7F48, &gOrig_agpc, (void *)W_agpc }, { 0x7F40, &gOrig_agpd, (void *)W_agpd },
};
static void resSwap(int on) {
	unsigned k;
	if (!gResToc) return;
	for (k = 0; k < sizeof(gResW) / sizeof(gResW[0]); k++) {
		UInt32 *slot = (UInt32 *)(gResToc - gResW[k].slot);
		if (on) { *gResW[k].orig = (Gen8)*slot; *slot = (UInt32)gResW[k].w; }
		else if (*slot == (UInt32)gResW[k].w) *slot = (UInt32)*gResW[k].orig;
	}
}
#define RADEON(off) le32(gNkRegs + (off))
static UInt32 resPre(UInt32 idx) {
	UInt32 D = gResToc - 0x8000, ctx, w0, f7c, v = 0x8000, e40, n = 0, i;
	if (idx >= 8 || *(UInt32 *)(D + 0x79E8) != 1) return 0x8000;
	ctx = D + 0x7A50 + idx * 0x19E4; gResCtx = ctx;
	w0 = *(UInt32 *)ctx; f7c = *(UInt32 *)(ctx + 0x7C);
	if (!w0) return 0x8000;
	e40 = RADEON(0xE40);
	if (w0 & 0x100) v |= 1 << 14;
	if (w0 & 2) v |= 1 << 13;
	if (w0 & 4) v |= 1 << 12;
	if (w0 & 0x10000000) v |= 1 << 11;
	if (f7c & 6) v |= 1 << 10;
	if (f7c & 4) v |= 1 << 9;
	if (w0 & 0x10) v |= 1 << 8;
	if (w0 & 0x400000) v |= 1 << 7;
	if (w0 & 0x200000) v |= 1 << 6;
	if (e40 & 0x80000000) v |= 1 << 5;
	if (e40 & 0x01FF4000) v |= 1 << 4;
	if (RADEON(0x30) & 0x40) v |= 1 << 3;
	if (RADEON(0x710) != RADEON(0x714)) v |= 1 << 2;
	for (i = 0; i < 27; i++) {
		UInt32 rec = ctx + 0x120 + i * 0xA0;
		if (*(UInt32 *)rec && (*(UInt32 *)(rec + 8) & 0x20000)) n++;
	}
	return v | (n > 3 ? 3 : n);
}
/* What the MP task sees while the Resource Manager's wake is stuck (step 24):
 * bits 0-3 last import mark, 4 CSQ mode set (0x740 != 0), 5 CSQ mode 7
 * (bus master), 6 GUI active, 7 E40 & 01FF4000, 8 bus mastering off, 9 ring
 * rptr != wptr, 10-17 ring rptr low byte. */
static UInt32 resHangVal(void) {
	UInt32 v = gResMark & 0xf, csq = RADEON(0x740), e40 = RADEON(0xE40), rp = RADEON(0x710);
	if (csq) v |= 1 << 4;
	if ((csq >> 28) == 7) v |= 1 << 5;
	if (e40 & 0x80000000) v |= 1 << 6;
	if (e40 & 0x01FF4000) v |= 1 << 7;
	if (RADEON(0x30) & 0x40) v |= 1 << 8;
	if (rp != RADEON(0x714)) v |= 1 << 9;
	return v | ((rp & 0xff) << 10);
}

static UInt8 gEvLog[64]; static UInt32 gEvN;
static UInt8 gResInfo[0x60]; static UInt32 gResRefcon; static int gResInfoOk;
/* 'power mask ati fix': after the display handler's sleep demand, if ATI
 * Resource Manager was not told to sleep (its context's suspended bit 0x100
 * clear), give it the sleep message the ATI driver skipped. */
static int gAtiFix; static UInt32 gAtiFixed;
static UInt32 gSleepSt;   /* ATI G+0x160 at the sleep demand: 0-2 state, 3 seen, 4 fix applied */
static int resSuspended(void) {
	UInt32 D, ctx;
	if (!gResToc || !gAtiG) return 1;
	D = gResToc - 0x8000; ctx = D + 0x7A50 + *(UInt32 *)(gAtiG + 0x1CC) * 0x19E4;
	return (*(UInt32 *)ctx & 0x100) != 0;
}
static UInt32 gResSleepSeen, gResWakeSeen;
static UInt32 gEvSum, gEvCnt;   /* since the last display wake: bit 0 R5, 1 A5, 2 H2, 3 H1 twice, 4 H4, 5 H18 */
static void evLog(int who, UInt32 msg) {
	gEvLog[gEvN++ & 63] = (UInt8)((who << 6) | (msg & 0x3f));
	gEvCnt++;
	if (who == 2 && msg == 5) gEvSum |= 1;
	if (who == 1 && msg == 5) gEvSum |= 2;
	if (who == 3 && msg == 2) gEvSum |= 4;
	if (who == 3 && msg == 1) gEvSum |= (gEvSum & 0x100) ? 8 : 0x100;
	if (who == 3 && msg == 4) gEvSum |= 16;
	if (who == 3 && msg == 18) gEvSum |= 32;
}
static long AtiCb0(void *info, UInt32 refcon, UInt32 msg) {
	long r; gAtiCalls[0]++; evLog(1, msg);
	atiCrumb(0x100 | (msg & 0xff)); r = gAtiOrig[0](info, refcon, msg); atiCrumb(0x200 | (msg & 0xff));
	return r;
}
static long AtiCb1(void *info, UInt32 refcon, UInt32 msg) {
	long r; gAtiCalls[1]++; evLog(2, msg);
	if (info) { memcpy(gResInfo, info, sizeof(gResInfo)); gResRefcon = refcon; gResInfoOk = 1; }
	if (msg == 5) gResSleepSeen++;
	if (msg == 10 && gInDisp && gResToc) {
		{   /* crumb (18 bits): 0-5 event summary, 6 suspended, 7 reset done, 8-13 events (cap 63), 14-17 ATI G+0x160 */
			UInt32 pre = resPre(refcon);
			gResPreLast = (gEvSum & 0x3f) | (((pre >> 14) & 1) << 6) | (((pre >> 11) & 1) << 7)
			    | ((gSleepSt & 0x1f) << 8) | ((*(UInt32 *)(gAtiG + 0x160) & 0xf) << 14);
			gSleepSt = 0;
			gWakeSum = gResPreLast & 0x3fff;
			gEvSum = 0; gEvCnt = 0;
		}
		gResSleepSeen = 0; gResWakeSeen = 0;
		atiCrumb(gResPreLast);
		gResHistN = 0; gResLastCrumb = 0;
		resSwap(1); cliSwap(1); gResMark = 0; gResTb = tbLow(); gInResWake = 1;
		r = gAtiOrig[1](info, refcon, msg);
		gInResWake = 0; resSwap(0); cliSwap(0);
		atiCrumb(0x400 | (msg & 0xff));
		return r;
	}
	if (msg == 10) gResWakeSeen++;
	atiCrumb(0x300 | (msg & 0xff)); r = gAtiOrig[1](info, refcon, msg); atiCrumb(0x400 | (msg & 0xff));
	return r;
}
typedef OSErr (*GetDrvInfoFn)(short, short *, UInt16 *, short *, StringPtr, void *, void *, CFragConnectionID *, void *, void *);
static void atiSetup(int on) {
	GDHandle gd = GetMainDevice();
	short ref = (*gd)->gdRefNum, unit; UInt16 fl; short cnt;
	Str255 nm; UInt8 regid[64], loc[600], desc[600]; void *mainp;
	CFragConnectionID conn = 0; Ptr fn = NULL, dio = NULL; CFragSymbolClass cls;
	OSErr e;
	if (!gAtiG) {
		e = symbolFrom("DriverLoaderLib", "GetDriverInformation", &fn);
		if (e || !fn) { say("ati: no GetDriverInformation (%d)\n", e); return; }
		e = ((GetDrvInfoFn)fn)(ref, &unit, &fl, &cnt, nm, regid, loc, &conn, &mainp, desc);
		if (e) { say("ati: GetDriverInformation(%d) = %d\n", ref, e); return; }
		e = FindSymbol(conn, (ConstStr255Param)"\012DoDriverIO", &dio, &cls);
		if (e || !dio) dio = (Ptr)mainp;   /* fragmentMain is DoDriverIO's TVector */
		say("ati: conn %08lx FindSymbol %d main %08lx\n", (unsigned long)conn, e, (unsigned long)mainp);
		if (!okPtr((UInt32)dio)) return;
		{
			UInt32 toc = ((UInt32 *)dio)[1];
			gAtiG = okPtr(toc) ? *(UInt32 *)(toc + 0x19F0) : 0;
			say("ati: driver %d '%.*s' DoDriverIO %08lx toc %08lx G %08lx\n", ref, nm[0], nm + 1,
			    (unsigned long)((UInt32 *)dio)[0], (unsigned long)toc, (unsigned long)gAtiG);
		}
		if (!okPtr(gAtiG)) { gAtiG = 0; return; }
	}
	{
		static UInt32 tv0[2], tv1[2];
		UInt32 *p0 = (UInt32 *)(gAtiG + 0x1BC), *p1 = (UInt32 *)(gAtiG + 0x1C8);
		if (on && !gAtiOn) {
			gAtiOrig[0] = (AtiCbFn)*p0; gAtiOrig[1] = (AtiCbFn)*p1;
			if (*p1) gResToc = ((UInt32 *)*p1)[1];
			tv0[0] = ((UInt32 *)AtiCb0)[0]; tv0[1] = ((UInt32 *)AtiCb0)[1];
			tv1[0] = ((UInt32 *)AtiCb1)[0]; tv1[1] = ((UInt32 *)AtiCb1)[1];
			if (*p0) *p0 = (UInt32)AtiCb0;
			if (*p1) *p1 = (UInt32)AtiCb1;
			gAtiOn = 1;
		} else if (!on && gAtiOn) {
			if (*p0 == (UInt32)AtiCb0) *p0 = (UInt32)gAtiOrig[0];
			if (*p1 == (UInt32)AtiCb1) *p1 = (UInt32)gAtiOrig[1];
			gAtiOn = 0;
		}
		(void)tv0; (void)tv1;
		if (gResToc) { Ptr d = NULL, u = NULL; symbolFrom("DriverServicesLib", "DelayForHardware", &d); symbolFrom("DriverServicesLib", "UpTime", &u);
			say("ati: slots DelayForHardware %08lx (lib %08lx), UpTime %08lx (lib %08lx)\n",
			    (unsigned long)*(UInt32 *)(gResToc - 0x7F64), (unsigned long)d, (unsigned long)*(UInt32 *)(gResToc - 0x7FC4), (unsigned long)u); }
		if (gResToc) say("ati: Resource Manager toc %08lx, init %lu, prestate now %04lx\n", (unsigned long)gResToc,
		    (unsigned long)*(UInt32 *)(gResToc - 0x8000 + 0x79E8), (unsigned long)resPre(*(UInt32 *)(gAtiG + 0x1CC)));
		{ unsigned k; char hb[200]; int o = 0;
		  for (k = 0; k < gResHistN && o < 180; k++) o += sprintf(hb + o, " %lx", (unsigned long)gResHist[k]);
		  hb[o] = 0;
		  say("ati: last wake: prestate %05lx, marks%s\n", (unsigned long)gResPreLast, gResHistN ? hb : " none");
		  o = 0;
		  for (k = gEvN > 40 ? gEvN - 40 : 0; k < gEvN; k++) o += sprintf(hb + o, " %c%lu", "?ARH"[gEvLog[k & 63] >> 6], (unsigned long)(gEvLog[k & 63] & 0x3f));
		  hb[o] = 0;
		  say("ati: events (A accel msg, R resman msg, H display handler msg):%s\n", gEvN ? hb : " none"); }
		if (gResToc) {
			UInt32 idx = *(UInt32 *)(gAtiG + 0x1CC), ctx = gResToc - 0x8000 + 0x7A50 + idx * 0x19E4; int i;
			for (i = 0; i < kCliMax; i++) {
				UInt32 rec = ctx + 0x120 + i * 0xA0, pr = *(UInt32 *)rec;
				if (!pr) continue;
				if (pr == (UInt32)gCliW[i]) pr = gCliTv[i];
				say("ati: client %d proc %08lx code %08lx toc %08lx type %lx flags %08lx dep %lx refcon %08lx\n", i,
				    (unsigned long)pr, (unsigned long)*(UInt32 *)pr, (unsigned long)((UInt32 *)pr)[1],
				    (unsigned long)*(UInt32 *)(rec + 4), (unsigned long)*(UInt32 *)(rec + 8),
				    (unsigned long)*(UInt32 *)(rec + 0xC), (unsigned long)*(UInt32 *)(rec + 0x10));
			}
		}
		say("ati wrap %s: accel %08lx (orig %08lx, %lu calls), resman %08lx (orig %08lx, %lu calls)\n", gAtiOn ? "on" : "off",
		    (unsigned long)*p0, (unsigned long)gAtiOrig[0], (unsigned long)gAtiCalls[0],
		    (unsigned long)*p1, (unsigned long)gAtiOrig[1], (unsigned long)gAtiCalls[1]);
	}
}


/* 'power mask pc on|test': a preemptive MP task that, when the display's
 * wake has run for more than 3 s, stops the blue task with the MP debugger
 * calls, reads its PC and LR, resumes it, and leaves the PC in the PMU clock
 * (trace crumb mode): step 20 = in ATI Resource Manager's code, value
 * offset/4; 21 = in the ATI driver's code, offset/4; 22 = elsewhere, PC>>14;
 * 23 = a call failed, value = -error. 'test' does the same while the
 * harness spins for 400 ms awake and reports what it saw. */
typedef OSStatus (*MPCreateTaskFn)(TaskProc, void *, ByteCount, MPQueueID, void *, void *, MPTaskOptions, MPTaskID *);
typedef MPTaskID (*MPCurTaskFn)(void);
typedef OSStatus (*MPDelayFn)(AbsoluteTime *);
typedef OSStatus (*MPSetExcFn)(MPTaskID, MPQueueID);
typedef OSStatus (*MPDispExcFn)(MPTaskID, OptionBits);
typedef OSStatus (*MPExtractFn)(MPTaskID, MPTaskStateKind, void *);
typedef OSStatus (*MPThrowFn)(MPTaskID, MPExceptionKind);
typedef OSStatus (*MPCreateQFn)(MPQueueID *);
typedef OSStatus (*MPWaitQFn)(MPQueueID, void **, void **, void **, Duration);
static struct {
	MPCreateTaskFn create; MPCurTaskFn cur; MPDelayFn delay; MPSetExcFn setExc; MPDispExcFn disp;
	MPExtractFn extract; MPThrowFn thr; MPCreateQFn createQ; MPWaitQFn waitQ;
} gMp;
static MPTaskID gBlue, gPcTask;
static MPQueueID gPcQ;
static volatile int gPcOn, gPcTest, gPcBusy;
static volatile UInt32 gDispTb;          /* timebase low when the display's wake began */
static volatile UInt32 gPcPc, gPcLr, gPcR1, gPcSamples;
static volatile long gPcErr, gPcStage;
static UInt32 gResBase;
static AbsoluteTime tbIn(UInt32 ticks) {
	AbsoluteTime a; UInt32 hi, lo, hi2;
	do { __asm__ volatile ("mftbu %0\n mftb %1\n mftbu %2" : "=r"(hi), "=r"(lo), "=r"(hi2)); } while (hi != hi2);
	a.lo = lo + ticks; a.hi = hi + (a.lo < lo);
	return a;
}
static void pcSample(void) {
	MachineInformationPowerPC mi; RegisterInformationPowerPC ri;
	void *a, *b, *c; OSStatus e;
	gPcStage = 1; e = gMp.setExc(gBlue, gPcQ); if (e) goto fail;
	gPcStage = 2; e = gMp.thr(gBlue, kMPTaskStoppedErr); if (e) goto unset;
	gPcStage = 3; (void)gMp.waitQ(gPcQ, &a, &b, &c, 100);
	gPcStage = 4; e = gMp.extract(gBlue, kMPTaskStateMachine, &mi);
	if (!e) { gPcPc = mi.PC.lo; gPcLr = mi.LR.lo; }
	if (!e && gMp.extract(gBlue, kMPTaskStateRegisters, &ri) == noErr) gPcR1 = ri.R1.lo;
	gPcStage = 5; (void)gMp.disp(gBlue, kMPTaskResumeMask);
unset:
	(void)gMp.setExc(gBlue, kInvalidID);
fail:
	gPcErr = e; gPcSamples++;
}
static void pcCrumb(void) {
	UInt32 pc = gPcPc, base2 = 0x11ED30UL;
	if (gPcErr) { gTrVal = (UInt32)(-gPcErr) & 0xffff; gTrVal |= (UInt32)gPcStage << 16; crumb(23); }
	else if (gResBase && pc >= gResBase && pc < gResBase + 0x24000) { gTrVal = (pc - gResBase) >> 2; crumb(20); }
	else if (pc >= base2 && pc < base2 + 0x14B18) { gTrVal = (pc - base2) >> 2; crumb(21); }
	else { gTrVal = pc >> 14; crumb(22); }
}
static OSStatus PcTask(void *arg) {
	AbsoluteTime t;
	(void)arg;
	for (;;) {
		UInt32 now;
		t = tbIn(41667UL * 100);
		gMp.delay(&t);
		now = tbLow();
		if (gPcTest == 1 && now - gDispTb > 41667UL * 100) { pcSample(); gPcTest = 2; }
		if (gPcOn && gInResWake && now - gResTb > 41667UL * 2000) {
			if (gCrumbOn && gPmuIo) { gTrVal = resHangVal(); crumb(24); }
			t = tbIn(41667UL * 900);
			gMp.delay(&t);
		}
	}
	return noErr;
}
static int pcSetup(void) {
	Ptr f;
	if (gPcTask) return 1;
#define MPSYM(n, v) if (symbolFrom("MPLibrary", n, &f) != noErr || !f) { say("pc: no %s\n", n); return 0; } v = (void *)f
	MPSYM("MPCreateTask", gMp.create); MPSYM("MPCurrentTaskID", gMp.cur); MPSYM("MPDelayUntil", gMp.delay);
	MPSYM("MPSetExceptionHandler", gMp.setExc); MPSYM("MPDisposeTaskException", gMp.disp);
	MPSYM("MPExtractTaskState", gMp.extract); MPSYM("MPThrowException", gMp.thr);
	MPSYM("MPCreateQueue", gMp.createQ); MPSYM("MPWaitOnQueue", gMp.waitQ);
#undef MPSYM
	gBlue = gMp.cur();
	if (gMp.createQ(&gPcQ) != noErr) { say("pc: no queue\n"); return 0; }
	if (gMp.create(PcTask, NULL, 16384, kInvalidID, NULL, NULL, 0, &gPcTask) != noErr) { say("pc: no task\n"); gPcTask = 0; return 0; }
	if (gAtiOrig[1]) gResBase = ((UInt32 *)gAtiOrig[1])[0] - 0x6EAC;
	return 1;
}
static void pcCmd(const char *args) {
	if (!pcSetup()) return;
	if (strstr(args, "test")) {
		UInt32 t0;
		gPcPc = gPcLr = gPcR1 = 0; gPcErr = 0; gPcStage = 0;
		gDispTb = tbLow(); gPcTest = 1;
		t0 = tbLow();
		while (tbLow() - t0 < 41667UL * 400 && gPcTest == 1) { }
		say("pc test: blue %08lx, sampled %s, stage %ld err %ld, PC %08lx LR %08lx r1 %08lx; spin loop near %08lx; %lu samples\n",
		    (unsigned long)gBlue, gPcTest == 2 ? "yes" : "no", gPcStage, gPcErr,
		    (unsigned long)gPcPc, (unsigned long)gPcLr, (unsigned long)gPcR1, (unsigned long)((UInt32 *)pcCmd)[0], (unsigned long)gPcSamples);
		gPcTest = 0;
		return;
	}
	gPcOn = strstr(args, "on") != NULL;
	say("hang sampler at the display's wake: %s (blue task %08lx, Resource Manager code %08lx)\n", gPcOn ? "on" : "off",
	    (unsigned long)gBlue, (unsigned long)gResBase);
}

static OSStatus MaskStub(UInt32 msg, void *param, UInt32 refCon, RegEntryID *reg) {
	UInt32 entry = (UInt32)reg - 0x14;
	int i;
	OSStatus r = 0;
	for (i = 0; i < gMaskN; i++) if (gMask[i].entry == entry) break;
	if (i == gMaskN) return -13009;
	if (msg == 2) { gWakeCalls = 0; if (gCrumbSnap == 3 && gPmuIo) gSleepRtc = rtcGet(); }
	if (msg == 3 && gWakeCalls == 0 && gWatchdogAtWake) watchdog((UInt32)gWatchdogAtWake);
	if (msg == 3 && gCrumbOn && gPmuIo) {
		if (gCrumbSnap == 5 && !gCrumbTmOn) {
			gCrumbTicks = 0;
			gCrumbTm.tmAddr = NewTimerUPP(crumbTick);
			InsTime((QElemPtr)&gCrumbTm);
			gCrumbTmOn = 1;
			PrimeTime((QElemPtr)&gCrumbTm, 300);
		}
		crumb(i + 1);
	}
	if (msg == 3 && i == gResetAtWake) pmuRestartNow();
	if (msg == 3 && ((gPciKeepMask >> i) & 1) && gPciSaved[i][0]) pciRestore(i, reg);
	if (gNk && msg == 3 && i == 9 && gCrumbOn && gPmuIo && gDelayHw) {
		gTrVal = 1 | nkRegsVal(); crumb(10);
		nkDelay();
		gTrVal = 2 | nkRegsVal(); crumb(10);
	}
	if (gQuiet2 && msg == 3 && gCrumbBar) {
		if (i == 9) { *(volatile UInt32 *)(gCrumbBar + 0x14) = 0x00000080; __asm__ volatile ("eieio"); }   /* MIE off (LE) */
		if (i == 11) { *(volatile UInt32 *)(gCrumbBar + 0x10) = 0x00000080; __asm__ volatile ("eieio"); }  /* MIE on */
	}
	if (msg == 3 && i == gTrIdx) {
		int k;
		for (k = 0; k < gTrN; k++) gTr[k].calls = 0;
		gTrSeqN = 0; gTrLast = -1; gTrVal = 0; gTrOn = 1;
	}
	if (i == 9 && gAtiOn) evLog(3, msg);
	if (msg == 3 && i == 9) { gDispTb = tbLow(); gInDisp = 1; }
	if (msg == 2 && i == 9 && gAtiOn && gAtiG) {
		UInt32 st = *(volatile UInt32 *)(gAtiG + 0x160);
		gSleepSt = (st & 7) | 8;
		evLog(3, 0x20 | (st & 0xf));
		if (gAtiFix && st == 0) { *(volatile UInt32 *)(gAtiG + 0x160) = 3; gAtiFixed++; gSleepSt |= 0x10; }
	}
	if (!(gMask[i].masked && isSleepOrWake(msg)))
		r = ((PwrHandlerFn)gMask[i].orig)(msg, param, refCon, reg);
	if (msg == 3 && i == 9) gInDisp = 0;

	if (msg == 3 && i == gTrIdx) gTrOn = 0;
	if (msg == 3 && i == gMaskN - 1 && gResetAtWake == gMaskN) pmuRestartNow();
	if (msg == 3 && ++gWakeCalls >= gMaskWrapped) {
		if (gCrumbTmOn) { gCrumbTmOn = 0; RmvTime((QElemPtr)&gCrumbTm); }
		if (gCrumbOn && gCrumbCur) crumb(0);
		if (gWatchdogAtWake) watchdog(0);
	}
	if (msg == 2 && ((gPciKeepMask >> i) & 1)) pciSave(i, reg);
	if (gMaskLogN < kMaskLogMax) {
		gMaskLog[gMaskLogN].idx = (UInt8)i;
		gMaskLog[gMaskLogN].msg = (UInt8)msg;
		gMaskLog[gMaskLogN].result = (SInt16)r;
		gMaskLog[gMaskLogN].ticks = TickCount();
		gMaskLogN++;
	}
	return r;
}

static void powerMask(const char *args) {
	UInt32 base = *(UInt32 *)0x0D18, e, bits;
	int i;
	if (!okPtr(base)) { failed("no PMgrBase", 0); return; }
	if (strncmp(args, "log", 3) == 0) {
		for (i = 0; i < gMaskLogN; i++) {
			UInt32 en = gMask[gMaskLog[i].idx].entry;
			char name[0x31];
			memcpy(name, (char *)en + 0x28, 0x30);
			name[0x30] = 0;
			say("%lu %2d %-14s msg %2d -> %d%s\n", gMaskLog[i].ticks, gMaskLog[i].idx, name,
			    gMaskLog[i].msg, gMaskLog[i].result,
			    gMask[gMaskLog[i].idx].masked && isSleepOrWake(gMaskLog[i].msg) ? " (masked)" : "");
		}
		say("%d calls logged\n", gMaskLogN);
		if (gCrumbSnap) {
			say("values at the last wake, before each handler:");
			for (i = 1; i <= gMaskN && i <= kMaskMax; i++) say(" %lx", (unsigned long)gCrumbLastVal[i]);
			say("\n");
		}
		return;
	}
	if (strncmp(args, "pcikeep ", 8) == 0) {
		gPciKeepMask = strtoul(args + 8, NULL, 16);
		say("PCI config kept across sleep for handlers %08lx\n", (unsigned long)gPciKeepMask);
		for (i = 0; i < gMaskN; i++)
			if (gPciSaved[i][0])
				say("  %d: saved cmd %08lx bar0 %08lx; found at wake cmd %08lx\n", i,
				    (unsigned long)gPciSaved[i][1], (unsigned long)gPciSaved[i][4],
				    (unsigned long)gPciRestored[i]);
		return;
	}
	if (strncmp(args, "cfg ", 4) == 0) {
		int k = (int)strtol(args + 4, NULL, 0), o;
		UInt32 v;
		if (k < 0 || k >= gMaskN) { failed("run 'power mask' first; no such handler", k); return; }
		for (o = 0; o < 16; o++) {
			ExpMgrConfigReadLong((RegEntryID *)(gMask[k].entry + 0x14), (LogicalAddress)(o * 4), &v);
			say("%08lx%s", (unsigned long)v, (o & 3) == 3 ? "\n" : " ");
		}
		return;
	}
	if (strncmp(args, "trace", 5) == 0) {
		if (args[5] == ' ' && !strcmp(args + 6, "off")) { trOff(); say("trace off\n"); }
		else if (args[5] == ' ') trInstall((int)strtol(args + 6, NULL, 0));
		else trShow();
		return;
	}
	if (strncmp(args, "pc", 2) == 0) { pcCmd(args); return; }
	if (strncmp(args, "ati", 3) == 0) {
		if (strstr(args, "fix")) { gAtiFix = strstr(args, "off") == NULL; say("ati fix %s; applied %lu times; Resource Manager suspended now: %d\n", gAtiFix ? "on" : "off", (unsigned long)gAtiFixed, resSuspended()); return; }
		atiSetup(strstr(args, "on") != NULL); return;
	}
	if (strncmp(args, "nk", 2) == 0) {
		gNk = strstr(args, "on") != NULL && nkSetup();
		if (gNk) {
			UInt32 a, b;
			__asm__ volatile ("mftb %0" : "=r"(a));
			nkDelay();
			__asm__ volatile ("mftb %0" : "=r"(b));
			say("own 1 ms delay at the display's wake: %s; 1 ms = %08lx%08lx timebase; test delay took %lu ticks; Radeon regs %03lx\n",
			    "on", (unsigned long)gNkAbs[0], (unsigned long)gNkAbs[1], (unsigned long)(b - a), (unsigned long)nkRegsVal());
		} else say("own 1 ms delay at the display's wake: off\n");
		return;
	}
	if (strncmp(args, "quiet2", 6) == 0) {
		gQuiet2 = strstr(args, "on") != NULL;
		say("bus 2 interrupts held off from handler 9's wake to handler 11's: %s (bus 2 registers at %08lx%s)\n",
		    gQuiet2 ? "on" : "off", (unsigned long)gCrumbBar, gCrumbBar ? "" : " -- run 'power mask crumb on' first");
		return;
	}
	if (strncmp(args, "gpu", 3) == 0) {
		UInt32 v = gpuSnap(0);
		say("Radeon config now: %05lx (cmd %lu, all-ones %lu, ATI %lu, BAR0 %lu, BAR2 %lu, D%lu, pm cap %lu, status hi %02lx)\n",
		    (unsigned long)v, (unsigned long)(v & 7), (unsigned long)((v >> 3) & 1), (unsigned long)((v >> 4) & 1),
		    (unsigned long)((v >> 5) & 1), (unsigned long)((v >> 6) & 1), (unsigned long)((v >> 7) & 3),
		    (unsigned long)((v >> 9) & 1), (unsigned long)((v >> 10) & 0xff));
		return;
	}
	if (strncmp(args, "props", 5) == 0) {     /* each handler's interrupts */
		for (i = 0; i < gMaskN; i++) {
			UInt32 v[4] = { 0, 0, 0, 0 };
			RegPropertyValueSize sz = sizeof(v);
			char name[0x31];
			memcpy(name, (char *)gMask[i].entry + 0x28, 0x30); name[0x30] = 0;
			if (RegistryPropertyGet((RegEntryID *)(gMask[i].entry + 0x14), "interrupts", v, &sz) != noErr) sz = 0;
			say("%2d %-14s interrupts", i, name);
			{ UInt32 j; for (j = 0; j < sz / 4; j++) say(" %lx", (unsigned long)v[j]); }
			sz = sizeof(v);
			if (RegistryPropertyGet((RegEntryID *)(gMask[i].entry + 0x14), "AAPL,interrupts", v, &sz) == noErr)
				say("  AAPL %lx", (unsigned long)v[0]);
			say("\n");
		}
		return;
	}
	if (strncmp(args, "crumb", 5) == 0) {
		if (strstr(args, "off")) gCrumbOn = 0;
		else if (strstr(args, "on")) {
			gCrumbOn = pmuFind();
			const char *sf = strstr(args, "sf=");
			if (sf) gSnapAddr = strtoul(sf + 3, NULL, 16) & ~3UL;
			gCrumbSnap = strstr(args, "gpu") ? 9 : strstr(args, "pmuint") ? 8 : strstr(args, "trace") ? 7 : strstr(args, "uni") ? 6 : strstr(args, "mpic") ? 5 : sf && okPtr(gSnapAddr) ? 4 : strstr(args, "time") ? 3 : strstr(args, "fcr") ? 2 : strstr(args, "snap") != NULL;
			gCrumbBus2 = -1; gCrumbBar = 0;
			for (i = 0; i < gMaskN; i++) {      /* Apple's own OHCI: bus 2 */
				UInt32 v = 0, b = 0;
				RegEntryID *reg = (RegEntryID *)(gMask[i].entry + 0x14);
				if (memcmp((char *)gMask[i].entry + 0x28, "usb", 4) != 0) continue;
				if (ExpMgrConfigReadLong(reg, (LogicalAddress)0, &v) == noErr && (v & 0xffff) == 0x106b &&
				    ExpMgrConfigReadLong(reg, (LogicalAddress)0x10, &b) == noErr) {
					gCrumbBus2 = i; gCrumbBar = b & ~0xfffUL;
				}
			}
			say("bus 2 is handler %d, registers at %08lx; its state in the clock: %s\n", gCrumbBus2,
			    (unsigned long)gCrumbBar, gCrumbSnap ? "yes" : "no");
		}
		if (gCrumbCur) crumb(0);
		say("wake breadcrumbs in the PMU clock: %s (clock %08lx); %d of %d handlers wrapped\n",
		    gCrumbOn ? "on" : "off", (unsigned long)rtcGet(), gMaskWrapped, gMaskN);
		return;
	}
	if (strncmp(args, "resetat ", 8) == 0) {
		gResetAtWake = (int)strtol(args + 8, NULL, 0);
		say("PMU restart just before handler %d gets its wake (-1 off; %d = after the last)%s\n",
		    gResetAtWake, gMaskN, gPmuIo ? "" : "  -- run 'power fcr5' first!");
		return;
	}
	bits = strtoul(args, NULL, 16);
	gMaskLogN = 0;
	gMaskWrapped = 0;
	e = *(UInt32 *)(base + 0x308);
	for (i = 0; okPtr(e) && i < kMaskMax; i++, e = *(UInt32 *)e) {
		if (i >= gMaskN) {
			gMask[i].entry = e;
			gMask[i].orig = *(UInt32 *)(e + 4);
			gMaskN = i + 1;
		} else if (gMask[i].entry != e) { failed("handler list changed; restart first", i); return; }
		gMask[i].masked = (bits >> i) & 1;
		if (!(*(UInt32 *)(e + 8) & 1)) {
			*(UInt32 *)(e + 4) = (UInt32)MaskStub;
			gMaskWrapped++;
		}
	}
	say("%d handlers wrapped; masked %08lx\n", gMaskN, bits);
}

/* 'power poke ADDR VALUE': write one aligned 32-bit word of RAM. */
static void powerPoke(const char *args) {
	char *end;
	UInt32 a = strtoul(args, &end, 0), v = strtoul(end, NULL, 0);
	if ((a & 3) || (!okPtr(a) && !(a >= 0x100 && a < 0x3000))) { failed("bad address", (long)a); return; }
	say("%08lx: %08lx -> %08lx\n", (unsigned long)a, (unsigned long)*(UInt32 *)a, (unsigned long)v);
	*(UInt32 *)a = v;
}

/* 'power find V1 OFF V2': RAM addresses A holding word V1 with word V2 at
 * A+OFF (both aligned), e.g. a driver's globals found by two known fields. */
static void powerFind(const char *args) {
	char *end;
	UInt32 v1 = strtoul(args, &end, 0);
	long off = strtol(end, &end, 0);
	UInt32 v2 = strtoul(end, NULL, 0), a, lim = (UInt32)LMGetMemTop() - 0x4000;
	int n = 0;
	for (a = 0x3000; a < lim && n < 16; a += 4)
		if (*(UInt32 *)a == v1 && okPtr(a + off) && a + off < lim &&
		    (v2 == 0xFFFFFFFF || *(UInt32 *)(a + off) == v2)) {
			say("%08lx  (+off: %08lx)\n", (unsigned long)a, (unsigned long)*(UInt32 *)(a + off));
			n++;
		}
	say("%d found\n", n);
}

/* 'power fcr5': the Intrepid's FCR5 (mac-io +0x4c: VIA/SCC clock sources)
 * is not in the KeyLargo-era power plugin's save list; Linux restores it at
 * wake. Wrap the plugin's MPCpuPlugin import so that around the CPU sleep
 * (12, 3) FCR5 is saved and written back the moment the CPU is awake again. */
static CpuPluginFn gOrigCpu;
static UInt32 gFcr5Saved, gFcr5Woke, gCpuWrapCalls;
/* 'power fcr5 reset': right after the CPU is awake again, ask the PMU to
 * restart the Mac, through the plugin's own PMUIO import. The Mac restarting
 * by itself proves the resume got that far. */
static Boolean gResetAfterWake;

static OSStatus CpuWrap(UInt32 a, UInt32 b, UInt32 c, UInt32 d, UInt32 e) {
	volatile UInt32 *fcr5 = (volatile UInt32 *)0x8000004C;
	OSStatus r;
	gCpuWrapCalls++;
	if (a != 12 || b != 3) return gOrigCpu(a, b, c, d, e);
	gFcr5Saved = *fcr5;
	r = gOrigCpu(a, b, c, d, e);
	gFcr5Woke = *fcr5;
	*fcr5 = gFcr5Saved;
	__asm__ volatile ("eieio");
	(void)*fcr5;
	if (gResetAfterWake && gPmuIo) pmuRestartNow();
	return r;
}

/* The power plugin's PMUIO import, found the way 'power fcr5' finds it but
 * without wrapping anything. */
static Boolean pmuFind(void) {
	static const char anchor[] = "via-pmu-99\0thermal-info\0\n.i2c-uni-n";
	UInt32 a, lim = (UInt32)LMGetMemTop() - 0x4000, data;
	if (gPmuIo) return true;
	for (a = 0x3000; a < lim; a += 1) {
		if (*(char *)a != 'v' || memcmp((void *)a, anchor, sizeof(anchor) - 1) != 0) continue;
		data = a - 0x9d3;
		if (data & 3) continue;
		if (!okPtr(*(UInt32 *)(data + 0x124)) || !okPtr(*(UInt32 *)(data + 0x130))) continue;
		gPmuIo = (PmuIoFn)(void *)*(UInt32 *)(data + 0x130);
		return true;
	}
	return false;
}

/* 'power pmu CMD [bytes]': send one PMU command (hex), print the reply. */
static void powerPmu(const char *q) {
	static PmuCmd cmd;
	static UInt8 sb[16], rb[32];
	char *e, t[240];
	int k = 0, i;
	unsigned long c;
	OSStatus r;
	if (!pmuFind()) { failed("power plugin PMU entry not found", 0); return; }
	c = strtoul(q, &e, 16);
	if (e == q) { failed("pmu: no command", 0); return; }
	q = e;
	while (k < 16) { unsigned long v = strtoul(q, &e, 16); if (e == q) break; sb[k++] = (UInt8)v; q = e; }
	memset(rb, 0xEE, sizeof(rb));
	cmd.cmd = (short)c; cmd.len = (short)k; cmd.send = sb; cmd.recv = rb;
	r = gPmuIo(&cmd);
	sprintf(t, "pmu %02lx: result %ld, len now %d, reply", c, (long)r, (int)cmd.len);
	for (i = 0; i < 12; i++) sprintf(t + strlen(t), " %02x", rb[i]);
	strcat(t, "\n");
	say(t);
}

static void powerFcr5(const char *args) {
	static const char anchor[] = "via-pmu-99\0thermal-info\0\n.i2c-uni-n";
	UInt32 a, lim = (UInt32)LMGetMemTop() - 0x4000, data, *slot;
	CFragConnectionID conn;
	Ptr main, addr;
	Str255 err;
	CFragSymbolClass cls;
	say("FCR5 now %08lx (byte-swapped register); last wake: saved %08lx, at wake %08lx, wrapper calls %lu\n",
	    (unsigned long)*(volatile UInt32 *)0x8000004C, (unsigned long)gFcr5Saved,
	    (unsigned long)gFcr5Woke, (unsigned long)gCpuWrapCalls);
	if (strcmp(args, "reset") == 0) gResetAfterWake = true;
	if (strcmp(args, "noreset") == 0) gResetAfterWake = false;
	say("restart right after CPU wake: %s\n", gResetAfterWake ? "ON" : "off");
	if (gOrigCpu) { say("wrapper already in place\n"); return; }
	if (GetSharedLibrary("\pMPLibrary", kPowerPCCFragArch, kFindCFrag, &conn, &main, err) != noErr ||
	    FindSymbol(conn, "\pMPCpuPlugin", &addr, &cls) != noErr) { failed("no MPCpuPlugin", 0); return; }
	for (a = 0x3000; a < lim; a += 1) {
		if (*(char *)a != 'v' || memcmp((void *)a, anchor, sizeof(anchor) - 1) != 0) continue;
		data = a - 0x9d3;
		if (data & 3) continue;
		slot = (UInt32 *)(data + 0x124);
		if (!okPtr(*slot)) continue;
		say("data 0x%08lx: import slot holds %08lx (MPLibrary's MPCpuPlugin is %08lx)\n",
		    (unsigned long)data, (unsigned long)*slot, (unsigned long)addr);
		gOrigCpu = (CpuPluginFn)(void *)*slot;
		gPmuIo = (PmuIoFn)(void *)*(UInt32 *)(data + 0x130);
		if (strcmp(args, "resetnow") == 0) {
			static PmuCmd cmd;
			static UInt8 buf[8];
			cmd.cmd = 0xD0; cmd.len = 0; cmd.send = buf; cmd.recv = buf;
			say("PMU restart now: %ld\n", (long)gPmuIo(&cmd));
		}
		*slot = (UInt32)CpuWrap;
		say("power plugin data 0x%08lx: MPCpuPlugin import wrapped; FCR5 will be restored at wake\n",
		    (unsigned long)data);
		return;
	}
	failed("power plugin import slot not found", 0);
}

static void doWifi(const uint8_t *p, uint32_t n) {
	static BcmStsBssList list;
	char c[320];
	uint32_t i;
	OSErr err;

	if (n == 0 || n >= sizeof(c)) { failed("bad command", 0); return; }
	memcpy(c, p, n); c[n] = 0;
	if (strcmp(c, "otlist") == 0) { doOtList(); return; }
	if (strcmp(c, "usb") == 0 || strncmp(c, "usb ", 4) == 0) { doUsb(c[3] ? c + 4 : ""); return; }
	if (strcmp(c, "say") == 0 || strncmp(c, "say ", 4) == 0) { doSay(c[3] ? c + 4 : ""); return; }
	if (strcmp(c, "bt") == 0 || strncmp(c, "bt ", 3) == 0) { doBt(c[2] ? c + 3 : ""); return; }
	if (strncmp(c, "sym ", 4) == 0) {          /* sym LIBRARY SYMBOL: is it exported? */
		char lib[64], name[64];
		Str255 l, n, err;
		CFragConnectionID conn;
		Ptr main, addr;
		CFragSymbolClass cls;
		OSErr e;
		if (sscanf(c + 4, "%63s %63s", lib, name) != 2) { failed("usage: sym LIBRARY SYMBOL", 0); return; }
		l[0] = (unsigned char)strlen(lib); memcpy(l + 1, lib, l[0]);
		n[0] = (unsigned char)strlen(name); memcpy(n + 1, name, n[0]);
		e = GetSharedLibrary(l, kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err);
		if (e != noErr) { say("%s: not loaded (error %d)\n", lib, e); return; }
		e = FindSymbol(conn, n, &addr, &cls);
		if (e == noErr) say("%s %s: at %p, class %d\n", lib, name, (void *)addr, (int)cls);
		else say("%s %s: not exported (error %d)\n", lib, name, e);
		return;
	}
	if (strcmp(c, "wapi") == 0 || strncmp(c, "wapi ", 5) == 0) { doWapi(c[4] ? c + 5 : ""); return; }
	if (strcmp(c, "tcpip") == 0 || strncmp(c, "tcpip ", 6) == 0) {
		doTcpip(c[5] ? c + 6 : "");
	} else if (strncmp(c, "ui ", 3) == 0) {
		doUi(c + 3);
		return;
	} else if (strncmp(c, "atalk", 5) == 0) {
		doAtalk(c[5] ? c + 6 : "");
		return;
	}
	if (!openDriver()) { failed("the driver is not loaded", 0); return; }

	if (strcmp(c, "scan") == 0) {
		if (!scanAndList(&list)) return;
		for (i = 0; i < list.count && i < 32; i++) {
			const BcmStsBssEntry *e = &list.entries[i];
			say("%2lu  %02x:%02x:%02x:%02x:%02x:%02x  ch %2u  signal %3d  %-14s %.*s\n",
			    (unsigned long)i, e->bssid[0], e->bssid[1], e->bssid[2],
			    e->bssid[3], e->bssid[4], e->bssid[5], (unsigned)e->channel,
			    (int)e->rssi, e->security, (int)e->ssidLen, (const char *)e->ssid);
		}
		say("%lu networks\n", (unsigned long)list.count);
	} else if (strncmp(c, "join ", 5) == 0) {
		i = (uint32_t)atoi(c + 5);
		memset(&list, 0, sizeof(list));
		(void)driverCall(1, kBcmStsGetBssList, &list);
		if (i >= list.count) { failed("no such network; scan first", 0); return; }
		join(&list.entries[i]);
	} else if (strncmp(c, "ssid ", 5) == 0) {
		size_t len = strlen(c + 5);
		const BcmStsBssEntry *best = NULL;
		memset(&list, 0, sizeof(list));
		(void)driverCall(1, kBcmStsGetBssList, &list);
		for (i = 0; i < list.count && i < 32; i++) {
			const BcmStsBssEntry *e = &list.entries[i];
			if (e->ssidLen == len && memcmp(e->ssid, c + 5, len) == 0 &&
			    (best == NULL || e->rssi > best->rssi)) best = e;
		}
		if (best == NULL) failed("that network was not in the last scan", 0);
		else join(best);
	} else if (strncmp(c, "pmk ", 4) == 0 && strlen(c) == 68) {
		BcmCtlPmkReq req;
		for (i = 0; i < 32; i++) {
			unsigned v;
			if (sscanf(c + 4 + i * 2, "%2x", &v) != 1) { failed("bad hex", 0); return; }
			req.pmk[i] = (uint8_t)v;
		}
		err = driverCall(0, kBcmCtlSetPmk, &req);
		if (err != noErr) failed("the driver refused the key", err);
		else say("key set\n");
	} else if (strncmp(c, "save ", 5) == 0 && strlen(c) > 5 + 64 + 1) {
		/* "save <64 hex pmk> <ssid>": the network WiFi Autojoin joins at
		 * startup, in Preferences:os9lives-wifi.cfg. */
		WifiCfg cfg;
		uint8_t pmk[32];
		const char *ssid = c + 5 + 64 + 1;
		FSSpec spec;
		short v, ref;
		long d, len = sizeof(cfg);
		for (i = 0; i < 32; i++) {
			unsigned x;
			if (sscanf(c + 5 + i * 2, "%2x", &x) != 1) { failed("bad hex", 0); return; }
			pmk[i] = (uint8_t)x;
		}
		if (strlen(ssid) > kWifiCfgSsidMax) { failed("SSID too long", 0); return; }
		WifiCfgInit(&cfg, (const uint8_t *)ssid, (uint8_t)strlen(ssid), pmk, 1);
		memset(pmk, 0, sizeof(pmk));
		err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
		if (err == noErr) {
			err = FSMakeFSSpec(v, d, "\pos9lives-wifi.cfg", &spec);
			if (err == fnfErr) err = FSpCreate(&spec, 'OS9L', 'pref', smSystemScript);
		}
		if (err == noErr) err = FSpOpenDF(&spec, fsWrPerm, &ref);
		if (err == noErr) {
			(void)SetEOF(ref, 0);
			err = FSWrite(ref, &len, &cfg);
			FSClose(ref);
			(void)FlushVol(NULL, v);
		}
		memset(&cfg, 0, sizeof(cfg));
		if (err != noErr) failed("could not write os9lives-wifi.cfg", err);
		else say("saved \"%s\" for WiFi Autojoin\n", ssid);
	} else if (strncmp(c, "http ", 5) == 0) {
		doHttp(c + 5);
	} else if (strncmp(c, "tcpsend ", 8) == 0) {
		doTcpSend(c + 8);
	} else if (strncmp(c, "serial ", 7) == 0) {
		doSerial(c + 7);
	} else if (strncmp(c, "otdhcp", 6) == 0 && (c[6] == 0 || c[6] == ' ')) {
		doOtDhcp(c[6] == ' ' ? c + 7 : wifiPort());     /* otdhcp [PORT], e.g. btpan */
	} else if (strcmp(c, "dhcp") == 0) {
		err = driverCall(0, kBcmCtlDhcpProbe, NULL);
		if (err != noErr) failed("the driver refused (is the link up?)", err);
		else say("DISCOVER sent; the reply shows in stats\n");
	} else if (strcmp(c, "trace") == 0) {
		err = driverCall(0, kBcmCtlTrace, NULL);
		if (err != noErr) failed("the driver refused", err);
		else say("latency trace written to the driver log; see log\n");
	} else if (strcmp(c, "stats") == 0) {
		err = driverCall(0, kBcmCtlStats, NULL);
		if (err != noErr) failed("the driver refused", err);
		else say("counters written to the driver log; see log\n");
	} else if (strcmp(c, "power info") == 0) {
		powerInfo();
	} else if (strncmp(c, "power quit ", 11) == 0 && strlen(c) == 15) {
		/* ask one application (by signature) to quit; it is back at restart */
		OSType sig = ((OSType)(UInt8)c[11] << 24) | ((OSType)(UInt8)c[12] << 16) | ((OSType)(UInt8)c[13] << 8) | (UInt8)c[14];
		ProcessSerialNumber psn = { 0, kNoProcess };
		ProcessInfoRec info; Str255 name; int found = 0;
		while (GetNextProcess(&psn) == noErr) {
			memset(&info, 0, sizeof(info)); info.processInfoLength = sizeof(info); info.processName = name;
			if (GetProcessInformation(&psn, &info) != noErr || info.processSignature != sig) continue;
			{
				AEDesc target; AppleEvent ev, reply; OSErr e = -1;
				if (AECreateDesc(typeProcessSerialNumber, (Ptr)&psn, sizeof(psn), &target) == noErr) {
					if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &target, kAutoGenerateReturnID, kAnyTransactionID, &ev) == noErr) {
						e = AESend(&ev, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
						AEDisposeDesc(&ev);
					}
					AEDisposeDesc(&target);
				}
				say("asked %.*s to quit (%d)\n", name[0], (char *)name + 1, e);
			}
			found = 1; break;
		}
		if (!found) say("no process with signature %.4s\n", c + 11);
	} else if (strcmp(c, "power stay on") == 0 || strcmp(c, "power stay off") == 0) {
		gStayAwake = c[12] == 'n';
		say("harness %s\n", gStayAwake ? "keeps the Mac awake"
		    : "no longer keeps the Mac awake: Energy Saver's idle sleep can happen");
	} else if (strncmp(c, "power timer ", 12) == 0) {
		powerTimer(c + 12);
	} else if (strncmp(c, "power sleep-wake ", 17) == 0) {
		powerSleepWake(atol(c + 17));
	} else if (strncmp(c, "power cpup ", 11) == 0) {
		char *e;
		UInt32 sel = strtoul(c + 11, &e, 0);
		powerCpup(sel, strtoul(e, NULL, 0));
	} else if (strcmp(c, "power plug") == 0) {
		powerPlugFlags();
	} else if (strncmp(c, "power fcr5", 10) == 0) {
		powerFcr5(c[10] ? c + 11 : "");
	} else if (strncmp(c, "sndvol", 6) == 0) {
		/* The old global sound level (0-7, low memory SdVolume): show, or set. */
		short v = -1;
		v = (short)(LMGetSdVolume() & 7);
		if (c[6] == ' ' && c[7] >= '0' && c[7] <= '7') { LMSetSdVolume((UInt8)((LMGetSdVolume() & ~7) | (c[7] - '0'))); say("sound level was %d, now %c\n", v, c[7]); }
		else say("sound level %d\n", v);
	} else if (strncmp(c, "sdevplay", 8) == 0) {
		/* A stereo tone (660 Hz left, 1320 Hz right) through the Bluetooth
		 * sound output ('sdev' 'o9bt'), not the default output; "sdevplay N hs"
		 * through the headset's earpiece ('o9hs'). */
		ComponentDescription cd;
		Component comp;
		long secs = atol(c + 8), i, frames;
		memset(&cd, 0, sizeof(cd));
		cd.componentType = 'sdev'; cd.componentSubType = strstr(c, " hs") ? 'o9hs' : 'o9bt';
		if (secs <= 0 || secs > 10) secs = 3;
		frames = secs * 44100;
		if ((comp = FindNextComponent(NULL, &cd)) == NULL) say("no Bluetooth sound output registered\n");
		else {
			ExtSoundHeaderPtr h = (ExtSoundHeaderPtr)NewPtrClear(sizeof(ExtSoundHeader) + frames * 4);
			SndChannelPtr ch = NULL;
			OSErr e;
			if (!h) { say("no memory for %ld s\n", secs); return; }
			h->numChannels = 2; h->sampleRate = rate44khz; h->encode = extSH;
			h->numFrames = (unsigned long)frames; h->sampleSize = 16; h->baseFrequency = kMiddleC;
			{       /* sines by rotation: no maths library here */
				double s1 = 0, c1 = 1, s2 = 0, c2 = 1, t;
				const double a1s = 0.0938955458544, a1c = 0.9955820541114, a2s = 0.1869614408273, a2c = 0.9823672529374;   /* 660, 1320 Hz */
				for (i = 0; i < frames; i++) {
					short *f = (short *)h->sampleArea + 2 * i;
					f[0] = (short)(12000.0 * s1);
					f[1] = (short)(12000.0 * s2);
					t = s1 * a1c + c1 * a1s; c1 = c1 * a1c - s1 * a1s; s1 = t;
					t = s2 * a2c + c2 * a2s; c2 = c2 * a2c - s2 * a2s; s2 = t;
				}
			}
			e = SndNewChannel(&ch, kUseOptionalOutputDevice, (long)comp, NULL);
			if (e) say("SndNewChannel on Bluetooth Audio: %d\n", e);
			else {
				SndCommand cmd;
				unsigned long t0 = TickCount();
				long dv = -1;
				(void)GetDefaultOutputVolume(&dv);
				say("default output volume %08lx\n", dv);
				if (strstr(c, "loud")) (void)SetDefaultOutputVolume(0x01000100);   /* for this sound; put back after */
				cmd.cmd = volumeCmd; cmd.param1 = 0; cmd.param2 = 0x01000100;
				(void)SndDoImmediate(ch, &cmd);
				cmd.cmd = bufferCmd; cmd.param1 = 0; cmd.param2 = (long)h;
				e = SndDoCommand(ch, &cmd, false);
				(void)SndDisposeChannel(ch, false);          /* waits for the sound to end */
				if (strstr(c, "loud")) (void)SetDefaultOutputVolume(dv);
				say("played %ld s through %s: %d, took %lu ticks\n", secs, cd.componentSubType == 'o9hs' ? "the earpiece" : "Bluetooth Audio", e, TickCount() - t0);
			}
			DisposePtr((Ptr)h);
		}
	} else if (strncmp(c, "sdevinfo ", 9) == 0 && strlen(c) >= 18) {
		/* "sdevinfo SUBT SEL [list]": GetSoundOutputInfo on the output with
		 * that subtype; the first 16 bytes back, and with "list" the
		 * SoundInfoList's handle (count, size, bytes). */
		ComponentDescription cd;
		Component k;
		unsigned char buf[64];
		OSType sel;
		OSErr e;
		char t[200];
		int i, n;
		memset(&cd, 0, sizeof(cd)); cd.componentType = 'sdev';
		memcpy(&cd.componentSubType, c + 9, 4); memcpy(&sel, c + 14, 4);
		if ((k = FindNextComponent(NULL, &cd)) == NULL) { say("no such output\n"); return; }
		typedef OSErr (*InfoFn)(Component, OSType, void *);
		InfoFn info;
		memset(buf, 0, sizeof(buf));
		if ((e = symbolFrom("SoundLib", "GetSoundOutputInfo", (Ptr *)&info)) == noErr) e = info(k, sel, buf);
		n = sprintf(t, "'%.4s' '%.4s': %d:", c + 9, c + 14, e);
		for (i = 0; i < 16; i++) n += sprintf(t + n, " %02x", buf[i]);
		strcat(t, "\n"); say(t);
		if (e == noErr && strstr(c + 18, "list")) {
			Handle h = *(Handle *)(buf + 2);
			long sz = h ? GetHandleSize(h) : -1;
			n = sprintf(t, "count %d, handle %08lx size %ld:", *(short *)buf, (unsigned long)h, sz);
			for (i = 0; h && i < sz && i < 40; i++) n += sprintf(t + n, " %02x", (unsigned char)(*h)[i]);
			strcat(t, "\n"); say(t);
		}
	} else if (strcmp(c, "sdevlist") == 0) {
		/* The sound output devices, and the default one (SoundLib's
		 * GetDefaultSoundOutput, as the Sound control panel asks). */
		typedef OSErr (*GetFn)(Component *);
		ComponentDescription cd, info;
		Component k = NULL, def = NULL;
		GetFn get;
		Handle nm = NewHandle(0);
		char t[160];
		OSErr e = symbolFrom("SoundLib", "GetDefaultSoundOutput", (Ptr *)&get);
		if (e == noErr) e = get(&def);
		sprintf(t, "default output %08lx (%d)\n", (unsigned long)def, e); say(t);
		memset(&cd, 0, sizeof(cd)); cd.componentType = 'sdev';
		while ((k = FindNextComponent(k, &cd)) != NULL) {
			memset(&info, 0, sizeof(info));
			(void)GetComponentInfo(k, &info, nm, NULL, NULL);
			sprintf(t, "%08lx '%.4s' '%.4s' flags %08lx %.*s%s\n", (unsigned long)k, (char *)&info.componentSubType,
			        (char *)&info.componentManufacturer, (unsigned long)info.componentFlags,
			        nm && GetHandleSize(nm) ? (int)(unsigned char)**nm : 0, nm && GetHandleSize(nm) ? *nm + 1 : "", k == def ? "  (default)" : "");
			say(t);
		}
		if (nm) DisposeHandle(nm);
	} else if (strncmp(c, "sdevfile ", 9) == 0) {
		sdevFile(c + 9);
	} else if (strncmp(c, "record ", 7) == 0) {
		doRecord(c + 7);
	} else if (strcmp(c, "keys") == 0) {
		gKeyRec[gKeyRecLen < sizeof(gKeyRec) ? gKeyRecLen : sizeof(gKeyRec) - 1] = 0;
		say("keys since last asked (%u bytes): %s\n", gKeyRecLen, gKeyRec);
		gKeyRecLen = 0;
	} else if (strcmp(c, "display off") == 0 || strcmp(c, "display on") == 0) {
		OSErr err = displayPower(c[9] == 'n');
		displaySetSticky(c[9] != 'n');
		gDispQuietSince = TickCount();
		if (err != noErr) failed("cscSetPowerState", err);
		else say(gDisplayOff ? "display off: back on at any mouse or key, and off again after a minute with nobody\n"
		                       "at the Mac (also after a restart or wake) until \"display on\"\n" : "display on, and it stays on\n");
	} else if (strncmp(c, "power autosleep ", 16) == 0) {
		/* AutoSleepControl(true|false): lowers or raises the count of
		 * requests that keep the Mac from sleeping when idle. */
		typedef void (*AscFn)(Boolean);
		typedef Boolean (*DisFn)(void);
		AscFn asc; DisFn dis;
		char t[80];
		if (symbolFrom("PowerMgrLib", "AutoSleepControl", (Ptr *)&asc) != noErr ||
		    symbolFrom("PowerMgrLib", "IsAutoSlpControlDisabled", (Ptr *)&dis) != noErr) {
			failed("PowerMgrLib calls not found", 0); return;
		}
		asc(strcmp(c + 16, "on") == 0);
		sprintf(t, "auto sleep now %s\n", dis() ? "disabled" : "enabled");
		say(t);
	} else if (strncmp(c, "power idle", 10) == 0) {
		/* "power idle": the Power Manager's idle sleep timeout (15 s units,
		 * 0 = never); "power idle N" sets it. */
		typedef UInt8 (*GetFn)(void);
		typedef void (*SetFn)(UInt8);
		typedef Boolean (*DisFn)(void);
		GetFn get; SetFn set; DisFn dis;
		char t[120];
		UInt8 before;
		if (symbolFrom("PowerMgrLib", "GetSleepTimeout", (Ptr *)&get) != noErr ||
		    symbolFrom("PowerMgrLib", "SetSleepTimeout", (Ptr *)&set) != noErr ||
		    symbolFrom("PowerMgrLib", "IsAutoSlpControlDisabled", (Ptr *)&dis) != noErr) {
			failed("PowerMgrLib calls not found", 0); return;
		}
		before = get();
		if (c[10] == ' ') {
			set((UInt8)atoi(c + 11));
			sprintf(t, "sleep timeout was %u (x15 s), now %u; auto sleep %s\n", before,
			        get(), dis() ? "disabled" : "enabled");
		} else
			sprintf(t, "sleep timeout %u (x15 s); auto sleep %s\n", before,
			        dis() ? "disabled" : "enabled");
		say(t);
	} else if (strncmp(c, "poke ", 5) == 0) {
		/* "poke ADDR HEX": one 32-bit word into Mac memory (a driver's
		 * switch, by the address its log gives); prints old and new. */
		char *e, t[100];
		UInt32 addr = strtoul(c + 5, &e, 16), v = strtoul(e, NULL, 16), old;
		if ((addr & 3) || !okPtr(addr)) { failed("poke: not a mapped, aligned address", (long)addr); return; }
		old = *(volatile UInt32 *)addr;
		*(volatile UInt32 *)addr = v;
		sprintf(t, "poke %08lx: %08lx -> %08lx\n", (unsigned long)addr, (unsigned long)old,
		        (unsigned long)*(volatile UInt32 *)addr);
		say(t);
	} else if (strncmp(c, "power pmu ", 10) == 0) {
		powerPmu(c + 10);
	} else if (strncmp(c, "power pmu8f ", 12) == 0) {
		/* PMU power-events command 0x8F with the given bytes (sub-command
		 * first: 0 get power-up, 3 get wake-up, 4 set, 5 clear); prints the
		 * reply. Needs 'power fcr5' first, for the plugin's PMU entry. */
		static PmuCmd cmd;
		static UInt8 sb[8], rb[16];
		char *q = c + 12, *e, t[200];
		int k = 0, i;
		OSStatus r;
		if (!gPmuIo) { failed("run 'power fcr5' first", 0); return; }
		while (k < 8) { unsigned long v = strtoul(q, &e, 16); if (e == q) break; sb[k++] = (UInt8)v; q = e; }
		memset(rb, 0xEE, sizeof(rb));
		cmd.cmd = 0x8F; cmd.len = (short)k; cmd.send = sb; cmd.recv = rb;
		r = gPmuIo(&cmd);
		sprintf(t, "pmu 8f: result %ld, len now %d, reply", (long)r, (int)cmd.len);
		for (i = 0; i < 8; i++) sprintf(t + strlen(t), " %02x", rb[i]);
		strcat(t, "\n");
		say(t);
	} else if (strncmp(c, "power vbl", 9) == 0) {
		/* The main screen driver's VBL interrupt: "power vbl" reads it,
		 * "power vbl on" enables it (cscSetInterrupt). */
		GDHandle gd = GetMainDevice();
		CntrlParam pb;
		VDFlagRecord f;
		char t[120];
		OSErr e1, e2 = 0;
		memset(&pb, 0, sizeof(pb));
		memset(&f, 0, sizeof(f));
		pb.ioCRefNum = (*gd)->gdRefNum;
		pb.csCode = cscGetInterrupt;
		*(void **)pb.csParam = &f;
		e1 = PBStatusSync((ParmBlkPtr)&pb);
		sprintf(t, "display driver %d: interrupts %s (status %d)", (int)(*gd)->gdRefNum,
		        f.csMode ? "disabled" : "enabled", (int)e1);
		if (strcmp(c + 9, " on") == 0) {
			memset(&f, 0, sizeof(f));
			pb.csCode = cscSetInterrupt;
			*(void **)pb.csParam = &f;
			e2 = PBControlSync((ParmBlkPtr)&pb);
			sprintf(t + strlen(t), "; enable: %d", (int)e2);
		}
		strcat(t, "\n");
		say(t);
	} else if (strncmp(c, "power find ", 11) == 0) {
		powerFind(c + 11);
	} else if (strncmp(c, "power poke ", 11) == 0) {
		powerPoke(c + 11);
	} else if (strncmp(c, "power mpic", 10) == 0) {
		powerMpic(c[10] == ' ' ? c + 11 : "");
	} else if (strncmp(c, "power watchdog ", 15) == 0) {
		powerWatchdog(c + 15);
	} else if (strncmp(c, "power mask ", 11) == 0) {
		powerMask(c + 11);
	} else if (strncmp(c, "power send ", 11) == 0) {
		powerSend(c + 11);
	} else if (strncmp(c, "power skip ", 11) == 0) {
		powerSkip(c + 11);
	} else if (strcmp(c, "power intrepid") == 0) {
		powerIntrepid();
	} else if (strcmp(c, "power pci") == 0) {
		powerPci();
	} else if (strcmp(c, "power slots") == 0) {
		powerSlots();
	} else if (strcmp(c, "power ask") == 0) {
		powerAsk();
	} else if (strcmp(c, "power handlers") == 0) {
		powerHandlers();
	} else if (strcmp(c, "power watch") == 0) {
		powerWatch();
	} else if (strcmp(c, "power sleep") == 0 || strcmp(c, "power wake") == 0) {
		/* What the Power Manager's sleep and wake calls do, without a sleep. */
		UInt32 sleep = c[6] == 's';
		err = driverCall(0, kBcmCtlPower, &sleep);
		if (err != noErr) failed("the driver refused", err);
		else say(sleep ? "the card is asleep; see log\n" : "the card is awake; see log\n");
	} else if (strcmp(c, "disconnect") == 0) {
		err = driverCall(0, kBcmCtlDisconnect, NULL);
		if (err != noErr) failed("disconnect failed", err);
		else say("disconnected\n");
	} else {
		failed("unknown wifi command", 0);
	}
}

/* ------------------------------------------------------------ start-up --- */

static const unsigned char kFlag[] = "\pos9lives-start";

/* The flag says which stage is running. It is on disk and flushed before the
 * stage begins and deleted when it returns, so finding it at launch means the
 * Mac went down inside that stage. */
static OSErr flagSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = prefsFolder(&v, &d);
	if (err != noErr) return err;
	return FSMakeFSSpec(v, d, kFlag, spec);
}

static OSErr writeFlag(const char *stage) {
	FSSpec spec;
	short ref;
	long n = (long)strlen(stage);
	OSErr err = flagSpec(&spec);

	if (err == fnfErr) err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
	if (err == noErr) err = FSpOpenDF(&spec, fsRdWrPerm, &ref);
	if (err != noErr) return err;
	err = SetEOF(ref, 0);
	if (err == noErr) err = FSWrite(ref, &n, stage);
	{
		OSErr cerr = FSClose(ref);
		if (err == noErr) err = cerr;
	}
	if (err == noErr) err = FlushVol(NULL, spec.vRefNum);
	return err;
}

static void clearFlag(void) {
	FSSpec spec;
	if (flagSpec(&spec) == noErr && FSpDelete(&spec) == noErr)
		(void)FlushVol(NULL, spec.vRefNum);
}

static void readFlag(void) {
	FSSpec spec;
	short ref;
	long n = sizeof(gDied) - 1;

	if (flagSpec(&spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr)
		return;
	(void)FSRead(ref, &n, gDied);
	FSClose(ref);
	gDied[n >= 0 && n < (long)sizeof(gDied) ? n : 0] = 0;
	if (gDied[0] == 0) strcpy(gDied, "?");
	startLogReadTail();
	note("the last start DIED during stage %s", gDied);
}

/* Lines sent while a stage runs. The driver calls streamLines after each line
 * it writes, in this program's own context at task level -- see bcmctl.h for
 * why nothing else can run then -- and it sends what is new on the main
 * endpoint, to whoever asked for the stage. */
static InetAddress  gStreamTo;
static int          gStreamEnet;
static T8022Address gStreamHw;
static uint32_t     gStreamSeq, gStreamIdx, gStreamLines, gStreamLen;
static RingReader   gStreamRr;
static uint8_t      gStreamPkt[kHarnessMaxPacket];

#define kStreamText (kHarnessChunk - 4)

static const unsigned char kStartLog[] = "\pos9lives-start.log";
static short   gStartLog;
static Boolean gStartLogOpen;
static unsigned long gStartLogBytes;

static OSErr startLogSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = prefsFolder(&v, &d);
	if (err != noErr) return err;
	return FSMakeFSSpec(v, d, kStartLog, spec);
}

/* A copy of every streamed line on disk, flushed as it is written, so that
 * after a hang the last lines are there to read at the next boot. */
static void startLogOpen(void) {
	FSSpec spec;
	OSErr err = startLogSpec(&spec);
	if (err == fnfErr) err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
	if (err == noErr) err = FSpOpenDF(&spec, fsRdWrPerm, &gStartLog);
	if (err != noErr) return;
	(void)SetEOF(gStartLog, 0);
	gStartLogOpen = true;
	gStartLogBytes = 0;
}

static void startLogClose(void) {
	if (gStartLogOpen) FSClose(gStartLog);
	gStartLogOpen = false;
}

static void startLogReadTail(void) {
	FSSpec spec;
	short ref;
	long eof = 0, n;

	if (startLogSpec(&spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr)
		return;
	(void)GetEOF(ref, &eof);
	n = eof < (long)sizeof(gDiedTail) - 1 ? eof : (long)sizeof(gDiedTail) - 1;
	if (SetFPos(ref, fsFromStart, eof - n) == noErr &&
	    FSRead(ref, &n, gDiedTail) == noErr)
		gDiedTail[n] = 0;
	else
		gDiedTail[0] = 0;
	FSClose(ref);
}

static void streamSend(void) {

	if (gStartLogOpen) {
		long n = (long)gStreamLen;
		if (FSWrite(gStartLog, &n, gStreamPkt + 16) == noErr)
			gStartLogBytes += (unsigned long)n;
	}

	HarnPut32(gStreamPkt, kHarnLogLines);
	HarnPut32(gStreamPkt + 4, gStreamSeq);
	HarnPut32(gStreamPkt + 8, gStreamLen + 4);
	HarnPut32(gStreamPkt + 12, gStreamIdx++);
	sendTo(gStreamEnet, &gStreamTo, &gStreamHw, gStreamPkt, 16 + gStreamLen);
	gStreamLen = 0;
}

static void streamLine(void *ctx, const char *line, uint32_t n) {
	(void)ctx;
	if (n > kStreamText - 1) n = kStreamText - 1;
	if (gStreamLen + n + 1 > kStreamText) streamSend();
	memcpy(gStreamPkt + 16 + gStreamLen, line, n);
	gStreamPkt[16 + gStreamLen + n] = '\n';
	gStreamLen += n + 1;
	gStreamLines++;
}

static void streamLines(void *ctx) {
	(void)ctx;
	(void)RingReaderDrain(&gStreamRr, streamLine, NULL);
	if (gStreamLen > 0) {
		streamSend();
		if (gStartLogOpen) (void)FlushVol(NULL, 0);
	}
}

/* Every stage after the last one done, up to `last`, stopping at a failure. */
static void doStart(const uint8_t *p, uint32_t n, uint32_t seq) {
	BcmStsStage sg;
	BcmCtlStartReq req;
	BcmStartEntry *entry;
	LogRing *ring;
	unsigned last, st;
	Boolean streaming;
	OSErr err = noErr;

	last = n > 0 ? p[0] : kBcmStageCount;
	if (last < 1 || last > kBcmStageCount) { failed("no such stage", 0); return; }
	if (!openDriver()) { failed("the driver is not loaded", 0); return; }
	memset(&sg, 0, sizeof(sg));
	if (driverCall(1, kBcmStsGetStage, &sg) != noErr) {
		failed("this driver cannot be started in stages; is it current?", 0);
		return;
	}
	if (sg.failed) {
		failed("a stage has already failed; restart the Mac to try again", 0);
		return;
	}
	if (sg.done >= last) {
		say("already started through %s\n", stageName(sg.done));
		return;
	}

	ring = findRing();
	streaming = ring != NULL;
	if (ring != NULL) {
		RingReaderInit(&gStreamRr, ring);
		gStreamRr.readSeq = ring->writeSeq;    /* only what is new */
	}
	gStreamTo = gFrom;
	gStreamEnet = gFromEnet;
	gStreamHw = gFromHw;
	gStreamSeq = seq;
	gStreamIdx = gStreamLines = gStreamLen = 0;
	gDied[0] = 0;
	gDiedTail[0] = 0;
	if (streaming) startLogOpen();

	for (st = sg.done + 1u; st <= last; st++) {
		err = writeFlag(stageName(st));
		if (err != noErr) { failed("cannot write the start flag", err); break; }
		note("starting: stage %s", stageName(st));
		/* Directly if the driver offers it, so that it can call back with
		 * each line; see bcmctl.h. Looked up each time: the driver may have
		 * been replaced. */
		entry = (BcmStartEntry *)findProp(kBcmStartProperty);
		if (entry != NULL && entry->magic == kBcmStartMagic) {
			err = (OSErr)entry->runStage((uint8_t)st,
			                             streaming ? streamLines : NULL, NULL);
		} else {
			streaming = false;
			req.stage = (uint8_t)st;
			err = driverCall(0, kBcmCtlStart, &req);
		}
		clearFlag();
		if (err != noErr) break;
	}

	startLogClose();

	/* Whatever was written after the last call back. */
	if (ring != NULL && RingReaderValid(&gStreamRr)) {
		RingReaderDrain(&gStreamRr, logLine, NULL);
		RingReaderFlush(&gStreamRr, logLine, NULL);
	}
	if (st > last) {
		snprintf(gLastStart, sizeof(gLastStart), "through %s", stageName(last));
		say("started through %s\n", stageName(last));
	} else if (err != noErr && gStatus != kHarnErr) {
		snprintf(gLastStart, sizeof(gLastStart), "stage %s failed (%d)",
		         stageName(st), (int)err);
		failed(gLastStart, 0);
	}
	say("%lu lines were sent while it ran, and %lu bytes saved to disk%s\n",
	    (unsigned long)gStreamLines, gStartLogBytes,
	    streaming ? "" : " (this driver cannot send them; is it current?)");
	note("start: %s", gLastStart);
}

/* -------------------------------------------------------------- remove --- */

static Boolean isThisProgram(const FSSpec *spec) {
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	FSSpec me;

	memset(&info, 0, sizeof(info));
	info.processInfoLength = sizeof(info);
	info.processAppSpec = &me;
	if (GetCurrentProcess(&psn) != noErr ||
	    GetProcessInformation(&psn, &info) != noErr) return true;  /* be safe */
	return me.vRefNum == spec->vRefNum && me.parID == spec->parID &&
	       EqualString(me.name, spec->name, false, true);
}

static void doRemove(const uint8_t *p, uint32_t n) {
	FSSpec spec;
	Str63 name;
	short v; long d;
	const char *folder;
	char msg[64];
	OSErr err;

	if (n < 2 || n - 1 > 31 || memchr("ESYMC", p[0], 5) == NULL ||
	    memchr(p + 1, ':', n - 1) != NULL) {
		failed("bad request", 0);
		return;
	}
	name[0] = (unsigned char)(n - 1);
	memcpy(name + 1, p + 1, n - 1);

	err = targetFolder(p[0], &v, &d, &folder);
	if (err == noErr) err = FSMakeFSSpec(v, d, name, &spec);
	if (err != noErr) {
		snprintf(msg, sizeof(msg), "no such file in %s", folder);
		failed(msg, err);
		return;
	}
	if (isThisProgram(&spec)) {
		failed("refusing to remove the harness itself: nothing could reach the"
		       " Mac afterwards", 0);
		return;
	}
	err = FSpDelete(&spec);
	if (err == noErr) {
		say("removed \"%.*s\"\n", (int)name[0], (const char *)name + 1);
	} else {
		err = setAside(&spec);
		if (err != noErr) { failed("cannot remove it", err); return; }
		say("\"%.*s\" was in use, so it was moved to Preferences, to be deleted"
		    " at the next launch. Anything already loaded stays loaded until"
		    " the Mac restarts.\n", (int)name[0], (const char *)name + 1);
	}
	(void)FlushVol(NULL, v);
	note("removed %.*s", (int)name[0], (const char *)name + 1);
}

/* A folder's contents, from a path on the startup disk ("System Folder:
 * Extensions"): type, creator, both fork sizes and the name, a line each. */
static void doList(const uint8_t *p, uint32_t n) {
	Str255 path, name;
	CInfoPBRec pb;
	short v; long d, dir;
	short i;
	OSErr err;

	if (n > 250) { failed("bad request", 0); return; }
	if (n == 1 && p[0] == '/') {          /* 'list /': the mounted volumes */
		HParamBlockRec vp;
		for (i = 1; ; i++) {
			memset(&vp, 0, sizeof(vp));
			name[0] = 0;
			vp.volumeParam.ioNamePtr = name;
			vp.volumeParam.ioVolIndex = i;
			if (PBHGetVInfoSync(&vp) != noErr) break;
			say("volume \"%.*s\" (vRefNum %d, drive %d, signature %04x)\n", name[0],
			    (const char *)name + 1, (int)vp.volumeParam.ioVRefNum,
			    (int)vp.volumeParam.ioVDrvInfo, (unsigned)vp.volumeParam.ioVSigWord);
		}
		return;
	}
	/* First as a full path from a volume ("Music:Installers"), then from the
	 * startup disk's root ("System Folder:Extensions"). */
	err = nsvErr;
	if (n > 0) {
		memcpy(path + 1, p, n);
		path[0] = (unsigned char)n;
		if (memchr(p, ':', n) == NULL) path[++path[0]] = ':';
		{
			FSSpec spec;     /* which volume: a full-path lookup doesn't say */
			err = FSMakeFSSpec(0, 0, path, &spec);
			if (err == noErr) {
				v = spec.vRefNum;
				memset(&pb, 0, sizeof(pb));
				pb.dirInfo.ioNamePtr = spec.name;
				pb.dirInfo.ioVRefNum = spec.vRefNum;
				pb.dirInfo.ioDrDirID = spec.parID;
				err = PBGetCatInfoSync(&pb);
			}
		}
	}
	if (err == nsvErr || err == bdNamErr) {
		path[0] = (unsigned char)(n + 1);
		path[1] = ':';
		memcpy(path + 2, p, n);
		err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &v, &d);
		if (err != noErr) { failed("no startup disk", err); return; }
		memset(&pb, 0, sizeof(pb));
		pb.dirInfo.ioNamePtr = path;
		pb.dirInfo.ioVRefNum = v;
		pb.dirInfo.ioDrDirID = fsRtDirID;
		err = n ? PBGetCatInfoSync(&pb) : noErr;
	}
	if (err != noErr || (n && !(pb.dirInfo.ioFlAttrib & ioDirMask))) {
		failed("no such folder", err ? err : dirNFErr);
		return;
	}
	dir = n ? pb.dirInfo.ioDrDirID : fsRtDirID;
	for (i = 1; ; i++) {
		memset(&pb, 0, sizeof(pb));
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = v;
		pb.hFileInfo.ioDirID = dir;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) break;
		if (pb.hFileInfo.ioFlAttrib & ioDirMask)
			say("folder                         %.*s\n", (int)name[0], (const char *)name + 1);
		else {
			OSType t = pb.hFileInfo.ioFlFndrInfo.fdType, c = pb.hFileInfo.ioFlFndrInfo.fdCreator;
			say("%c%c%c%c %c%c%c%c %9ld %9ld  %.*s\n",
			    (char)(t >> 24), (char)(t >> 16), (char)(t >> 8), (char)t,
			    (char)(c >> 24), (char)(c >> 16), (char)(c >> 8), (char)c,
			    pb.hFileInfo.ioFlLgLen, pb.hFileInfo.ioFlRLgLen,
			    (int)name[0], (const char *)name + 1);
		}
	}
	say("%d items\n", i - 1);
}

/* Move a file between Extensions and "Extensions (Disabled)", or Control
 * Panels and "Control Panels (Disabled)", as Extensions Manager does. 'DSBL'
 * moves it out, 'ENBL' back. Takes effect at the next restart. */
static void doDisable(const uint8_t *p, uint32_t n, int enable) {
	static const unsigned char kExtOff[] = "\pExtensions (Disabled)";
	static const unsigned char kCdevOff[] = "\pControl Panels (Disabled)";
	/* "Control Strip Modules (Disabled)" is one over HFS's 31: an existing
	 * folder starting "Control Strip Modules " is used, or this one made. */
	static unsigned char kStripOff[32] = "\pControl Strip Modules (Disabled";
	const unsigned char *offName;
	FSSpec spec, to;
	Str63 name;
	CInfoPBRec pb;
	short v, sv; long d, sd, off;
	const char *folder;
	OSErr err;

	if (n < 2 || n - 1 > 31 || (p[0] != 'E' && p[0] != 'C' && p[0] != 'T') ||
	    memchr(p + 1, ':', n - 1) != NULL) {
		failed("bad request", 0);
		return;
	}
	name[0] = (unsigned char)(n - 1);
	memcpy(name + 1, p + 1, n - 1);
	offName = p[0] == 'E' ? kExtOff : p[0] == 'C' ? kCdevOff : kStripOff;

	err = targetFolder(p[0], &v, &d, &folder);
	if (err == noErr)
		err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &sv, &sd);
	if (err != noErr) { failed("no such folder", err); return; }
	if (p[0] == 'T') {
		static const char kPre[] = "Control Strip Modules ";
		Str63 fn;
		short i;
		for (i = 1; i < 500; i++) {
			memset(&pb, 0, sizeof(pb));
			pb.dirInfo.ioNamePtr = fn;
			pb.dirInfo.ioVRefNum = sv;
			pb.dirInfo.ioDrDirID = sd;
			pb.dirInfo.ioFDirIndex = i;
			if (PBGetCatInfoSync(&pb) != noErr) break;
			if ((pb.dirInfo.ioFlAttrib & ioDirMask) && fn[0] >= sizeof(kPre) - 1 &&
			    memcmp(fn + 1, kPre, sizeof(kPre) - 1) == 0) {
				memcpy(kStripOff, fn, fn[0] + 1);
				break;
			}
		}
	}
	memset(&pb, 0, sizeof(pb));
	pb.dirInfo.ioNamePtr = (StringPtr)offName;
	pb.dirInfo.ioVRefNum = sv;
	pb.dirInfo.ioDrDirID = sd;
	err = PBGetCatInfoSync(&pb);
	if (err == noErr) off = pb.dirInfo.ioDrDirID;
	else if (err == fnfErr) err = DirCreate(sv, sd, offName, &off);
	if (err != noErr) { failed("cannot make the disabled folder", err); return; }

	err = enable ? FSMakeFSSpec(sv, off, name, &spec) : FSMakeFSSpec(v, d, name, &spec);
	if (err != noErr) { failed("no such file there", err); return; }
	if (isThisProgram(&spec)) { failed("refusing to move the harness itself", 0); return; }
	err = FSMakeFSSpec(sv, enable ? d : off, "\p", &to);
	if (err == noErr) err = FSpCatMove(&spec, &to);
	if (err != noErr) { failed("cannot move it", err); return; }
	(void)FlushVol(NULL, v);
	say("moved \"%.*s\" %s %.*s; it takes effect at the next restart\n",
	    (int)name[0], (const char *)name + 1, enable ? "back from" : "to",
	    (int)offName[0], (const char *)offName + 1);
	note("%s %.*s", enable ? "enabled" : "disabled", (int)name[0], (const char *)name + 1);
}

/* Move a file or folder, named by its full path ("Music:Installers:x.img"),
 * to the Trash of its own volume. Nothing is lost until the Trash is emptied. */
static void doTrash(const uint8_t *p, uint32_t n) {
	Str255 path;
	FSSpec spec, to;
	short tv; long td;
	char msg[80];
	int k;
	OSErr err;

	if (n < 3 || n > 250 || memchr(p, ':', n) == NULL || p[0] == ':') {
		failed("give a full path, starting with the volume's name", 0);
		return;
	}
	path[0] = (unsigned char)n;
	memcpy(path + 1, p, n);
	if (path[n] == ':') path[0]--;                /* a folder: drop the last ':' */
	err = FSMakeFSSpec(0, 0, path, &spec);
	if (err != noErr) { failed("no such file", err); return; }
	if (isThisProgram(&spec)) { failed("refusing to trash the harness itself", 0); return; }
	err = FindFolder(spec.vRefNum, kTrashFolderType, kCreateFolder, &tv, &td);
	if (err == noErr) err = FSMakeFSSpec(tv, td, "\p", &to);
	if (err != noErr) { failed("cannot find that volume's Trash", err); return; }
	err = FSpCatMove(&spec, &to);
	for (k = 2; err == dupFNErr && k < 100; k++) {   /* same name already in the Trash */
		Str63 nn;
		int len = spec.name[0] > 27 ? 27 : spec.name[0];
		memcpy(nn + 1, spec.name + 1, len);
		len += sprintf((char *)nn + 1 + len, " %d", k);
		nn[0] = (unsigned char)len;
		if (FSpRename(&spec, nn) == noErr) {
			memcpy(spec.name, nn, (size_t)nn[0] + 1);
			err = FSpCatMove(&spec, &to);
		}
	}
	if (err != noErr) { failed("cannot move it to the Trash", err); return; }
	(void)FlushVol(NULL, spec.vRefNum);
	snprintf(msg, sizeof(msg), "%.*s", (int)spec.name[0], (const char *)spec.name + 1);
	say("moved \"%s\" to the Trash\n", msg);
	note("trashed %s", msg);
}

/* Parameter RAM through the system's own traps: _ReadXPRam / _WriteXPRam take
 * A0 = buffer, D0 = count << 16 | address. Calling the trap's code straight
 * from PowerPC (CallOSTrapUniversalProc) returned noErr but left the buffer
 * untouched on the mini: the trap dispatcher, which these traps rely on, was
 * skipped. So run a tiny 68k routine that executes the trap instruction itself.
 * Byte 8 is the speaker volume the startup chime is played at. */
enum {
	kXPRamProcInfo = kCStackBased | RESULT_SIZE(SIZE_CODE(2)) |
	                 STACK_ROUTINE_PARAMETER(1, SIZE_CODE(4)) |
	                 STACK_ROUTINE_PARAMETER(2, SIZE_CODE(4))
};

static OSErr xpram(int write, uint8_t addr, uint16_t count, uint8_t *buf) {
	static UniversalProcPtr upp[2];
	if (upp[write] == NULL) {
		const uint16_t code[8] = {
			0x206F, 0x0004,           /* move.l 4(sp),a0   buffer           */
			0x202F, 0x0008,           /* move.l 8(sp),d0   count<<16 | addr */
			(uint16_t)(write ? 0xA052 : 0xA051), /* _WriteXPRam / _ReadXPRam */
			0x4E75, 0x4E71, 0x4E71    /* rts, nop, nop                       */
		};
		Ptr m = NewPtrSys(sizeof(code));
		if (m == NULL) return memFullErr;
		BlockMove(code, m, sizeof(code));
		(void)FlushCodeCacheRange(m, sizeof(code));
		upp[write] = NewRoutineDescriptor((ProcPtr)m, kXPRamProcInfo, kM68kISA);
		if (upp[write] == NULL) return memFullErr;
	}
	return (OSErr)CallUniversalProc(upp[write], kXPRamProcInfo, buf,
	                                ((UInt32)count << 16) | addr);
}

/* 'XPRM': 'R' addr count -> hex dump; 'W' addr bytes... -> written, read back. */
static void doXPRam(const uint8_t *p, uint32_t n) {
	uint8_t buf[256];
	uint32_t i, cnt;
	OSErr err;

	memset(buf, 0, sizeof(buf));
	if (n >= 3 && p[0] == 'R') {
		cnt = p[2] ? p[2] : 256;
		if (p[1] + cnt > 256) cnt = 256 - p[1];
		err = xpram(0, p[1], (uint16_t)cnt, buf);
		if (err != noErr) { failed("reading PRAM failed", err); return; }
		for (i = 0; i < cnt; i++)
			say("%02x%s", buf[i], (i + 1) % 16 == 0 || i + 1 == cnt ? "\n" : " ");
		return;
	}
	if (n >= 3 && p[0] == 'W' && p[1] + (n - 2) <= 256) {
		cnt = n - 2;
		memcpy(buf, p + 2, cnt);
		err = xpram(1, p[1], (uint16_t)cnt, buf);
		if (err == noErr) err = xpram(0, p[1], (uint16_t)cnt, buf);
		if (err != noErr) { failed("writing PRAM failed", err); return; }
		if (memcmp(buf, p + 2, cnt) != 0) { failed("PRAM did not keep what was written", 0); return; }
		say("wrote %lu byte(s) at 0x%02x, read back the same\n", (unsigned long)cnt, p[1]);
		note("PRAM 0x%02x written", p[1]);
		return;
	}
	failed("bad request", 0);
}

/* 'NREG': a Name Registry entry's properties (name, size, value as text or
 * hex) and its children's names. Read only. "Devices:device-tree:options" is
 * Open Firmware's settings as Mac OS sees them. */
static void doRegistry(const uint8_t *p, uint32_t n) {
	char path[256];
	RegEntryID e, child;
	RegPropertyIter pit;
	RegEntryIter it;
	RegPropertyNameBuf pname;
	Boolean done = false;
	static uint8_t val[512];
	int props = 0, kids = 0;
	OSStatus err;

	if (n == 0 || n > 255) { failed("give a path, e.g. Devices:device-tree:options", 0); return; }
	memcpy(path, p, n); path[n] = 0;
	/* "find TEXT": every entry whose path contains TEXT (case as given). */
	if (strncmp(path, "find ", 5) == 0) {
		RegEntryID x;
		RegEntryIterationOp op = kRegIterDescendants;     /* then kRegIterContinue */
		int hits = 0, seen = 0;
		if (RegistryEntryIterateCreate(&it) != noErr) { failed("iterate", 0); return; }
		done = false;
		while (RegistryEntryIterate(&it, op, &x, &done) == noErr && !done && seen < 20000) {
			static char full[1024];
			op = kRegIterContinue;
			seen++;
			if (RegistryCStrEntryToPath(&x, full, sizeof(full)) == noErr && strstr(full, path + 5)) {
				say("%s\n", full);
				hits++;
			}
			RegistryEntryIDDispose(&x);
			if (hits >= 200) break;
		}
		RegistryEntryIterateDispose(&it);
		say("%d of %d entries match\n", hits, seen);
		return;
	}
	/* "PATH#N": the Nth entry with exactly that path (names can repeat:
	 * the mini has three "pci"). */
	if (strchr(path, '#')) {
		char *h = strchr(path, '#');
		int want = atoi(h + 1), seen = 0;
		RegEntryID x;
		RegEntryIterationOp op = kRegIterDescendants;
		*h = 0;
		err = -1;
		if (RegistryEntryIterateCreate(&it) != noErr) { failed("iterate", 0); return; }
		done = false;
		while (RegistryEntryIterate(&it, op, &x, &done) == noErr && !done) {
			static char full[1024];
			op = kRegIterContinue;
			if (RegistryCStrEntryToPath(&x, full, sizeof(full)) == noErr && strcmp(full, path) == 0 &&
			    ++seen == want) { e = x; err = noErr; break; }
			RegistryEntryIDDispose(&x);
		}
		RegistryEntryIterateDispose(&it);
		done = false;
	} else
		err = RegistryCStrEntryLookup(NULL, path, &e);
	if (err != noErr) { failed("no such entry", err); return; }

	if (RegistryPropertyIterateCreate(&e, &pit) == noErr) {
		while (RegistryPropertyIterate(&pit, pname, &done) == noErr && !done) {
			RegPropertyValueSize size = 0, k;
			int text = 1;
			(void)RegistryPropertyGetSize(&e, pname, &size);
			k = size > sizeof(val) ? sizeof(val) : size;
			if (k && RegistryPropertyGet(&e, pname, val, &k) != noErr) k = 0;
			for (RegPropertyValueSize i = 0; i < k; i++)
				if ((val[i] < 0x20 || val[i] > 0x7e) && !(val[i] == 0 && i == k - 1)) text = 0;
			say("%-28s %4lu  ", pname, (unsigned long)size);
			if (k && text) say("\"%.*s\"", (int)(val[k - 1] ? k : k - 1), (const char *)val);
			else for (RegPropertyValueSize i = 0; i < k && i < 48; i++) say("%02x", val[i]);
			say("%s\n", !text && k > 48 ? "..." : "");
			props++;
		}
		RegistryPropertyIterateDispose(&pit);
	}
	if (RegistryEntryIterateCreate(&it) == noErr) {
		done = false;
		if (RegistryEntryIterateSet(&it, &e) == noErr) {
			RegEntryIterationOp op = kRegIterChildren;
			while (RegistryEntryIterate(&it, op, &child, &done) == noErr && !done) {
				RegCStrEntryName name[kRegCStrMaxEntryNameLength + 1];
				RegEntryID parent;
				Boolean dummy;
				OSStatus ne;
				op = kRegIterContinue;
				ne = RegistryCStrEntryToName(&child, &parent, name, &dummy);
				if (ne == noErr) { say("child: %s\n", name); RegistryEntryIDDispose(&parent); }
				else say("child: (name error %ld)\n", (long)ne);
				RegistryEntryIDDispose(&child);
				kids++;
			}
		}
		RegistryEntryIterateDispose(&it);
	}
	RegistryEntryIDDispose(&e);
	say("%d properties, %d children\n", props, kids);
}

/* 'BDEV': set Open Firmware's boot-device, as the Startup Disk control panel
 * does, through the options entry of the Name Registry. Only this one setting,
 * and only to a value that looks like a device path. Answers what it reads
 * back. Empty payload: just read it. */
/* The startup disk as the Startup Disk control panel sets it: StartLib's
 * SetSelectedStartupDevice with the volume's drive number. Setting the Name
 * Registry's boot-device alone does not last: at restart Mac OS writes
 * boot-device from StartLib's selection. NewWorld machines only. */
typedef OSErr   (*SetSelFn)(UInt16);
typedef OSErr   (*GetSelFn)(UInt16 *);
typedef Boolean (*SelectableFn)(UInt16);

static void sayStartupSelection(GetSelFn get) {
	UInt16 drv = 0;
	HParamBlockRec pb;
	Str255 name;
	short i;
	OSErr err = get(&drv);
	if (err != noErr) { say("selected startup device: error %d\n", (int)err); return; }
	for (i = 1; ; i++) {
		memset(&pb, 0, sizeof(pb));
		name[0] = 0;
		pb.volumeParam.ioNamePtr = name;
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb) != noErr) break;
		if ((UInt16)pb.volumeParam.ioVDrvInfo == drv) {
			say("selected startup disk: \"%.*s\" (drive %u)\n", name[0], (const char *)name + 1, (unsigned)drv);
			return;
		}
	}
	say("selected startup device: drive %u\n", (unsigned)drv);
}

static void doBootDevice(const uint8_t *p, uint32_t n);

static void doStartupDisk(const uint8_t *p, uint32_t n) {
	SetSelFn set; GetSelFn get; SelectableFn ok;
	HParamBlockRec pb;
	Str255 want, name;
	short i;
	OSErr err;

	if (symbolFrom("StartLib", "SetSelectedStartupDevice", (Ptr *)&set) != noErr ||
	    symbolFrom("StartLib", "GetSelectedStartupDevice", (Ptr *)&get) != noErr ||
	    symbolFrom("StartLib", "IsDriveSelectable", (Ptr *)&ok) != noErr) {
		failed("no StartLib (not a NewWorld Mac?)", 0); return;
	}
	if (n == 0) { sayStartupSelection(get); return; }
	if (n > 27) { failed("volume name too long", 0); return; }
	want[0] = (unsigned char)n; memcpy(want + 1, p, n);
	for (i = 1; ; i++) {
		memset(&pb, 0, sizeof(pb));
		name[0] = 0;
		pb.volumeParam.ioNamePtr = name;
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb) != noErr) { failed("no mounted volume by that name", 0); return; }
		if (EqualString(name, want, false, true)) break;
	}
	if (!ok((UInt16)pb.volumeParam.ioVDrvInfo)) { failed("that volume's drive cannot be a startup disk", 0); return; }
	err = set((UInt16)pb.volumeParam.ioVDrvInfo);
	if (err != noErr) { failed("SetSelectedStartupDevice failed", err); return; }
	note("startup disk set to %.*s", want[0], (const char *)want + 1);
	sayStartupSelection(get);
	doBootDevice(NULL, 0);             /* and what the Name Registry now says */
}

static void doBootDevice(const uint8_t *p, uint32_t n) {
	RegEntryID e;
	char val[128];
	RegPropertyValueSize size = sizeof(val) - 1;
	OSStatus err;

	/* No colon: a volume name, set the way Startup Disk does. */
	if (n > 0 && memchr(p, ':', n) == NULL) { doStartupDisk(p, n); return; }

	err = RegistryCStrEntryLookup(NULL, "Devices:device-tree:options", &e);
	if (err != noErr) { failed("no options entry", err); return; }
	if (n > 0) {
		if (n > 100 || memchr(p, ':', n) == NULL || memchr(p, 0, n) != NULL) {
			RegistryEntryIDDispose(&e);
			failed("that does not look like a device path", 0);
			return;
		}
		memcpy(val, p, n); val[n] = 0;
		err = RegistryPropertySet(&e, "boot-device", val, n + 1);
		if (err != noErr) { RegistryEntryIDDispose(&e); failed("setting boot-device failed", err); return; }
		note("boot-device set to %s", val);
	}
	memset(val, 0, sizeof(val));
	err = RegistryPropertyGet(&e, "boot-device", val, &size);
	RegistryEntryIDDispose(&e);
	if (err != noErr) { failed("reading boot-device failed", err); return; }
	say("boot-device = %s\n", val);
}

/* 'NVRD': raw bytes of the NVRAM flash (Open Firmware's settings and Mac OS's
 * parameter RAM): two 8 KB banks. Physically at 0xFFF04000; Mac OS's own
 * NVRAM plugin reaches them at logical 0xFF004000, the boot flash's mapping
 * (0xFFF04000 itself shows the ROM image in RAM). offset (4) [address (4),
 * which must be one of those two] -> total size (4), then the bytes. */
#define kNvramSize 0x4000UL

static void doNvramRead(const uint8_t *p, uint32_t n) {
	uint32_t off, count, i, base = 0xFF004000UL;
	volatile const uint8_t *b;
	if (n < 4) { failed("bad request", 0); return; }
	off = HarnGet32(p);
	if (n >= 8) base = HarnGet32(p + 4);
	if (base != 0xFF004000UL && base != 0xFFF04000UL) { failed("not an NVRAM address", 0); return; }
	b = (volatile const uint8_t *)base;
	if (off > kNvramSize) off = kNvramSize;
	count = kNvramSize - off;
	if (count > kHarnessFetchMax) count = kHarnessFetchMax;
	for (i = 0; i < count; i++) gText[4 + i] = (char)b[off + i];
	HarnPut32((uint8_t *)gText, kNvramSize);
	gTextLen = 4 + count;
}

/* 'NVWR': write one 8 KB bank of the NVRAM flash, the way Linux does on these
 * machines (arch/powerpc/platforms/powermac/nvram.c, the AMD routines -- the
 * chip is "amd-0137"; Mac OS's own plugin only speaks the Sharp/Intel
 * commands, which is why nothing Mac OS saves there sticks). The new bank comes
 * from the staging file. It must carry a valid header checksum and Adler-32
 * and the generation after the active bank's; it goes into the OTHER bank, so
 * the active one -- what Open Firmware boots from -- is never touched, and a
 * failure leaves Open Firmware on it. Payload: 'C' checks only, 'W' writes. */
#define kNvBank 0x2000UL
static volatile uint8_t *const kNvFlash = (volatile uint8_t *)0xFF004000UL;
static uint8_t gNvNew[0x2000];

static uint8_t nvHeaderSum(const uint8_t *h) {
	unsigned sum = h[0], i;
	for (i = 2; i < 16; i++) sum += h[i];
	while (sum > 0xFF) sum = (sum & 0xFF) + (sum >> 8);
	return (uint8_t)sum;
}
static uint32_t nvAdler(const volatile uint8_t *b) {
	uint32_t low = 1, high = 0, i;
	for (i = 0x14; i < kNvBank; i++) { low += b[i]; high += low; if ((i & 0x3FF) == 0) { low %= 65521UL; high %= 65521UL; } }
	return ((high % 65521UL) << 16) | (low % 65521UL);
}
static int nvValid(const volatile uint8_t *b, uint32_t *gen) {
	uint8_t h[24]; int i;
	for (i = 0; i < 24; i++) h[i] = b[i];
	if (h[0] != 0x5A || memcmp(h + 4, "nvram", 6) != 0) return 0;
	if (h[1] != nvHeaderSum(h)) return 0;
	if (HarnGet32(h + 16) != nvAdler(b)) return 0;
	*gen = HarnGet32(h + 20);
	return 1;
}
static uint32_t timebase(void) { uint32_t t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
static void nvDelay(void) { uint32_t t = timebase(); while (timebase() - t < 200) ; }
static void nvOut(volatile uint8_t *a, uint8_t v) { *a = v; __asm__ volatile("eieio; sync"); nvDelay(); }
static int nvWait(volatile uint8_t *base) {      /* DQ6 stops toggling when done */
	uint32_t n;
	for (n = 0; n < 1000000UL; n++) {
		uint8_t a = *base, b;
		__asm__ volatile("eieio");
		b = *base;
		__asm__ volatile("eieio");
		if (a == b) return 1;
	}
	return 0;
}

/* 'NVID': ask the flash chip what it is, changing nothing: AMD autoselect
 * (manufacturer and device codes) and the CFI query (its sector layout), each
 * followed by a reset back to reading. */
static void doNvramId(void) {
	volatile uint8_t *base = kNvFlash;
	uint8_t id[8], cfi[0x80];
	int i;

	nvOut(base + 0x555, 0xAA); nvOut(base + 0x2AA, 0x55); nvOut(base + 0x555, 0x90);
	for (i = 0; i < 8; i++) id[i] = base[i];
	nvOut(base, 0xF0);
	nvOut(base + 0x55, 0x98);
	for (i = 0; i < 0x80; i++) cfi[i] = base[i];
	nvOut(base, 0xF0);
	nvOut(base + 0xAA, 0x98);                    /* a x16 part in byte mode */
	say("autoselect:");
	for (i = 0; i < 8; i++) say(" %02x", id[i]);
	say("\nCFI at 0x55:");
	for (i = 0; i < 0x80; i++) say("%s%02x", (i & 15) ? " " : "\n  ", cfi[i]);
	for (i = 0; i < 0x80; i++) cfi[i] = base[i];
	nvOut(base, 0xF0);
	say("\nCFI at 0xAA:");
	for (i = 0; i < 0x80; i++) say("%s%02x", (i & 15) ? " " : "\n  ", cfi[i]);
	say("\nafter reset, bank 0 starts:");
	for (i = 0; i < 8; i++) say(" %02x", base[i]);
	say("\n");
}

static void doNvramWrite(const uint8_t *p, uint32_t n) {
	FSSpec spec; short ref; long count = sizeof(gNvNew), size = 0;
	uint32_t g0 = 0, g1 = 0, gNew = 0, i;
	int v0, v1, target;
	volatile uint8_t *base;
	OSErr err;

	if (n < 1 || (p[0] != 'C' && p[0] != 'W')) { failed("say C (check) or W (write)", 0); return; }
	closeFile();
	err = stagingSpec(&spec);
	if (err == noErr) err = FSpOpenDF(&spec, fsRdPerm, &ref);
	if (err != noErr) { failed("nothing has been sent", err); return; }
	err = GetEOF(ref, &size);
	if (err == noErr && size != (long)sizeof(gNvNew)) err = paramErr;
	if (err == noErr) err = FSRead(ref, &count, gNvNew);
	FSClose(ref);
	if (err != noErr) { failed("the staging file is not one 8 KB bank", err); return; }

	v0 = nvValid(kNvFlash, &g0);
	v1 = nvValid(kNvFlash + kNvBank, &g1);
	say("bank 0: %s, generation %lu\nbank 1: %s, generation %lu\n",
	    v0 ? "valid" : "INVALID", (unsigned long)g0, v1 ? "valid" : "INVALID", (unsigned long)g1);
	if (!v0 && !v1) { failed("neither bank is valid; not touching anything", 0); return; }
	target = (v0 && v1) ? (g0 > g1 ? 1 : 0) : (v0 ? 1 : 0);   /* the older or the broken one */
	if (!nvValid(gNvNew, &gNew)) { failed("the new bank's checksums are wrong", 0); return; }
	if (gNew != (target ? g0 : g1) + 1) { failed("the new bank's generation must be the active one's plus one", (long)gNew); return; }
	say("new bank: valid, generation %lu; it goes into bank %d\n", (unsigned long)gNew, target);
	if (p[0] == 'C') { say("checked only; nothing written\n"); return; }

	base = kNvFlash + (uint32_t)target * kNvBank;
	nvOut(base + 0x555, 0xAA); nvOut(base + 0x2AA, 0x55);    /* sector erase */
	nvOut(base + 0x555, 0x80); nvOut(base + 0x555, 0xAA);
	nvOut(base + 0x2AA, 0x55); nvOut(base, 0x30);
	if (!nvWait(base)) say("erase: timed out\n");
	nvOut(base, 0xF0);
	for (i = 0; i < kNvBank; i++) if (base[i] != 0xFF) break;
	if (i < kNvBank) { failed("the erase did not take; the active bank is untouched", (long)i); return; }
	for (i = 0; i < kNvBank; i++) {
		if (gNvNew[i] == 0xFF) continue;                    /* erased already */
		nvOut(base + 0x555, 0xAA); nvOut(base + 0x2AA, 0x55);
		nvOut(base + 0x555, 0xA0);
		base[i] = gNvNew[i]; __asm__ volatile("eieio; sync");
		if (!nvWait(base)) { say("write timed out at %lu\n", (unsigned long)i); break; }
	}
	nvOut(base, 0xF0);
	for (i = 0; i < kNvBank; i++) if (base[i] != gNvNew[i]) break;
	if (i < kNvBank) { failed("the new bank does not read back right; Open Firmware keeps the old one", (long)i); return; }
	say("bank %d written and read back: generation %lu is now the active one\n", target, (unsigned long)gNew);
	note("NVRAM bank %d written", target);
}

/* 'PEEK': logical memory, read only, as GETF answers: offset (4), address (4),
 * length (4, at most 64 KB). The caller must know the range is mapped: a
 * fault here takes the Mac down. */
static void doPeek(const uint8_t *p, uint32_t n) {
	uint32_t off, addr, len, count, i;
	if (n < 12) { failed("bad request", 0); return; }
	off = HarnGet32(p); addr = HarnGet32(p + 4); len = HarnGet32(p + 8);
	if (len > 65536) len = 65536;
	if (off > len) off = len;
	count = len - off;
	if (count > kHarnessFetchMax) count = kHarnessFetchMax;
	for (i = 0; i < count; i++) gText[4 + i] = ((volatile const char *)addr)[off + i];
	HarnPut32((uint8_t *)gText, len);
	gTextLen = 4 + count;
}

/* 'GPOK': bytes into the block a Gestalt selector points at (a program's
 * published control block): selector (4), offset (4, under 4 KB), bytes. */
static void doGPoke(const uint8_t *p, uint32_t n) {
	long v;
	uint32_t sel, off, i;
	OSErr err;
	if (n < 9) { failed("bad request", 0); return; }
	sel = HarnGet32(p); off = HarnGet32(p + 4);
	if ((err = Gestalt((OSType)sel, &v)) != noErr || v == 0) { failed("no such Gestalt block", err); return; }
	if (off + (n - 8) > 4096) { failed("past the first 4 KB of the block", 0); return; }
	for (i = 0; i < n - 8; i++) ((volatile uint8_t *)v)[off + i] = p[8 + i];
	say("wrote %lu bytes at %08lx + %lu\n", (unsigned long)(n - 8), (unsigned long)v, (unsigned long)off);
}

/* 'NVFX': Mac OS's own NVRAM saves, made to stick (src/common/nvfix.c).
 * 'C' checks and answers the AMD routine's bytes; 'W' also patches. */
static void doNvramFix(const uint8_t *p, uint32_t n) {
	char msg[200];
	const uint8_t *code; uint32_t len;
	OSStatus err;
	if (n < 1 || (p[0] != 'C' && p[0] != 'W')) { failed("say C (check) or W (patch)", 0); return; }
	err = NvFixApply(p[0] == 'W', msg, sizeof(msg));
	if (err != noErr) { failed(msg, err); return; }
	say("%s\n", msg);
	if (p[0] == 'C' && NvFixCode(&code, &len) == noErr && gTextLen + len < sizeof(gText)) {
		memcpy(gText + gTextLen, code, len);
		gTextLen += len;
	}
}

/* 'LNCH': launch an application by full path; answers the error. */
static void doLaunch(const uint8_t *p, uint32_t n) {
	Str255 path;
	FSSpec spec;
	LaunchParamBlockRec lp;
	OSErr err;
	if (n == 0 || n > 255) { failed("bad path", 0); return; }
	path[0] = (unsigned char)n; memcpy(path + 1, p, n);
	err = FSMakeFSSpec(0, 0, path, &spec);
	if (err != noErr) { failed("no such file", err); return; }
	memset(&lp, 0, sizeof(lp));
	lp.launchBlockID = extendedBlock;
	lp.launchEPBLength = extendedBlockLen;
	lp.launchControlFlags = launchContinue | launchNoFileFlags | launchDontSwitch;
	lp.launchAppSpec = &spec;
	err = LaunchApplication(&lp);
	if (err != noErr) { failed("launch failed", err); return; }
	say("launched\n");
}

/* 'PSLS': the running processes: type, creator, partition, name. */
static void doProcesses(void) {
	ProcessSerialNumber psn = { 0, kNoProcess };
	ProcessInfoRec info;
	Str255 name;
	int count = 0;
	while (GetNextProcess(&psn) == noErr) {
		memset(&info, 0, sizeof(info));
		info.processInfoLength = sizeof(info);
		info.processName = name;
		if (GetProcessInformation(&psn, &info) != noErr) continue;
		say("%.4s %.4s %7ld  %.*s\n", (char *)&info.processType, (char *)&info.processSignature,
		    (long)info.processSize, name[0], (char *)name + 1);
		count++;
	}
	say("%d processes\n", count);
}

/* 'NRGP': one Name Registry property, raw, as GETF answers: offset (4), then
 * "entry path" NUL "property name". Read only. */
static void doRegProp(const uint8_t *p, uint32_t n) {
	char path[256], *prop;
	RegEntryID e;
	RegPropertyValueSize size = 0;
	static uint8_t value[16384];
	uint32_t off, count;
	OSStatus err;

	if (n < 7 || n - 4 > sizeof(path) - 1) { failed("bad request", 0); return; }
	off = HarnGet32(p);
	memcpy(path, p + 4, n - 4); path[n - 4] = 0;
	prop = path + strlen(path) + 1;
	if (prop >= path + (n - 4)) { failed("no property name", 0); return; }
	err = RegistryCStrEntryLookup(NULL, path, &e);
	if (err != noErr) { failed("no such entry", err); return; }
	err = RegistryPropertyGetSize(&e, prop, &size);
	if (err == noErr && size > sizeof(value)) err = paramErr;
	if (err == noErr) err = RegistryPropertyGet(&e, prop, value, &size);
	RegistryEntryIDDispose(&e);
	if (err != noErr) { failed("cannot read that property", err); return; }
	if (off > size) off = size;
	count = size - off;
	if (count > kHarnessFetchMax) count = kHarnessFetchMax;
	memcpy(gText + 4, value + off, count);
	HarnPut32((uint8_t *)gText, size);
	gTextLen = 4 + count;
}

/* --------------------------------------------------------------- fetch --- */

/* Any file on the startup disk, data fork only, a piece at a time: crash logs,
 * the saved start log, whatever is wanted back. The answer is binary, which
 * answer() does not mind. */
/* A Gestalt value, and optionally the bytes it points at: how other
 * extensions publish their state (Mini Sound Enabler's 'MmAf', for one).
 * Only addresses inside RAM are read, so a value that isn't a pointer
 * gets a refusal rather than a bus error. */
static void doGestalt(const uint8_t *p, uint32_t n) {
	uint32_t sel, want, i;
	long v = 0;
	OSErr err;
	const uint8_t *at;

	if (n < 8) { failed("bad request", 0); return; }
	sel = HarnGet32(p); want = HarnGet32(p + 4);
	err = Gestalt((OSType)sel, &v);
	if (err != noErr) { failed("Gestalt", err); return; }
	say("gestalt %c%c%c%c = 0x%08lx\n", (int)(sel >> 24), (int)(sel >> 16 & 0xFF),
	    (int)(sel >> 8 & 0xFF), (int)(sel & 0xFF), (unsigned long)v);
	if (want == 0) return;
	if (want > 1024) want = 1024;
	at = (const uint8_t *)v;
	if ((unsigned long)v < 0x3000 ||
	    (unsigned long)v + want > (unsigned long)LMGetMemTop()) {
		say("not dumped: 0x%08lx is not inside RAM\n", (unsigned long)v);
		return;
	}
	for (i = 0; i < want; i++)
		say("%s%02x%s", i % 16 == 0 ? "  " : "", at[i],
		    i % 16 == 15 || i + 1 == want ? "\n" : " ");
}

static void doFetch(const uint8_t *p, uint32_t n) {
	Str255 path;
	FSSpec spec;
	short v, ref;
	long d, eof = 0, count = 0;
	uint32_t off;
	OSErr err;

	int rsrc = 0;

	if (n < 5 || n - 4 > 250) { failed("bad request", 0); return; }
	off = HarnGet32(p);
	/* "rsrc PATH": the resource fork instead of the data fork. */
	if (n - 4 > 5 && memcmp(p + 4, "rsrc ", 5) == 0) { rsrc = 1; p += 5; n -= 5; }
	path[0] = (unsigned char)(n - 4 + 1);
	path[1] = ':';                        /* relative to the root directory */
	memcpy(path + 2, p + 4, n - 4);

	err = FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, fsRtDirID, path, &spec);
	if (err != noErr) { failed("no such file", err); return; }
	err = rsrc ? FSpOpenRF(&spec, fsRdPerm, &ref) : FSpOpenDF(&spec, fsRdPerm, &ref);
	if (err != noErr) { failed("cannot open it", err); return; }
	err = GetEOF(ref, &eof);
	if (err == noErr && off < (uint32_t)eof) {
		count = eof - (long)off;
		if (count > kHarnessFetchMax) count = kHarnessFetchMax;
		err = SetFPos(ref, fsFromStart, (long)off);
		if (err == noErr) err = FSRead(ref, &count, gText + 4);
		if (err == eofErr) err = noErr;
	}
	FSClose(ref);
	if (err != noErr) { failed("cannot read it", err); return; }
	HarnPut32((uint8_t *)gText, (uint32_t)eof);
	gTextLen = 4 + (uint32_t)count;
	note("sent %lu bytes of a file", (unsigned long)count);
}

/* ------------------------------------------------------------ loopback --- */

/* Four frames down through DLPI and back. Needs the emulator's loopback build;
 * the address has to be a T8022Address -- Open Transport refuses anything else
 * with -3150 before the driver hears of it. */
/* A DHCP DISCOVER through the Open Transport module ("bcmwl"), the way TCP/IP
 * would send it, and the router's OFFER back through the same endpoint. It
 * proves the OT path on the card with TCP/IP left on Ethernet. The link must
 * be up (harnessctl connect). */
/* "http A.B.C.D[:PORT] /path [secs]": GET over TCP/IP (whatever port TCP/IP
 * is on -- WiFi on the mini), count the body, report the speed. "tcpsend
 * A.B.C.D:PORT KB [secs]": the other direction, KB of zeros to a sink.
 * Non-blocking with a deadline, so a stalled link cannot hang the harness. */
static int parseHostPort(const char **pp, InetHost *host, InetPort *port) {
	unsigned a, b, c, d, pt = 80;
	int n = 0;
	if (sscanf(*pp, "%u.%u.%u.%u%n", &a, &b, &c, &d, &n) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
		return 0;
	*pp += n;
	if (**pp == ':') { int m = 0; if (sscanf(*pp + 1, "%u%n", &pt, &m) != 1) return 0; *pp += 1 + m; }
	while (**pp == ' ') (*pp)++;
	*host = ((UInt32)a << 24) | ((UInt32)b << 16) | ((UInt32)c << 8) | d;
	*port = (InetPort)pt;
	return 1;
}

/* Ask for a socket buffer size (XTI_RCVBUF/XTI_SNDBUF); returns what OT
 * settled on, 0 if it refused. Before connecting: the window is offered in
 * the SYN. */
static unsigned long setBuf(EndpointRef ep, OTXTIName name, unsigned long bytes) {
	UInt8 buf[kOTFourByteOptionSize];
	TOption *o = (TOption *)buf;
	TOptMgmt req, ret;
	o->len = kOTFourByteOptionSize; o->level = XTI_GENERIC; o->name = name;
	o->status = 0; o->value[0] = bytes;
	req.opt.buf = buf; req.opt.len = sizeof(buf); req.opt.maxlen = sizeof(buf); req.flags = T_NEGOTIATE;
	ret.opt.buf = buf; ret.opt.len = 0; ret.opt.maxlen = sizeof(buf); ret.flags = 0;
	if (OTOptionManagement(ep, &req, &ret) != noErr) return 0;
	return o->value[0];
}

static unsigned long gTcpBuf;   /* 0: OT's default */

static EndpointRef tcpConnect(InetHost host, InetPort port, unsigned long deadline) {
	OSStatus err;
	EndpointRef ep;
	InetAddress a;
	TCall call;
	EventRecord ev;
	InetInterfaceInfo info;
	/* Without an address yet, OTBind waits for TCP/IP's DHCP, and a
	 * synchronous wait in an app stops every program on the Mac (with the
	 * Bluetooth port, the one that would bring the link up: 2026-12-17). */
	if (OTInetGetInterfaceInfo(&info, kDefaultInetInterface) != noErr || info.fAddress == 0) {
		failed("TCP/IP has no address yet", kOTNoAddressErr); return NULL;
	}
	ep = OTOpenEndpoint(OTCreateConfiguration(kTCPName), 0, NULL, &err);
	if (err != noErr) { failed("cannot open a TCP endpoint", err); return NULL; }
	if ((err = OTBind(ep, NULL, NULL)) != noErr) { OTCloseProvider(ep); failed("bind", err); return NULL; }
	if (gTcpBuf) {
		unsigned long r = setBuf(ep, XTI_RCVBUF, gTcpBuf), w = setBuf(ep, XTI_SNDBUF, gTcpBuf);
		say("buffers asked %lu: receive %lu, send %lu\n", gTcpBuf, r, w);
	}
	OTSetNonBlocking(ep);
	OTInitInetAddress(&a, port, host);
	OTMemzero(&call, sizeof(call));
	call.addr.buf = (UInt8 *)&a;
	call.addr.len = sizeof(a);
	err = OTConnect(ep, &call, NULL);
	while (err == kOTNoDataErr && (long)(TickCount() - deadline) < 0) {
		OTResult look = OTLook(ep);
		if (look == T_CONNECT) { err = OTRcvConnect(ep, NULL); break; }
		if (look == T_DISCONNECT) { (void)OTRcvDisconnect(ep, NULL); err = kOTLookErr; break; }
		(void)WaitNextEvent(0, &ev, 1, NULL);
	}
	if (err != noErr) {
		OTCloseProvider(ep);
		failed(err == kOTNoDataErr ? "connect timed out" : "connect refused", err);
		return NULL;
	}
	return ep;
}

static void sayRate(const char *what, unsigned long bytes, unsigned long ticks) {
	unsigned long ms = ticks * 1000 / 60, kbps = ms ? (bytes * 8 / ms) : 0;
	say("%s %lu bytes in %lu.%02lu s: %lu.%03lu Mbit/s, %lu KB/s\n", what, bytes,
	    ms / 1000, (ms % 1000) / 10, kbps / 1000, kbps % 1000, ms ? bytes / ms * 1000 / 1024 : 0);
}

static void doHttp(const char *args) {
	InetHost host; InetPort port;
	const char *p = args;
	char path[200], req[300];
	unsigned long secs = 30, start, end, got = 0, body = 0, hdrEnd = 0;
	static char buf[8192];
	char head[512]; unsigned long headLen = 0;
	EndpointRef ep;
	OTFlags fl;
	EventRecord ev;
	int done = 0;
	gTcpBuf = 0;
	if (!parseHostPort(&p, &host, &port) || sscanf(p, "%199s %lu %lu", path, &secs, &gTcpBuf) < 1) {
		failed("usage: http A.B.C.D[:PORT] /path [secs]", paramErr); return;
	}
	end = TickCount() + secs * 60;
	if ((ep = tcpConnect(host, port, TickCount() + 10 * 60)) == NULL) return;
	sprintf(req, "GET %s HTTP/1.0\r\nHost: os9\r\nUser-Agent: os9lives-harness\r\n\r\n", path);
	(void)OTSnd(ep, req, strlen(req), 0);
	start = TickCount();
	while (!done && (long)(TickCount() - end) < 0) {
		OTResult n = OTRcv(ep, buf, sizeof(buf), &fl);
		if (n > 0) {
			got += (unsigned long)n;
			if (!hdrEnd) {
				unsigned long i, take = (unsigned long)n < sizeof(head) - headLen ? (unsigned long)n : sizeof(head) - 1 - headLen;
				memcpy(head + headLen, buf, take); headLen += take; head[headLen] = 0;
				for (i = 3; i < headLen; i++)
					if (head[i - 3] == '\r' && head[i - 2] == '\n' && head[i - 1] == '\r' && head[i] == '\n') {
						hdrEnd = i + 1; break;
					}
			}
			continue;
		}
		if (n == kOTNoDataErr) { (void)WaitNextEvent(0, &ev, 0, NULL); continue; }
		if (n == kOTLookErr) {
			OTResult look = OTLook(ep);
			if (look == T_ORDREL) { (void)OTRcvOrderlyDisconnect(ep); done = 1; break; }
			if (look == T_DISCONNECT) { (void)OTRcvDisconnect(ep, NULL); done = 2; break; }
			if (look == T_GODATA || look == T_GOEXDATA) continue;
		}
		say("receive error %ld\n", (long)n); done = 3; break;
	}
	end = TickCount();
	OTCloseProvider(ep);
	body = got > hdrEnd ? got - hdrEnd : 0;
	{ char *e = strchr(head, '\r'); if (e) *e = 0; }
	say("status: %s\n", headLen ? head : "(nothing)");
	sayRate(done == 1 ? "complete:" : done == 0 ? "stopped at the time limit:" : "CUT OFF:", body, end - start);
}

static void doTcpSend(const char *args) {
	InetHost host; InetPort port;
	const char *p = args;
	unsigned long kb = 1024, secs = 30, start, end, sent = 0, total;
	static char buf[8192];
	EndpointRef ep;
	EventRecord ev;
	if (!parseHostPort(&p, &host, &port) || port == 80) {
		failed("usage: tcpsend A.B.C.D:PORT KB [secs]", paramErr); return;
	}
	unsigned long scanAt = 0;   /* seconds in: start a driver scan mid-transfer */
	int scanned = 0;
	gTcpBuf = 0;
	(void)sscanf(p, "%lu %lu %lu %lu", &kb, &secs, &gTcpBuf, &scanAt);
	total = kb * 1024;
	memset(buf, 0, sizeof(buf));
	end = TickCount() + secs * 60;
	if ((ep = tcpConnect(host, port, TickCount() + 10 * 60)) == NULL) return;
	start = TickCount();
	while (sent < total && (long)(TickCount() - end) < 0) {
		unsigned long want = total - sent > sizeof(buf) ? sizeof(buf) : total - sent;
		if (scanAt && !scanned && TickCount() - start >= scanAt * 60) {
			BcmCtlScanReq req;
			memset(&req, 0, sizeof(req));
			say("scan started mid-transfer: %d\n", (int)driverCall(0, kBcmCtlScan, &req));
			scanned = 1;
		}
		OTResult n = OTSnd(ep, buf, want, 0);
		if (n > 0) { sent += (unsigned long)n; continue; }
		if (n == kOTFlowErr || n == kOTNoDataErr) { (void)WaitNextEvent(0, &ev, 0, NULL); continue; }
		if (n == kOTLookErr) {
			OTResult look = OTLook(ep);
			if (look == T_GODATA) continue;
			if (look == T_DISCONNECT) (void)OTRcvDisconnect(ep, NULL);
		}
		say("send error %ld (look %ld)\n", (long)n, (long)OTLook(ep)); break;
	}
	/* Queued is not delivered: wait for the peer to take it all, by closing
	 * in order and waiting for its close. */
	(void)OTSndOrderlyDisconnect(ep);
	{
		unsigned long until = TickCount() + 20 * 60;
		while ((long)(TickCount() - until) < 0) {
			OTResult look = OTLook(ep);
			if (look == T_ORDREL) { (void)OTRcvOrderlyDisconnect(ep); break; }
			if (look == T_DISCONNECT) { (void)OTRcvDisconnect(ep, NULL); break; }
			if (look == T_DATA) { OTFlags fl; (void)OTRcv(ep, buf, sizeof(buf), &fl); continue; }
			(void)WaitNextEvent(0, &ev, 1, NULL);
		}
	}
	end = TickCount();
	OTCloseProvider(ep);
	sayRate(sent == total ? "sent:" : "STOPPED:", sent, end - start);
}

static void doOtDhcp(const char *port) {
	EndpointRef ep;
	OSStatus err;
	T8022Address a, me, from;
	TBind b, ret;
	TUnitData ud;
	OTFlags flags;
	static UInt8 frame[kBcmDhcpDiscoverLen], in[1600], eth[1614];
	UInt32 xid = TickCount() | 0x10000UL, n;
	unsigned long end;
	int seen = 0, other = 0;
	BcmDhcpReply r;

	ep = OTOpenEndpoint(OTCreateConfiguration(port), 0, NULL, &err);
	if (err != noErr) { failed("cannot open the port through OT", err); return; }
	say("opened OT port \"%s\"\n", port);
	OTMemzero(&a, sizeof(a));
	a.fAddrFamily = AF_8022;
	a.fSAP = 0x0800;
	OTMemzero(&b, sizeof(b));
	b.addr.buf = (UInt8 *)&a;
	b.addr.len = k8022BasicAddressLength;
	OTMemzero(&ret, sizeof(ret));
	OTMemzero(&me, sizeof(me));
	ret.addr.buf = (UInt8 *)&me;
	ret.addr.maxlen = sizeof(me);
	err = OTBind(ep, &b, &ret);
	if (err != noErr) { OTCloseProvider(ep); failed("cannot bind IPv4", err); return; }
	OTSetNonBlocking(ep);
	say("bound; the port says its address is %02x:%02x:%02x:%02x:%02x:%02x\n",
	    me.fHWAddr[0], me.fHWAddr[1], me.fHWAddr[2],
	    me.fHWAddr[3], me.fHWAddr[4], me.fHWAddr[5]);

	n = BcmDhcpBuildDiscover(frame, sizeof(frame), me.fHWAddr, xid);
	OTMemset(a.fHWAddr, 0xFF, 6);
	a.fSAP = 0x0800;
	OTMemzero(&ud, sizeof(ud));
	ud.addr.buf = (UInt8 *)&a;
	ud.addr.len = k8022BasicAddressLength;
	ud.udata.buf = frame + 14;           /* OT adds the Ethernet header */
	ud.udata.len = n - 14;
	err = OTSndUData(ep, &ud);
	if (err != noErr) {
		OTUnbind(ep); OTCloseProvider(ep);
		failed("the send was refused", err);
		return;
	}
	say("DISCOVER sent through OT, xid %08lx\n", (unsigned long)xid);

	end = TickCount() + 6 * 60;
	while (!seen && (long)(TickCount() - end) < 0) {
		EventRecord ev;
		OTMemzero(&ud, sizeof(ud));
		ud.addr.buf = (UInt8 *)&from;
		ud.addr.maxlen = sizeof(from);
		ud.udata.buf = in;
		ud.udata.maxlen = sizeof(in);
		if (OTRcvUData(ep, &ud, &flags) != noErr) {
			(void)WaitNextEvent(0, &ev, 1, NULL);
			continue;
		}
		/* Put the Ethernet header back so the one parser serves both paths. */
		OTMemcpy(eth, me.fHWAddr, 6);
		OTMemcpy(eth + 6, from.fHWAddr, 6);
		eth[12] = 0x08; eth[13] = 0x00;
		if (ud.udata.len > sizeof(eth) - 14) ud.udata.len = sizeof(eth) - 14;
		OTMemcpy(eth + 14, in, ud.udata.len);
		if (BcmDhcpParseReply(eth, ud.udata.len + 14, xid, &r)) seen = 1;
		else other++;
	}
	OTUnbind(ep);
	OTCloseProvider(ep);
	say("%d other IPv4 packets came through OT while waiting\n", other);
	if (!seen) { failed("no DHCP reply through OT within 6 s", 0); return; }
	say("reply through OT: type %u (%s), offers %u.%u.%u.%u from %u.%u.%u.%u,"
	    " router %u.%u.%u.%u\n", (unsigned)r.type,
	    r.type == 2 ? "OFFER" : r.type == 5 ? "ACK" : r.type == 6 ? "NAK" : "?",
	    r.yiaddr[0], r.yiaddr[1], r.yiaddr[2], r.yiaddr[3],
	    r.server[0], r.server[1], r.server[2], r.server[3],
	    r.router[0], r.router[1], r.router[2], r.router[3]);
}

static void doLoop(void) {
	enum { kFrames = 4, kLen = 64 };
	static const UInt8 kDest[6] = { 0x02, 0x4F, 0x39, 0x44, 0x53, 0x54 };
	EndpointRef ep;
	OSStatus err;
	T8022Address a;
	TBind b;
	TUnitData ud;
	OTFlags flags;
	UInt8 out[kLen], in[1600];
	unsigned long end;
	int i, j, sent = 0, good = 0, bad = 0;
	unsigned seen = 0;

	ep = OTOpenEndpoint(OTCreateConfiguration(wifiPort()), 0, NULL, &err);
	if (err != noErr) { failed("cannot open the port", err); return; }

	OTMemzero(&a, sizeof(a));
	a.fAddrFamily = AF_8022;
	a.fSAP = 0x88B5;
	OTMemzero(&b, sizeof(b));
	b.addr.buf = (UInt8 *)&a;
	b.addr.len = k8022BasicAddressLength;
	err = OTBind(ep, &b, NULL);
	if (err != noErr) { OTCloseProvider(ep); failed("cannot bind", err); return; }
	OTSetNonBlocking(ep);

	for (i = 0; i < kFrames; i++) {
		for (j = 0; j < kLen; j++) out[j] = (UInt8)(j * 7 + i * 31);
		out[0] = (UInt8)i;
		OTMemcpy(a.fHWAddr, kDest, 6);
		OTMemzero(&ud, sizeof(ud));
		ud.addr.buf = (UInt8 *)&a;
		ud.addr.len = k8022BasicAddressLength;
		ud.udata.buf = out;
		ud.udata.len = kLen;
		err = OTSndUData(ep, &ud);
		if (err == noErr) sent++;
	}
	end = TickCount() + 5 * 60;
	while (good < kFrames && (long)(TickCount() - end) < 0) {
		EventRecord ev;
		T8022Address from;
		OTMemzero(&ud, sizeof(ud));
		ud.addr.buf = (UInt8 *)&from;
		ud.addr.maxlen = sizeof(from);
		ud.udata.buf = in;
		ud.udata.maxlen = sizeof(in);
		if (OTRcvUData(ep, &ud, &flags) != noErr) {
			(void)WaitNextEvent(0, &ev, 1, NULL);
			continue;
		}
		i = in[0];
		for (j = 1; j < kLen && i < kFrames; j++)
			if (in[j] != (UInt8)(j * 7 + i * 31)) break;
		if (ud.udata.len >= kLen && i < kFrames && j == kLen && !(seen & (1u << i))) {
			seen |= 1u << i;
			good++;
		} else bad++;
	}
	OTUnbind(ep);
	OTCloseProvider(ep);
	say("sent %d of %d, %d came back intact, %d did not match\n", sent,
	    (int)kFrames, good, bad);
	if (good != kFrames) {
		gStatus = kHarnErr;
		say("loopback FAILED (it can only pass on an emulator loopback build)\n");
	}
}

/* ------------------------------------------------------------- network --- */

static Boolean openNetwork(void) {
	InetAddress a;
	TBind b;
	OSStatus err;

	gEp = OTOpenEndpoint(OTCreateConfiguration(kUDPName), 0, NULL, &err);
	if (err != noErr) { gEp = kOTInvalidEndpointRef; return false; }
	OTInitInetAddress(&a, kHarnessPort, 0);
	memset(&b, 0, sizeof(b));
	b.addr.buf = (UInt8 *)&a;
	b.addr.len = sizeof(a);
	err = OTBind(gEp, &b, NULL);
	if (err != noErr) {
		OTCloseProvider(gEp);
		gEp = kOTInvalidEndpointRef;
		note("cannot listen on port %d (error %ld)", kHarnessPort, (long)err);
		return false;
	}
	OTSetNonBlocking(gEp);
	return true;
}

/* Opening a UDP endpoint makes Open Transport load and configure TCP/IP.
 * With TCP/IP on the WiFi port by DHCP and the card not up yet, that
 * configuration holds the whole Mac (the classic OS 9 DHCP freeze) and comes
 * back with an error -- and we would try again three seconds later. So while
 * WiFi Autojoin ('wfAj') is still bringing the card up, wait (two minutes at
 * most); raw Ethernet, which needs no TCP/IP, answers meanwhile. */
static Boolean autojoinRunning(void) {
	static unsigned long giveUpAt;
	ProcessSerialNumber psn = { 0, kNoProcess };
	ProcessInfoRec info;
	if (giveUpAt == 0) giveUpAt = TickCount() + 120UL * 60;
	if ((long)(TickCount() - giveUpAt) >= 0) return false;
	while (GetNextProcess(&psn) == noErr) {
		memset(&info, 0, sizeof(info));
		info.processInfoLength = sizeof(info);
		if (GetProcessInformation(&psn, &info) == noErr && info.processSignature == 'wfAj')
			return true;
	}
	return false;
}

/* The raw Ethernet way in. Failure is not fatal: UDP still works. */
static Boolean openEnet(void) {
	T8022Address a;
	TBind b;
	OSStatus err;

	gEnet = OTOpenEndpoint(OTCreateConfiguration("enet"), 0, NULL, &err);
	if (err != noErr) { gEnet = kOTInvalidEndpointRef; return false; }
	OTMemzero(&a, sizeof(a));
	a.fAddrFamily = AF_8022;
	a.fSAP = kHarnessEtherType;
	memset(&b, 0, sizeof(b));
	b.addr.buf = (UInt8 *)&a;
	b.addr.len = k8022BasicAddressLength;
	err = OTBind(gEnet, &b, NULL);
	if (err != noErr) {
		OTCloseProvider(gEnet);
		gEnet = kOTInvalidEndpointRef;
		note("cannot open raw Ethernet (error %ld)", (long)err);
		return false;
	}
	OTSetNonBlocking(gEnet);
	return true;
}

static void handle(const uint8_t *p, uint32_t n) {
	uint32_t tag = HarnGet32(p), seq = HarnGet32(p + 4), len = HarnGet32(p + 8);
	const uint8_t *body = p + kHarnessHdr;
	int again;

	if (len > n - kHarnessHdr) return;
	again = gDone.have && gDone.enet == gFromEnet &&
	        (gFromEnet ? memcmp(gDone.hw, gFromHw.fHWAddr, 6) == 0
	                   : gDone.from.fHost == gFrom.fHost &&
	                     gDone.from.fPort == gFrom.fPort);

	if (tag == kHarnCmdMore) {
		if (again && len >= 8 && HarnGet32(body) == gDone.seq)
			answer(seq, HarnGet32(body + 4));
		return;
	}
	if (again && gDone.seq == seq && gDone.tag == tag) { answer(seq, 0); return; }

	gTextLen = 0; gText[0] = 0;
	gStatus = kHarnOk;
	gRequests++;
	switch (tag) {
	case kHarnCmdPing:    doPing(); break;
	case kHarnCmdLog:     doLog(body, len); break;
	case kHarnCmdBegin:   doBegin(body, len); break;
	case kHarnCmdData:    doData(body, len); break;
	case kHarnCmdEnd:     doEnd(body, len); break;
	case kHarnCmdInstall: doInstall(body, len); break;
	case kHarnCmdStatus:  doStatus(); break;
	case kHarnCmdWifi:    note("wifi command"); doWifi(body, len); break;
	case kHarnCmdCards:   doCards(); break;
	case kHarnCmdLoop:    note("loopback test"); doLoop(); break;
	case kHarnCmdStart:   doStart(body, len, seq); break;
	case kHarnCmdRemove:  doRemove(body, len); break;
	case kHarnCmdFetch:   doFetch(body, len); break;
	case kHarnCmdList:    doList(body, len); break;
	case kHarnCmdTrash:   doTrash(body, len); break;
	case kHarnCmdXPRam:   doXPRam(body, len); break;
	case kHarnCmdReg:     doRegistry(body, len); break;
	case kHarnCmdBootDev: doBootDevice(body, len); break;
	case kHarnCmdNvRead:  doNvramRead(body, len); break;
	case kHarnCmdRegProp: doRegProp(body, len); break;
	case kHarnCmdNvWrite: doNvramWrite(body, len); break;
	case kHarnCmdNvId:    doNvramId(); break;
	case kHarnCmdPeek:    doPeek(body, len); break;
	case kHarnCmdGPoke:   doGPoke(body, len); break;
	case kHarnCmdLaunch:  doLaunch(body, len); break;
	case kHarnCmdProcs:   doProcesses(); break;
	case kHarnCmdNvFix:   doNvramFix(body, len); break;
	case kHarnCmdDisable: doDisable(body, len, 0); break;
	case kHarnCmdEnable:  doDisable(body, len, 1); break;
	case kHarnCmdGestalt: doGestalt(body, len); break;
	case kHarnCmdCrash:
		/* On purpose, to check what a crash does on this Mac: with MacsBug set
		 * up as docs/08 says, it writes StdLog and restarts by itself. */
		gCrashHow = len > 0 && body[0] == 'A' ? 'A' : 'T';
		say("crashing in 1.5 s (%s)\n", gCrashHow == 'A' ? "access fault" : "trap");
		gCrashAt = TickCount() + 90;    /* let the answer get away first */
		break;
	case kHarnCmdRestart:
		say("restarting\n");
		gRestartAsked = false;
		gRestartAt = TickCount() + 90;    /* let the answer get away first */
		break;
	default:              failed("unknown command", 0); break;
	}
	gDone.from = gFrom; gDone.seq = seq; gDone.tag = tag; gDone.have = 1;
	gDone.enet = gFromEnet; memcpy(gDone.hw, gFromHw.fHWAddr, 6);
	answer(seq, 0);
}

/* Returns how many packets were dealt with. */
static int serveNetwork(void) {
	static uint8_t p[2048];
	TUnitData ud;
	OTFlags flags;
	OTResult r;
	int n, total = 0;

	for (n = 0; gEp != kOTInvalidEndpointRef && n < 64; n++) {
		/* a file transfer keeps many in flight */
		memset(&ud, 0, sizeof(ud));
		ud.addr.buf = (UInt8 *)&gFrom;
		ud.addr.maxlen = sizeof(gFrom);
		ud.udata.buf = p;
		ud.udata.maxlen = sizeof(p);
		r = OTRcvUData(gEp, &ud, &flags);
		if (r == kOTLookErr) {          /* "your last reply was undeliverable" */
			(void)OTRcvUDErr(gEp, NULL);
			continue;
		}
		if (r != noErr) break;
		gFromEnet = 0;
		if (ud.udata.len >= kHarnessHdr) handle(p, ud.udata.len);
	}
	total += n;

	/* Short frames arrive padded to Ethernet's minimum; handle() goes by the
	 * length in the header, so the padding is ignored. */
	for (n = 0; gEnet != kOTInvalidEndpointRef && n < 64; n++) {
		memset(&ud, 0, sizeof(ud));
		ud.addr.buf = (UInt8 *)&gFromHw;
		ud.addr.maxlen = sizeof(gFromHw);
		ud.udata.buf = p;
		ud.udata.maxlen = sizeof(p);
		r = OTRcvUData(gEnet, &ud, &flags);
		if (r == kOTLookErr) { (void)OTRcvUDErr(gEnet, NULL); continue; }
		if (r != noErr) break;
		gFromEnet = 1;
		if (ud.udata.len >= kHarnessHdr) handle(p, ud.udata.len);
	}
	return total + n;
}

/* -------------------------------------------------------------- awake --- */

/* A sleeping Mac does not answer, and Energy Saver's default puts it to sleep.
 * Telling the Power Manager the user is busy, every 30 s, keeps it awake with
 * nobody having to change a setting. Looked up at run time rather than linked:
 * if PowerMgrLib were missing, a linked import would stop this program from
 * launching at all. */
typedef OSErr (*ActivityFn)(UInt8 activity);
/* gAwake, declared above: the Power Manager call was found */

/* "display off": the main screen's panel off through its video driver, back
 * on at the first sign of someone at the Mac (pointer, button, key) or with
 * "display on". The Mac keeps running; only the screen is dark. */
static Point gDispMouse;
static KeyMap gDispKeys;

static OSErr displayPower(Boolean on) {
	GDHandle gd = GetMainDevice();
	CntrlParam pb;
	VDPowerStateRec ps;
	OSErr err;
	if (gd == NULL) return nilHandleErr;
	memset(&pb, 0, sizeof(pb));
	memset(&ps, 0, sizeof(ps));
	ps.powerState = on ? kAVPowerOn : kAVPowerOff;
	pb.ioCRefNum = (**gd).gdRefNum;
	pb.csCode = cscSetPowerState;
	*(VDPowerStatePtr *)pb.csParam = &ps;
	err = PBControlSync((ParmBlkPtr)&pb);
	if (err == noErr) {
		gDisplayOff = !on;
		gDispMouse = LMGetMouseLocation();
		GetKeys(gDispKeys);
	}
	return err;
}

/* "display off" is remembered (a file in the Preferences folder): while it
 * holds, the screen goes off again after a minute with nobody at the Mac,
 * also after a restart or a wake. "display on" forgets it. */
static Boolean gDisplaySticky, gDisplayStickyRead;

static OSErr displayPrefSpec(FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err == noErr) err = FSMakeFSSpec(v, d, "\pos9lives harness display off", spec);
	return err;
}

static void displaySetSticky(Boolean on) {
	FSSpec spec;
	OSErr err = displayPrefSpec(&spec);
	gDisplaySticky = on;
	gDisplayStickyRead = true;
	if (on && err == fnfErr) (void)FSpCreate(&spec, 'o9lh', 'pref', smSystemScript);
	if (!on && err == noErr) (void)FSpDelete(&spec);
}

static void displayWatch(void) {
	KeyMap k;
	Point m;
	Boolean active;
	if (!gDisplayStickyRead) {
		FSSpec spec;
		gDisplayStickyRead = true;
		gDisplaySticky = displayPrefSpec(&spec) == noErr;
		gDispMouse = LMGetMouseLocation();
		GetKeys(gDispKeys);
		gDispQuietSince = TickCount();
	}
	m = LMGetMouseLocation();
	GetKeys(k);
	active = m.h != gDispMouse.h || m.v != gDispMouse.v || Button() || memcmp(k, gDispKeys, sizeof(k)) != 0;
	if (active) {
		gDispMouse = m;
		memcpy(gDispKeys, k, sizeof(k));
		gDispQuietSince = TickCount();
		if (gDisplayOff) {
			(void)displayPower(true);
			note("display on: someone is at the Mac");
		}
	} else if (gDisplaySticky && !gDisplayOff && TickCount() - gDispQuietSince > 60 * 60) {
		(void)displayPower(false);
	}
}

static void stayAwake(void) {
	static unsigned long next;
	static ActivityFn fn;
	static Boolean looked;

	if (!gStayAwake || (long)(TickCount() - next) < 0) return;
	next = TickCount() + 30 * 60;
	if (!looked) {
		CFragConnectionID conn;
		Ptr main;
		Str255 err;
		CFragSymbolClass cls;
		Ptr addr;
		looked = true;
		if (GetSharedLibrary("\pPowerMgrLib", kPowerPCCFragArch, kFindCFrag,
		                     &conn, &main, err) == noErr &&
		    FindSymbol(conn, "\pUpdateSystemActivity", &addr, &cls) == noErr)
			fn = (ActivityFn)(void *)addr;
		gAwake = fn != NULL;
	}
	if (fn != NULL) (void)fn(1 /* UsrActivity */);
	else {
		/* No PowerMgrLib (the mini): IdleUpdate is in InterfaceLib, but its trap
		 * only exists where there is a Power Manager, so ask Gestalt first. */
		static int havePowr = -1;
		if (havePowr < 0) {
			long a = 0;
			havePowr = Gestalt(gestaltPowerMgrAttr, &a) == noErr;
		}
		gAwake = havePowr;
		if (havePowr) (void)IdleUpdate();
	}
}

/* ---------------------------------------------------------------- main --- */

/* Once the harness has asked the Finder to restart, it stays: if the Finder's
 * quit reached it and something else then held the restart up, the Mac was
 * left at the desktop with no harness and nothing to finish the restart
 * (2026-12-16, a third time). Still running, it restarts the Mac directly 30 s
 * later (restartStep, phase 3). */

static pascal OSErr onQuit(const AppleEvent *ev, AppleEvent *reply, UInt32 ref) {
	(void)ev; (void)reply; (void)ref;
	if (gRestartPhase >= 2) { note("restart: staying until the Mac restarts"); return noErr; }
	gQuit = true;
	return noErr;
}

static pascal OSErr onIgnore(const AppleEvent *ev, AppleEvent *reply, UInt32 ref) {
	(void)ev; (void)reply; (void)ref;
	return noErr;
}

int main(void) {
	EventRecord ev;
	MenuHandle file;
	Rect r = { 60, 40, 200, 460 };
	unsigned long busyUntil = 0, retryAt = 0;

	MaxApplZone();      /* so that FreeMem in ping measures the partition */
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	InitCursor();
	file = NewMenu(128, "\pFile");
	AppendMenu(file, "\pQuit/Q");
	InsertMenu(file, 0);
	DrawMenuBar();
	gWindow = NewWindow(NULL, &r, "\pos9lives harness", true, noGrowDocProc,
	                    (WindowPtr)-1, true, 0);
	AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
	                      NewAEEventHandlerUPP(onQuit), 0, false);
	AEInstallEventHandler(kCoreEventClass, kAEOpenApplication,
	                      NewAEEventHandlerUPP(onIgnore), 0, false);

	deleteOldCopies();
	restoreVolume();
	gTextLen = 0; doPing(); gTextLen = 0;       /* fixes gSession now */
	readFlag();
	while (InitOpenTransport() != noErr && !gQuit)
		(void)WaitNextEvent(everyEvent, &ev, 60, NULL);
	tcpTrialRevertAtLaunch();   /* before anything opens TCP/IP */

	while (!gQuit) {
		long sleep = (long)(TickCount() - busyUntil) < 0 ? 0 : 3;

		if (WaitNextEvent(everyEvent, &ev, (UInt32)sleep, NULL)) switch (ev.what) {
		case updateEvt:
			BeginUpdate((WindowPtr)ev.message);
			drawWindow();
			EndUpdate((WindowPtr)ev.message);
			break;
		case mouseDown: {
			WindowPtr w;
			long m;
			switch (FindWindow(ev.where, &w)) {
			case inMenuBar:
				m = MenuSelect(ev.where);
				if (HiWord(m) == 128) gQuit = true;
				HiliteMenu(0);
				break;
			case inDrag:      DragWindow(w, ev.where, &qd.screenBits.bounds); break;
			case inGoAway:    if (TrackGoAway(w, ev.where)) gQuit = true; break;
			case inSysWindow: SystemClick(&ev, w); break;
			case inContent:   SelectWindow(w); break;
			}
			break;
		}
		case keyDown:
		case autoKey: {
			char t[24];
			unsigned char c = (unsigned char)(ev.message & 255), k = (unsigned char)((ev.message >> 8) & 255);
			int n;
			if (c >= 0x20 && c < 0x7F && !(ev.modifiers & (cmdKey | controlKey)))
				n = snprintf(t, sizeof(t), "%c", c);
			else
				n = snprintf(t, sizeof(t), "{%s%s%s%s%02x/%02x}", ev.modifiers & cmdKey ? "cmd-" : "",
				             ev.modifiers & optionKey ? "opt-" : "", ev.modifiers & controlKey ? "ctl-" : "",
				             ev.modifiers & shiftKey ? "sh-" : "", k, c);
			if (ev.what == autoKey && gKeyRecLen + 1 < sizeof(gKeyRec)) gKeyRec[gKeyRecLen++] = '~';
			if (n > 0 && gKeyRecLen + (unsigned)n < sizeof(gKeyRec)) { memcpy(gKeyRec + gKeyRecLen, t, (size_t)n); gKeyRecLen += (unsigned)n; }
			if (ev.what == autoKey) break;
		}
			if ((ev.modifiers & cmdKey) && HiWord(MenuKey((short)(ev.message & 255))) == 128)
				gQuit = true;
			break;
		case kHighLevelEvent:
			(void)AEProcessAppleEvent(&ev);
			break;
		}

		if (gEp == kOTInvalidEndpointRef || gEnet == kOTInvalidEndpointRef) {
			if ((long)(TickCount() - retryAt) >= 0) {
				retryAt = TickCount() + 180;
				if (gEnet == kOTInvalidEndpointRef) (void)openEnet();
				if (gEp == kOTInvalidEndpointRef && !autojoinRunning()) (void)openNetwork();
			}
		}
		if (serveNetwork() > 0) busyUntil = TickCount() + 120;
		if (gEp != kOTInvalidEndpointRef) refreshIp();
		restartStep();
		stayAwake();
		displayWatch();
		btTick();
		if (gCrashAt != 0 && (long)(TickCount() - gCrashAt) >= 0) {
			note("crashing on purpose");
			(void)FlushVol(NULL, 0);
			if (gCrashHow == 'A') (void)*(volatile long *)0xFFFFFFF0UL;
			__builtin_trap();
		}
	}

	sleepProbeRemove();
	closeFile();
	if (gEp != kOTInvalidEndpointRef) OTCloseProvider(gEp);
	if (gEnet != kOTInvalidEndpointRef) OTCloseProvider(gEnet);
	CloseOpenTransport();
	return 0;
}

/* serial SECS TEXT: what a terminal program does with a serial port: find
 * it with the Communications Resource Manager, open its drivers, send TEXT
 * (\r for return), read whatever comes for SECS seconds, close. Made for the
 * "Bluetooth Serial" port. */
static void doSerial(const char *args) {
	CRMRec crit;
	CRMRecPtr r;
	short in = 0, out = 0;
	OSErr err;
	unsigned long secs = 5, end;
	const char *text;
	char buf[512], tx[200];
	long n, got = 0, k = 0;
	int found = 0;
	EventRecord ev;
	SerStaRec st;
	if (sscanf(args, "%lu", &secs) != 1) { failed("usage: serial SECS TEXT", paramErr); return; }
	text = strchr(args, ' ');
	text = text ? text + 1 : "";
	while (*text && k < (long)sizeof(tx)) {         /* \r and \n escapes */
		if (text[0] == '\\' && (text[1] == 'r' || text[1] == 'n')) { tx[k++] = text[1] == 'r' ? '\r' : '\n'; text += 2; }
		else tx[k++] = *text++;
	}
	InitCRM();
	memset(&crit, 0, sizeof(crit));
	crit.crmDeviceType = crmSerialDevice;
	crit.crmDeviceID = 0;
	r = &crit;
	while ((r = CRMSearch(r)) != NULL) {
		CRMSerialPtr sp = (CRMSerialPtr)r->crmAttributes;
		if (sp && sp->name && *sp->name) {
			char nm[64]; int len = (*sp->name)[0] > 63 ? 63 : (*sp->name)[0];
			memcpy(nm, *sp->name + 1, len); nm[len] = 0;
			say("CRM serial port: \"%s\"\n", nm);
			if (strstr(nm, "Bluetooth")) found = 1;
		}
		crit.crmDeviceID = r->crmDeviceID;
		r = &crit;
	}
	if (!found) say("no Bluetooth port in the CRM\n");
	if ((err = OpenDriver("\p.BtOut", &out)) != noErr) { failed("open .BtOut", err); return; }
	if ((err = OpenDriver("\p.BtIn", &in)) != noErr) { (void)CloseDriver(out); failed("open .BtIn", err); return; }
	say("opened: in %d, out %d\n", in, out);
	(void)SerReset(out, baud9600 + data8 + noParity + stop10);
	if (SerStatus(out, &st) == noErr) say("status: ctsHold %d, cumErrs %d\n", st.ctsHold, st.cumErrs);
	if (k) {
		ParamBlockRec pb;
		memset(&pb, 0, sizeof(pb));
		pb.ioParam.ioRefNum = out; pb.ioParam.ioBuffer = tx; pb.ioParam.ioReqCount = k;
		err = PBWriteAsync(&pb);
		end = TickCount() + 5 * 60;
		while (pb.ioParam.ioResult > 0 && (long)(TickCount() - end) < 0) (void)WaitNextEvent(0, &ev, 1, NULL);
		if (pb.ioParam.ioResult > 0) { (void)KillIO(out); say("write: no completion in 5 s (killed)\n"); }
		else say("wrote %ld bytes: %d\n", pb.ioParam.ioActCount, pb.ioParam.ioResult);
	}
	end = TickCount() + secs * 60;
	while ((long)(TickCount() - end) < 0) {
		n = 0;
		if (SerGetBuf(in, &n) == noErr && n > 0) {
			if (n > (long)sizeof(buf) - 1 - got) n = (long)sizeof(buf) - 1 - got;
			if (n > 0 && FSRead(in, &n, buf + got) == noErr) got += n;
		}
		(void)WaitNextEvent(0, &ev, 2, NULL);
	}
	buf[got] = 0;
	{ long i; for (i = 0; i < got; i++) if (buf[i] == '\r') buf[i] = '\n'; }
	say("read %ld bytes: %s\n", got, buf);
	(void)CloseDriver(in);
	(void)CloseDriver(out);
	say("closed\n");
}
