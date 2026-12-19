/* Host tests for the MLME state machine.
 *
 * Each test scripts a sequence of events and verifies that the MLME produces
 * the correct actions and state transitions. No OS, no timers, no radio —
 * the test IS the driver, feeding events and checking outputs.
 *
 * The state diagram under test:
 *
 *   IDLE --[ScanStart]--> SCANNING
 *   SCANNING --[Timeout, more]--> SCANNING (next channel)
 *   SCANNING --[Timeout, done]--> IDLE (ScanDone)
 *   SCANNING --[Beacon]--> SCANNING (BSS list updated)
 *
 *   IDLE --[Join]--> AUTHENTICATING
 *   AUTHENTICATING --[AuthResp ok]--> ASSOCIATING
 *   AUTHENTICATING --[AuthResp fail]--> IDLE (JoinFailed)
 *   AUTHENTICATING --[Timeout, retry]--> AUTHENTICATING (resend)
 *   AUTHENTICATING --[Timeout, exhausted]--> IDLE (JoinFailed)
 *
 *   ASSOCIATING --[AssocResp ok]--> ASSOCIATED (Joined)
 *   ASSOCIATING --[AssocResp fail]--> IDLE (JoinFailed)
 *   ASSOCIATING --[Timeout, retry]--> ASSOCIATING (resend)
 *   ASSOCIATING --[Timeout, exhausted]--> IDLE (JoinFailed)
 *
 *   ASSOCIATED --[Disconnect]--> IDLE (Disconnected)
 *   any --[Disconnect]--> IDLE
 */

#include <stdio.h>
#include <string.h>

#include "../src/bcm/mlme.c"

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
	if (got == want) printf("ok   %s (0x%lx)\n", what, got);
	else { printf("FAIL %s: got 0x%lx want 0x%lx\n", what, got, want); failures++; }
}

/* --------------------------------------------------------- fixtures -- */

