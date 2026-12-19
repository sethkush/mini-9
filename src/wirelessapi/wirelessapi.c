/*
 * os9lives -- WirelessAPI, a drop-in replacement for the library Apple ships
 * inside "AirPort Driver" (AirPort 2.x), so that Apple's AirPort application
 * drives the AirPort Extreme card (BCM4306) through our driver (.BCM43xx,
 * src/bcm/bcmctl.h) -- including WPA2, which Apple's library cannot do: it
 * hashes every password into a WEP key, where ours takes the password as the
 * WPA2 passphrase.
 *
 * The interfaces are reverse-engineered in docs/airport-re/: wirelessapi.md
 * (the library), airport-app.md (how the application uses it). Section
 * numbers below refer to wirelessapi.md.
 *
 * Text and the "Other..." dialog: the application loads STR# 8100-8103/8109
 * and DLOG 8101 from "the library's resource file". Ours is Apple's own
 * AirPort Driver file, wherever it sits -- Extensions (Disabled) once this
 * library replaces it -- so nothing of Apple's is copied.
 *
 * Shared state (radio switched off, the time of the last scan) lives in a
 * system-heap block published as Gestalt 'o9AP', so every process using the
 * library -- and the control strip, later -- sees the same card.
 */
#include <string.h>
#include <Devices.h>
#include <Dialogs.h>
#include <Controls.h>
#include <ControlDefinitions.h>
#include <Events.h>
#include <Files.h>
#include <Folders.h>
#include <Gestalt.h>
#include <Memory.h>
#include <Resources.h>
#include <Script.h>
#include <Appearance.h>
#include <AppleEvents.h>
#include <Processes.h>
#include <Folders.h>
#include <TextUtils.h>
#include <OpenTransport.h>
#include <OpenTransportProviders.h>
/* From OpenTransportProtocol.h, whose kernel types clash with the C headers. */
extern void OTGetUserPortNameFromPortRef(OTPortRef ref, Str255 friendlyName);
#include "../bcm/bcmctl.h"
#include "../bcm/sha1.h"
#include "../bcm/wcrypt.h"
#include "../bcm/wificfg.h"

/* BcmStsState.mlmeState (src/bcm/mlme.h, which this library doesn't need). */
enum { kBcmMlmeIdle = 0, kBcmMlmeScanning, kBcmMlmeAuthenticating,
       kBcmMlmeAssociating, kBcmMlmeAssociated };

/* What a join is given: a WPA PMK (zeros for an open network), or a WEP key
 * in the first wepLen bytes of `key`. */
typedef struct Cred {
	uint8_t key[32];
	uint8_t wepLen;
	uint8_t wepShared;
} Cred;

/* ---------------------------------------------------------- the API's types */

typedef long WRef;              /* ours: the driver's refNum */

enum {
	kWNoCard      = -3201,      /* kOTNotFoundErr: "no AirPort card" */
	kWBadKey      = -3152,      /* kOTAccessErr: the app's "wrong password" alert */
	kWBadAuth     = -3151,      /* kOTBadOptionErr: authentication refused */
	kWTimedOut    = -3259,      /* no association */
	kWBadReply    = -3278
};

/* §3.1: a network, as the application lists it. Host byte order. */
typedef struct WScanEntry {
	UInt16 channel;
	UInt16 noise;               /* Hermes units: dBm + 149 */
	UInt16 signal;
	UInt8  bssid[6];
	UInt16 beaconInterval;
	UInt16 capability;          /* 0x0002 IBSS, 0x0010 Privacy */
	char   ssid[34];            /* C string */
} WScanEntry;

/* §3.3: what the AirPort window shows. */
typedef struct WLinkQuality {
	UInt16 quality;             /* 0..92, about the SNR in dB */
	UInt16 signal;
	UInt16 noise;
	UInt16 status;              /* low nibble 1 = connected; 0x4000 radio off */
	UInt16 mode;                /* 1 infrastructure */
	UInt8  bssid[6];
	char   ssid[34];
	UInt16 txRate;              /* Mb/s, 6 meaning 5.5 */
} WLinkQuality;

typedef char WLQSize[sizeof(WLinkQuality) == 52 ? 1 : -1];
typedef char WSESize[sizeof(WScanEntry) == 50 ? 1 : -1];

#define kStatusConnected   0x0001
#define kStatusDisconnect  0x0002
#define kStatusRadioOff    0x4000
#define kStatusBaseStation 0x8000      /* Software Base Station on: link quality mode 2 */
#define kCapIbss           0x0002
#define kCapPrivacy        0x0010
#define kHermes            149      /* Hermes level = dBm + 149 */
#define kNoiseDbm          (-95)    /* the BCM4306 reports no noise floor */

/* ------------------------------------------------------------ shared state */

#define kSharedSelector 'o9AP'
typedef struct Shared {
	UInt32 version;
	UInt8  radioOff;            /* switched off from the AirPort application */
	UInt8  pad[3];
	UInt32 lastScan;            /* TickCount of the last scan we ran */
	UInt8  prefs[512];          /* §3.5, kept here and in the prefs file */
	UInt8  havePrefs;
} Shared;

static Shared *gShared;

static Shared *shared(void) {
	long v;
	if (gShared) return gShared;
	if (Gestalt(kSharedSelector, &v) == noErr && v) return gShared = (Shared *)v;
	gShared = (Shared *)NewPtrSysClear(sizeof(Shared));
	if (gShared == NULL) {                       /* no system heap: process-local */
		static Shared local;
		return gShared = &local;
	}
	gShared->version = 1;
	if (NewGestaltValue(kSharedSelector, (long)gShared) != noErr)
		(void)SetGestaltValue(kSharedSelector, (long)gShared);
	return gShared;
}

/* A record of the calls made to us, newest last, for finding what an
 * application of Apple's wants: Gestalt 'o9AT' -> { UInt32 count; char
 * names[32][12] }, read with the harness's "gestalt o9AT 388". */
#define kTraceSelector 'o9AT'
typedef struct Trace { UInt32 count; char names[32][12]; } Trace;
static Trace *gTrace;

static void TRACE(const char *name) {
	long v;
	char *e;
	size_t i;
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	memset(&info, 0, sizeof(info));
	info.processInfoLength = sizeof(info);
	if (GetCurrentProcess(&psn) == noErr && GetProcessInformation(&psn, &info) == noErr &&
	    info.processSignature == 'sdev')
		return;                       /* the Control Strip: it polls all the time */
	if (gTrace == NULL) {
		if (Gestalt(kTraceSelector, &v) == noErr && v) gTrace = (Trace *)v;
		else {
			gTrace = (Trace *)NewPtrSysClear(sizeof(Trace));
			if (gTrace == NULL) return;
			if (NewGestaltValue(kTraceSelector, (long)gTrace) != noErr)
				(void)SetGestaltValue(kTraceSelector, (long)gTrace);
		}
	}
	e = gTrace->names[gTrace->count % 32];
	for (i = 0; i < 11 && name[i]; i++) e[i] = name[i];
	for (; i < 12; i++) e[i] = 0;
	gTrace->count++;
}

/* ----------------------------------------------------------------- driver */

static short gDriver;

static OSErr openDriver(void) {
	if (gDriver) return noErr;
	return OpenDriver((ConstStr255Param)"\p.BCM43xx", &gDriver);
}

static OSErr call(int status, short code, void *param) {
	CntrlParam pb;
	if (openDriver() != noErr) return kWNoCard;
	memset(&pb, 0, sizeof(pb));
	pb.ioCRefNum = gDriver;
	pb.csCode = code;
	*(void **)pb.csParam = param;
	return status ? PBStatusSync((ParmBlkPtr)&pb) : PBControlSync((ParmBlkPtr)&pb);
}

/* Set by the control strip, which is called from inside other applications'
 * event handling and must not yield: busy waits, cached scans, short joins. */
static int gQuiet;

/* Give the rest of the Mac time, and the driver a chance to run. */
static void idle(unsigned long ticks) {
	EventRecord ev;
	unsigned long end = TickCount() + ticks;
	do {
		if (!gQuiet) (void)WaitNextEvent(0, &ev, 2, NULL);
		(void)call(0, kBcmCtlPoll, NULL);
	} while ((long)(TickCount() - end) < 0);
}

