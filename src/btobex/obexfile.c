/*
 * os9lives -- the Mac side of Bluetooth File Exchange (see obexfile.h).
 * Task level only: the File Manager calls here are synchronous.
 *
 * Where files go: Mac OS X 10.4's Bluetooth File Exchange put accepted
 * files in the user's Documents folder by default; OS 9 has no per-user
 * Documents (FindFolder's Documents folder exists only if General Controls
 * asks for it), so files go on the desktop, where they are seen. One
 * constant (kReceiveFolder) changes that.
 */
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <CodeFragments.h>
#include <Files.h>
#include <Folders.h>
#include <InternetConfig.h>
#include <Notification.h>
#include <Script.h>
#include "obexfile.h"
#include "obexname.h"

enum { kReceiveFolder = kDesktopFolderType };

static void (*gLog)(const char *fmt, ...);
#define FLOG(...) do { if (gLog) gLog(__VA_ARGS__); } while (0)

/* --------------------------------------------- Internet Config, if any */

typedef OSStatus (*ICStartFn)(ICInstance *, OSType);
typedef OSStatus (*ICStopFn)(ICInstance);
typedef OSStatus (*ICFindConfigFileFn)(ICInstance, short, ICDirSpecArrayPtr);
typedef OSStatus (*ICMapFilenameFn)(ICInstance, ConstStr255Param, ICMapEntry *);

static uint8_t gICTried;
static ICInstance gIC;
static ICStopFn gICStop;
static ICMapFilenameFn gICMap;

/* Loaded at the first file, not linked: if Internet Config is switched off
 * in Extensions Manager, a hard import would keep btd from launching. */
static void LoadIC(void) {
	CFragConnectionID conn;
	Ptr main, sym;
	Str255 err;
	CFragSymbolClass cls;
	ICStartFn start;
	OSStatus e;
	if (gICTried) return;
	gICTried = 1;
	/* Mac OS 9's "Internet Config Extension" names its fragment with the
	 * creator in front; older Internet Configs use the plain name. */
	if ((e = GetSharedLibrary("\pICAp;InternetConfigLib", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err)) != noErr &&
	    (e = GetSharedLibrary("\pInternetConfigLib", kPowerPCCFragArch, kReferenceCFrag, &conn, &main, err)) != noErr) {
		FLOG("obex: no Internet Config (%ld); built-in file types", (long)e);
		return;
	}
	if (FindSymbol(conn, "\pICStart", &sym, &cls) != noErr) return;
	start = (ICStartFn)sym;
	if (FindSymbol(conn, "\pICStop", &sym, &cls) != noErr) return;
	gICStop = (ICStopFn)sym;
	if (FindSymbol(conn, "\pICMapFilename", &sym, &cls) != noErr) return;
	gICMap = (ICMapFilenameFn)sym;
	if ((e = start(&gIC, 'o9bt')) != noErr) { FLOG("obex: ICStart %ld", (long)e); gIC = NULL; gICMap = NULL; return; }
	FLOG("obex: file types from Internet Config");
	/* Before IC 2.0 this was required; since, harmless. */
	if (FindSymbol(conn, "\pICFindConfigFile", &sym, &cls) == noErr) (void)((ICFindConfigFileFn)sym)(gIC, 0, NULL);
}

static void TypeOf(const char *name, const char *mime, OSType *type, OSType *creator) {
	static ICMapEntry entry;
	unsigned char pname[256];
	uint32_t t, c;
	size_t n = strlen(name);
	LoadIC();
	if (gIC && gICMap && n > 0) {
		if (n > 255) n = 255;
		pname[0] = (unsigned char)n;
		memcpy(pname + 1, name, n);
		if (gICMap(gIC, pname, &entry) == noErr && entry.fileType) {
			*type = entry.fileType; *creator = entry.fileCreator;
			return;
		}
	}
	(void)ObexBuiltinType(name, mime, &t, &c);
	*type = t; *creator = c;
}

/* ---------------------------------------------------------- the note */

static void NoteReceived(const unsigned char *pname) {
	static NMRec nm;
	static Str255 msg;
	static unsigned count;
	char name[32];
	memcpy(name, pname + 1, pname[0]); name[pname[0]] = 0;
	/* The last note still up (not seen yet): this one replaces it and
	 * counts both. */
	if (NMRemove(&nm) == noErr) count++;
	else count = 1;
	if (count == 1)
		msg[0] = (unsigned char)snprintf((char *)msg + 1, 254,
		    "Bluetooth: \"%s\" was received. It is on the desktop.", name);
	else
		msg[0] = (unsigned char)snprintf((char *)msg + 1, 254,
		    "Bluetooth: %u files were received, the last \"%s\". They are on the desktop.", count, name);
	memset(&nm, 0, sizeof(nm));
	nm.qType = nmType;
	nm.nmMark = 0;
	nm.nmSound = (Handle)-1;            /* the system alert sound */
	nm.nmStr = msg;
	nm.nmResp = (NMUPP)-1;              /* removed once the user has seen it */
	(void)NMInstall(&nm);
}

/* --------------------------------------------------------- the hooks */

