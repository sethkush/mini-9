# The AirPort application (creator `1wna`) as a WirelessAPI client

How Apple's Mac OS 9 **AirPort** application (AirPort 2.0 era) drives the
`WirelessAPI` shared library, Open Transport and the Keychain. Everything here
is reconstructed from the **consumer side**, out of the app's disassembly
(`images/airport/AirPort.s`). The goal is a replacement `WirelessAPI` on top of
our BCM4306 driver that this unmodified app accepts completely.

Notation: `code+X` and `data+X` are offsets into the app's code and data
sections (data is unrelocated; TOC = `data+8000`). Addresses like `0x6750` are
code offsets in `AirPort.s`. The app object (the PowerPlant `LApplication`
subclass, 4226 bytes) is called **App**, and `App+N` is one of its fields.
**[?]** marks an inference that could not be pinned down exactly.

The library side is in `wirelessapi.md`, which another agent is writing. In the
images, `images/airport/AirPort_Driver` *is* the WirelessAPI fragment (it
exports all the `Wireless*` symbols). I looked at it only to cross-check two
things; see §3.4.

---

## 0. Summary

* **Card present** means `WirelessConnect(&h, 0)` returns **0**. Any non-zero
  result counts as "no card"; the app does not look for -3201 in particular.
  The app checks this once when it initializes, then again in StartUp, where a
  failure is fatal.
* **Shown as on** means `WirelessGetLinkQuality` succeeds and the flags word
  at +6 has bit `0x4000` clear. **Shown as joined** means mode
  `(flags & 0xF) == 1` and state `+8 == 1`. In that state the network name,
  base-station ID and signal bar appear.
* **Join**: `WirelessAuthenticate(handle, const char *ssid, const char *password)`
  takes three arguments. Both strings are NUL-terminated C strings. A NULL
  password means an open network, and NULL/NULL means "any network". The app
  passes the typed or keychain password **verbatim**; it does no hashing.
* **Password prompt**: the app asks for a password **only** when the scan
  entry's 802.11 capability word (entry+14) has the Privacy bit `0x10` set.