static int cardStarted(void) {
	BcmStsStage sg;
	memset(&sg, 0, sizeof(sg));
	return call(1, kBcmStsGetStage, &sg) == noErr && sg.done >= kBcmStageCount;
}

/* Bring the card up, stage by stage, as WiFi Autojoin does at startup. */
static OSErr startCard(void) {
	BcmStsStage sg;
	BcmCtlStartReq req;
	unsigned st;
	OSErr err;
	memset(&sg, 0, sizeof(sg));
	if ((err = call(1, kBcmStsGetStage, &sg)) != noErr) return err;
	if (sg.failed) return kWNoCard;
	for (st = sg.done + 1u; st <= kBcmStageCount; st++) {
		req.stage = (uint8_t)st;
		if ((err = call(0, kBcmCtlStart, &req)) != noErr) return err;
		idle(6);
	}
	return noErr;
}

static OSErr getState(BcmStsState *st) {
	memset(st, 0, sizeof(*st));
	return call(1, kBcmStsGetState, st);
}

static void disconnectAndWait(void) {
	BcmStsState st;
	unsigned long end;
	(void)call(0, kBcmCtlDisconnect, NULL);
	end = TickCount() + 120;
	do {
		idle(3);
		if (getState(&st) != noErr) return;
	} while (st.mlmeState != kBcmMlmeIdle && (long)(TickCount() - end) < 0);
}

/* A fresh scan when the card is idle; when joined, the driver cannot scan
 * (it would leave the channel), so the last results stand. */
static void scanIfIdle(int force) {
	BcmStsState st;
	BcmCtlScanReq req;
	unsigned long end;
	Shared *sh = shared();
	int joined;
	if (getState(&st) != noErr) return;
	/* Joined to an access point: the driver scans without leaving it, a
	 * channel at a time (about 2 s for all), so the menu shows what is
	 * around rather than the list from before we joined. */
	joined = st.mlmeState == kBcmMlmeAssociated && st.linkUp && !st.apMode;
	if (st.mlmeState != kBcmMlmeIdle && !joined) return;
	if (sh->lastScan && TickCount() - sh->lastScan < (gQuiet ? 30 * 60 : force ? 0 : joined ? 30 * 60 : 5 * 60)) return;
	memset(&req, 0, sizeof(req));
	if (call(0, kBcmCtlScan, &req) != noErr) return;
	end = TickCount() + 6 * 60;
	do {
		idle(6);
		if (getState(&st) != noErr) break;
	} while ((joined ? st.bgScanning : st.mlmeState == kBcmMlmeScanning) &&
	         (long)(TickCount() - end) < 0);
	sh->lastScan = TickCount();
}

/* A scan that asks for one network by name: a hidden ("closed") network
 * answers only that, and its beacons carry no name. */
static void scanFor(const uint8_t *ssid, uint8_t len) {
	BcmStsState st;
	BcmCtlScanReq req;
	unsigned long end;
	if (getState(&st) != noErr || st.mlmeState != kBcmMlmeIdle) return;
	memset(&req, 0, sizeof(req));
	memcpy(req.ssid, ssid, len > 32 ? 32 : len);
	req.ssidLen = len > 32 ? 32 : len;
	if (call(0, kBcmCtlScan, &req) != noErr) return;
	end = TickCount() + 6 * 60;
	do {
		idle(6);
		if (getState(&st) != noErr) break;
	} while (st.mlmeState == kBcmMlmeScanning && (long)(TickCount() - end) < 0);
	shared()->lastScan = TickCount();
}

static BcmStsBssList gList;

/* Start a scan if the last one is older than `stale` ticks; returns at once.
 * Joined, the driver scans in the background without leaving the network
 * and keeps the list; idle, it clears the list and fills it again. */
static void kick(unsigned long stale) {
	BcmStsState st;
	BcmCtlScanReq req;
	Shared *sh = shared();
	int joined;
	if (sh->radioOff || !cardStarted()) return;
	if (getState(&st) != noErr) return;
	joined = st.mlmeState == kBcmMlmeAssociated && st.linkUp && !st.apMode;
	if (joined ? st.bgScanning : st.mlmeState != kBcmMlmeIdle) return;
	if (sh->lastScan && TickCount() - sh->lastScan < stale) return;
	memset(&req, 0, sizeof(req));
	if (call(0, kBcmCtlScan, &req) == noErr) sh->lastScan = TickCount();
}

static OSErr getList(void) {
	memset(&gList, 0, sizeof(gList));
	return call(1, kBcmStsGetBssList, &gList);
}

static int isSecure(const BcmStsBssEntry *e) {
	return e->hasRsn || e->hasWpa || (e->capability & kCapPrivacy);
}

static UInt16 hermes(int dbm) {
	return dbm ? (UInt16)(dbm + kHermes) : 0;
}

/* --------------------------------------------------------- saved network */

static OSErr prefsFile(const void *name, FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err != noErr) return err;
	err = FSMakeFSSpec(v, d, (ConstStr255Param)name, spec);
	return err == fnfErr ? noErr : err;
}

