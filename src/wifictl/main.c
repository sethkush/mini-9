/* os9lives -- wifi configuration tool
 *
 * A Mac OS 9 console application that sends control/status calls to the
 * BCM43xx NDRV, giving access to scan, join, disconnect, and WPA
 * configuration from a text prompt.
 *
 * Usage: double-click or run from Startup Items.
 *
 *   scan              -- scan channels 1-11, print the BSS list
 *   join <index>      -- join the Nth BSS from the last scan
 *   pmk <hex>         -- set the 32-byte WPA PMK (64 hex chars)
 *   status            -- print MLME state and current association
 *   disconnect        -- disconnect from the current BSS
 *   quit              -- exit
 *
 * The driver must be loaded (its NDRV must have matched a PCI device) for
 * any of this to work. If the driver is not found, the tool says so and
 * exits; it does not poll.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Devices.h>
#include <Events.h>

#include "../bcm/bcmctl.h"
#include "../bcm/sha1.h"
#include "../bcm/wificfg.h"

static DriverRefNum gRefNum;

static int openDriver(void) {
	OSErr err;
	short refNum = 0;

	/* The NDRV's name as registered in the unit table. NDrivers register
	 * as ".drivername" — in our case ".BCM43xx". The leading dot is the Mac
	 * Device Manager convention for driver names. */
	err = OpenDriver((ConstStr255Param)"\p.BCM43xx", &refNum);
	if (err != noErr) {
		printf("cannot open .BCM43xx driver (err=%d)\n", (int)err);
		printf("is the driver loaded? check Extensions and reboot.\n");
		return 0;
	}
	gRefNum = refNum;
	printf("driver opened (refNum=%d)\n\n", (int)refNum);
	return 1;
}

/* The classic Mac csParam field is only 22 bytes (11 shorts). Our parameter
 * structures are larger, so we pass a POINTER to the actual structure in the
 * first 4 bytes of csParam. The driver dereferences it — same technique
 * Apple's AirPort driver uses. */
static OSErr doControl(short csCode, void *param) {
	CntrlParam pb;
	memset(&pb, 0, sizeof(pb));
	pb.ioCRefNum = gRefNum;
	pb.csCode = csCode;
	*(void **)pb.csParam = param;
	return PBControlSync((ParmBlkPtr)&pb);
}

static OSErr doStatus(short csCode, void *param) {
	CntrlParam pb;
	memset(&pb, 0, sizeof(pb));
	pb.ioCRefNum = gRefNum;
	pb.csCode = csCode;
	*(void **)pb.csParam = param;
	return PBStatusSync((ParmBlkPtr)&pb);
}

/* Wait for a scan to finish, letting the driver work meanwhile: until something
 * has the port open in Open Transport, it only runs inside these calls. */
static void waitForScan(void) {
	BcmStsState st;
	unsigned long dummy;
	int i;
	for (i = 0; i < 60; i++) {
		Delay(6, &dummy);
		(void)doControl(kBcmCtlPoll, NULL);
		if (doStatus(kBcmStsGetState, &st) != noErr || st.mlmeState != 1) return;
	}
}

static const char *mlmeStateName(uint8_t state) {
	switch (state) {
	case 0: return "idle";
	case 1: return "scanning";
	case 2: return "authenticating";
	case 3: return "associating";
	case 4: return "associated";
	default: return "?";
	}
}

static void printStatus(void) {
	BcmStsState state;
	OSErr err = doStatus(kBcmStsGetState, &state);

	if (err != noErr) {
		printf("status failed (err=%d)\n", (int)err);
		return;
	}

	printf("state:   %s\n", mlmeStateName(state.mlmeState));

	if (state.mlmeState == 4 /* associated */) {
		char ssid[33];
		memcpy(ssid, state.ssid, state.ssidLen);
		ssid[state.ssidLen] = 0;
		printf("ssid:    %s\n", state.ssidLen > 0 ? ssid : "(hidden)");
		printf("bssid:   %02x:%02x:%02x:%02x:%02x:%02x\n",
		       state.bssid[0], state.bssid[1], state.bssid[2],
		       state.bssid[3], state.bssid[4], state.bssid[5]);
		printf("channel: %u\n", (unsigned)state.channel);
		printf("rate:    %u.%u Mbps\n",
		       (unsigned)(state.txRate / 2),
		       (state.txRate & 1) ? 5 : 0);
		if (state.rssi != 0)
			printf("rssi:    %d dBm\n", (int)state.rssi);
		else
			printf("rssi:    --\n");
		printf("aid:     %u\n", (unsigned)state.aid);
		printf("key:     %s\n", state.haveKey ? "installed" : "none");
		printf("link:    %s\n", state.linkUp ? "up" : "down");
	} else {
		printf("pmk:     %s\n", state.havePmk ? "configured" : "none");
		printf("networks: %lu in scan cache\n", (unsigned long)state.bssCount);
	}
}