static const uint8_t kSelf[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55 };
static const uint8_t kApBssid[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
static const uint8_t kAp2Bssid[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
static const uint8_t kRates[] = { 2, 4, 11, 22, 12, 18, 24, 36 };
static const uint8_t kChannels[] = { 1, 6, 11 };

static void initCtx(BcmMlmeCtx *ctx) {
	BcmMlmeInit(ctx, kSelf, kRates, 8, 0x0431);
}

static BcmBssInfo makeBss(const uint8_t *bssid, const char *ssid,
                          uint8_t channel) {
	BcmBssInfo bss;
	uint8_t ssidLen = (uint8_t)strlen(ssid);
	memset(&bss, 0, sizeof(bss));
	memcpy(bss.bssid, bssid, 6);
	memcpy(bss.ssid, ssid, ssidLen);
	bss.ssidLen = ssidLen;
	bss.channel = channel;
	bss.ess = 1;
	bss.capabilityInfo = 0x0431;
	bss.beaconInterval = 100;
	return bss;
}

static BcmAuthInfo makeAuthResp(const uint8_t *bssid, uint16_t status) {
	BcmAuthInfo auth;
	memset(&auth, 0, sizeof(auth));
	memcpy(auth.bssid, bssid, 6);
	auth.algorithm = 0;
	auth.transactionSeq = 2;
	auth.statusCode = status;
	return auth;
}

static BcmAssocRespInfo makeAssocResp(const uint8_t *bssid, uint16_t status,
                                      uint16_t aid) {
	BcmAssocRespInfo resp;
	memset(&resp, 0, sizeof(resp));
	memcpy(resp.bssid, bssid, 6);
	resp.capabilityInfo = 0x0431;
	resp.statusCode = status;
	resp.aid = aid;
	resp.rates[0] = 2; resp.rates[1] = 4;
	resp.rateCount = 2;
	return resp;
}

/* ============================================================ tests == */

static void testInitialState(void) {
	BcmMlmeCtx ctx;

	printf("\n-- initial state --\n");

	initCtx(&ctx);
	eqU32("starts idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
	ok("state name is idle",
	   strcmp(BcmMlmeStateName(BcmMlmeGetState(&ctx)), "idle") == 0);
	eqU32("BSS list empty", BcmBssListCount(&ctx.bssList), 0);
}

static void testScanHappyPath(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;

	printf("\n-- scan: happy path (3 channels, 2 APs) --\n");

	initCtx(&ctx);

	/* Start scan on channels 1, 6, 11. */
	r = BcmMlmeScanStart(&ctx, kChannels, 3, NULL, 0);
	eqU32("action is SendProbe", r.action, kBcmMlmeActSendProbe);
	eqU32("first channel is 1", r.channel, 1);
	eqU32("state is scanning", BcmMlmeGetState(&ctx), kBcmMlmeScanning);
	ok("probe frame built", ctx.frameLen > 0);

	/* Verify the probe request is a management frame with subtype 4. */
	ok("probe is management", BcmMgmtIsManagement(ctx.frameBuf));
	eqU32("probe subtype is 4", BcmMgmtSubtype(ctx.frameBuf), 4);

	/* A beacon arrives on channel 1. */
	bss = makeBss(kApBssid, "HomeNet", 1);
	r = BcmMlmeOnBeacon(&ctx, &bss);
	eqU32("beacon produces no action", r.action, kBcmMlmeActNone);
	eqU32("BSS list has 1 entry", BcmBssListCount(&ctx.bssList), 1);

	/* Channel 1 dwell expires → move to channel 6. */
	r = BcmMlmeOnScanTimeout(&ctx);
	eqU32("action is SendProbe", r.action, kBcmMlmeActSendProbe);
	eqU32("second channel is 6", r.channel, 6);
	eqU32("still scanning", BcmMlmeGetState(&ctx), kBcmMlmeScanning);

	/* A second AP on channel 6. */
	bss = makeBss(kAp2Bssid, "CoffeeShop", 6);
	r = BcmMlmeOnBeacon(&ctx, &bss);
	eqU32("BSS list has 2 entries", BcmBssListCount(&ctx.bssList), 2);

	/* Channel 6 dwell expires → move to channel 11. */
	r = BcmMlmeOnScanTimeout(&ctx);
	eqU32("third channel is 11", r.channel, 11);

	/* Channel 11 dwell expires → scan done. */
	r = BcmMlmeOnScanTimeout(&ctx);
	eqU32("action is ScanDone", r.action, kBcmMlmeActScanDone);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
	eqU32("BSS list preserved", BcmBssListCount(&ctx.bssList), 2);

	/* Both APs are findable. */
	ok("HomeNet found", BcmBssListFind(&ctx.bssList, kApBssid) != NULL);
	ok("CoffeeShop found", BcmBssListFind(&ctx.bssList, kAp2Bssid) != NULL);
}

static void testScanDirected(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;

	printf("\n-- scan: directed (specific SSID) --\n");

	initCtx(&ctx);
	r = BcmMlmeScanStart(&ctx, kChannels, 3,
	                      (const uint8_t *)"Target", 6);
	eqU32("action is SendProbe", r.action, kBcmMlmeActSendProbe);

	/* The probe request should contain the SSID "Target". Check the SSID IE
	 * at offset 24 (right after the MAC header). */
	eqU32("SSID IE tag", ctx.frameBuf[24], 0);
	eqU32("SSID IE length", ctx.frameBuf[25], 6);
	ok("SSID is Target", memcmp(ctx.frameBuf + 26, "Target", 6) == 0);
}

static void testScanGuards(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;

	printf("\n-- scan: guard conditions --\n");

	initCtx(&ctx);

	/* Can't scan with no channels. */
	r = BcmMlmeScanStart(&ctx, kChannels, 0, NULL, 0);
	eqU32("empty channel list → no action", r.action, kBcmMlmeActNone);

	/* Start a real scan. */
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);

	/* Can't start a second scan while scanning. */
	r = BcmMlmeScanStart(&ctx, kChannels, 3, NULL, 0);
	eqU32("scan while scanning → no action", r.action, kBcmMlmeActNone);

	/* Beacon in wrong state is ignored. */
	{
		BcmMlmeCtx ctx2;
		BcmBssInfo bss = makeBss(kApBssid, "X", 1);
		initCtx(&ctx2);
		r = BcmMlmeOnBeacon(&ctx2, &bss);
		eqU32("beacon while idle → no action", r.action, kBcmMlmeActNone);
		eqU32("BSS list still empty", BcmBssListCount(&ctx2.bssList), 0);
	}
}

static void testJoinHappyPath(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	BcmAuthInfo auth;
	BcmAssocRespInfo assocResp;

	printf("\n-- join: happy path (scan → auth → assoc) --\n");

	initCtx(&ctx);

	/* Scan to discover the AP. */
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "HomeNet", 6);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);   /* scan done */
	eqU32("back to idle after scan", BcmMlmeGetState(&ctx), kBcmMlmeIdle);

	/* Join the AP. */
	r = BcmMlmeJoin(&ctx, kApBssid);
	eqU32("action is SendAuth", r.action, kBcmMlmeActSendAuth);
	eqU32("state is authenticating", BcmMlmeGetState(&ctx), kBcmMlmeAuthenticating);
	ok("auth frame built", ctx.frameLen > 0);

	/* Verify the auth frame is addressed to the AP. */
	ok("auth is management", BcmMgmtIsManagement(ctx.frameBuf));
	eqU32("auth subtype is 11", BcmMgmtSubtype(ctx.frameBuf), 11);
	ok("auth addr1 is AP BSSID",
	   memcmp(ctx.frameBuf + 4, kApBssid, 6) == 0);

	/* Verify target info was copied. */
	eqU32("target channel is 6", ctx.target.channel, 6);
	ok("target SSID is HomeNet",
	   memcmp(ctx.target.ssid, "HomeNet", 7) == 0);

	/* Auth response: success. */
	auth = makeAuthResp(kApBssid, 0);
	r = BcmMlmeOnAuthResp(&ctx, &auth);
	eqU32("action is SendAssoc", r.action, kBcmMlmeActSendAssoc);
	eqU32("state is associating", BcmMlmeGetState(&ctx), kBcmMlmeAssociating);
	ok("assoc frame built", ctx.frameLen > 0);

	/* Verify the assoc request. */
	eqU32("assoc subtype is 0", BcmMgmtSubtype(ctx.frameBuf), 0);
	ok("assoc addr1 is AP BSSID",
	   memcmp(ctx.frameBuf + 4, kApBssid, 6) == 0);

	/* Assoc response: success with AID 5. */
	assocResp = makeAssocResp(kApBssid, 0, 5);
	r = BcmMlmeOnAssocResp(&ctx, &assocResp);
	eqU32("action is Joined", r.action, kBcmMlmeActJoined);
	eqU32("state is associated", BcmMlmeGetState(&ctx), kBcmMlmeAssociated);
	eqU32("AID is 5", ctx.aid, 5);
}