static int readFile(const void *name, void *buf, long size) {
	FSSpec spec; short ref; long n = size; OSErr err;
	if (prefsFile(name, &spec) != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return 0;
	err = FSRead(ref, &n, buf);
	FSClose(ref);
	return err == noErr && n == size;
}

static void writeFile(const void *name, OSType creator, OSType type, const void *buf, long size) {
	FSSpec spec; short ref; long n = size;
	if (prefsFile(name, &spec) != noErr) return;
	(void)FSpCreate(&spec, creator, type, smSystemScript);
	if (FSpOpenDF(&spec, fsWrPerm, &ref) != noErr) return;
	(void)SetEOF(ref, 0);
	(void)FSWrite(ref, &n, buf);
	FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

/* The network WiFi Autojoin joins at startup: the one joined last. */
static void saveNetwork(const uint8_t *ssid, uint8_t len, const Cred *c) {
	WifiCfg cfg;
	WifiCfgInit(&cfg, ssid, len, c->key, 1);
	cfg.wepLen = c->wepLen;
	cfg.wepShared = c->wepShared;
	writeFile("\p" kWifiCfgFileName, 'OS9L', 'pref', &cfg, sizeof(cfg));
	memset(&cfg, 0, sizeof(cfg));
}

static int savedNetwork(WifiCfg *cfg) {
	return readFile("\p" kWifiCfgFileName, cfg, sizeof(*cfg)) && WifiCfgValid(cfg);
}

static void credFromCfg(const WifiCfg *cfg, Cred *c) {
	memcpy(c->key, cfg->pmk, 32);
	c->wepLen = cfg->wepLen;
	c->wepShared = cfg->wepShared;
}

/* ------------------------------------------------------------------ join */

static int inIbss(void) {
	uint8_t b = 0;
	return call(1, kBcmStsGetIbss, &b) == noErr && b;
}

/* With WEP and open authentication the join itself never tests the key:
 * the AP associates anyone. So ask for traffic -- a DHCP DISCOVER, which the
 * router answers -- and see whether what comes back decrypts. Silence proves
 * nothing either way, and is let through. */
static OSErr checkWepKey(void) {
	BcmStsState st;
	unsigned long end = TickCount() + 3 * 60, probe = 0;
	do {
		if ((long)(TickCount() - probe) >= 0) {
			(void)call(0, kBcmCtlDhcpProbe, NULL);
			probe = TickCount() + 60;
		}
		idle(10);
		if (getState(&st) != noErr) return kWTimedOut;
		if (!st.linkUp) return kWBadKey;
		if (st.rxDecryptOk > 0) return noErr;
		if (st.rxDecryptFailed >= 3) break;
	} while ((long)(TickCount() - end) < 0);
	if (st.rxDecryptOk == 0 && st.rxDecryptFailed > 0) {
		(void)call(0, kBcmCtlDisconnect, NULL);
		return kWBadKey;
	}
	return noErr;
}

/* Join the strongest BSS called `ssid` with this credential. */
static OSErr join(const uint8_t *ssid, uint8_t len, const Cred *cred, int fresh) {
	const BcmStsBssEntry *best = NULL;
	BcmCtlPmkReq pk;
	BcmCtlWepReq wk;
	BcmCtlJoinReq jr;
	BcmStsState st;
	unsigned long end;
	int associated = 0;
	uint32_t i;

	if (!cardStarted() && startCard() != noErr) return kWNoCard;
	if (getState(&st) == noErr && st.linkUp && st.ssidLen == len &&
	    memcmp(st.ssid, ssid, len) == 0 && fresh == 0) {
		/* Already on it -- with this password? The driver's PMK is the
		 * one that worked; a different one gets a real rejoin. */
		WifiCfg cfg;
		int same = savedNetwork(&cfg) && cfg.ssidLen == len &&
		           memcmp(cfg.ssid, ssid, len) == 0 && memcmp(cfg.pmk, cred->key, 32) == 0 &&
		           cfg.wepLen == cred->wepLen;
		memset(&cfg, 0, sizeof(cfg));
		if (same) return noErr;
	}
	if (getState(&st) == noErr && st.mlmeState != kBcmMlmeIdle) disconnectAndWait();
	scanIfIdle(fresh);
	if (getList() != noErr) return kWTimedOut;
	/* An access point by that name, strongest first; else a computer-to-
	 * computer network by that name. */
	for (i = 0; i < gList.count && i < 32; i++) {
		const BcmStsBssEntry *e = &gList.entries[i];
		if (e->ssidLen == len && memcmp(e->ssid, ssid, len) == 0 &&
		    (best == NULL || (best->capability & kCapIbss) > (e->capability & kCapIbss) ||
		     ((best->capability & kCapIbss) == (e->capability & kCapIbss) && e->rssi > best->rssi)))
			best = e;
	}
	if (best == NULL) {                     /* just appeared, or hidden: ask by name */
		scanFor(ssid, len);
		if (getList() == noErr)
			for (i = 0; i < gList.count && i < 32; i++) {
				const BcmStsBssEntry *e = &gList.entries[i];
				if (e->ssidLen == len && memcmp(e->ssid, ssid, len) == 0 &&
				    (best == NULL || e->rssi > best->rssi)) best = e;
			}
	}
	if (best == NULL) return kWTimedOut;
	if (!best->joinable) return kWBadAuth;  /* enterprise, WPA3, PMF required */

	memset(&pk, 0, sizeof(pk));
	memset(&wk, 0, sizeof(wk));
	if (cred->wepLen) {
		memcpy(wk.key, cred->key, cred->wepLen);
		wk.len = cred->wepLen;
		wk.shared = cred->wepShared;
	} else {
		memcpy(pk.pmk, cred->key, 32);
	}
	(void)call(0, kBcmCtlSetPmk, &pk);
	(void)call(0, kBcmCtlSetWep, &wk);
	memset(&pk, 0, sizeof(pk));
	memset(&wk, 0, sizeof(wk));
	memcpy(jr.bssid, best->bssid, 6);
	if (call(0, kBcmCtlJoin, &jr) != noErr) return isSecure(best) ? kWBadKey : kWTimedOut;

	end = TickCount() + (gQuiet ? 8 : 20) * 60;
	do {
		idle(10);
		if (getState(&st) != noErr) return kWTimedOut;
		/* The key check asks a DHCP server; a computer-to-computer network
		 * has none, so there the key cannot be tested this way. */
		if (st.linkUp) return st.wep && !inIbss() ? checkWepKey() : noErr;
		/* The driver clears dropReason when a join starts and sets it only on
		 * losing an association, so it shows one that came and went between
		 * two polls: the test AP's hostapd deauthenticates a wrong WPA password
		 * 0.1 s after associating, and the driver's own retries keep the
		 * state from ever settling on Idle. */
		if (st.mlmeState == kBcmMlmeAssociated || st.dropReason != 0) associated = 1;
		/* Refused outright. 15: the shared key challenge failed, a wrong
		 * key. 13: authentication the AP does not do. */
		if (!associated && st.mlmeState == kBcmMlmeIdle && st.failStatus != 0)
			return st.failStatus == 15 ? kWBadKey :
			       st.failStatus == 13 ? kWBadAuth : kWTimedOut;
		/* Associated, then dropped before the keys were in place: the
		 * access point refused the handshake -- the password is wrong. */
		if (associated && st.mlmeState == kBcmMlmeIdle) return kWBadKey;
	} while ((long)(TickCount() - end) < 0);
	(void)call(0, kBcmCtlDisconnect, NULL);
	return associated && isSecure(best) ? kWBadKey : kWTimedOut;
}

/* The WPA2 PMK from what the user typed: 64 hex digits are the PMK itself,
 * 8..63 characters a passphrase (PBKDF2-SHA1 over the SSID, 4096 rounds). */
static int pmkFrom(const char *pw, const uint8_t *ssid, uint8_t len, uint8_t pmk[32]) {
	size_t n = strlen(pw), i;
	if (n == 64) {
		for (i = 0; i < 64; i++) {
			char c = pw[i];
			int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
			        c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
			if (v < 0) break;
			if (i & 1) pmk[i / 2] |= (uint8_t)v; else pmk[i / 2] = (uint8_t)(v << 4);
		}
		if (i == 64) return 1;
	}
	if (n < 8 || n > 63) return 0;
	Pbkdf2Sha1((const uint8_t *)pw, (uint32_t)n, ssid, len, 4096, pmk, 32);
	return 1;
}

/* ------------------------------------------------------------- the exports */

UInt32 WirelessAPIVersion(void);
UInt32 WirelessAPIVersion(void) { TRACE("APIVersion"); return 0x01308000; }
UInt32 WirelessGetVersionAPI(void);
UInt32 WirelessGetVersionAPI(void) { TRACE("GetVersionAPI"); return 0x01308000; }

OSStatus WirelessConnect(WRef *outRef, long flags);
OSStatus WirelessConnect(WRef *outRef, long flags) { TRACE("Connect");
	if (flags != 0) return kWNoCard;
	if (outRef == NULL) return paramErr;
	if (openDriver() != noErr) return kWNoCard;
	*outRef = gDriver;
	return noErr;
}

OSStatus WirelessDisconnect(WRef h);
OSStatus WirelessDisconnect(WRef h) { TRACE("Disconnect"); (void)h; return noErr; }

OSStatus WirelessRON(WRef h);
OSStatus WirelessRON(WRef h) { TRACE("RON"); (void)h; return noErr; }
OSStatus WirelessROFF(WRef h);
OSStatus WirelessROFF(WRef h) { TRACE("ROFF"); (void)h; return noErr; }

OSStatus WirelessStatus(WRef h, UInt32 *outFlags, UInt8 *outAPMode);
OSStatus WirelessStatus(WRef h, UInt32 *outFlags, UInt8 *outAPMode) { TRACE("Status");
	(void)h;
	if (openDriver() != noErr) return kWNoCard;
	if (outFlags) *outFlags = shared()->radioOff ? 0x0001 : 0;
	if (outAPMode) {
		BcmStsState st;
		*outAPMode = (UInt8)(cardStarted() && getState(&st) == noErr && st.apMode);
	}
	return noErr;
}

OSStatus WirelessOnOff(WRef h, Boolean on);
OSStatus WirelessOnOff(WRef h, Boolean on) { TRACE("OnOff");
	Shared *sh = shared();
	WifiCfg cfg;
	(void)h;
	if (!on) {
		sh->radioOff = 1;
		(void)call(0, kBcmCtlDisconnect, NULL);
		return noErr;
	}
	sh->radioOff = 0;
	{
		/* A wake request: nothing unless a wake from sleep failed to bring the
		 * card back, in which case the driver tries again now. */
		UInt32 wake = 0;
		(void)call(0, kBcmCtlPower, &wake);
	}
	if (!cardStarted() && startCard() != noErr) return kWNoCard;
	/* Back on: the network joined last, as Apple's driver did. */
	if (savedNetwork(&cfg) && cfg.autoConnect) {
		Cred c;
		credFromCfg(&cfg, &c);
		(void)join(cfg.ssid, cfg.ssidLen, &c, 1);
		memset(&c, 0, sizeof(c));
	}
	memset(&cfg, 0, sizeof(cfg));
	return noErr;
}

OSStatus WirelessGetLinkQuality(WRef h, WLinkQuality *q);
OSStatus WirelessGetLinkQuality(WRef h, WLinkQuality *q) { TRACE("GetLinkQuality");
	BcmStsState st;
	(void)h;
	if (q == NULL) return paramErr;
	memset(q, 0, sizeof(*q));
	q->mode = 1;
	if (shared()->radioOff || !cardStarted()) { q->status = kStatusRadioOff; return noErr; }
	if (getState(&st) != noErr) return kWNoCard;
	if (st.apMode) {                        /* we are the base station */
		q->mode = 2;
		q->status = kStatusBaseStation;
		q->quality = 92;
		q->signal = hermes(-30);
		q->noise = hermes(kNoiseDbm);
		memcpy(q->bssid, st.bssid, 6);
		memcpy(q->ssid, st.ssid, st.ssidLen > 32 ? 32 : st.ssidLen);
		q->txRate = 54 / 2;
		return noErr;
	}
	if (inIbss()) q->mode = 4;              /* computer to computer */
	if (st.mlmeState == kBcmMlmeAssociated && st.linkUp) {
		int snr = st.rssi ? st.rssi - kNoiseDbm : 0;
		q->status = kStatusConnected;
		q->quality = (UInt16)(snr < 0 ? 0 : snr > 92 ? 92 : snr);
		q->signal = hermes(st.rssi);
		q->noise = hermes(kNoiseDbm);
		memcpy(q->bssid, st.bssid, 6);
		memcpy(q->ssid, st.ssid, st.ssidLen > 32 ? 32 : st.ssidLen);
		q->txRate = st.txRate == 11 ? 6 : (UInt16)(st.txRate / 2);
	} else {
		q->status = kStatusDisconnect;
	}
	return noErr;
}

OSStatus WirelessGetConfig(WRef h, void *cfg);
OSStatus WirelessGetConfig(WRef h, void *cfg) { TRACE("GetConfig");
	BcmStsMac m;
	UInt8 *c = (UInt8 *)cfg;
	(void)h;
	if (cfg == NULL) return paramErr;
	memset(&m, 0, sizeof(m));
	(void)call(1, kBcmStsGetMac, &m);
	memcpy(c + 2, m.mac, 6);
	memset(c + 8, 0, 34);
	return noErr;
}

static int byStrength(const WScanEntry *a, const WScanEntry *b) {
	return (int)b->signal - (int)a->signal;
}

OSStatus WirelessScanMerge(WRef h, WScanEntry *list, long *ioCount, long passes, long delayTicks);
OSStatus WirelessScanMerge(WRef h, WScanEntry *list, long *ioCount, long passes, long delayTicks) { TRACE("ScanMerge");
	long cap, n = 0, i, j;
	BcmStsBssEntry cur;
	(void)h; (void)passes; (void)delayTicks;
	if (list == NULL || ioCount == NULL) return paramErr;
	cap = *ioCount;
	*ioCount = 0;
	if (shared()->radioOff || !cardStarted()) return noErr;
	if (gQuiet) {
		/* The control strip, in the middle of someone's mouse click: never
		 * wait for a scan. What is known now goes in the menu, and a fresh
		 * scan starts for next time if this list is over a minute old. Only
		 * an idle card's scan, which empties the list first, is waited for. */
		BcmStsState st;
		unsigned long end = TickCount() + 6 * 60;
		kick(60 * 60);
		while (getState(&st) == noErr && st.mlmeState == kBcmMlmeScanning &&
		       (long)(TickCount() - end) < 0)
			idle(2);
	} else {
		scanIfIdle(1);
	}
	if (getList() != noErr) return noErr;
	/* The network we are on, in case its beacon aged out of the list. */
	memset(&cur, 0, sizeof(cur));
	if (call(1, kBcmStsGetBssInfo, &cur) == noErr && cur.ssidLen) {
		for (i = 0; i < (long)gList.count; i++)
			if (memcmp(gList.entries[i].bssid, cur.bssid, 6) == 0) break;
		if (i == (long)gList.count && gList.count < 32) gList.entries[gList.count++] = cur;
	}
	for (i = 0; i < (long)gList.count && i < 32 && n < cap; i++) {
		const BcmStsBssEntry *e = &gList.entries[i];
		WScanEntry *w = &list[n];
		uint8_t k, named = 0;
		/* A hidden network's beacon has no name (empty, or zeros): not in
		 * the menu, as with Apple's. Joined by name with Other... */
		for (k = 0; k < e->ssidLen && k < 32; k++) if (e->ssid[k]) named = 1;
		if (!named) continue;
		memset(w, 0, sizeof(*w));
		w->channel = e->channel;
		w->signal = hermes(e->rssi);
		w->noise = hermes(kNoiseDbm);
		memcpy(w->bssid, e->bssid, 6);
		w->beaconInterval = e->beaconInterval;
		w->capability = (UInt16)(e->capability & 0x00FF);
		if (isSecure(e)) w->capability |= kCapPrivacy;
		memcpy(w->ssid, e->ssid, e->ssidLen > 32 ? 32 : e->ssidLen);
		n++;
	}
	/* Strongest first, as Apple's did (insertion sort: 32 at most). */
	for (i = 1; i < n; i++) {
		WScanEntry t = list[i];
		for (j = i; j > 0 && byStrength(&list[j - 1], &t) > 0; j--) list[j] = list[j - 1];
		list[j] = t;
	}
	*ioCount = n;
	return noErr;
}

OSStatus WirelessScan(WRef h, WScanEntry *list, long *ioCount);
OSStatus WirelessScan(WRef h, WScanEntry *list, long *ioCount) { TRACE("Scan");
	return WirelessScanMerge(h, list, ioCount, 1, 0);
}

OSStatus WirelessAuthenticate(WRef h, const char *ssid, const char *password);
/* Is the network called `ssid` WEP (privacy without a WPA or RSN element)? */
static int isWepNetwork(const uint8_t *ssid, uint8_t len) {
	uint32_t i;
	scanIfIdle(0);
	if (getList() != noErr) return 0;
	for (i = 0; i < gList.count && i < 32; i++) {
		const BcmStsBssEntry *e = &gList.entries[i];
		if (e->ssidLen == len && memcmp(e->ssid, ssid, len) == 0)
			return !e->hasRsn && !e->hasWpa && (e->capability & kCapPrivacy);
	}
	return 0;
}

static int hexVal(char c) {
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* 10 or 26 hex digits to a 5- or 13-byte key. */
static int wepHex(const char *s, size_t n, uint8_t *out) {
	size_t i;
	if (n != 10 && n != 26) return 0;
	for (i = 0; i < n; i++) {
		int v = hexVal(s[i]);
		if (v < 0) return 0;
		if (i & 1) out[i / 2] |= (uint8_t)v; else out[i / 2] = (uint8_t)(v << 4);
	}
	return (int)(n / 2);
}

/* What Apple's driver did with a WEP password (AirPort_Driver.code,
 * WirelessAuthenticate): a key written out as one -- $ or 0x and 10 or 26 hex
 * digits, or 5 or 13 characters in double quotes -- is used as it stands.
 * Anything else is first a password for Apple's MD5 hash (40-bit, then
 * 104-bit, the AirPort Base Station's "network password"), then the key itself
 * if it is shaped like one. Each with shared key authentication first and
 * open if the AP doesn't do shared. */
static OSErr joinWep(const uint8_t *ssid, uint8_t len, const char *pw, Cred *ok) {
	size_t n = strlen(pw);
	Cred c;
	OSErr err;
	int k;
	memset(&c, 0, sizeof(c));
	c.wepShared = 1;
	if ((pw[0] == '$' && (k = wepHex(pw + 1, n - 1, c.key)) != 0) ||
	    (n > 2 && pw[0] == '0' && (pw[1] == 'x' || pw[1] == 'X') &&
	     (k = wepHex(pw + 2, n - 2, c.key)) != 0)) {
		c.wepLen = (uint8_t)k;
		err = join(ssid, len, &c, 0);
		goto done;
	}
	if (n >= 2 && pw[0] == '"' && pw[n - 1] == '"' && (n - 2 == 5 || n - 2 == 13)) {
		memcpy(c.key, pw + 1, n - 2);
		c.wepLen = (uint8_t)(n - 2);
		err = join(ssid, len, &c, 0);
		goto done;
	}
	AppleWepHash(pw, c.key, 0);
	c.wepLen = 5;
	err = join(ssid, len, &c, 0);
	if (err != kWBadKey) goto done;
	AppleWepHash(pw, c.key, 1);
	c.wepLen = 13;
	err = join(ssid, len, &c, 0);
	if (err != kWBadKey) goto done;
	memset(c.key, 0, sizeof(c.key));
	if ((k = wepHex(pw, n, c.key)) != 0) c.wepLen = (uint8_t)k;
	else if (n == 5 || n == 13) { memcpy(c.key, pw, n); c.wepLen = (uint8_t)n; }
	else goto done;
	err = join(ssid, len, &c, 0);
done:
	if (err == noErr) *ok = c;
	memset(&c, 0, sizeof(c));
	return err;
}

OSStatus WirelessAuthenticate(WRef h, const char *ssid, const char *password) { TRACE("Authenticate");
	Cred c;
	uint8_t len;
	WifiCfg cfg;
	OSStatus err;
	(void)h;
	shared()->radioOff = 0;
	memset(&c, 0, sizeof(c));
	if (ssid == NULL || ssid[0] == 0) {     /* "any network": the one saved */
		if (!savedNetwork(&cfg)) return kWTimedOut;
		credFromCfg(&cfg, &c);
		err = join(cfg.ssid, cfg.ssidLen, &c, 1);
		memset(&cfg, 0, sizeof(cfg));
		memset(&c, 0, sizeof(c));
		return err;
	}
	len = (uint8_t)(strlen(ssid) > 32 ? 32 : strlen(ssid));
	if (password && password[0] && isWepNetwork((const uint8_t *)ssid, len)) {
		err = joinWep((const uint8_t *)ssid, len, password, &c);
	} else {
		if (password && password[0]) {
			if (!pmkFrom(password, (const uint8_t *)ssid, len, c.key))
				return kWBadKey;            /* too short or too long for WPA */
		} else if (savedNetwork(&cfg) && cfg.ssidLen == len && memcmp(cfg.ssid, ssid, len) == 0) {
			credFromCfg(&cfg, &c);          /* no password: the saved one, if any */
		}
		memset(&cfg, 0, sizeof(cfg));
		err = join((const uint8_t *)ssid, len, &c, 0);
	}
	/* Not a computer-to-computer one: WiFi Autojoin joins access points. */
	if (err == noErr && !inIbss()) saveNetwork((const uint8_t *)ssid, len, &c);
	memset(&c, 0, sizeof(c));
	return err;
}

/* §3.5: an opaque block the application keeps with the "driver". */
OSStatus WirelessGetPrefs(WRef h, void *prefs);
OSStatus WirelessGetPrefs(WRef h, void *prefs) { TRACE("GetPrefs");
	Shared *sh = shared();
	(void)h;
	if (prefs == NULL) return paramErr;
	if (!sh->havePrefs) {
		if (!readFile("\pos9lives AirPort Prefs", sh->prefs, sizeof(sh->prefs))) {
			memset(sh->prefs, 0, sizeof(sh->prefs));
			sh->prefs[1] = 5;
		}
		sh->havePrefs = 1;
	}
	memcpy(prefs, sh->prefs, sizeof(sh->prefs));
	return noErr;
}

OSStatus WirelessSetPrefs(WRef h, const void *prefs);
OSStatus WirelessSetPrefs(WRef h, const void *prefs) { TRACE("SetPrefs");
	Shared *sh = shared();
	(void)h;
	if (prefs == NULL) return paramErr;
	memcpy(sh->prefs, prefs, sizeof(sh->prefs));
	sh->prefs[0] = 0; sh->prefs[1] = 5;     /* the version, as Apple's forced it */
	sh->havePrefs = 1;
	writeFile("\pos9lives AirPort Prefs", 'o9wa', 'pref', sh->prefs, sizeof(sh->prefs));
	return noErr;
}

OSStatus WirelessGetACL(WRef h, void *acl);
OSStatus WirelessGetACL(WRef h, void *acl) { TRACE("GetACL"); (void)h; if (acl) memset(acl, 0, 13312); return noErr; }
OSStatus WirelessSetACL(WRef h, const void *acl);
OSStatus WirelessSetACL(WRef h, const void *acl) { TRACE("SetACL"); (void)h; (void)acl; return noErr; }

OSStatus WirelessGetPreferredChannels(WRef h, UInt32 *outMask);
OSStatus WirelessGetPreferredChannels(WRef h, UInt32 *outMask) { TRACE("GetPreferredChannels");
	(void)h;
	if (outMask) *outMask = 0x07FF;         /* channels 1-11 */
	return noErr;
}

/* The quietest of 1, 6 and 11 (Apple's weighed every channel; these three
 * are the ones that don't overlap). */
long WirelessGetBestAPChannel(WRef h);
long WirelessGetBestAPChannel(WRef h) { TRACE("GetBestAPChannel");
	static const int kCh[3] = { 1, 6, 11 };
	long load[3] = { 0, 0, 0 };
	uint32_t i;
	int k, best = 2;
	(void)h;
	if (cardStarted()) { scanIfIdle(0); (void)getList(); }
	for (i = 0; i < gList.count && i < 32; i++) {
		const BcmStsBssEntry *e = &gList.entries[i];
		long w = e->rssi ? 100 + e->rssi : 10;      /* stronger counts more */
		for (k = 0; k < 3; k++) {
			int d = (int)e->channel - kCh[k];
			if (d < 0) d = -d;
			if (d < 5) load[k] += w * (5 - d);
		}
	}
	for (k = 0; k < 3; k++) if (load[k] < load[best]) best = k;
	return kCh[best];
}

/* A computer-to-computer network of our own, open or -- with a password --
 * WEP, the key made from it as Apple's base station did (AppleApKey: $hex,
 * "5 or 13 characters", else the Apple hash). */
OSStatus WirelessCreateIBSS(WRef h, const char *ssid, const char *key, UInt16 channel);
OSStatus WirelessCreateIBSS(WRef h, const char *ssid, const char *key, UInt16 channel) { TRACE("CreateIBSS");
	BcmCtlIbssReq r;
	BcmStsState st;
	size_t n = ssid ? strlen(ssid) : 0;
	(void)h;
	if (n == 0 || n > 32) return paramErr;
	shared()->radioOff = 0;
	if (!cardStarted() && startCard() != noErr) return kWNoCard;
	if (channel < 1 || channel > 13) channel = (UInt16)WirelessGetBestAPChannel(h);
	if (getState(&st) == noErr && st.mlmeState != kBcmMlmeIdle) disconnectAndWait();
	memset(&r, 0, sizeof(r));
	memcpy(r.ssid, ssid, n);
	r.ssidLen = (uint8_t)n;
	r.channel = (uint8_t)channel;
	if (key && key[0]) {
		r.keyLen = (uint8_t)AppleApKey(key, r.key);
		if (r.keyLen != 5 && r.keyLen != 13) { memset(&r, 0, sizeof(r)); return kWBadKey; }
	}
	{
		OSErr err = call(0, kBcmCtlCreateIbss, &r);
		memset(&r, 0, sizeof(r));
		return err == noErr ? noErr : kWTimedOut;
	}
}

/* ------------------------------------------------ Software Base Station */

/* docs/airport-re/swbs.md. The card becomes an access point (the driver's AP
 * mode), and Apple's gateway -- "AirPort AP", IPNetRouter inside -- does NAT
 * and DHCP for it, driven by a text file we write, exactly as Apple's library
 * did. Only an Ethernet uplink is supported; Apple's PPP (modem) case, which
 * also moved TCP/IP onto AirPort, is not. */

#define kGatewayType    'appe'
#define kGatewayCreator 'IPnl'
#define kGatewayConfig  "\pAirPort AP Configuration"     /* Apple's STR 151 */

/* The gateway: in Extensions, as Apple installed it, or in Extensions
 * (Disabled), where it can sit to keep it out of startup. */
static OSErr findInFolder(OSType folder, OSType type, OSType creator, FSSpec *out) {
	short v; long d; CInfoPBRec pb; Str63 name; short i;
	if (FindFolder(kOnSystemDisk, folder, kDontCreateFolder, &v, &d) != noErr) return fnfErr;
	for (i = 1; ; i++) {
		memset(&pb, 0, sizeof(pb));
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = v;
		pb.hFileInfo.ioDirID = d;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) return fnfErr;
		if (pb.hFileInfo.ioFlAttrib & ioDirMask) continue;
		if (pb.hFileInfo.ioFlFndrInfo.fdType == type &&
		    pb.hFileInfo.ioFlFndrInfo.fdCreator == creator)
			return FSMakeFSSpec(v, d, name, out);
	}
}

static OSErr findGateway(FSSpec *out) {
	if (findInFolder(kExtensionFolderType, kGatewayType, kGatewayCreator, out) == noErr) return noErr;
	if (findInFolder(kExtensionFolderType, 'APPL', kGatewayCreator, out) == noErr) return noErr;
	return findInFolder(kExtensionDisabledFolderType, kGatewayType, kGatewayCreator, out);
}

static int gatewayRunning(ProcessSerialNumber *psn) {
	ProcessInfoRec info;
	psn->highLongOfPSN = 0;
	psn->lowLongOfPSN = kNoProcess;
	while (GetNextProcess(psn) == noErr) {
		memset(&info, 0, sizeof(info));
		info.processInfoLength = sizeof(info);
		if (GetProcessInformation(psn, &info) == noErr &&
		    info.processSignature == kGatewayCreator &&
		    (info.processType == kGatewayType || info.processType == 'APPL'))
			return 1;
	}
	return 0;
}

/* An AppleEvent 'quit', then up to five seconds for it to go (Apple's §1.6). */
static void quitGateway(void) {
	ProcessSerialNumber psn;
	AEAddressDesc to;
	AppleEvent ev, reply;
	unsigned long end;
	if (!gatewayRunning(&psn)) return;
	if (AECreateDesc(typeProcessSerialNumber, &psn, sizeof(psn), &to) != noErr) return;
	if (AECreateAppleEvent(kCoreEventClass, kAEQuitApplication, &to, kAutoGenerateReturnID,
	                       kAnyTransactionID, &ev) == noErr) {
		(void)AESend(&ev, &reply, kAENoReply, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
		AEDisposeDesc(&ev);
	}
	AEDisposeDesc(&to);
	end = TickCount() + 300;
	while (gatewayRunning(&psn) && (long)(TickCount() - end) < 0) idle(10);
}

static OSErr launchGateway(const FSSpec *spec) {
	LaunchParamBlockRec lp;
	ProcessSerialNumber psn;
	unsigned long end;
	OSErr err;
	memset(&lp, 0, sizeof(lp));
	lp.launchBlockID = extendedBlock;
	lp.launchEPBLength = extendedBlockLen;
	lp.launchControlFlags = launchContinue | launchNoFileFlags | launchDontSwitch;
	lp.launchAppSpec = (FSSpecPtr)spec;
	err = LaunchApplication(&lp);
	if (err != noErr) return err;
	/* Apple waited while it ran, at most five seconds: long enough for it to
	 * read the file and plumb the AirPort interface, or to quit on #quit. */
	end = TickCount() + 300;
	while (gatewayRunning(&psn) && (long)(TickCount() - end) < 0) idle(30);
	return noErr;
}

/* What the uplink is: TCP/IP's live interface, and the first Ethernet port
 * that is not ours (OT does not say which port TCP/IP is on). */
typedef struct Uplink {
	int    have;
	char   userName[64];        /* "Built-in Ethernet" */
	char   ifName[40];          /* module name + 0, the gateway's interface name */
	UInt32 ip, mask, router, dns;
	char   domain[64];
	char   radioName[64];       /* our port's user name, "AirPort" */
} Uplink;

static void getUplink(Uplink *u) {
	OTPortRecord port;
	InetInterfaceInfo info;
	OTItemCount i;
	memset(u, 0, sizeof(*u));
	strcpy(u->radioName, "AirPort");
	if (InitOpenTransport() != noErr) return;
	for (i = 0; OTGetIndexedPort(&port, i); i++) {
		Str255 un;
		if (port.fPortFlags & kOTPortIsDisabled) continue;
		if (strcmp(port.fModuleName, "radio") == 0) {
			OTGetUserPortNameFromPortRef(port.fRef, un);
			if (un[0] && un[0] < sizeof(u->radioName)) { memcpy(u->radioName, un + 1, un[0]); u->radioName[un[0]] = 0; }
			continue;
		}
		if (OTGetDeviceTypeFromPortRef(port.fRef) != kOTEthernetDevice || u->ifName[0]) continue;
		OTGetUserPortNameFromPortRef(port.fRef, un);
		if (un[0] && un[0] < sizeof(u->userName)) { memcpy(u->userName, un + 1, un[0]); u->userName[un[0]] = 0; }
		else strcpy(u->userName, port.fPortName);
		strncpy(u->ifName, port.fModuleName, sizeof(u->ifName) - 2);
		strcat(u->ifName, "0");
	}
	memset(&info, 0, sizeof(info));
	if (OTInetGetInterfaceInfo(&info, kDefaultInetInterface) == noErr && info.fAddress) {
		u->ip = info.fAddress;
		u->mask = info.fNetmask;
		u->router = info.fDefaultGatewayAddr;
		u->dns = info.fDNSAddr;
		strncpy(u->domain, info.fDomainName, sizeof(u->domain) - 1);
		u->have = u->ifName[0] != 0;
	}
	CloseOpenTransport();
}

/* No C library here: two appenders are all the config text needs. */
static char *cat(char *p, const char *s) {
	while (*s) *p++ = *s++;
	return p;
}

static char *ipText(char *p, UInt32 a) {
	int i, v;
	for (i = 3; i >= 0; i--) {
		v = (int)((a >> (8 * i)) & 255);
		if (v >= 100) *p++ = (char)('0' + v / 100);
		if (v >= 10) *p++ = (char)('0' + v / 10 % 10);
		*p++ = (char)('0' + v % 10);
		if (i) *p++ = '.';
	}
	return p;
}

/* Apple's §1.3 text for an Ethernet uplink, in the shape Apple's library
 * wrote for a DHCP-configured Ethernet: the uplink as 0.0.0.0 (the gateway
 * adds NAT to the interface TCP/IP already has), no route for it, a
 * Default-Gateway of 0.0.0.0. The AirPort side is 10.0.1.1/24, DHCP
 * 10.0.1.2-50. One change: Apple's code read the DNS servers through a bug
 * (an address byte used as a pointer; swbs.md), so its DHCP clients got junk
 * or nothing. We hand them TCP/IP's real DNS server and domain. */
static OSErr writeGatewayConfig(const Uplink *u) {
	static char t[1536];
	char *p = t;
	FSSpec spec; short ref; long n; OSErr err;
	p = cat(p, "! AP 1.1.1\r#addOnly\r#forwardingAutomatic\r#dialOnDemandOff\r#DHCPServerOn\r");
	if (u->ifName[0]) {
		p = cat(p, "+interface\\"); p = cat(p, u->userName); *p++ = '\\';
		p = cat(p, u->ifName); p = cat(p, "\\0.0.0.0\\0.0.0.0\\masquerading\\\r");
	}
	p = cat(p, "+interface\\"); p = cat(p, u->radioName);
	p = cat(p, "\\radio0\\10.0.1.1\\255.255.255.0\\\r");
	p = cat(p, "+route\\Direct\\10.0.1.0\\10.0.1.1\\\r");
	p = cat(p, "+route\\Default-Gateway\\0.0.0.0\\0.0.0.0\\\r");
	p = cat(p, "+dhcpDynamic\\10.0.1.1\\10.0.1.2\\10.0.1.50\\\r");
	p = cat(p, "+dhcpLeaseOptions\\10.0.1.1\\255.255.255.0\\10.0.1.1\\0.0.0.0");
	if (u->dns) { *p++ = ','; p = ipText(p, u->dns); }
	p = cat(p, "\\00001518\\076A7000\\"); p = cat(p, u->domain); p = cat(p, "\\\r#end\r");
	n = p - t;
	err = prefsFile(kGatewayConfig, &spec);
	if (err != noErr) return err;
	(void)FSpCreate(&spec, kGatewayCreator, 'TEXT', smSystemScript);
	if ((err = FSpOpenDF(&spec, fsWrPerm, &ref)) != noErr) return err;
	(void)SetEOF(ref, 0);
	err = FSWrite(ref, &n, t);
	FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
	return err;
}

/* §1.5: "#quit" and "#end" in front, so the gateway quits at once if it
 * starts at boot, the old content kept behind them. */
static void neuterGatewayConfig(void) {
	static char t[2048];
	static const char q[] = "#quit\r#end\r";
	FSSpec spec; short ref; long n = sizeof(t) - sizeof(q), m;
	if (prefsFile(kGatewayConfig, &spec) != noErr || FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr) return;
	memcpy(t, q, sizeof(q) - 1);
	(void)FSRead(ref, &n, t + sizeof(q) - 1);
	m = n + (long)sizeof(q) - 1;
	(void)SetFPos(ref, fsFromStart, 0);
	(void)FSWrite(ref, &m, t);
	FSClose(ref);
	(void)FlushVol(NULL, spec.vRefNum);
}

OSStatus WirelessAPEnable(WRef h, const char *ssid, const char *key, UInt16 channel);
OSStatus WirelessAPEnable(WRef h, const char *ssid, const char *key, UInt16 channel) { TRACE("APEnable");
	BcmCtlApReq r;
	BcmStsState st;
	size_t n = ssid ? strlen(ssid) : 0;
	OSErr err;
	if (n == 0 || n > 32) return paramErr;
	shared()->radioOff = 0;
	if (!cardStarted() && startCard() != noErr) return kWNoCard;
	if (getState(&st) == noErr && st.apMode) (void)call(0, kBcmCtlStopAp, NULL);
	if (getState(&st) == noErr && st.mlmeState != kBcmMlmeIdle) disconnectAndWait();
	if (channel < 1 || channel > 13) channel = (UInt16)WirelessGetBestAPChannel(h);
	memset(&r, 0, sizeof(r));
	memcpy(r.ssid, ssid, n);
	r.ssidLen = (uint8_t)n;
	r.channel = (uint8_t)channel;
	r.keyLen = (uint8_t)AppleApKey(key, r.key);
	err = call(0, kBcmCtlStartAp, &r);
	memset(&r, 0, sizeof(r));
	return err == noErr ? noErr : kWBadReply;
}

OSStatus WirelessAPDisable(WRef h);
OSStatus WirelessAPDisable(WRef h) { TRACE("APDisable");
	(void)h;
	if (!cardStarted()) return noErr;
	return call(0, kBcmCtlStopAp, NULL) == noErr ? noErr : kWBadReply;
}

/* Apple's reasons (STR# 8103): 1 not set up yet, 2 no gateway, 7 TCP/IP is
 * already on AirPort -- the base station shares another connection. */
Boolean WirelessSWAPPossible(WRef h, FSSpec *gateway, UInt32 *outReason, Boolean checkPrefs);
Boolean WirelessSWAPPossible(WRef h, FSSpec *gateway, UInt32 *outReason, Boolean checkPrefs) { TRACE("SWAPPossible");
	FSSpec spec;
	uint8_t ipBound = 0;
	BcmStsState st;
	UInt8 prefs[512];
	UInt32 reason = 0;
	if (findGateway(&spec) != noErr) reason = 2;
	else if (cardStarted() && getState(&st) == noErr && !st.apMode &&
	         call(1, kBcmStsIpBound, &ipBound) == noErr && ipBound) reason = 7;
	else if (checkPrefs) {
		(void)WirelessGetPrefs(h, prefs);
		if (prefs[95] == 0) reason = 1;
	}
	if (gateway && reason != 2) *gateway = spec;
	if (outReason) *outReason = reason;
	return reason == 0;
}

OSStatus WirelessSWAPEnable(WRef h);
OSStatus WirelessSWAPEnable(WRef h) { TRACE("SWAPEnable");
	FSSpec gw;
	UInt32 reason;
	UInt8 prefs[512];
	char ssid[33], pw[33];
	UInt16 ch;
	Uplink u;
	OSStatus err;
	if (!WirelessSWAPPossible(h, &gw, &reason, true)) return noErr;   /* as Apple's: 0 */
	(void)WirelessGetPrefs(h, prefs);
	quitGateway();
	getUplink(&u);
	if ((err = writeGatewayConfig(&u)) != noErr) return err;
	memcpy(ssid, prefs + 28, 32); ssid[32] = 0;
	memcpy(pw, prefs + 60, 32);   pw[32] = 0;
	if (ssid[0] == 0) strcpy(ssid, "Software Base Station");
	ch = (UInt16)(prefs[92] << 8 | prefs[93]);
	if (ch == 0) ch = 11;
	err = WirelessAPEnable(h, ssid, pw, ch);
	memset(pw, 0, sizeof(pw));
	prefs[96] = 0;                  /* TCP/IP is left alone: nothing to restore */
	if (err == noErr) { prefs[94] = 1; (void)WirelessSetPrefs(h, prefs); }
	else return err;
	return launchGateway(&gw);
}

OSStatus WirelessSWAPDisable(WRef h);
OSStatus WirelessSWAPDisable(WRef h) { TRACE("SWAPDisable");
	UInt8 prefs[512];
	OSStatus err;
	quitGateway();
	neuterGatewayConfig();
	(void)WirelessGetPrefs(h, prefs);
	err = WirelessAPDisable(h);
	if (err == noErr) { prefs[94] = 0; (void)WirelessSetPrefs(h, prefs); }
	return err;
}

/* Hardware base station modem control (UDP to 10.0.1.1): not ported. */
OSStatus WirelessAP_Dial(UInt32 ip);
OSStatus WirelessAP_Dial(UInt32 ip) { TRACE("AP_Dial"); (void)ip; return kWTimedOut; }
OSStatus WirelessAP_Hangup(UInt32 ip);
OSStatus WirelessAP_Hangup(UInt32 ip) { TRACE("AP_Hangup"); (void)ip; return kWTimedOut; }
OSStatus WirelessAP_DialDynamic(UInt32 ip, ConstStr255Param a, ConstStr255Param b,
                                ConstStr255Param c, ConstStr255Param d);
OSStatus WirelessAP_DialDynamic(UInt32 ip, ConstStr255Param a, ConstStr255Param b,
                                ConstStr255Param c, ConstStr255Param d) {
	(void)ip; (void)a; (void)b; (void)c; (void)d;
	return kWTimedOut;
}

/* ---------------------------------------------------- the resource file */

static short gResRef = -1;

/* Apple's AirPort Driver file: in Extensions, or Extensions (Disabled). */
static OSErr findAppleFile(FSSpec *out) {
	short v; long sys, dirs[2]; int k;
	CInfoPBRec pb;
	Str63 name;
	OSErr err = FindFolder(kOnSystemDisk, kExtensionFolderType, kDontCreateFolder, &v, &dirs[0]);
	if (err != noErr) return err;
	dirs[1] = 0;
	if (FindFolder(kOnSystemDisk, kSystemFolderType, kDontCreateFolder, &v, &sys) == noErr) {
		memset(&pb, 0, sizeof(pb));
		pb.dirInfo.ioNamePtr = (StringPtr)"\pExtensions (Disabled)";
		pb.dirInfo.ioVRefNum = v;
		pb.dirInfo.ioDrDirID = sys;
		if (PBGetCatInfoSync(&pb) == noErr && (pb.dirInfo.ioFlAttrib & 0x10)) dirs[1] = pb.dirInfo.ioDrDirID;
	}
	for (k = 0; k < 2; k++) {
		short i;
		if (!dirs[k]) continue;
		for (i = 1; i < 2000; i++) {
			memset(&pb, 0, sizeof(pb));
			pb.hFileInfo.ioNamePtr = name;
			pb.hFileInfo.ioVRefNum = v;
			pb.hFileInfo.ioDirID = dirs[k];
			pb.hFileInfo.ioFDirIndex = i;
			if (PBGetCatInfoSync(&pb) != noErr) break;
			if (pb.hFileInfo.ioFlAttrib & 0x10) continue;
			if (pb.hFileInfo.ioFlFndrInfo.fdType == 'ndrv' &&
			    (pb.hFileInfo.ioFlFndrInfo.fdCreator == '1wdr' ||
			     pb.hFileInfo.ioFlFndrInfo.fdCreator == '1wpc'))
				return FSMakeFSSpec(v, dirs[k], name, out);
		}
	}
	return fnfErr;
}

OSErr WirelessOpenResFile(Boolean makeCurrent);
OSErr WirelessOpenResFile(Boolean makeCurrent) { TRACE("OpenResFile");
	FSSpec spec;
	short saved;
	if (gResRef != -1) return noErr;
	if (findAppleFile(&spec) != noErr) return resFNotFound;
	saved = CurResFile();
	gResRef = FSpOpenResFile(&spec, fsRdPerm);
	if (gResRef == -1) return ResError() ? ResError() : resFNotFound;
	if (!makeCurrent) UseResFile(saved);
	return noErr;
}

OSErr WirelessCloseResFile(void);
OSErr WirelessCloseResFile(void) { TRACE("CloseResFile");
	if (gResRef != -1) CloseResFile(gResRef);
	gResRef = -1;
	return ResError();
}

OSErr WirelessUseResFile(void);
OSErr WirelessUseResFile(void) { TRACE("UseResFile"); return WirelessOpenResFile(true); }
OSErr WirelessDontUseResFile(void);
OSErr WirelessDontUseResFile(void) { TRACE("DontUseResFile"); return WirelessCloseResFile(); }

/* The "Other..." dialog (DLOG 8101 from Apple's file): it only collects a
 * network name (item 8) and password (item 4); the application joins. */
OSStatus WirelessPromptForOther(const Rect *anchor, char *name, long nameMax,
                                char *password, long pwMax, Boolean fromStrip,
                                ModalFilterProcPtr filter);
OSStatus WirelessPromptForOther(const Rect *anchor, char *name, long nameMax,
                                char *password, long pwMax, Boolean fromStrip,
                                ModalFilterProcPtr filter) {
	DialogPtr d;
	DialogItemIndex hit = 0;
	ControlHandle c;
	ModalFilterUPP upp = NULL;
	Size n = 0;
	short saved = CurResFile();
	(void)anchor; (void)fromStrip;

	if (WirelessOpenResFile(true) != noErr) return resFNotFound;
	d = GetNewDialog(8101, NULL, (WindowPtr)-1);
	if (d == NULL) { UseResFile(saved); WirelessCloseResFile(); return resNotFound; }
	(void)SetDialogDefaultItem(d, 1);
	(void)SetDialogCancelItem(d, 2);
	if (GetDialogItemAsControl(d, 8, &c) == noErr) (void)SetKeyboardFocus(GetDialogWindow(d), c, kControlFocusNextPart);
	if (filter) upp = NewModalFilterUPP(filter);
	ShowWindow(GetDialogWindow(d));
	while (hit != 1 && hit != 2) ModalDialog(upp, &hit);
	if (hit == 1) {
		if (name && nameMax > 0 && GetDialogItemAsControl(d, 8, &c) == noErr &&
		    GetControlData(c, 0, kControlEditTextTextTag, nameMax - 1, name, &n) == noErr)
			name[n < nameMax ? n : nameMax - 1] = 0;
		else if (name) name[0] = 0;
		n = 0;
		if (password && pwMax > 0 && GetDialogItemAsControl(d, 4, &c) == noErr &&
		    GetControlData(c, 0, kControlEditTextPasswordTag, pwMax - 1, password, &n) == noErr)
			password[n < pwMax ? n : pwMax - 1] = 0;
		else if (password) password[0] = 0;
	}
	DisposeDialog(d);
	if (upp) DisposeModalFilterUPP(upp);
	UseResFile(saved);
	WirelessCloseResFile();
	return hit == 1 ? noErr : userCanceledErr;
}

/* WirelessGetInfo: one Hermes record, {u16 length in words, u16 rid,
 * data as little-endian words}, as Apple's driver answered it. Only what
 * Apple's applications ask for: the AirPort Setup Assistant reads 0xFD14
 * at start and quits if it cannot; word 1 bit 0 is kept by it as a card
 * capability, set here because this card has it all (128-bit WEP, WPA). */
static void putLE(UInt8 *p, UInt16 v) { p[0] = (UInt8)v; p[1] = (UInt8)(v >> 8); }

OSStatus WirelessGetInfo(WRef h, UInt16 rid, UInt16 lenWords, void *ltv);
OSStatus WirelessGetInfo(WRef h, UInt16 rid, UInt16 lenWords, void *ltv) {
	UInt8 rec[4 + 512];
	UInt16 words;                  /* the Hermes length: data words + 1 */
	long n;
	(void)h;
	TRACE("GetInfo");
	if (ltv == NULL || lenWords == 0) return paramErr;
	if (openDriver() != noErr) return kWNoCard;
	memset(rec, 0, sizeof(rec));
	switch (rid) {
	case 0xFD14:
		words = 4;
		putLE(rec + 6, 0x0001);
		break;
	case 0xFC01: {                 /* our MAC address, as bytes */
		BcmStsMac m;
		memset(&m, 0, sizeof(m));
		if (call(1, kBcmStsGetMac, &m) != noErr) return kWNoCard;
		words = 4;
		memcpy(rec + 4, m.mac, 6);
		break;
	}
	case 0xA000: {                 /* the driver's copy of the prefs */
		Shared *sh = shared();
		if (!sh->havePrefs) return kWNoCard;
		words = 257;
		memcpy(rec + 4, sh->prefs, 512);
		break;
	}
	default:
		return kWNoCard;
	}
	rec[0] = (UInt8)(words >> 8); rec[1] = (UInt8)words;     /* both host order */
	rec[2] = (UInt8)(rid >> 8);   rec[3] = (UInt8)rid;
	n = 2 + (long)words * 2;                                  /* what we have */
	if (n > (long)lenWords * 2 + 2) n = (long)lenWords * 2 + 2;
	memcpy(ltv, rec, (size_t)n);
	return noErr;
}

/* --------------------------------------- exports nothing here calls */

#define STUB(n) OSStatus n(void); OSStatus n(void) { TRACE(#n + 8); return kWNoCard; }
STUB(WirelessKickTCPConfigNoDialog)
STUB(WirelessKickTCPConfig)
STUB(WirelessEncrypt)
STUB(WirelessAP_ScriptBuild)
STUB(WirelessAP_ScriptAppendMenu)
STUB(WirelessAP_Ping)
STUB(WirelessPogoHangup)
STUB(WirelessPing)
STUB(WirelessPutInfo)
STUB(WirelessGetRegulatoryDomains)
STUB(WirelessSWAPGetTCPConfig)

/* §3.7: no hardware base station answers; the application gives up after ten tries. */
OSStatus WirelessAP_GetPPPStatus(UInt32 ip, void *st, void (*idleProc)(void), Boolean twoTries);
OSStatus WirelessAP_GetPPPStatus(UInt32 ip, void *st, void (*idleProc)(void), Boolean twoTries) { TRACE("AP_GetPPPStatus");
	(void)ip; (void)idleProc; (void)twoTries;
	if (st) memset(st, 0, 104);
	return -3162;
}

/* ------------------------------------------ OTPortCfg$radio (TCP/IP's name) */

/* The same container is registered a second time as "OTPortCfg$radio" (see
 * wirelessapi.r), the configuration helper Open Transport loads for our port
 * (fResourceInfo "radio"): the name and icon the TCP/IP control panel shows. */
void OTGetUserPortName(void *port, Boolean includeSlot, Boolean includePort, Str255 name);
void OTGetUserPortName(void *port, Boolean includeSlot, Boolean includePort, Str255 name) {
	(void)port; (void)includeSlot; (void)includePort;
	name[0] = 7;
	memcpy(name + 1, "AirPort", 7);
}

typedef struct { FSSpec fFile; UInt16 fResID; } PortIconLocator;

/* Apple's AirPort icon (ICN# 150), from its AirPort Driver file. */
Boolean OTGetPortIcon(void *port, PortIconLocator *where);
Boolean OTGetPortIcon(void *port, PortIconLocator *where) {
	(void)port;
	if (where == NULL || findAppleFile(&where->fFile) != noErr) return false;
	where->fResID = 150;
	return true;
}

/* ------------------------------------------- for our control strip module */

void o9WirelessQuiet(Boolean quiet);
void o9WirelessQuiet(Boolean quiet) { TRACE("o9Quiet"); gQuiet = quiet ? 1 : 0; }

/* Start a scan if the card is idle and the last one is stale; returns at once.
 * The strip calls this now and then, so its menu opens on fresh results. */
void o9WirelessKickScan(void);
void o9WirelessKickScan(void) { TRACE("o9KickScan");
	kick(30 * 60);
}

/* Whether `ssid` is the saved network (so joining needs no password). */
Boolean o9WirelessKnown(const char *ssid);
Boolean o9WirelessKnown(const char *ssid) { TRACE("o9Known");
	WifiCfg cfg;
	size_t n = ssid ? strlen(ssid) : 0;
	Boolean known = savedNetwork(&cfg) && cfg.ssidLen == n && memcmp(cfg.ssid, ssid, n) == 0;
	memset(&cfg, 0, sizeof(cfg));
	return known;
}