static void doScan(void) {
	BcmCtlScanReq req;
	BcmStsBssList list;
	uint32_t i;
	OSErr err;

	printf("scanning channels 1-11...\n");

	memset(&req, 0, sizeof(req));
	err = doControl(kBcmCtlScan, &req);
	if (err != noErr) {
		printf("scan start failed (err=%d)\n", (int)err);
		return;
	}

	waitForScan();

	/* Read the BSS list. */
	memset(&list, 0, sizeof(list));
	err = doStatus(kBcmStsGetBssList, &list);
	if (err != noErr) {
		printf("get BSS list failed (err=%d)\n", (int)err);
		return;
	}

	if (list.count == 0) {
		printf("no networks found.\n");
		return;
	}

	printf("\n%u network%s found:\n\n", (unsigned)list.count,
	       list.count == 1 ? "" : "s");
	printf(" #  BSSID              Ch  RSSI  Security   SSID\n");
	printf("--- -----------------  --  ----  ---------  ----\n");

	for (i = 0; i < list.count; i++) {
		BcmStsBssEntry *e = &list.entries[i];
		char ssid[33];
		const char *sec;

		memcpy(ssid, e->ssid, e->ssidLen);
		ssid[e->ssidLen] = 0;

		sec = e->security;

		if (e->rssi != 0)
			printf("%2u  %02x:%02x:%02x:%02x:%02x:%02x  %2u  %4d  %-9s  %s\n",
			       (unsigned)i,
			       e->bssid[0], e->bssid[1], e->bssid[2],
			       e->bssid[3], e->bssid[4], e->bssid[5],
			       (unsigned)e->channel, (int)e->rssi, sec,
			       e->ssidLen > 0 ? ssid : "(hidden)");
		else
			printf("%2u  %02x:%02x:%02x:%02x:%02x:%02x  %2u    --  %-9s  %s\n",
			       (unsigned)i,
			       e->bssid[0], e->bssid[1], e->bssid[2],
			       e->bssid[3], e->bssid[4], e->bssid[5],
			       (unsigned)e->channel, sec,
			       e->ssidLen > 0 ? ssid : "(hidden)");
	}
	printf("\n");
}

