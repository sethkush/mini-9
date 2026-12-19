/* os9lives -- WiFi Autojoin, a background-only application ('appe').
 *
 * Put in the Extensions folder, the Process Manager launches it at startup.
 * It brings the AirPort card up through the driver's start-up stages, joins
 * the network saved in Preferences:os9lives-wifi.cfg (see wificfg.h), waits
 * for the link, and quits. Once the link is up the Open Transport module
 * tells TCP/IP, which then asks for an address -- so with TCP/IP set to the
 * WiFi port, the Mac is on the network without anyone touching it.
 *
 * A crash while starting the card restarts the Mac (MacsBug is set up to log
 * and restart). So the card is only started after writing a flag file, which
 * is deleted when the attempt finishes either way. Finding the flag at launch
 * means the last attempt never finished: that boot is skipped and the flag
 * removed, so a fault can cost one restart but never a loop.
 *
 * Everything it does goes to Preferences:os9lives-autojoin.log. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <Devices.h>
#include <Events.h>
#include <Files.h>
#include <Folders.h>
#include <Processes.h>
#include <Script.h>
#include "../bcm/bcmctl.h"
#include "../bcm/wcrypt.h"
#include "../bcm/wificfg.h"

static short gDriver;
static short gLogRef;

static OSErr prefsSpec(const unsigned char *name, FSSpec *spec) {
	short v; long d;
	OSErr err = FindFolder(kOnSystemDisk, kPreferencesFolderType, kCreateFolder, &v, &d);
	if (err != noErr) return err;
	return FSMakeFSSpec(v, d, name, spec);
}

static void logLine(const char *fmt, ...) {
	char b[200];
	long n;
	va_list ap;
	unsigned long t = TickCount() / 60;
	if (gLogRef == 0) return;
	n = snprintf(b, sizeof(b), "%5lus ", t);
	va_start(ap, fmt);
	n += vsnprintf(b + n, sizeof(b) - (size_t)n, fmt, ap);
	va_end(ap);
	if (n > (long)sizeof(b) - 2) n = (long)sizeof(b) - 2;
	b[n++] = '\r';
	(void)FSWrite(gLogRef, &n, b);
	(void)FlushVol(NULL, 0);
}

static void logOpen(void) {
	FSSpec spec;
	OSErr err = prefsSpec("\pos9lives-autojoin.log", &spec);
	if (err != noErr && err != fnfErr) return;
	(void)FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
	if (FSpOpenDF(&spec, fsRdWrPerm, &gLogRef) != noErr) { gLogRef = 0; return; }
	(void)SetEOF(gLogRef, 0);           /* this boot only */
}

static OSErr call(int status, short code, void *param) {
	CntrlParam pb;
	memset(&pb, 0, sizeof(pb));
	pb.ioCRefNum = gDriver;
	pb.csCode = code;
	*(void **)pb.csParam = param;
	return status ? PBStatusSync((ParmBlkPtr)&pb) : PBControlSync((ParmBlkPtr)&pb);
}

/* Give the rest of the Mac time, and the driver a chance to run. */
static void idle(unsigned long ticks) {
	EventRecord ev;
	unsigned long end = TickCount() + ticks;
	do {
		(void)WaitNextEvent(0, &ev, 6, NULL);
		(void)call(0, kBcmCtlPoll, NULL);
	} while ((long)(TickCount() - end) < 0);
}

static int readConfig(WifiCfg *cfg) {
	FSSpec spec;
	short ref;
	long n = sizeof(*cfg);
	OSErr err = prefsSpec("\pos9lives-wifi.cfg", &spec);
	if (err != noErr) return 0;
	if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return 0;
	err = FSRead(ref, &n, cfg);
	FSClose(ref);
	return err == noErr && n == (long)sizeof(*cfg) && WifiCfgValid(cfg);
}

/* The AirPort application's prefs (wirelessapi.md §3.5), as our WirelessAPI
 * keeps them: +94 says the Software Base Station was on. */
static int readAirPortPrefs(uint8_t prefs[512]) {
	FSSpec spec;
	short ref;
	long n = 512;
	OSErr err = prefsSpec("\pos9lives AirPort Prefs", &spec);
	if (err != noErr || FSpOpenDF(&spec, fsRdPerm, &ref) != noErr) return 0;
	err = FSRead(ref, &n, prefs);
	FSClose(ref);
	return err == noErr && n == 512;
}

static int startCard(void) {
	BcmStsStage sg;
	BcmCtlStartReq req;
	unsigned st;
	OSErr err;

	memset(&sg, 0, sizeof(sg));
	if (call(1, kBcmStsGetStage, &sg) != noErr) { logLine("driver has no stages"); return 0; }
	if (sg.failed) { logLine("stage %u failed earlier; not starting", sg.failed); return 0; }
	for (st = sg.done + 1u; st <= kBcmStageCount; st++) {
		req.stage = (uint8_t)st;
		logLine("stage %u", st);
		err = call(0, kBcmCtlStart, &req);
		if (err != noErr) { logLine("stage %u failed (%d)", st, (int)err); return 0; }
		idle(6);
	}
	logLine("card started");
	return 1;
}