static void testAuthFailure(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	BcmAuthInfo auth;

	printf("\n-- join: auth failure (AP refuses) --\n");

	initCtx(&ctx);
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "Locked", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);

	BcmMlmeJoin(&ctx, kApBssid);

	/* AP says "algorithm unsupported" (status 13). */
	auth = makeAuthResp(kApBssid, 13);
	r = BcmMlmeOnAuthResp(&ctx, &auth);
	eqU32("action is JoinFailed", r.action, kBcmMlmeActJoinFailed);
	eqU32("reason is 13", r.reason, 13);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testAuthTimeout(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	int i;

	printf("\n-- join: auth timeout with retries --\n");

	initCtx(&ctx);
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "Silent", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);

	BcmMlmeJoin(&ctx, kApBssid);

	/* First two timeouts should retry. */
	for (i = 0; i < kBcmMlmeMaxRetries - 1; i++) {
		r = BcmMlmeOnAuthTimeout(&ctx);
		eqU32("retry sends auth", r.action, kBcmMlmeActSendAuth);
		eqU32("still authenticating", BcmMlmeGetState(&ctx),
		      kBcmMlmeAuthenticating);
	}

	/* Third timeout exhausts retries. */
	r = BcmMlmeOnAuthTimeout(&ctx);
	eqU32("exhausted → JoinFailed", r.action, kBcmMlmeActJoinFailed);
	eqHex("reason is timeout", r.reason, kBcmMlmeReasonTimeout);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testAssocFailure(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	BcmAuthInfo auth;
	BcmAssocRespInfo assocResp;

	printf("\n-- join: assoc failure (AP full) --\n");

	initCtx(&ctx);
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "Full", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);

	BcmMlmeJoin(&ctx, kApBssid);
	auth = makeAuthResp(kApBssid, 0);
	BcmMlmeOnAuthResp(&ctx, &auth);

	/* AP says "AP full" (status 17). */
	assocResp = makeAssocResp(kApBssid, 17, 0);
	r = BcmMlmeOnAssocResp(&ctx, &assocResp);
	eqU32("action is JoinFailed", r.action, kBcmMlmeActJoinFailed);
	eqU32("reason is 17", r.reason, 17);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testAssocTimeout(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	BcmAuthInfo auth;
	int i;

	printf("\n-- join: assoc timeout with retries --\n");

	initCtx(&ctx);
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "Slow", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);

	BcmMlmeJoin(&ctx, kApBssid);
	auth = makeAuthResp(kApBssid, 0);
	BcmMlmeOnAuthResp(&ctx, &auth);

	for (i = 0; i < kBcmMlmeMaxRetries - 1; i++) {
		r = BcmMlmeOnAssocTimeout(&ctx);
		eqU32("retry sends assoc", r.action, kBcmMlmeActSendAssoc);
		eqU32("still associating", BcmMlmeGetState(&ctx),
		      kBcmMlmeAssociating);
	}

	r = BcmMlmeOnAssocTimeout(&ctx);
	eqU32("exhausted → JoinFailed", r.action, kBcmMlmeActJoinFailed);
	eqHex("reason is timeout", r.reason, kBcmMlmeReasonTimeout);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testDisconnect(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;
	BcmAuthInfo auth;
	BcmAssocRespInfo assocResp;

	printf("\n-- disconnect from associated --\n");

	initCtx(&ctx);

	/* Get associated first. */
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "Home", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);
	BcmMlmeJoin(&ctx, kApBssid);
	auth = makeAuthResp(kApBssid, 0);
	BcmMlmeOnAuthResp(&ctx, &auth);
	assocResp = makeAssocResp(kApBssid, 0, 3);
	BcmMlmeOnAssocResp(&ctx, &assocResp);
	eqU32("now associated", BcmMlmeGetState(&ctx), kBcmMlmeAssociated);

	/* Deauth from AP (reason 3 = "station is leaving"). */
	r = BcmMlmeDisconnect(&ctx, 3);
	eqU32("action is Disconnected", r.action, kBcmMlmeActDisconnected);
	eqU32("reason is 3", r.reason, 3);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
	eqU32("AID cleared", ctx.aid, 0);
}