static int hexval(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static void doPassphrase(const char *args) {
	BcmCtlPmkReq req;
	BcmStsBssList list;
	const uint8_t *ssid;
	uint8_t ssidLen;
	const char *pass;
	uint32_t i;

	pass = args;
	if (pass == NULL || *pass == 0) {
		printf("usage: pass <password>\n");
		printf("  derives PMK using the first WPA2 SSID from scan results.\n");
		printf("  use 'connect <ssid> <pass>' for a specific network.\n");
		return;
	}

	{
		size_t plen = strlen(pass);
		if (plen < 8 || plen > 63) {
			printf("WPA passphrase must be 8-63 characters.\n");
			return;
		}
	}

	memset(&list, 0, sizeof(list));
	if (doStatus(kBcmStsGetBssList, &list) != noErr || list.count == 0) {
		printf("no scan results — scan first, then set passphrase.\n");
		return;
	}

	ssid = NULL;
	ssidLen = 0;
	for (i = 0; i < list.count; i++) {
		if (list.entries[i].hasRsn) {
			ssid = list.entries[i].ssid;
			ssidLen = list.entries[i].ssidLen;
			break;
		}
	}

	if (ssid == NULL || ssidLen == 0) {
		printf("no WPA2 network in scan results.\n");
		return;
	}

	{
		char ssidStr[33];
		memcpy(ssidStr, ssid, ssidLen);
		ssidStr[ssidLen] = 0;
		printf("deriving PMK for SSID \"%s\" (4096 iterations, ~3 sec)...\n",
		       ssidStr);
	}

	Pbkdf2Sha1((const uint8_t *)pass, (uint32_t)strlen(pass),
	           ssid, ssidLen, 4096, req.pmk, 32);

	if (doControl(kBcmCtlSetPmk, &req) != noErr) {
		printf("set PMK failed\n");
		return;
	}
	printf("PMK derived and set.\n");
}

static void doSetPmk(const char *hexStr) {
	BcmCtlPmkReq req;
	int i;

	if (strlen(hexStr) != 64) {
		printf("PMK must be exactly 64 hex characters (32 bytes).\n");
		return;
	}

	for (i = 0; i < 32; i++) {
		int hi = hexval(hexStr[i * 2]);
		int lo = hexval(hexStr[i * 2 + 1]);
		if (hi < 0 || lo < 0) {
			printf("invalid hex at position %d\n", i * 2);
			return;
		}
		req.pmk[i] = (uint8_t)((hi << 4) | lo);
	}

	if (doControl(kBcmCtlSetPmk, &req) != noErr) {
		printf("set PMK failed\n");
		return;
	}
	printf("PMK set.\n");
}

static void doJoin(int index) {
	BcmStsBssList list;
	BcmCtlJoinReq req;
	OSErr err;

	memset(&list, 0, sizeof(list));
	err = doStatus(kBcmStsGetBssList, &list);
	if (err != noErr) {
		printf("get BSS list failed (err=%d)\n", (int)err);
		return;
	}

	if (index < 0 || (uint32_t)index >= list.count) {
		printf("index %d out of range (0-%lu)\n", index,
		       (unsigned long)(list.count > 0 ? list.count - 1 : 0));
		return;
	}

	memcpy(req.bssid, list.entries[index].bssid, 6);
	printf("joining %02x:%02x:%02x:%02x:%02x:%02x...\n",
	       req.bssid[0], req.bssid[1], req.bssid[2],
	       req.bssid[3], req.bssid[4], req.bssid[5]);

	err = doControl(kBcmCtlJoin, &req);
	if (err != noErr) {
		printf("join failed (err=%d)\n", (int)err);
		return;
	}
	printf("auth/assoc started -- use 'status' to check progress.\n");
}

static void doConnect(const char *args) {
	BcmStsBssList list;
	BcmCtlPmkReq pmkReq;
	BcmCtlJoinReq joinReq;
	BcmCtlScanReq scanReq;
	const char *pass;
	char ssid[33];
	uint8_t ssidLen;
	uint32_t i;
	int target = -1;
	OSErr err;

	/* "connect <ssid> <passphrase>" */
	if (args == NULL || *args == 0) {
		printf("usage: connect <ssid> <passphrase>\n");
		printf("       (for open networks, use: scan + join)\n");
		return;
	}

	/* Split on last space. SSID is first, passphrase is rest. */
	pass = NULL;
	{
		const char *lastSpace = NULL;
		const char *p;
		for (p = args; *p; p++)
			if (*p == ' ') lastSpace = p;
		if (lastSpace != NULL && lastSpace > args && *(lastSpace + 1) != 0) {
			ssidLen = (uint8_t)(lastSpace - args);
			if (ssidLen > 32) ssidLen = 32;
			memcpy(ssid, args, ssidLen);
			ssid[ssidLen] = 0;
			pass = lastSpace + 1;
		} else {
			printf("usage: connect <ssid> <passphrase>\n");
			return;
		}
	}

	{
		size_t plen = strlen(pass);
		if (plen < 8 || plen > 63) {
			printf("WPA passphrase must be 8-63 characters.\n");
			return;
		}
	}

	/* Scan. */
	printf("scanning...\n");
	memset(&scanReq, 0, sizeof(scanReq));
	err = doControl(kBcmCtlScan, &scanReq);
	if (err != noErr) {
		printf("scan failed (err=%d)\n", (int)err);
		return;
	}

	waitForScan();

	/* Find the target SSID. */
	memset(&list, 0, sizeof(list));
	if (doStatus(kBcmStsGetBssList, &list) != noErr || list.count == 0) {
		printf("no networks found.\n");
		return;
	}

	for (i = 0; i < list.count; i++) {
		if (list.entries[i].ssidLen == ssidLen &&
		    memcmp(list.entries[i].ssid, ssid, ssidLen) == 0) {
			target = (int)i;
			break;
		}
	}

	if (target < 0) {
		printf("network \"%s\" not found in scan results.\n", ssid);
		return;
	}

	printf("found \"%s\" on channel %u\n", ssid,
	       (unsigned)list.entries[target].channel);

	/* Derive PMK and set it. */
	if (!list.entries[target].joinable) {
		printf("error: \"%s\" uses %s.\n", ssid, list.entries[target].security);
		printf("       This driver joins open and WPA2-PSK (AES) networks.\n");
		return;
	}
	if (list.entries[target].needsKey) {
		printf("deriving PMK (4096 iterations, ~3 sec)...\n");
		Pbkdf2Sha1((const uint8_t *)pass, (uint32_t)strlen(pass),
		           (const uint8_t *)ssid, ssidLen, 4096, pmkReq.pmk, 32);

		if (doControl(kBcmCtlSetPmk, &pmkReq) != noErr) {
			printf("set PMK failed\n");
			return;
		}
		printf("PMK set.\n");
	}

	/* Join. */
	memcpy(joinReq.bssid, list.entries[target].bssid, 6);
	printf("joining...\n");
	err = doControl(kBcmCtlJoin, &joinReq);
	if (err != noErr) {
		printf("join failed (err=%d)\n", (int)err);
		return;
	}
	printf("auth/assoc started — use 'status' to check.\n");
}

static void doSaveConfig(const char *args) {
	BcmStsBssList list;
	BcmStsState state;
	WifiCfg cfg;
	FILE *f;
	int target = -1;
	uint32_t i;

	if (doStatus(kBcmStsGetState, &state) != noErr || !state.havePmk) {
		printf("no PMK configured — set one with 'pass' or 'connect' first.\n");
		return;
	}

	memset(&list, 0, sizeof(list));
	(void)doStatus(kBcmStsGetBssList, &list);

	if (state.mlmeState == 4) {
		for (i = 0; i < list.count; i++) {
			if (memcmp(list.entries[i].bssid, state.bssid, 6) == 0) {
				target = (int)i;
				break;
			}
		}
	}

	if (target < 0 && list.count > 0) {
		for (i = 0; i < list.count; i++) {
			if (list.entries[i].hasRsn) { target = (int)i; break; }
		}
	}

	if (target < 0) {
		printf("no SSID to save — scan or associate first.\n");
		return;
	}

	/* We can't read the PMK back from the driver, so the caller must
	 * re-derive or provide it. For save, we require the passphrase. */
	if (args == NULL || *args == 0) {
		printf("usage: save <passphrase>\n");
		printf("  saves SSID + derived PMK to %s\n", kWifiCfgFileName);
		return;
	}

	{
		size_t plen = strlen(args);
		if (plen < 8 || plen > 63) {
			printf("WPA passphrase must be 8-63 characters.\n");
			return;
		}
	}

	{
		uint8_t pmk[32];
		Pbkdf2Sha1((const uint8_t *)args, (uint32_t)strlen(args),
		           list.entries[target].ssid, list.entries[target].ssidLen,
		           4096, pmk, 32);

		WifiCfgInit(&cfg, list.entries[target].ssid,
		            list.entries[target].ssidLen, pmk, 1);
	}

	f = fopen(kWifiCfgFileName, "wb");
	if (f == NULL) {
		printf("could not write %s\n", kWifiCfgFileName);
		return;
	}
	fwrite(&cfg, sizeof(cfg), 1, f);
	fclose(f);

	{
		char ssid[33];
		memcpy(ssid, cfg.ssid, cfg.ssidLen);
		ssid[cfg.ssidLen] = 0;
		printf("saved profile for \"%s\" to %s\n", ssid, kWifiCfgFileName);
	}
}

static void doLoadConfig(void) {
	WifiCfg cfg;
	FILE *f;
	BcmCtlPmkReq pmkReq;
	char ssid[33];

	f = fopen(kWifiCfgFileName, "rb");
	if (f == NULL) {
		printf("no saved profile (%s not found)\n", kWifiCfgFileName);
		return;
	}
	if (fread(&cfg, sizeof(cfg), 1, f) != 1) {
		printf("could not read %s\n", kWifiCfgFileName);
		fclose(f);
		return;
	}
	fclose(f);

	if (!WifiCfgValid(&cfg)) {
		printf("%s has invalid magic or version\n", kWifiCfgFileName);
		return;
	}

	memcpy(ssid, cfg.ssid, cfg.ssidLen);
	ssid[cfg.ssidLen] = 0;
	printf("loaded profile: SSID \"%s\", autoconnect=%s\n",
	       ssid, cfg.autoConnect ? "yes" : "no");

	memcpy(pmkReq.pmk, cfg.pmk, 32);
	if (doControl(kBcmCtlSetPmk, &pmkReq) != noErr) {
		printf("set PMK failed\n");
		return;
	}
	printf("PMK installed from saved profile.\n");

	if (cfg.autoConnect) {
		BcmCtlScanReq scanReq;
		BcmStsBssList list;
		uint32_t i;

		printf("scanning for \"%s\"...\n", ssid);
		memset(&scanReq, 0, sizeof(scanReq));
		(void)doControl(kBcmCtlScan, &scanReq);
		waitForScan();

		memset(&list, 0, sizeof(list));
		(void)doStatus(kBcmStsGetBssList, &list);

		for (i = 0; i < list.count; i++) {
			if (list.entries[i].ssidLen == cfg.ssidLen &&
			    memcmp(list.entries[i].ssid, cfg.ssid, cfg.ssidLen) == 0) {
				BcmCtlJoinReq joinReq;
				memcpy(joinReq.bssid, list.entries[i].bssid, 6);
				printf("found \"%s\", joining...\n", ssid);
				(void)doControl(kBcmCtlJoin, &joinReq);
				printf("auth/assoc started.\n");
				return;
			}
		}
		printf("network \"%s\" not found in scan results.\n", ssid);
	}
}

static void doDisconnect(void) {
	if (doControl(kBcmCtlDisconnect, NULL) != noErr)
		printf("disconnect failed\n");
	else
		printf("disconnected.\n");
}

int main(void) {
	char buf[256];

	printf("os9lives wifi configuration tool v0.1\n");
	printf("======================================\n\n");

	if (!openDriver()) {
		printf("press return to quit.\n");
		getchar();
		return 1;
	}

	printStatus();
	printf("\ntype 'help' for commands.\n\n");

	for (;;) {
		printf("> ");
		fflush(stdout);

		if (fgets(buf, sizeof(buf), stdin) == NULL) break;

		/* Strip trailing newline/CR. */
		{
			size_t len = strlen(buf);
			while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
				buf[--len] = 0;
		}

		if (buf[0] == 0) continue;

		if (strcmp(buf, "quit") == 0 || strcmp(buf, "q") == 0) break;
		else if (strcmp(buf, "help") == 0 || strcmp(buf, "?") == 0) {
			printf("\n  connect <ssid> <passphrase>  scan, join, and connect\n");
			printf("  scan                        scan for networks\n");
			printf("  join <n>                    join network #n from scan\n");
			printf("  pass <passphrase>           set WPA passphrase for SSID\n");
			printf("  pmk <64 hex chars>          set raw PMK\n");
			printf("  status                      show connection status\n");
			printf("  disconnect                  disconnect from network\n");
			printf("  save <passphrase>           save config to file\n");
			printf("  load                        load config and connect\n");
			printf("  quit                        exit\n\n");
		}
		else if (strcmp(buf, "scan") == 0) doScan();
		else if (strcmp(buf, "status") == 0) printStatus();
		else if (strcmp(buf, "disconnect") == 0) doDisconnect();
		else if (strncmp(buf, "join ", 5) == 0) doJoin(atoi(buf + 5));
		else if (strncmp(buf, "connect ", 8) == 0) doConnect(buf + 8);
		else if (strncmp(buf, "pass ", 5) == 0) doPassphrase(buf + 5);
		else if (strncmp(buf, "pmk ", 4) == 0) doSetPmk(buf + 4);
		else if (strncmp(buf, "save ", 5) == 0) doSaveConfig(buf + 5);
		else if (strcmp(buf, "save") == 0) doSaveConfig(NULL);
		else if (strcmp(buf, "load") == 0) doLoadConfig();
		else printf("unknown command: %s — type 'help' for a list\n", buf);
	}

	printf("bye.\n");
	return 0;
}