/* The driver does the rest on its own (kBcmCtlAutoJoin): scans, joins the
 * strongest access point with the name, scans again if it is not there. It
 * runs from the card's frames and timers, not from here, because at startup
 * another application can hold the Mac in a call that waits for TCP/IP's
 * DHCP -- Apple's Setup Info Dispatcher does, ~28 s into a boot -- and only
 * the link coming up ends that wait. Waiting here for each step turned it
 * into a 20 s stall whenever that call came first. */
static int join(const WifiCfg *cfg) {
	BcmCtlPmkReq pmk;
	BcmCtlWepReq wep;
	BcmCtlAutoJoinReq aj;
	BcmStsState st;
	unsigned long end;

	memset(&pmk, 0, sizeof(pmk));
	memset(&wep, 0, sizeof(wep));
	if (cfg->wepLen) {                  /* a WEP network: the key, not a PMK */
		memcpy(wep.key, cfg->pmk, cfg->wepLen);
		wep.len = cfg->wepLen;
		wep.shared = cfg->wepShared;
	} else {
		memcpy(pmk.pmk, cfg->pmk, 32);
	}
	if (call(0, kBcmCtlSetPmk, &pmk) != noErr || call(0, kBcmCtlSetWep, &wep) != noErr) {
		logLine("the driver refused the key");
		return 0;
	}
	memset(&pmk, 0, sizeof(pmk));
	memset(&wep, 0, sizeof(wep));

	memset(&aj, 0, sizeof(aj));
	memcpy(aj.ssid, cfg->ssid, cfg->ssidLen);
	aj.ssidLen = cfg->ssidLen;
	aj.tries = 6;
	logLine("joining \"%.*s\"", (int)cfg->ssidLen, cfg->ssid);
	if (call(0, kBcmCtlAutoJoin, &aj) != noErr) { logLine("the driver refused to join"); return 0; }

	end = TickCount() + 60 * 60;
	do {
		idle(30);
		if (call(1, kBcmStsGetState, &st) != noErr) return 0;
		if (st.linkUp) {
			logLine("link up: channel %u, signal %d", (unsigned)st.channel, (int)st.rssi);
			return 1;
		}
	} while ((long)(TickCount() - end) < 0);
	logLine("the link did not come up (state %u, last status %u, reason %u)",
	        (unsigned)st.mlmeState, (unsigned)st.failStatus, (unsigned)st.dropReason);
	return 0;
}

/* The base station, as WirelessSWAPEnable left it. Apple's gateway, if it is
 * in Extensions, restores its own half from its configuration file. */
static int startBaseStation(const uint8_t *prefs) {
	BcmCtlApReq r;
	char pw[33];
	size_t n;
	memset(&r, 0, sizeof(r));
	for (n = 0; n < 32 && prefs[28 + n]; n++) r.ssid[n] = prefs[28 + n];
	if (n == 0) { memcpy(r.ssid, "Software Base Station", 21); n = 21; }
	r.ssidLen = (uint8_t)n;
	r.channel = (uint8_t)(prefs[92] << 8 | prefs[93]);
	if (r.channel < 1 || r.channel > 13) r.channel = 11;
	memcpy(pw, prefs + 60, 32); pw[32] = 0;
	r.keyLen = (uint8_t)AppleApKey(pw, r.key);
	memset(pw, 0, sizeof(pw));
	n = call(0, kBcmCtlStartAp, &r) == noErr;
	memset(&r, 0, sizeof(r));
	logLine(n ? "Software Base Station on" : "the driver refused the base station");
	return (int)n;
}

int main(void) {
	FSSpec flag;
	WifiCfg cfg;
	static uint8_t prefs[512];
	short ref;
	int swbs;

	logOpen();
	logLine("WiFi Autojoin");

	if (prefsSpec("\pos9lives-autojoin-running", &flag) == noErr) {
		logLine("the last attempt never finished; skipping this boot");
		(void)FSpDelete(&flag);
		(void)FlushVol(NULL, flag.vRefNum);
		goto done;
	}
	swbs = readAirPortPrefs(prefs) && prefs[94] == 1;
	if (!swbs) {
		if (!readConfig(&cfg)) { logLine("no saved network (%s)", kWifiCfgFileName); goto done; }
		if (!cfg.autoConnect)  { logLine("saved network has autojoin off"); goto done; }
	}
	if (OpenDriver("\p.BCM43xx", &gDriver) != noErr) { logLine("the driver is not loaded"); goto done; }

	/* No waiting for the rest of startup: whatever opens TCP/IP as the
	 * applications start (~25 s into a boot) makes DHCP hold the whole Mac
	 * until it has an answer or gives up, about 20 s. With the card up and
	 * the join under way first, the answer comes in a second or two. */
	(void)FSpCreate(&flag, 'OS9L', 'TEXT', smSystemScript);
	if (FSpOpenDF(&flag, fsWrPerm, &ref) == noErr) FSClose(ref);
	(void)FlushVol(NULL, flag.vRefNum);

	if (startCard()) {
		if (swbs) (void)startBaseStation(prefs);
		else (void)join(&cfg);
	}

	(void)FSpDelete(&flag);
	(void)FlushVol(NULL, flag.vRefNum);
	memset(&cfg, 0, sizeof(cfg));
done:
	logLine("done");
	if (gLogRef) FSClose(gLogRef);
	return 0;
}