static void testDisconnectDuringAuth(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;

	printf("\n-- disconnect during authentication --\n");

	initCtx(&ctx);
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "X", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);
	BcmMlmeJoin(&ctx, kApBssid);
	eqU32("authenticating", BcmMlmeGetState(&ctx), kBcmMlmeAuthenticating);

	r = BcmMlmeDisconnect(&ctx, 0);
	eqU32("action is Disconnected", r.action, kBcmMlmeActDisconnected);
	eqU32("back to idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testJoinNotFound(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	uint8_t unknown[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01 };

	printf("\n-- join: BSSID not in scan results --\n");

	initCtx(&ctx);

	/* Scan with no results. */
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	BcmMlmeOnScanTimeout(&ctx);

	r = BcmMlmeJoin(&ctx, unknown);
	eqU32("action is JoinFailed", r.action, kBcmMlmeActJoinFailed);
	eqHex("reason is not-found", r.reason, kBcmMlmeReasonNotFound);
	eqU32("still idle", BcmMlmeGetState(&ctx), kBcmMlmeIdle);
}

static void testSequenceNumbers(void) {
	BcmMlmeCtx ctx;

	printf("\n-- sequence numbers advance --\n");

	initCtx(&ctx);

	/* Each probe request should use a different sequence number. */
	BcmMlmeScanStart(&ctx, kChannels, 3, NULL, 0);
	{
		uint16_t seq0 = (uint16_t)(ctx.frameBuf[22] | ((uint16_t)ctx.frameBuf[23] << 8)) >> 4;
		BcmMlmeOnScanTimeout(&ctx);
		{
			uint16_t seq1 = (uint16_t)(ctx.frameBuf[22] | ((uint16_t)ctx.frameBuf[23] << 8)) >> 4;
			ok("sequence numbers differ", seq0 != seq1);
			eqU32("seq1 = seq0 + 1", seq1, (unsigned long)((seq0 + 1) & 0x0FFF));
		}
	}
}