* **Errors**: `-3152` (kOTAccessErr) gets the "wrong key" message (STR# 8100
  #12). `-128` is silent. Every other error gets a generic message (#9) plus
  the error number.
* **Keychain**: service = `STR# 8109 #1` from the *WirelessAPI resource file*,
  account = the network name. If a keychain password fails
  `WirelessAuthenticate`, the app **deletes the keychain item**.
* **TCP/IP**: the app **never writes** the TCP/IP configuration. It only reads
  the active TCP/IP config to see which port it uses. It recognizes AirPort by
  the `iitf` module name `radio` (or `156,WaveLAN-IEEE`), compared without
  regard to case.
* **Strings**: much of the UI text comes from `STR#` resources in the
  *library's* resource file (8100, 8102, 8103, 8109), reached through
  `WirelessUseResFile`/`WirelessDontUseResFile`. The replacement has to carry
  them.

---

## 1. Startup and the card-present decision

### 1.1 Linking

`WirelessAPI` is imported as a **weak library** (import options `0x40`). Every
symbol is weak (class `0x82`). The importer asks for `oldImpVersion 0`,
`currentVersion 2`, so our fragment needs `oldDefVersion <= 2`. The fragment
name has to be `WirelessAPI`.

When a weak symbol is missing, its TVector is NULL. The app checks for NULL
before calling **only** these:

| symbol | where checked | effect if missing |
|---|---|---|
| `WirelessConnect` | 0x9c0, 0x17f8 | "no card"; the join/other/create/off Apple-event handlers do nothing |
| `WirelessUseResFile` | 0xa54 | init skips loading the library strings (0x4158 and 0xe2e4 still call it **without** a check) |
| `WirelessAPIVersion` | 0x42754 | keychain description falls back |
| `WirelessAP_GetPPPStatus` | 0x12cf8 | base-station modem polling thread is never started |

Every other import is called **without a check**, so a missing one jumps
through NULL. **Export every function listed in §2.**

`KeychainLib` is also weak. `CfgOpenTpt` (the Network Setup `OTCfg*` calls) is
a strong import.

### 1.2 Call sequence when the app launches

1. **App constructor** (0x210) clears the flag bytes App+2962…2975 and so on.
2. **App initialize** (0x980):
   * `FlushEvents`.
   * If `&WirelessConnect != NULL`: `err = WirelessConnect(&tmp, 0)`.
     * `err != 0` → **App+2970 = 1, the "no AirPort card" flag**.
     * `err == 0` → `WirelessDisconnect(tmp)` right away. This was only a
       probe.
   * On a system at or below 9.0.4 (`*(data+11ae0)+4 <= 0x0904`) it checks
     Gestalt `'strm'` bit 0. If that fails it shows STR# 8003/13 + 8004/6 and
     calls `ExitToShell`. 9.2.2 is not affected.
   * If `&WirelessUseResFile != NULL`, it calls `WirelessUseResFile()` (no
     arguments, result ignored) and then:
     * builds UI strings with `GetIndString`: STR# 8100 #4, #5, #1, #2, #3, #16;
       8102 #2; 8003 #11;
     * calls `Get1Resource('STR#', 8100)`, `('STR#', 8102)` and
       `('STR#', 8101)`, then `DetachResource` and `HNoPurge` on each. The
       handles go to globals `data+15704` (8100), `data+15700` (8102) and
       `data+156fc` (8101, never used afterwards).
     * `WirelessDontUseResFile()`.

     `Get1Resource` searches **only the current resource file**, so
     `WirelessUseResFile` must make the file holding these resources current.
     If they are missing, the app degrades to empty strings: the reader at
     0x76f0 copes with a NULL handle.
3. **StartUp** (0x1370; `App+2974` is 0 on a fresh launch; it is a
   "re-initializing" flag set only by the refresh path at 0x16d0):
   * If the card is present (`!2970`), it creates the status attachment and
     calls **0x6750**:
     1. `err = WirelessConnect(&gHandle /*data+156f8*/, 0)`. On error it shows
        the **"no card" alert** (0x40de0: STR# 8003 #1 + 8004 #3) and
        throws, which is fatal.
     2. `App+2962 = 1`: a persistent handle is now held.
     3. `WirelessStatus(h, &u32 status, &u8 other)`. If `status & 0x2`, it
        calls `WirelessRON(h)` and sets `App+2969 = 1`, so that `ROFF` gets
        called at quit. **[?]** Bit 0x2 probably means "radio sleeps when
        idle".
     4. `err = WirelessGetLinkQuality(h, gLQ /*data+156c4, 52 bytes*/)`. If
        the mode `(flags & 0xF)` is not 1, it zeroes the signal, BSSID and
        SSID fields.
     5. If `err == 0` and `!(flags & 0x1000)`:
        * if `flags & 0x4000` (radio off) or `flags & 0x2000`: `WirelessRON(h)`
          for the moment;
        * `err = WirelessGetConfig(h, gCfg /*data+1548c, 56 bytes*/)`;
        * if it turned the radio on above: `err = WirelessROFF(h)`.
     6. **If any of these return non-zero**, it shows STR# 8003 #9 + 8004 #9
        with the error number and throws, which is **fatal**. So
        `GetLinkQuality`, `GetConfig`, `RON` and `ROFF` must all succeed at
        launch, *even with the radio off*.
   * **0x6430** reads the TCP/IP configuration (§4). It sets `App+2971`
     ("TCP/IP is on a wired/other port") and the global `data+169e2` ("TCP/IP
     is on the AirPort port").
   * If `2970 && !2971`: shows the **"no card" alert** (0x40de0) and quits.
   * If the card is present: `WirelessGetPrefs(h, gPrefs /*data+154c4, 512 bytes*/)`
     (result ignored), then the window is built (0x6940; it reads prefs+2 and
     prefs+3).
   * If `2970 && 2971` (no card, TCP/IP on Ethernet): the app still opens. It
     looks for an Apple base station at 10.0.1.1 over SNMP/ACP so it can
     control the base station's modem. This is irrelevant for us.
4. **Idle task** (0x1180, through the LPeriodical thunk at 0x7960). It runs
   once per second (`TickCount + 60`) when not busy (`App+2968`) and not
   `(2970 && 2971)`:
   * `WirelessGetLinkQuality(h, local52)` (0x1a70). The signal is mapped (§5).
     If `mode != 1`, or `0x4000`, or `0x8000`, or (`mode == 1` and
     `state == 3`), the signal, BSSID and SSID are zeroed.
   * 0x2e50 handles UI transitions (radio on/off, base-station mode, IBSS,
     searching). On the off→on edge it calls `WirelessGetConfig(h, gCfg)` and
     shows the MAC.
   * If none of the special states apply and the 52 bytes differ from the
     cache (memcmp of all 52), it refreshes the BSSID, SSID and signal
     (0x36d0).
   * The new 52 bytes are copied into the cache, and the bits App+2964…2967
     are recomputed.
5. **Quit** (destructor 0x550): if `App+2969`, `WirelessROFF(h)`; if
   `App+2962`, `WirelessDisconnect(h)`.

### 1.3 The flags in App that the WirelessAPI results drive

| App byte | meaning | set from |
|---|---|---|
| 2962 | persistent handle open (`data+156f8`) | `WirelessConnect` ok in 0x6750 |
| 2964 | in IBSS: mode 1, state 4 | LQ |
| 2965 | radio on: `!(flags & 0x4000)` | LQ |
| 2966 | searching / not associated: mode 1, state 3 | LQ |
| 2967 | software base station running: `flags & 0x8000` | LQ |
| 2968 | busy (re-entrancy guard around operations) | — |
| 2969 | the app did RON at startup, so it does ROFF at quit | Status bit 0x2 |
| 2970 | **no AirPort card** | `WirelessConnect != 0` in init |
| 2971 | TCP/IP is on a recognized non-AirPort port | TCP/IP scan |
| 2975 | Apple-event command in progress (a second one beeps) | — |

While App+2962 is 0 (which only happens with no card), the command handlers
open a temporary `WirelessConnect(&h,0)` and close it afterwards. With a card
present they reuse the global handle.

---

## 2. Each WirelessAPI call, as the app uses it

All functions return a 32-bit status; 0 means success. The app compares the
full 32-bit register. "h" is the handle filled in by `WirelessConnect`.

| call | args as passed | buffers / sizes | used result |
|---|---|---|---|
| `WirelessConnect(UInt32 *h, UInt32 0)` | ptr to handle, 0 | — | 0 means card present |
| `WirelessDisconnect(h)` | | | ignored |
| `WirelessAPIVersion()` | none | — | `(v & 0xFFFF0000) >= 0x01110000` enables the STR# 8109 #3 keychain description (only on a path this app does not reach) |
| `WirelessUseResFile()` / `WirelessDontUseResFile()` | none | — | ignored; brackets every read of the library's resources |
| `WirelessStatus(h, UInt32 *st, UInt8 *x)` | | 4 + 1 bytes | `st & 0x2` → RON at startup |
| `WirelessRON(h)` / `WirelessROFF(h)` | | | errors are fatal at startup |
| `WirelessOnOff(h, Boolean on)` | 1 = turn on, 0 = turn off | | ignored |
| `WirelessGetLinkQuality(h, void *lq)` | | **52 bytes** (§2.1) | everywhere |
| `WirelessGetConfig(h, void *cfg)` | | **56 bytes** (§2.2) | MAC at +2..+7 |
| `WirelessGetPrefs(h, void *p)` / `WirelessSetPrefs(h, void *p)` | | **512 bytes** (§2.3) | read-modify-write |
| `WirelessScanMerge(h, void *list, UInt32 *count, 2, 5)` | `*count = 32` on input | **32 × 50 bytes** (§2.4) | `*count` on output |
| `WirelessAuthenticate(h, char *ssid, char *pw)` | see §3 | C strings | 0 / -3152 / other |
| `WirelessPromptForOther(0, char *ssid, 34, char *pw, 64, 0, ModalFilterProcPtr)` | see §3.3 | 34 / 64 bytes | 0 and ssid[0] ≠ 0 → join |
| `WirelessCreateIBSS(h, char *ssid, char *pw, UInt16 channel)` | name ≤ 32, pw may be "" | | 0 → refresh |
| `WirelessGetBestAPChannel(h)` | | | returns a channel; values outside 1..13 become 1 |
| `WirelessGetPreferredChannels(h, UInt32 *mask)` | | 4 bytes | bit n-1 = channel n is allowed (n = 1..14) |
| `WirelessSWAPPossible(h, UInt32 *?, UInt32 *reason, 1)` | | | returns a Boolean (low byte); if false, shows STR# 8103 #`reason` from the library file |
| `WirelessSWAPEnable(h)` / `WirelessSWAPDisable(h)` | | | 0 = ok |
| `WirelessGetACL(h, void *acl)` / `WirelessSetACL(h, void *acl)` | | **13312 bytes** (§2.5) | |
| `WirelessAP_Dial(0x0A000101)`, `WirelessAP_Hangup(0x0A000101)` | base-station IP 10.0.1.1 | | modem control of an Apple base station |
| `WirelessAP_DialDynamic(0x0A000101, phone?, user?, pw?, 0)` | three Pascal/C strings **[?]** | | 0 → start polling |
| `WirelessAP_GetPPPStatus(0x0A000101, void *st, ptr data+18d4, 0)` | | `st[0]`, `st[3]` read **even on error**; -3162 = retry | polling thread |

### 2.1 Link-quality record (52 bytes; cache at `data+156c4`)

| off | size | meaning (consumer view) |
|---|---|---|
| 0 | u16 | **quality**, raw 0..92 (the Hermes "comms quality" SNR in dB). The app maps it through a table to 0..100 % and writes the percentage back into the field (§5). Zeroed when not in mode 1. |
| 2 | u16 | copied and compared, never displayed (Hermes signal level) **[?]** |
| 4 | u16 | copied and compared, never displayed (Hermes noise level) **[?]** |
| 6 | u16 | **flags**, below |
| 8 | u16 | **state**, below |
| 10 | 6 | **BSSID**. Shown as "XX XX XX XX XX XX" (base-station ID); all zero means none shown. Zeroed when not mode 1. |
| 16 | 33 | **SSID as a C string** (NUL-terminated, ≤ 32 chars). The app writes a NUL at +49 and converts in place to a Pascal string (`c2pstr`). |
| 49 | 1 | pad (the app overwrites it with 0) |
| 50 | u16 | copied, never interpreted **[?]** (perhaps the channel) |

Flags word (+6):

| bits | meaning as used |
|---|---|
| `& 0x000F` | **mode**. Only the value 1 is tested ("client mode, link info valid"). If mode ≠ 1, the SSID, BSSID and signal are ignored or zeroed. |
| `0x1000` | at startup, skip the RON/GetConfig probe **[?]** |
| `0x2000` | at startup, RON is needed before GetConfig **[?]** (radio dozing) |
| `0x4000` | **radio off**. Window shows "off", menu is empty, no scan. |
| `0x8000` | **software base station running**. No scan; power-off asks first, then `SWAPDisable`. |

State word (+8), meaningful when mode == 1:

| value | UI behavior |
|---|---|
| 1 | **joined an access point** (infrastructure): signal bar and label shown, current SSID gets the menu check mark; when the AP_GetPPPStatus symbol exists, base-station modem polling starts |
| 2 | network menu is built **without scanning** (same as 0x8000). Avoid returning this. **[?]** |
| 3 | **not joined / searching**: status text STR# 8100 #3; signal, BSSID and SSID ignored |
| 4 | **computer-to-computer (IBSS)**: status text STR# 8100 #16; no signal bar; SSID listed in the "computer-to-computer" section of the menu |

What our library should return: mode 1 always while the card is in client
mode; state 1 with real BSSID/SSID/quality while joined; state 3 while
scanning or unjoined (SSID may be empty); bit 0x4000 when powered off.

### 2.2 Config record (56 bytes; `data+1548c`)

Only bytes **+2..+7 = the card's MAC address** are read. They are shown as
the "AirPort ID". `WirelessGetConfig` has to succeed at launch (fatal
otherwise) and whenever the radio goes from off to on. **[?]** The other 50
bytes are unused by this app.

### 2.3 Prefs record (512 bytes; `data+154c4`)

The app always calls `GetPrefs`, changes some fields, then calls `SetPrefs`
with the whole 512 bytes. **Store and return the full blob unchanged**,
including bytes the app never touches.

| off | type | meaning |
|---|---|---|
| 2 | u8 | checkbox 1014 in the main window: when set, the network menu gets **"Other…"** (STR# 8100 #7, closed networks). Probably "Allow closed networks". **[?]** |
| 3 | u8 | main window disclosure triangle (1003), expanded or not |
| 28 | char[32] | software base station network name (C string; zero-filled first; empty means owner name, then 8102 #1) |
| 60 | char[32] | software base station password (C string) |
| 92 | u16 | software base station channel (0 shows as channel 11) |
| 95 | u8 | set to 1 when software base station settings are saved; 0 means "not configured" (selects 8102 #8 / #13 texts) |
| 350, 351 | u8 | both set from checkbox 464 of the software base station window **[?]** |
| 352 | 20 × 8 | port mapping: `{u16 publicPort; u16 privatePort; u32 privateIP}`, ended by publicPort 0 |

A zero-filled default is fine. Note that prefs+2 = 0 hides "Other…".

### 2.4 Scan entry (50 bytes) and `WirelessScanMerge`

The app calls `WirelessScanMerge(h, buf, &count, 2, 5)` with `count = 32` and a
1600-byte buffer. It does this **synchronously while building the network
pop-up menu**, and again in the Create Network dialog to reject duplicate
names. The meaning of the constants 2 and 5 is unknown **[?]** (passes and
dwell/timeout?). Return cached background-scan results quickly; the UI blocks
during the call.

| off | size | meaning as used |
|---|---|---|
| 0..13 | | not read by the app (in Hermes terms: channel, noise, signal, BSSID at +6, beacon interval) **[?]** |
| 14 | u16 | **802.11 capability info**: `0x0002` IBSS (listed under "computer-to-computer"), `0x0010` **Privacy** (selecting it asks for a password) |
| 16 | 33 | **SSID as a C string**. The app NUL-terminates at +49 and runs `c2pstr` |
| 49 | 1 | pad |

The whole 50-byte entry is attached to its menu item as property
`('1wcs','SCAN')`. At selection time the app reads it back and uses only +14
and +16.

Menu layout (0x7f50):
* If radio off: empty. If `0x8000` or state 2: a single separator.
* Count 0: STR# 8100 #6, disabled ("no networks" **[?]**).
* Infrastructure entries (not 0x2, SSID non-empty), in the order returned.
  Duplicate SSIDs are dropped (first one kept). Each item has command ID 1.
* If the current SSID (mode 1, state ≠ 4) is not among them, it is appended
  as an item with command 0.
* If prefs+2: "Other…" (8100 #7, command 2).
* If any IBSS entries: separator, italic header STR# 8100 #17 (command 0),
  then the IBSS entries (command 1).
* The current network gets check mark 18.
* Separator, then "Create Network…" STR# 8100 #15 (command 8).
* If `GetLinkQuality`/`GetPrefs`/`ScanMerge` returns an error, the error
  **number** is appended as a menu item.

### 2.5 ACL (13312 bytes; software base station only)

`UInt16 mac[512][3]` (3072 bytes), then `char name[512][20]` (19 chars + NUL).
On read the app stops at the first all-zero MAC or after 498 entries. Before
`SetACL` it zero-fills all 13312 bytes. Returning `GetACL` → 0 with all zeros
is fine.

---

## 3. Joining

### 3.1 Choosing a network from the main window pop-up

The pop-up (pane 214) runs 0x3b80 → 0x7dd0(menu, item). The item's command
ID decides what happens:

| cmd | action |
|---|---|
| 0, 5, 7 | nothing (returns -128) |
| 1 | network item (0x7a60): read the `SCAN` property. **If `cap & 0x10`**, send itself the Apple event `'aeSN'` with the SSID as `'----'` TEXT; that becomes command 9000 (§3.2). **Otherwise** call `WirelessAuthenticate(h, ssid_cstr, NULL)`. |
| 2 | "Other…": Apple event `'aeCN'`, which becomes 9001 (§3.3) |
| 3 | `WirelessAuthenticate(h, NULL, NULL)`, i.e. "any network" (the library substitutes an empty desired SSID) |
| 4 | power toggle (same as the power button) |
| 6 | `WirelessSWAPDisable(h)` if `0x8000` (after a confirmation) |
| 8 | "Create Network…": Apple event `'aeIB'`, which becomes 9004 |

Result handling in 0x3b80:
* `0` → refresh next tick (`App+2950 = 0` / `TickCount+60`);
* `-3152` → alert with STR# 8100 #12 (the "8105" class);
* `-128` → silent;
* anything else → alert with STR# 8100 #9 plus the number.

After a failure the pop-up is reset (0x57c0).

The alert (0x3a30) is a StandardAlert. Main text comes from STR# 8100 at
index 9 (class 8102), 11 (8104), 12 (8105) or 13 (other). Secondary text is
`NumToString(err)`, except for **-3152, -3278, -3259** (kOTAccessErr,
kENOMSGErr, kETIMEDOUTErr), which show no number.

### 3.2 Password-protected network (command 9000; 0x4120)

1. Get the network name: Apple-event direct parameter, TEXT, ≤ 255 bytes.
2. `WirelessUseResFile()`. Service = `STR# 8109 #1`, label/description =
   `STR# 8109 #2`. `WirelessDontUseResFile()`.
3. Keychain is used if `KCGetKeychainManagerVersion` is linked and
   `KCGetKeychainManagerVersion(NULL) != -2802`.
4. `KCFindGenericPassword(service, account = network name (Pascal), maxLen = 60, buf, &len, &item)`.
   If found with length > 0:
   `WirelessAuthenticate(h, ssid_cstr, password_cstr)` with errors **not**
   shown.
   * `0` → `KCReleaseItem`, done.
   * non-zero → **`KCDeleteItem(item)`** and fall through to the dialog.
5. Password dialog: PPob 2003, app-owned. Edit field `'PWD1'`, OK = 900,
   Cancel = 901, a checkbox for "add to keychain" (pane at +130 of the
   dialog). On OK, 0x425a0 takes up to 255 chars of the password. If the
   checkbox is on (and the keychain is available, else -25291), it calls
   `KCAddGenericPassword(service, account, len, pw, &item)`. On -25299
   (duplicate) it calls `KCSetData` instead. It then sets attributes
   `crtr = '1wna'`, `type = 'APPL'`, `cusi = true`, `desc` = STR# 8109 #2
   (when non-empty), `labl` = the network name, and calls `KCUpdateItem` and
   `KCReleaseItem`.
6. `WirelessAuthenticate(h, ssid_cstr, password_cstr)` **with** error alerts
   (§3.1 mapping).

### 3.3 "Other…" / closed networks (command 9001; 0x4020)

```
char ssid[34], pw[64];
err = WirelessPromptForOther(0, ssid, 34, pw, 64, 0, filterTVector);
if (err == 0 && ssid[0] != 0)
    WirelessAuthenticate(h, ssid, pw);   /* errors shown, as in §3.1 */
```

The **library owns this dialog**. The 7th argument is a raw native
`ModalFilterProcPtr` (a TVector at `data+15bc` → code 0x3f30), **not** a UPP:
call it directly from our own filter. It expects:
* **dialog item 8** = the network-name edit-text control. It reads it with
  `GetDialogItemAsControl` + `GetControlData(…,'text',256)`;
* **item 1** = OK. The filter deactivates it while the name is empty.
* Return/Enter (chars 3 and 13) give item -1 when the filter's base handles
  the event.

The password may be returned as `""` for an open network; treat `""` the
same as NULL. The buffer holds 63 characters at most, so a 64-hex raw PSK
does not fit.

### 3.4 `WirelessAuthenticate` argument layout

```
OSStatus WirelessAuthenticate(UInt32 handle,
                              const char *networkName,   /* C string, ≤32; NULL = any */
                              const char *password);     /* C string; NULL or "" = none */
```

Three arguments, no flags. Cross-check in the library (`AirPort_Driver`,
0x17d0): r4 NULL → a default empty SSID, r5 NULL → length 0. It writes Hermes
RIDs 0xFC00, 0xFC02 and 0xFC20/21 and hashes or parses the key itself. The
app never transforms the password; it passes exactly what was typed or what
the keychain returned. That makes the passphrase pass-through for WPA2
straightforward.

What our library must do with the result:
* Return 0 only when the credentials are accepted, or the join is under way
  with no evidence of a wrong key.
* Return **-3152 (kOTAccessErr)** for a definite wrong passphrase (WPA 4-way
  handshake failure, or a length outside 8..63). The user sees the "wrong
  key" text, and in the keychain flow the stale item is deleted and the user
  asked again.
* **Do not return transient errors** such as timeouts on the keychain path.
  Any non-zero result there deletes the user's saved password.
* The app is unresponsive while the call runs (it is synchronous on the main
  thread, under the busy flag). Blocking a few seconds for the handshake is
  acceptable; keep it bounded.

### 3.5 Create Network (command 9004; 0x4670)

The dialog (PPob 2001) has: name, defaulting to STR# 1000 #18 with the owner
name (STR −16413) and clipped to 32; password plus confirmation, which must
match; and a channel pop-up. The pop-up's first item is "Automatic (n)"
(n = `WirelessGetBestAPChannel`) followed by channels 1–14 that are set in
`WirelessGetPreferredChannels`.

On OK:
* `WirelessScanMerge` is called again. If an entry has the same name, it
  shows STR# 1000 #17 and stays in the dialog.
* If ScanMerge failed, **nothing is created**.
* Otherwise: an empty name gives `WirelessAuthenticate(h, NULL, NULL)`; else
  `WirelessCreateIBSS(h, name, pw /*"" if none*/, (UInt16)channel)`.

On success the app calls `WirelessGetLinkQuality` and sets the pop-up to the
returned SSID. Errors are not put in an alert; the pop-up is just reset.

### 3.6 Power and software base station

* **Power button** (message 1012 → 0x3c60): `on = !(lq.flags & 0x4000)`.
  If it is on and `0x8000` is set, it asks first (STR# 8102 #6/#7), then calls
  `WirelessSWAPDisable`. Then `WirelessOnOff(h, !on)`. The window follows
  the next LQ poll.
* Apple event 9006 (Boolean parameter): `WirelessSWAPDisable(h)`; if that
  succeeds and the Boolean is true, `WirelessOnOff(h, 0)`.
* Software base station start (0xe2a0): `WirelessSWAPPossible(h, &x, &reason, 1)`.
  If false, it shows STR# 8103 #reason from the library file. Otherwise it
  calls `WirelessSWAPEnable(h)`. To refuse cleanly, return false with a
  reason index that has text.

### 3.7 Apple events the app handles (from the Control Strip and from itself)

All of them use event class **`'aeAP'`**. The app's own network pop-up uses
the same events: 0x8820 builds them, addressed by `typeProcessSerialNumber`
`'psn '`, and sends them with `AESend`. The Control Strip
(`control-strip.md`) sends the same events to the process with signature
`'1wna'`. PowerPlant turns each (class, ID) pair into a command number
through the app's `'aedt'` resource. That resource is in the app's resource
fork, which is not in the images, so the ID ↔ command pairing below is
inferred from which parameters each handler reads. I consider it solid.

| event ID | command | parameters the handler reads | what it does |
|---|---|---|---|
| **`'aeSN'`** (join a protected network) | 9000 → 0x4120 | `keyDirectObject '----'` as **`'TEXT'`**: the network name, raw bytes without a length byte, ≤ 255 | Keychain lookup (STR# 8109 #1 service, name as account). On a hit it calls `WirelessAuthenticate(h, name, kcPassword)`. On a miss, or if that fails (the item is then deleted), it shows the password dialog, may add the password to the keychain, then calls `WirelessAuthenticate(h, name, typed)` with error alerts. §3.2. |
| **`'aeCN'`** ("Other…" / closed network) | 9001 → 0x4020 | none | `WirelessPromptForOther(…)`, then `WirelessAuthenticate(h, name, pw)`. §3.3. This is what the app's own menu sends for its "Other…" item (command 2), so `'aeCN'` means **Choose Network (Other)**, not dial-up. |
| **`'aeIB'`** (create a computer-to-computer network) | 9004 → 0x4670 | none | Create Network dialog, then `WirelessCreateIBSS`. §3.5. |
| **`'aeDS'`** (turn off the software base station) | 9006 → 0x52d0 | `'----'` as **`'bool'`** (1 byte, optional; defaults to false) | `WirelessSWAPDisable(h)`; if that succeeds and the Boolean is true, also `WirelessOnOff(h, 0)`. The strip sends false. |

Common behavior:
* Each handler does nothing if `WirelessConnect` is not linked (NULL
  TVector).
* If another command is still running (`App+2975`), the handler only beeps.
* With a card present they use the global handle. Without one they open and
  close a temporary handle, and if 2962 is clear they also post an `'ask '`
  message to the app object.
* Failures in 9000/9001 are shown with the alert in §3.1. 9004 and 9006
  return their status without an alert.
* The app opens the event's sender to the front as needed. The Control Strip
  launches the app first if it is not running (0x8b10/0x8bd0 in the app's
  copy of that code).

For the replacement this means: nothing in these events crosses the
WirelessAPI boundary. They keep working as long as the library calls they
lead to (`Authenticate`, `PromptForOther`, `CreateIBSS`, `SWAPDisable`,
`OnOff`, `ScanMerge`, `GetBestAPChannel`, `GetPreferredChannels`,
`GetLinkQuality`) behave as in §2–§3. An open network chosen from the strip is
joined by the strip itself; only protected networks reach the app, through
`'aeSN'`.

---

## 4. TCP/IP and Open Transport ports

The app **does not modify TCP/IP**. It opens the Network Setup database
read-only (`OTCfgOpenDatabase`, `OTCfgGetCurrentArea`, `OTCfgOpenArea`) and
lists the `'tcp4'` entities, flagging those in the active set. It then
parses the active entity's prefs. `OTCfgSetPrefs` and `BeginAreaModifications`
are linked (Apple's MoreNetworkSetup glue) but every path reaches them with
the "modify" flag false, so they are dead code. Any re-DHCP after a join is
the library's job (Apple's library exports `WirelessKickTCPConfig*`; the app
does not import it).

Per active TCP/IP config (0x6430 → parser 0x56e50):
* `'pnam'` → config name. Shown in the "TCP/IP is set to ^0" message,
  STR# 8003 #12.
* `'port'` → the port **user** name (Pascal), e.g. "Ethernet".
* `'iitf'` → method, IP, mask, zone, then **`path[36]`** (OT **port name**)
  and **`module[32]`** (OT **module name**).
* `'dtyp'` → device type.
* The port ref is found with `OTFindPort(&rec, path)` (or `"ddp1"` if the
  module is `"ddp"`). It is confirmed by 0x56d20, which checks that
  `OTGetUserPortNameFromPortRef` equals `'port'`, `rec.fPortName` equals the
  path, `rec.fModuleName` equals the module, and
  `OTGetDeviceTypeFromPortRef` equals `'dtyp'`. Otherwise portRef = 0.

How the port is classified:
1. **Module name `"radio"` or `"156,WaveLAN-IEEE"`** (`EqualString`, ignoring
   case) → AirPort. Sets global `data+169e2`; the status line shows the
   normal AirPort/base-station text (STR# 263 #14).
2. Otherwise, by `OTGetDeviceTypeFromPortRef(portRef) & 0xFFFF`:
   * 0 (port not found): treated as wired only if the user port name is
     `"Ethernet"`;
   * 3, 5, **10 (Ethernet)**, 14–19: wired → `App+2971 = 1`;
   * 2, 11, 12 (MDEV, SLIP, PPP): recognized, not wired;
   * 1, 4, 6–9, 13: not recognized.
3. If the active config is **not recognized at all**, it shows STR# 8003 #9 +
   8004 #5 and throws −1 during StartUp, which probably kills the app
   **[?]**.

Effect for us. With a card present this mostly changes one status line:
* If our TCP/IP port has module name `radio`, the app behaves as on Apple
  hardware.
* With the current driver's module name `bcmwl` and device type 10, it counts
  as "wired". The window still works but shows "TCP/IP is set to use ‹config›"
  (8003 #12) instead of the AirPort status text.
* Device type 0 with an unknown name would hit the fatal path.

The app re-reads this list periodically (0x76a0 → 0xbb0). It compares port
ref, config method and IP address, and refreshes the window when they change.

`OTInetGetInterfaceInfo(&info, 0)` (0x48fc0) only gets the local IP for the
base-station SNMP/ACP endpoint. It is not about the AirPort port.

**Requirements on our OT port:**
* `fModuleName = "radio"` (preferred), or at least device type
  `kOTEthernetDevice`;
* a stable `fPortName` that `OTFindPort` can find;
* a user port name from our port configurator. Apple's is "AirPort".

---

## 5. Signal strength

* Source: `WirelessGetLinkQuality`, u16 at **+0**, polled once per second.
* Raw range: 0..92 maps through this table, and any value ≥ 93 becomes 100:
  `0,10,20,23,26,29,32,35,38,40,43,46,49,52,55,58,60,62,64,66,68,70,72,74,76,78,80,80,80,81,81,81,82,…,99,99,99,99,100,100,100,100`
  (`data+9898`). It rises steeply to 80 % at raw 26, then about 1 % per 3
  units. This is the Hermes "comms quality" (SNR in dB).
* Shown only when mode 1 and state 1: the progress-bar pane 218 gets the
  percentage (0..100), and pane 222 is its label. In any other state they are
  hidden. The bar is redrawn only when the mapped value changes.
* **Mapping for the BCM4306:** `raw = clamp(rssi_dBm − noise_dBm, 0, 92)`.
  Then 10 dB → 43 %, 20 dB → 68 %, 30 dB → 81 %, 45 dB → 86 %. +2 and +4 may
  carry signal and noise. They are only used for change detection, which
  costs one redundant refresh a second at most.

---

## 6. Resources the replacement must carry

These are read **after `WirelessUseResFile()`**, so they live in the
library's resource file (Apple's `AirPort Driver` file). They are not in the
app. Best: copy them from Apple's original resource fork. Index meanings are
inferred from where each string is used.

| STR# | indices used | used for |
|---|---|---|
| 8100 | 1, 2, 4, 5 | power texts: 4 / 5 = on / off state, 1 / 2 = "turn on" / "turn off" button titles **[?]** |
| 8100 | 3, 16 | status: searching (state 3) / computer-to-computer (state 4) |
| 8100 | 6, 7, 15, 17 | menu: no networks, Other…, Create Network…, IBSS section header |
| 8100 | 9, 11, 12, 13 | error alert main texts (§3.1) |
| 8101 | (loaded, unused) | — |
| 8102 | 1, 2, 3, 6, 7, 8, 9, 10, 11, 12, 13, 14 | software base station: default name, "is on" status, confirmations, panel texts |
| 8103 | `reason` from SWAPPossible | why a software base station is not possible |
| 8109 | 1, 2 (3) | keychain service name, description (alternate description) |

The app's own resources (STR# 8003/8004/1000/259/262/263/264, PPob 1000,
2001, 2003, and so on) come from the app file and are not our concern.
`GetIndString` searches down the resource chain, so missing library strings
show up as empty text rather than crashes. The one exception is
`Get1Resource` at init (§1.2), which leaves NULL handles; those also turn
into empty text.

---

## 7. What the replacement must satisfy

**Linking**
- [ ] Fragment named `WirelessAPI`, `oldDefVersion <= 2`, with **every**
      function in §2 exported. `WirelessAP_GetPPPStatus` may be left out to
      turn off base-station modem polling; the app checks it for NULL.
- [ ] `WirelessUseResFile()`/`WirelessDontUseResFile()` (no arguments) make a
      resource file containing STR# 8100–8103 and 8109 current, then restore
      the previous one.

**Card present and power**
- [ ] `WirelessConnect(&h, 0)` returns 0 when the BCM card is up, and can be
      opened, closed and reopened at once (the app probes, closes, then
      reopens).
- [ ] At launch, `WirelessStatus` (return `st & 0x2` = 0 is fine),
      `WirelessGetLinkQuality`, `WirelessGetConfig`, `WirelessRON` and
      `WirelessROFF` **all return 0**, including when the radio is off.
      Otherwise the app shows a fatal alert.
- [ ] LQ flags: low nibble = 1; `0x4000` set exactly while powered off;
      `0x8000` clear (no software base station); `0x1000`/`0x2000` clear.
- [ ] `WirelessOnOff(h, 1/0)` powers on/off; the next LQ poll reflects it.
- [ ] `WirelessGetConfig` puts the MAC at bytes 2..7 of a 56-byte buffer.

**Networks**
- [ ] `WirelessScanMerge(h, buf, &count /*in 32*/, 2, 5)` fills 50-byte
      entries: capability word at +14 (IBSS 0x02, **Privacy 0x10, set for
      WEP/WPA/WPA2**), SSID as a NUL-terminated C string at +16. Return 0,
      and quickly: use cached results.
- [ ] `WirelessGetLinkQuality` (52 bytes): +0 quality 0..92, +8 state
      (1 joined, 3 searching, 4 IBSS; never 2), BSSID at +10, SSID C string
      at +16.
- [ ] `WirelessGetPrefs`/`SetPrefs` keep an opaque 512-byte blob (default
      zeros; prefs+2 = 1 shows "Other…").

**Joining**
- [ ] `WirelessAuthenticate(h, ssid, pw)`: C strings; NULL or "" password =
      open; NULL SSID = any network; a non-empty password is used as the WPA
      passphrase (8–63). Return 0 on success or join in progress, -3152 on a
      definite bad key, and never a transient error (it deletes keychain
      items).
- [ ] `WirelessPromptForOther(0, ssid, 34, pw, 64, 0, filterProcPtr)`: a
      library dialog with OK = item 1 and network name = edit-text control
      item 8. Call the app's filter directly. Return 0 on OK, -128 on Cancel.
- [ ] `WirelessCreateIBSS`, `WirelessGetBestAPChannel` (1..13) and
      `WirelessGetPreferredChannels` (bitmask, bit 0 = channel 1) return sane
      values. An error from IBSS creation is acceptable.

**Software base station / ACL / base-station modem**: these need only be
stubs:
- [ ] `WirelessSWAPPossible` returns false with a valid STR# 8103 index;
      `SWAPEnable`/`SWAPDisable` return 0 or an error; `GetACL` returns 0
      with zeros; `SetACL` returns 0.
- [ ] `WirelessAP_Dial`/`Hangup`/`DialDynamic` return an error. If
      `WirelessAP_GetPPPStatus` is exported, it must zero its buffer; it is
      better to omit it.

**TCP/IP / OT port**
- [ ] Our OT port's module name is `radio` (the app then shows the normal
      AirPort status), or at least has device type `kOTEthernetDevice`, and
      the TCP/IP config's port must be findable by name. The app never
      writes TCP/IP prefs, so any DHCP renewal after a join is ours to do.

**Keychain**
- [ ] STR# 8109 #1 should equal Apple's service string, so passwords Apple's
      library stored still match. The exact text is in Apple's resource fork,
      which is not in the images. **[?]**
- [ ] Passwords longer than 60 bytes are never found in the keychain
      (`maxLength` 60), so the app re-prompts.