typedef struct {
	FSSpec   spec;
	short    ref;
	uint8_t  created;
	uint32_t got;
	uint32_t length;
} OFile;
static OFile gF;

static uint8_t Code(OSErr err) {
	switch (err) {
	case noErr:     return 0;
	case dskFulErr: return kObexRspDatabaseFull;
	case wPrErr:
	case vLckdErr:  return kObexRspForbidden;
	default:        return kObexRspInternal;
	}
}

static uint8_t Begin(void *ref, const char *name, uint32_t length, const char *type) {
	short v;
	long dir;
	OSErr err;
	unsigned dup;
	unsigned char pname[kObexHfsMax + 1];
	OSType ftype, creator;
	(void)ref;
	memset(&gF, 0, sizeof(gF));
	gF.length = length;
	if ((err = FindFolder(kOnSystemDisk, kReceiveFolder, kCreateFolder, &v, &dir)) != noErr) {
		FLOG("obex: no desktop folder (%d)", err);
		return Code(err);
	}
	if (length != 0xFFFFFFFFUL) {
		HParamBlockRec pb;
		memset(&pb, 0, sizeof(pb));
		pb.volumeParam.ioVRefNum = v;
		if (PBHGetVInfoSync(&pb) == noErr) {
			uint32_t free = (uint32_t)pb.volumeParam.ioVFrBlk * pb.volumeParam.ioVAlBlkSiz;
			/* The product is pinned near 2 GB on big volumes: only
			 * believe it below that. */
			if (free < 0x7F000000UL && length > free) {
				FLOG("obex: \"%s\" is %lu bytes; %lu free", name, (unsigned long)length, (unsigned long)free);
				return kObexRspDatabaseFull;
			}
		}
	}
	for (dup = 0; ; dup++) {
		FSSpec probe;
		if (dup > 999) return kObexRspInternal;
		ObexHfsName(name, type, dup, pname);
		err = FSMakeFSSpec(v, dir, pname, &probe);
		if (err == fnfErr) { gF.spec = probe; break; }
		if (err != noErr) { FLOG("obex: FSMakeFSSpec %d", err); return Code(err); }
	}
	TypeOf(name, type, &ftype, &creator);
	if ((err = FSpCreate(&gF.spec, creator, ftype, smSystemScript)) != noErr) {
		FLOG("obex: create failed (%d)", err);
		return Code(err);
	}
	gF.created = 1;
	if ((err = FSpOpenDF(&gF.spec, fsRdWrPerm, &gF.ref)) != noErr) {
		FLOG("obex: open failed (%d)", err);
		(void)FSpDelete(&gF.spec);
		gF.created = 0; gF.ref = 0;
		return Code(err);
	}
	{
		char shown[32];
		memcpy(shown, gF.spec.name + 1, gF.spec.name[0]); shown[gF.spec.name[0]] = 0;
		FLOG("obex: receiving \"%s\" (%s, %lu bytes) as \"%s\" %.4s/%.4s", name, *type ? type : "no type",
		     (unsigned long)length, shown, (char *)&ftype, (char *)&creator);
	}
	return 0;
}

static uint8_t Data(void *ref, const uint8_t *p, uint32_t n) {
	long count = (long)n;
	OSErr err;
	(void)ref;
	if (!gF.ref) return kObexRspInternal;
	err = FSWrite(gF.ref, &count, p);
	if (err == noErr && count != (long)n) err = ioErr;
	if (err != noErr) { FLOG("obex: write failed (%d) after %lu bytes", err, (unsigned long)gF.got); return Code(err); }
	gF.got += n;
	return 0;
}

static uint8_t End(void *ref) {
	OSErr err;
	(void)ref;
	if (!gF.ref) return kObexRspInternal;
	err = FSClose(gF.ref);
	gF.ref = 0;
	(void)FlushVol(NULL, gF.spec.vRefNum);
	if (err != noErr) { FLOG("obex: close failed (%d)", err); return Code(err); }
	if (gF.length != 0xFFFFFFFFUL && gF.got != gF.length)
		FLOG("obex: %lu bytes received, %lu announced", (unsigned long)gF.got, (unsigned long)gF.length);
	FLOG("obex: saved (%lu bytes)", (unsigned long)gF.got);
	gF.created = 0;                     /* kept: abort no longer deletes it */
	NoteReceived(gF.spec.name);
	return 0;
}

static void Abort(void *ref) {
	(void)ref;
	if (gF.ref) { (void)FSClose(gF.ref); gF.ref = 0; }
	if (gF.created) {
		(void)FSpDelete(&gF.spec);
		(void)FlushVol(NULL, gF.spec.vRefNum);
		gF.created = 0;
		FLOG("obex: partial file deleted (%lu bytes had come)", (unsigned long)gF.got);
	}
}

void ObexFileHooks(ObexHooks *h, void (*log)(const char *fmt, ...)) {
	gLog = log;
	h->ref = &gF;
	h->begin = Begin;
	h->data = Data;
	h->end = End;
	h->abort = Abort;
}

void ObexFileQuit(void) {
	Abort(&gF);
	if (gIC && gICStop) (void)gICStop(gIC);
	gIC = NULL; gICMap = NULL;
}