static void testStateNames(void) {
	printf("\n-- state names --\n");

	ok("idle", strcmp(BcmMlmeStateName(kBcmMlmeIdle), "idle") == 0);
	ok("scanning", strcmp(BcmMlmeStateName(kBcmMlmeScanning), "scanning") == 0);
	ok("authenticating",
	   strcmp(BcmMlmeStateName(kBcmMlmeAuthenticating), "authenticating") == 0);
	ok("associating",
	   strcmp(BcmMlmeStateName(kBcmMlmeAssociating), "associating") == 0);
	ok("associated",
	   strcmp(BcmMlmeStateName(kBcmMlmeAssociated), "associated") == 0);
}

static void testScanThenRescan(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmBssInfo bss;

	printf("\n-- scan, then scan again (BSS list reset) --\n");

	initCtx(&ctx);

	/* First scan finds one AP. */
	BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	bss = makeBss(kApBssid, "First", 1);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);
	eqU32("1 AP after first scan", BcmBssListCount(&ctx.bssList), 1);

	/* Second scan should start fresh. */
	r = BcmMlmeScanStart(&ctx, kChannels, 1, NULL, 0);
	eqU32("action is SendProbe", r.action, kBcmMlmeActSendProbe);
	eqU32("BSS list cleared for new scan", BcmBssListCount(&ctx.bssList), 0);

	/* Find a different AP. */
	bss = makeBss(kAp2Bssid, "Second", 6);
	BcmMlmeOnBeacon(&ctx, &bss);
	BcmMlmeOnScanTimeout(&ctx);
	eqU32("1 AP after second scan", BcmBssListCount(&ctx.bssList), 1);
	ok("Second found", BcmBssListFind(&ctx.bssList, kAp2Bssid) != NULL);
	ok("First gone", BcmBssListFind(&ctx.bssList, kApBssid) == NULL);
}

static void testWrongStateIgnored(void) {
	BcmMlmeCtx ctx;
	BcmMlmeResult r;
	BcmAuthInfo auth;
	BcmAssocRespInfo assocResp;

	printf("\n-- events in wrong state are ignored --\n");

	initCtx(&ctx);

	/* Auth response while idle. */
	auth = makeAuthResp(kApBssid, 0);
	r = BcmMlmeOnAuthResp(&ctx, &auth);
	eqU32("auth resp while idle → none", r.action, kBcmMlmeActNone);

	/* Assoc response while idle. */
	assocResp = makeAssocResp(kApBssid, 0, 1);
	r = BcmMlmeOnAssocResp(&ctx, &assocResp);
	eqU32("assoc resp while idle → none", r.action, kBcmMlmeActNone);

	/* Auth timeout while idle. */
	r = BcmMlmeOnAuthTimeout(&ctx);
	eqU32("auth timeout while idle → none", r.action, kBcmMlmeActNone);

	/* Assoc timeout while idle. */
	r = BcmMlmeOnAssocTimeout(&ctx);
	eqU32("assoc timeout while idle → none", r.action, kBcmMlmeActNone);

	/* Scan timeout while idle. */
	r = BcmMlmeOnScanTimeout(&ctx);
	eqU32("scan timeout while idle → none", r.action, kBcmMlmeActNone);
}

int main(void) {
	printf("MLME state machine tests\n");

	testInitialState();
	testScanHappyPath();
	testScanDirected();
	testScanGuards();
	testJoinHappyPath();
	testAuthFailure();
	testAuthTimeout();
	testAssocFailure();
	testAssocTimeout();
	testDisconnect();
	testDisconnectDuringAuth();
	testJoinNotFound();
	testSequenceNumbers();
	testStateNames();
	testScanThenRescan();
	testWrongStateIgnored();

	printf("\n%s\n", failures ? "FAILED" : "all passed");
	return failures ? 1 : 0;
}
