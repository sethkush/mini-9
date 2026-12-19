# WirelessAPI (AirPort 2.0-era) — interface specification

Reverse-engineered from the PowerPC code of Apple's "AirPort Driver" file. The goal is a
drop-in replacement library with the same exports, running on the Broadcom BCM4306 driver
(`src/bcm/bcmctl.h`), so that Apple's unmodified AirPort application works with it, WPA2
included.

Confidence markers: **[verified]** means read directly from the code. **[inferred]** means
deduced from how the value is used, or from Lucent/Agere Hermes conventions. **[?]** means
not resolved.

---

## 0. Sources and layout

`images/airport/AirPort_Driver` is a data-fork-only file that holds **three** PEF containers:

| offset | size | contents |
|---|---|---|
| 0 | 73296 | **WirelessAPI library** (`AirPort_Driver.s/.code/.data`), 48 exports. TOC = data+0. |
| 73296 | 1344 | small helper lib: exports `OTGetUserPortName`, `OTGetPortIcon` |
| 74640 | ~65 KB | the **OT/DLPI driver** (Lucent HCF 4.6; exports `InitStreamModule`, `GetOTInstallInfo`, `TheDriverDescription`, …). Its disassembly is in `images/airport/apdrv/c.s`. The private-command jump table is at driver TOC+0x720 and covers codes 0x01–0x1A. Driver addresses below ("ndrv 0x…") are code offsets in that container. |

The resource fork is **not** in the extracted files, but the library and the app both depend
on it (§6).

`AirPort_Control_Strip` **does not import WirelessAPI.** It contains its own statically linked
copy of the same code (same strings, same RIDs, same `0x5A5A00xx` messages) and talks to the
driver over a STREAMS stream itself (§7).

Library globals (TOC = data+0):

| TOC off | meaning |
|---|---|
| 852 (s16) | refnum of the library's own resource file; −1 when closed |
| 854 (s16) | `CurResFile` saved when that file was opened |
| 856 (s32) | "inside ScanMerge" flag: changes how `WirelessScan` behaves |
| 860 (s32) | DLPI bind reference count (`WirelessRON`/`ROFF`) |
| 0x8D4 | FSSpec of the library file, copied from the CFM init block (`fragLocator`, kinds 1/2) by the init routine at 0x3010 |

The init routine (0x3010) also calls `InitOpenTransportPriv`, after checking Gestalt
`'otan'` bit 0; it returns −3201 if Open Transport is absent. The term routine (0x30b0) closes
the resource file and Open Transport.

### Error codes

| value | OT name (probable) | where it comes from |
|---|---|---|
| 0 | noErr | |
| −50 | paramErr | `WirelessConnect(NULL,…)` |
| −108 | memFullErr | `AP_DialDynamic` alloc failure, SWAP |
| −128 | userCanceledErr | `WirelessPromptForOther` Cancel |
| −3151 | kOTBadOptionErr | association status 102: AP rejected the **authentication algorithm** (802.11 status 13). Authenticate then falls back to Open System. |
| −3152 | kOTAccessErr | association status 101: **wrong key** (802.11 status 15, "challenge failure"). The app shows its "wrong password" alert (ALRT/STR 8105) **only** for this code. |
| −3160 | kOTBufferOverflowErr | scan returned more entries than the caller's array holds (the list is truncated) |
| −3162 | kOTNoDataErr | `AP_GetPPPStatus` got no UDP reply; the app retries 10× |
| −3201 | kOTNotFoundErr / kENOENTErr | no AirPort port; `WirelessConnect` `flags != 0`; stream open failed |
| −3259 | kETIMEDOUTErr [?name] | no association within ~2 s (100 polls ≥ 20 ms) |
| −3278 | kENOMSGErr [?name] | driver reply shorter than 4 bytes, or the wrong reply code |
| −1 | | `GetInfo` alloc failure, `PutInfo(NULL)` |
| small positive | DL error | `WirelessPutInfo` returns `dl_errno` from a DL_ERROR_ACK |
| <0 other | | the raw `putmsg`/`getmsg` result is passed through |

---

## 1. Calling conventions

These are standard PowerPC CFM C calls: arguments in r3…r10, result in r3. "Handle" (`WRef`
below) is the `int` stream descriptor returned by `stream_open_priv`. Apple's code never
dereferences it except to pass it to `putmsg`/`getmsg`, so **a replacement may store anything
32-bit in it** (for example a pointer to its own context).

```c
typedef long  WRef;       /* opaque; Apple: OT StreamRef (fd) */
typedef long  WErr;       /* OSStatus/OTResult as in the table above */
```

All strings passed into the API are **C strings** (the app NUL-terminates its Pascal strings
and passes `p+1`). All strings returned are C strings unless stated otherwise.

---

## 2. Library ⇄ driver stream protocol

This section matters because the control strip uses it directly.

### 2.1 Transport

* Port selection (`WirelessConnect`, also in the strip): iterate `OTGetIndexedPort(&rec, i)`
  for i = 0, 1, …. Take the first port where **the first 4 bytes of `fPortName` (rec+24) are
  `'enet'`** and **`fModuleName` (rec+60) equals `"radio"` or `"156,WaveLAN-IEEE"`**
  (strcmp). Copy `fPortName` and `stream_open_priv(fPortName, 0, ctx)` it (blocking stream).
  Apple's driver registers its module as `"radio"`; our driver currently uses `"bcmwl"`.
* Requests are sent with `putmsg(fd, &ctl, NULL, 0)`, which makes them M_PROTO. The control
  part's first 32-bit word is the command `0x5A5A0000 | code`.
* Replies are read with `getmsg(fd, &ctl, NULL, &flags)` with `flags = RS_HIPRI` (1). The
  driver sends every reply as **M_PCPROTO** (driver code: `db_type = 131`). The reply's first
  word is `0x5A5A0000 | replyCode`. `getmsg` blocks.
* Errors come back as a 16-byte DL_ERROR_ACK-shaped M_PCPROTO:
  `{ u32 5, u32 erroredPrimitive (the 0x5A5A.. code), u32 dl_errno, u32 unix_errno }`.
  The library only recognises this in `PutInfo`, where it returns `dl_errno` from +8.
  Everywhere else a non-matching reply gives −3278.
* All multi-byte header fields are **big-endian (host)**. Payload words read from or written
  to the Hermes hardware (RID data, scan records, comms quality) are **little-endian**, and
  the library byte-swaps the ones it interprets.

### 2.2 Command table

Every code below is `0x5A5A0000 + n`, given here as **hex (decimal)** to match `control-strip.md` §2.3, which documents the same protocol from the control strip's side. The two documents agree on every code and layout. "Lib" means the WirelessAPI routine that sends it.

| req | reply | lib helper / export | request payload (after the 4-byte code) | reply payload | driver action [verified in ndrv] |
|---|---|---|---|---|---|
| 0x01 (1) | 0x02 | `WirelessScan` | — | N × 50-byte Hermes scan records (§3.1, raw LE); count = (len−4)/50. The lib reads at most 1754 bytes, i.e. ≤35 records. | Starts an inquiry and arms a 1000 ms timer. Replies when the 0xF101 scan info frame arrives. On timeout it replies with DL_ERROR_ACK `{5, 0x5A5A0001, −1, −1}`; the lib then returns noErr with 0 entries. |
| 0x03 (3) | 0x05 | `WirelessOnOff(h,true)` | — | — | Clears "radio off" (softc flags6 0x8000) and re-enables the MAC if it was active; `OTChangePortState(port, kOTPortOnline 0x25000004)`. |
| 0x04 (4) | 0x05 | `WirelessOnOff(h,false)` | — | — | Disables the MAC and runs a Hermes cmd 17 (radio off) [inferred]; sets flags6 0x8000; `OTChangePortState(kOTPortOffline 0x25000003)`. |
| 0x06 (6) | *none* | helper 0x20 "enable/commit" | — | — | Enables the MAC port (applies the RIDs written so far). **No reply.** The lib then polls status (cmd 22) if it wants to wait. |
| 0x09 (9) | 0x0A | helper 0x150 "disable" | — | the lib reads ≤80 bytes and ignores them | Disables the MAC port. |
| 0x0D (13) | 0x0E | `WirelessGetLinkQuality` | — | 52 bytes = `WLinkQuality` (§3.3) | see §3.3 |
| 0x0F (15) | 0x10 | `WirelessGetInfo` | `u16 rid, u16 lenWords` (8 bytes in total) | `u16 lenWords, u16 rid, data…` (Hermes LTV; message length lenWords·2+8) | RID 0xA000 → copies 512 bytes of prefs from driver RAM; 0xA001 → 13312-byte ACL; 0xFC01 → the 6-byte MAC; any other RID → hardware read. Error → DL_ERROR_ACK. |
| 0x11 (17) | 0x12 | `WirelessPutInfo` | `u16 lenWords, u16 rid, data…` (Hermes LTV); total ctl length = lenWords·2+6 | — | RIDs 0xAxxx are driver-private (stored in RAM and **not** sent to the card); others go to the hardware. Error → DL_ERROR_ACK. |
| 0x13 (19) | 0x15 | `WirelessAPEnable` | — | — | Disables the MAC, sets AP mode (flags6 0x2000), port type (softc+3366) = 2, reconfigures. |
| 0x14 (20) | 0x15 | `WirelessAPDisable` | — | — | Clears AP mode; port type = 1; flushes; re-enables as a station. |
| 0x16 (22) | 0x17 | `WirelessStatus`, helper 0x1440 | — | 6 bytes: `u16 flags, u16 apMode, u16 linkStatus` (§3.2) | |
| 0x18/0x19 (24/25) | — | (not used by lib or strip) | — | — | Register/unregister the stream as a listener [inferred]. |
| 0x1A (26) | *none* | Authenticate, for `"<…>"` passwords | NUL-terminated string (inner text of `<…>`) | — | Driver-specific key/secret pass-through (ndrv 0x4070) [?]. |

Codes 0x02, 0x05, 0x0A, 0x0E, 0x10, 0x12, 0x15 and 0x17 are reply codes only. Other values in 0x01..0x1A get a DL_ERROR_ACK. Any other code goes to the DLPI
path.

### 2.3 DLPI bind ("radio on" reference)

* `WirelessRON` → helper 0x200(h, 0x809B). This sends a DL_BIND_REQ (20 bytes:
  `{1, sap=0x809B, max_conind 0, u16 service_mode 2 (DL_CLDLS), u16 conn_mgmt 0,
  xidtest_flg 3}`) and expects DL_BIND_ACK (4) with the same SAP. It is reference-counted
  through TOC+860: once bound, further calls only increment the count. It returns a Boolean,
  which RON discards.
* `WirelessROFF` → helper 0x350(h, force=false): decrements the count and sends
  DL_UNBIND_REQ (2), expecting DL_OK_ACK (6), when the count reaches 0.
  `WirelessDisconnect` calls it with force=true (count := 0 and always unbinds).
* Why it matters: the driver has no special case for SAP 0x809B. It does keep the MAC active only while a client holds the port: ndrv 0xfb0/0x1060 set and clear softc flags6 0x0008. Whether a bind or merely an open/attach triggers this was not traced [?]. When nobody does, status flag 0x2 and
  link-quality bit 0x2000 are set, and **the app calls `WirelessRON` when it sees them**.

### 2.4 Hermes RIDs the library uses (all go through GetInfo/PutInfo)

| RID | name (Lucent/Agere) | use |
|---|---|---|
| 0xFC00 | CNF_PORT_TYPE | 1 = infrastructure (Authenticate, CreateIBSS); 3 = used temporarily for scanning while disabled (ScanMerge) |
| 0xFC01 | CNF_OWN_MAC_ADDR | GetConfig (the driver answers from RAM) |
| 0xFC02 | CNF_DESIRED_SSID | Authenticate/CreateIBSS; Scan saves it, sets it to "" and restores it |
| 0xFC03 | CNF_OWN_CHANNEL | CreateIBSS, APEnable |
| 0xFC04 | CNF_OWN_SSID | CreateIBSS, APEnable |
| 0xFC0E | CNF_OWN_NAME | GetConfig +8 |
| 0xFC10 | CNF_OWN_DTIM_PERIOD [inferred] | GetConfig +42 |
| 0xFC20 | CNF_ENCRYPTION (WEP on) | 0/1 |
| 0xFC21 | CNF_AUTHENTICATION | 1 = Open System, 2 = Shared Key |
| 0xFC81 | CNF_CREATE_IBSS | 1 in CreateIBSS, 0 otherwise |
| 0xFC83 | CNF_RTS_THRESHOLD | GetConfig +44 |
| 0xFC84 | CNF_TX_RATE_CONTROL | GetConfig +46 |
| 0xFCB0 | CNF_DEFAULT_KEYS | the 4 WEP keys; LTV len 33: key0 `{u16 lenLE, u8[14]}` at data+0 (only key 0 is set) |
| 0xFCB1 | CNF_TX_KEY | 0 |
| 0xFD10 | CHANNEL_LIST | GetPreferredChannels (bitmask, LE) |
| 0xFD11 | REGULATORY_DOMAINS | GetRegulatoryDomains |
| 0xFD14 | ? (NIC/firmware information) [?] | GetConfig +48..+53 (3 words, byte-swapped) |
| 0xA000 | driver-private: **prefs blob** (512 bytes) | Get/SetPrefs |
| 0xA001 | driver-private: **ACL** (13312 bytes) | Get/SetACL |

Helpers: 0x4b0 = read one u16 RID (swapped to host); 0x5c0 = write one u16 RID (swapped to
LE); 0x520 = read an SSID-style RID (`u16 lenLE, chars`) into a C string ≤33; 0x640 = write a
C string as such a RID (len words = (n+1)/2 + 2).

---

## 3. Structures

### 3.1 `WScanEntry` — 50 bytes (`WirelessScan`, `WirelessScanMerge`)

This is the Lucent/Agere Hermes scan record, post-processed by the library [verified].

| off | type | field | source |
|---|---|---|---|
| 0 | u16 | channel (1–14) | hw, byte-swapped by lib |
| 2 | u16 | noise level, Hermes units | hw, swapped |
| 4 | u16 | signal level, Hermes units. ScanMerge sorts on this, descending. | hw, swapped |
| 6 | u8[6] | BSSID | hw, raw |
| 12 | u16 | beacon interval (TU) | hw, swapped |
| 14 | u16 | capability: 802.11 bits (0x0001 ESS, **0x0002 IBSS**, **0x0010 Privacy**) plus two **library flags** (below) | hw + computed |
| 16 | char[34] | SSID as a **C string** (≤32 chars + NUL; NUL at most at +48). The lib moves the raw `u16 len, chars` from +16/+18 down to +16. The app sets +49 = 0 and converts it to a Pascal string in place. | hw, reshaped |

Library flags in +14 (routine 0x25e0) [verified]:
* `0x8000`: the SSID's first 6 chars equal the **lowercase hex** of BSSID bytes 3..5.
* `0x4000`: the SSID (after skipping that 6-char prefix when 0x8000 is set) starts with
  `"AirPort Network "`, `"AirMac Network "` or `"Apple Network "`, followed by those 6 hex
  chars or `"XXXXXX"`. This marks an Apple base station still using its factory default
  name. I did not trace how the app uses either flag.

Hermes level units: dBm = value − 149 (0x95), as in Linux orinoco for Agere firmware
[inferred; this binary does not show the conversion]. Typical values are 40–100.

How the app uses it [verified]: the network menu lists entries with `(cap & 0x0002) == 0` and
a non-empty SSID. **Closed networks (empty SSID) are hidden**; IBSS entries are counted
separately. It stores the whole 50-byte entry as menu-item property (`'1wcs'`, `'SCAN'`).
When the user joins, `(cap & 0x0010)` decides whether to ask for a password (keychain or
dialog) or call `WirelessAuthenticate(h, ssid, NULL)`.

### 3.2 Status reply (cmd 22) and `WirelessStatus` outputs

Driver reply payload (ndrv 0x1d1c) [verified]:

| off in reply | field | bits |
|---|---|---|
| +4 u16 | **flags** → `*outFlags` (zero-extended to u32) | `0x0001` radio switched off (cmd 4) · `0x0002` MAC not active: no client holds the port, card idle/powered down (the app calls RON) · `0x0004` MAC port disabled (between cmd 9 and cmd 6) |
| +6 u16 | **apMode** → `*outAP` (low byte) | 1 while software-base-station (AP) mode is on (cmd 19) |
| +8 u16 | **linkStatus** (not returned by `WirelessStatus`; used by the enable/wait helper) | Hermes link status: 1 connected, 2 disconnected, 3 AP change, 4 out of range, 5 back in range, 6 association failed. Apple additions from the 0xF202 assoc-status info frame: **101** = status 15 (challenge failure, wrong WEP key), **102** = status 13 (unsupported auth algorithm), **103** = other failure. (If an internal flag is set, the driver substitutes the result of ndrv 0xb8f0 [?].) |

Enable/wait helper (lib 0x20, `wait=1`) [verified]: send cmd 6, then up to 100 times: spin
≥20 ms (OTElapsedMilliseconds, **no yielding**), read status. `apMode≠0` → 0;
`linkStatus==1` → 0; `101` → **−3152**; `102` → **−3151**; anything else keeps polling.
After 100 polls → **−3259**. `wait=0` sends cmd 6 and returns `putmsg`'s result.

### 3.3 `WLinkQuality` — 52 bytes (`WirelessGetLinkQuality`)

Driver builds a 56-byte reply (ndrv 0x19fc). The lib copies reply+4..+55 [verified]:

| off | type | field | notes |
|---|---|---|---|
| 0 | u16 | comms quality (Hermes CQ, 0..92-ish, roughly SNR in dB) | hw RID 0xFD43 word 0, swapped by lib. The app maps it through a 93-entry table to a percentage (≥93 → 100%). |
| 2 | u16 | signal level (Hermes units) | 0xFD43 word 1 |
| 4 | u16 | noise level (Hermes units) | 0xFD43 word 2 |
| 6 | u16 | **status** | low 4 bits = linkStatus (§3.2; 1 = connected). `0x8000` AP mode · `0x4000` radio off · `0x2000` MAC not active (same as status flag 0x2) · `0x1000` card absent or not ready (set when driver softc+4 bit 0x2000 is clear; the meaning is inferred from the control strip, which closes the stream and shows "no card" when it sees this bit, see control-strip.md §1.2). The app skips `WirelessGetConfig` when 0x1000 is set; **keep it clear.** |
| 8 | u16 | **mode** = port type | 1 infrastructure client, 2 software base station, 3 scan/"demo" ad-hoc, **4 = created an IBSS** (driver reports 4 and status low bits 1 when CREATE_IBSS is set) |
| 10 | u8[6] | current BSSID | driver RAM |
| 16 | char[34] | current SSID, C string | driver RAM. The app forces +49 = 0 and converts it to Pascal. |
| 50 | u16 | current TX rate (host order) | RID 0xFD44; Lucent units: Mb/s, with **6 meaning 5.5** [inferred] |

The lib zeroes +0/+2/+4 unless `(status & 0xE000) == 0 && (status & 0xF) == 1`; otherwise it
byte-swaps them. The driver itself zeroes them when not connected. The app additionally
clears quality, BSSID and SSID unless status==1, not radio-off, not AP, and `mode != 3`
[verified, app 0x1ad0].

### 3.4 `WConfig` — at least 54 bytes (`WirelessGetConfig`)

| off | type | field | source |
|---|---|---|---|
| 0 | u16 | — (not written) | |
| 2 | u8[6] | **MAC address** ("AirPort ID"); the **only field the app reads** | RID 0xFC01 (driver RAM) |
| 8 | char[34] | station name, C string ≤33 incl. NUL | RID 0xFC0E |
| 42 | u16 | RID 0xFC10 (DTIM period?) [?] | hw |
| 44 | u16 | RTS threshold | RID 0xFC83 |
| 46 | u16 | TX rate control | RID 0xFC84 |
| 48 | u16[3] | RID 0xFD14 words 1..3, swapped [?] | hw |

Note that MAC bytes go in at +2 as raw RID data words.

### 3.5 Prefs blob — 512 bytes (`WirelessGetPrefs`/`WirelessSetPrefs`)

This is opaque storage that the driver keeps for the app and the library (RID 0xA000). Known
fields:

| off | type | meaning | who |
|---|---|---|---|
| 0 | u16 | version; **SetPrefs always forces it to 5** | lib |
| 2 | u8 | app UI checkbox (menu command 1014 toggles it) | app |
| 3 | u8 | app UI checkbox | app |
| 28 | char[32] | software base station network name (C string, zero-filled; may be unterminated at 32). Default when empty: "Software Base Station". | app/SWAP |
| 60 | char[32] | software base station password (C string) | app/SWAP |
| 92 | u16 | SWAP channel (0 → 11) | app/SWAP |
| 94 | u8 | SWAP currently on (SWAPEnable sets 1, Disable 0) | lib |
| 95 | u8 | SWAP has been configured (app sets 1 on save; `SWAPPossible` reason 1 if 0) | app |
| 96 | Pascal string (≤254) | name of the TCP/IP configuration that was active before SWAP; restored by `SWAPDisable` | lib |
| 350, 351 | u8 | SWAP dialog checkbox (both written from the same control) | app |
| 352 | 20 × 8 bytes | `{u16, u16, u32}` entries from the SWAP dialog (port-mapping-like) [?] | app |

### 3.6 ACL — 13312 bytes (`WirelessGetACL`/`WirelessSetACL`)

| off | layout |
|---|---|
| 0 | 512 × 6-byte MAC addresses. The list ends at the first entry whose first u16 is 0. |
| 3072 | 512 × 20-byte names, C strings (≤19 chars + NUL); entry *i* at 3072 + 20·i |

The driver consults the MAC half in AP mode (ndrv 0x3698). `SetACL` sends only **6650
words**, i.e. ACL bytes 0..13297; the last 14 bytes (the tail of name #511) are dropped
[verified; probably a bug].

### 3.7 `WAPPPPStatus` — 104 bytes (`WirelessAP_GetPPPStatus`)

Parsed from a UDP reply from a hardware base station (§5 AP_*). The library zeroes the record
first. The reply body is TLVs `{s16 len, s16 tag, data}` starting at offset 2 and must begin
with bytes `08 02`.

| tag | → off | type |
|---|---|---|
| 785–788 | 0,1,2,3 | u8 each |
| 789 | 4 | u32 |
| 790 | 8 | u32 |
| 793 | 12 | u16 |
| 792 | 14 | u8 |
| — | 15 | u8: round-trip time in ticks (computed, clamped to 255) |
| 791 | 16 | Pascal string, len & 63 |
| 801–806 | 80,84,88,92,96,100 | u32 each |

---

## 4. Exported functions used by the AirPort app

The app imports these **weakly**. It tests `&WirelessConnect` and `&WirelessUseResFile` for
NULL. A missing library means "no AirPort card".

### WirelessAPIVersion
`UInt32 WirelessAPIVersion(void)` → **0x01308000** (NumVersion 1.3.0 final) [verified].
The app compares `(v & 0xFFFF0000) >= 0x01110000` to decide whether STR# 8109 #3 exists.
`WirelessGetVersionAPI` (not imported) returns the same value.

### WirelessConnect
`WErr WirelessConnect(WRef *outRef, long flags)`
* `flags != 0` → −3201 (only 0 is supported); `outRef == NULL` → −50.
* Port search as in §2.1. If no port matches, or `stream_open_priv` returns −1, it returns
  −3201. Otherwise `*outRef = fd` and it returns 0.
* **It does not associate.** Despite the name it only opens the control stream. The app calls
  it at launch, and **a non-zero result makes the app treat the card as absent** (flag
  2970). In the main path the app throws a fatal alert.

### WirelessDisconnect
`WErr WirelessDisconnect(WRef h)`: forced DLPI unbind (§2.3), then `stream_close(h)`.
Always returns 0. **It does not disassociate**; it closes the handle.

### WirelessOnOff
`WErr WirelessOnOff(WRef h, Boolean on)`: cmd 3 (on) or cmd 4 (off). It expects reply 5
(else −3278; `putmsg`/`getmsg` errors pass through) and returns 0 on success. The app's radio
toggle calls `WirelessSWAPDisable` first when in AP mode.

### WirelessRON / WirelessROFF
`WErr WirelessRON(WRef h)` and `WErr WirelessROFF(WRef h)`: the reference-counted DLPI bind
and unbind (§2.3). Both **always return 0**.

### WirelessStatus
`WErr WirelessStatus(WRef h, UInt32 *outFlags, UInt8 *outAPMode)`: cmd 22.
`*outFlags = flags` (§3.2), `*outAPMode = low byte of apMode`. Returns 0, −3278, or the
stream error. App use: `if (flags & 0x2) WirelessRON(h)`.

### WirelessGetLinkQuality
`WErr WirelessGetLinkQuality(WRef h, WLinkQuality *q)`: cmd 13, then 52 bytes as in §3.3.
Returns 0 or −3278 or the stream error.

### WirelessGetConfig
`WErr WirelessGetConfig(WRef h, WConfig *cfg)`: six GetInfo reads (§3.4). It stops at the
first error and returns it. If GetConfig fails during startup, the app shows the error alert
(STR# 8003/8004).

### WirelessScanMerge
`WErr WirelessScanMerge(WRef h, WScanEntry *list, long *ioCount, long passes, long delayTicks)`
[verified]
* `*ioCount` in = capacity, out = number of entries. **The caller's existing entries are
  ignored**: merging starts from 0 and only merges across passes.
* It sets the merge flag, saves FC02 (desired SSID) and sets it to "" if it was non-empty.
  If status flag 0x4 is set (port disabled), it saves and clears FC20 (WEP), switches FC00 to
  3 (if it wasn't already) and sends cmd 6 without waiting.
* For each of `passes`: `WirelessScan(h, local[32], &n)`. Every result whose BSSID matches an
  entry replaces that entry (all 50 bytes); otherwise it is appended if there is room.
  Between passes (not after the last) it waits `delayTicks` in a
  `WaitNextEvent(0, …, sleep 5, nil)` loop, so it **yields**.
* It qsorts the list by signal (+4), descending, and sets `*ioCount`.
* Restore: FC02 is written back. If the port had been enabled for the scan, it sends cmd 9
  (disable) and restores FC00/FC20, **without re-enabling**. It clears the merge flag and
  returns the last error (for example −3160).
* App calls: `(h, buf, &32, 2, 5)` from the network menu and from "Create Network" (to refuse
  a duplicate name; STR# 1000 #17).

### WirelessScan (not imported by the app; used internally)
`WErr WirelessScan(WRef h, WScanEntry *list, long *ioCount)`.
* Outside a merge it saves FC02 and sets it to "", and enables the port if it is disabled.
* cmd 1, then reads the reply (≤1754 bytes). Count = (len−4)/50. If that exceeds the
  capacity it returns −3160 and truncates.
* It copies the records, swaps fields 0/2/4/12/14, reshapes the SSID and sets the flags
  (§3.1).
* It restores FC02 and, if it had enabled the port, disables it again.
* A wrong reply code gives **0** with `*ioCount = 0`.

### WirelessGetPreferredChannels
`WErr WirelessGetPreferredChannels(WRef h, UInt32 *outMask)`: RID 0xFD10 word 0, swapped.
Bit *n−1* = channel *n* allowed (1–14). The app builds the SWAP channel menu from it.

### WirelessGetBestAPChannel
`long WirelessGetBestAPChannel(WRef h)` [verified]
* Mask from GetPreferredChannels, then `WirelessScan` with up to 35 entries.
* `e[ch+1] += level − 50` for each BSS. For ch = 1..14:
  `score = e[ch+1] + (e[ch]+e[ch+2])/2 + (e[ch−1]+e[ch+3])/4` (array indices are ch+1-based).
* Returns the allowed channel with the lowest score below 10000.
* If no channel qualifies it **returns an uninitialised register** (bug). The app replaces
  any result outside 1..13, and any GetPreferredChannels error, with channel 1.
* Used when CreateIBSS/APEnable are given channel 0.

### WirelessAuthenticate
`WErr WirelessAuthenticate(WRef h, const char *ssid, const char *password)`. Both may be NULL;
NULL ssid means "" (any network). This is the **join** call. It receives the **plaintext
password**. Sequence [verified]:
1. cmd 9 (disable); FC81 = 0; FC00 = 1 (BSS); FC02 = ssid.
2. If `ssid` is empty **or** the password is empty/NULL: FC20 = 0, FC21 = 1 (open), then
   enable+wait.
3. Else if the password is `"<…>"`: send cmd 26 with the inner text, then enable+wait.
4. Else WEP: FC20 = 1, FC21 = 2 (Shared Key), FCB1 = 0, then try in order:
   a. **Explicit key** (helper 0xa00): `$hex` or `0xhex`/`0Xhex` with exactly 10 or 26 hex
      digits; or a 7- or 15-char string `"…"` giving 5 or 13 literal bytes. Write key 0, then
      enable+wait. On −3151: disable, FC21 = 1 (open), enable (**no wait**, so the result is
      just `putmsg`'s).
   b. Otherwise **Apple password hash** (helper 0xcc0): `WirelessEncrypt(pw, key, 1)`, write
      the first **5** bytes, enable+wait. On −3152: disable, write the **13**-byte key,
      enable+wait.
   c. If (b) failed: remember whether the error was −3151. Then try the password as a **raw
      key** (helper 0xaf0): exactly 10/26 hex digits, or a 5/13-char ASCII literal. If it
      parses: disable, FC21 = 1 if (b) gave −3151, enable+wait.
5. On any final error: disable, FC20 = 0, FC21 = 1, FC02 = "". **The port is left
   disabled.**
* Returns 0, −3152 (wrong key; the app shows alert 8105), −3151, −3259 (not found or
  timeout; the app shows the generic alert 8102), or a stream error.
* App calls: `(h, ssid, NULL)` for open networks from the menu, `(h, ssid, pw)` after the
  password dialog or keychain, and `(h, NULL, NULL)` from one menu command (join any open
  network) and from "Create Network" with an empty name.

### WirelessCreateIBSS
`WErr WirelessCreateIBSS(WRef h, const char *ssid, const char *key, UInt16 channel)`
[verified]
* `channel == 0` → GetBestAPChannel.
* cmd 9. WEP setup through helper 0xd50(key, long = **false**): an empty key means WEP off
  and open auth; otherwise WEP on and FC21 = 2. Key formats are as in 4a, else the **5-byte**
  Apple hash; FCB1 = 0.
* FC00 = 1, FC04 = ssid, FC03 = channel, FC81 = 1, FC02 = ssid, then cmd 6 with **no wait**.
  It stops at the first error.
* On error: cmd 9, FC81 = 0, FC02 = "".
* The app calls it with the C strings from the "Computer to Computer" dialog and a channel
  from GetBestAPChannel.

### WirelessGetPrefs / WirelessSetPrefs
`WErr WirelessGetPrefs(WRef h, void *prefs512)`: GetInfo 0xA000 (257 words), copy 512 bytes.
**It copies even on error.**
`WErr WirelessSetPrefs(WRef h, const void *prefs512)`: GetInfo 0xA000 first, and returns that
error if it fails. Then PutInfo `{len 257, rid 0xA000, data}` with **data[0..1] forced to
5**.
The app always does read-modify-write (GetPrefs, change a byte, SetPrefs), and keeps its own
global copy.

### WirelessGetACL / WirelessSetACL
`WErr WirelessGetACL(WRef h, void *acl13312)`: GetInfo 0xA001 (6657 words), copy 13312 bytes.
`WErr WirelessSetACL(WRef h, const void *acl13312)`: PutInfo 0xA001 with len 6650 (§3.6).
The app edits the ACL in the SWAP dialog.

### WirelessPromptForOther
`WErr WirelessPromptForOther(const Rect *anchor, char *name, long nameMax, char *password,
long pwMax, Boolean fromControlStrip, ModalFilterProcPtr filter)` [verified]
* Opens the library's resource file (§6) and calls `GetNewDialog(8101, nil, -1)`; default
  item 1, cancel item 2.
* If `anchor` is not NULL (local Rect), it converts it to global coordinates and moves the
  window beside it, staying under the menu bar.
* Keyboard focus goes to **item 8**; **item 4** is the password control.
* The `filter` (a PPC ProcPtr; NULL means a StdFilterProc wrapper) is wrapped with
  `NewRoutineDescriptor(…, uppModalFilterProcInfo 0xFD0, kPowerPCISA)`.
* The loop runs `ModalDialog` until item 1 or 2. When `fromControlStrip` is set it instead
  calls `_ControlStripDispatch` (trap 0xAAF2) selector 0x040D, `SBModalDialogInContext`.
* OK: `GetControlData(item 8, 0, 'text', nameMax, name, &n)` with `name[n] = 0`;
  `GetControlData(item 4, 0, 'pass', pwMax, password, &n)` with `password[n] = 0`.
* Closes the resource file. Returns **0** on OK, **−128** on Cancel.
* It **only collects strings**; it does not join. The app calls `(NULL, buf, 34, pwbuf, 64,
  false, appFilter)` and then, if the name is non-empty, `WirelessAuthenticate`. The app's
  filter enables OK only while item 8 is non-empty.

### WirelessUseResFile / WirelessDontUseResFile (also WirelessOpenResFile / WirelessCloseResFile)
* `WirelessOpenResFile(Boolean makeCurrent)`: if not already open, saves `CurResFile`,
  calls `FSpOpenResFile(&libSpec, fsRdPerm)`, and calls `UseResFile(saved)` again if
  `!makeCurrent`. If already open it does **nothing**, not even UseResFile. Returns
  `ResError()`.
* `WirelessUseResFile()` = `OpenResFile(true)`.
* `WirelessDontUseResFile()` = `WirelessCloseResFile()`: `CloseResFile` if open, refnum = −1,
  returns `ResError()`.
* The app wraps every load of the library's string/dialog resources in this pair.

### WirelessSWAPPossible
`Boolean WirelessSWAPPossible(WRef h, FSSpec *outGatewayApp, UInt32 *outReason,
Boolean checkPrefs)` [verified structure, partly inferred meaning]
* Looks in the Extensions folder for a file of type `'appe'`, creator `'IPnl'` (Apple's IP
  gateway background app). If it isn't there, the reason is 2.
* Reads the current TCP/IP configuration (`'tcp4'`) through OTCfg. Reasons:
  * 3: Remote Access (`'ara '`) configuration problem.
  * 6: Remote Access option flags.
  * 4: AOL link module (`"AOLLinkmod"`, `"AOLLink0"`, `"AOL Link"`).
  * 5: `"CompuServe PPP"`.
  * 7: TCP/IP already uses AirPort (module `"radio"` / `"156,WaveLAN-IEEE"`).
* If `checkPrefs` and prefs+95 == 0, the reason is 1.
* Returns true if possible. On false the app shows **STR# 8103, index = reason**, from the
  library's resource file.

### WirelessSWAPEnable
`WErr WirelessSWAPEnable(WRef h)`
* Requires SWAPPossible. If that is false it **returns 0** without doing anything.
* GetPrefs. Quits a running `'IPnl'` process (AppleEvent). Reads the TCP/IP configurations,
  saves the current configuration's name to prefs+96 and switches TCP/IP [details not traced].
* `WirelessRON`, then `WirelessAPEnable(h, prefs+28 or "Software Base Station",
  prefs+60, prefs+92 or 11)`.
* Sets prefs+94 = 1 and calls SetPrefs. Launches the gateway app and waits up to 300 ticks
  for it to run.
* Returns the first error.

### WirelessSWAPDisable
`WErr WirelessSWAPDisable(WRef h)`
* Quits `'IPnl'`. Prepends the Pascal string `"#quit\r#end\r"` to the gateway's preferences
  file, whose name is STR 151 in the Preferences folder.
* GetPrefs, then `WirelessAPDisable`. On success: prefs+94 = 0 and SetPrefs.
* If prefs+96 names a TCP/IP configuration, it makes that configuration current and waits
  60 ticks.
* Returns the APDisable result.

### WirelessAP_Dial / WirelessAP_Hangup / WirelessAP_DialDynamic / WirelessAP_GetPPPStatus
These talk to a **hardware AirPort Base Station over UDP port 192** and do not involve the
card. The app always targets **10.0.1.1** (0x0A000101). [verified]
* `WErr WirelessAP_Dial(UInt32 ip)`: sends the single byte `0x07`.
  `WErr WirelessAP_Hangup(UInt32 ip)`: sends the single byte `0x06`.
  (`WirelessPogoHangup(ip)` is the same as Hangup.)
* `WErr WirelessAP_DialDynamic(UInt32 ip, ConstStr255Param phone, ConstStr255Param user,
  ConstStr255Param password, ConstStr255Param script)`: sends one datagram
  `0x07, [01 len phonePStr], [02 len userPStr pwPStr 01 00 00 00], [03 len compiledScript], 00`.
  Each block appears only if its input is present. The script compiler understands quoting
  and the keywords `match`, `send`, `sendcr`, `delay`, … ([details not needed]). The app
  passes `script = NULL`. Returns −108 if the allocation fails.
* `WErr WirelessAP_GetPPPStatus(UInt32 ip, WAPPPPStatus *st, void (*idle)(void),
  Boolean twoTries)`: sends `08 01 03 10` (and on the second try `08 01 03 20`). Waits up to
  45 ticks per try, calling `idle()`, for a reply beginning `08 02`, then parses §3.7.
  Returns −3162 on no reply (the app retries up to 10×).

---

## 5. Other exports (not imported by the app)

| export | signature / behaviour |
|---|---|
| `WirelessGetInfo` | `WErr (WRef h, UInt16 rid, UInt16 lenWords, void *ltv)`: cmd 15. Copies `min(replyLen−4, lenWords·2+2)` bytes `{u16 len, u16 rid, data(LE)}` to `ltv`. Errors: −1 (alloc), −3278, stream. |
| `WirelessPutInfo` | `WErr (WRef h, void *rec)`: `rec = {u32 scratch (overwritten with the code), u16 lenWords, u16 rid, data}`; cmd 17. Returns 0, −1 (NULL), stream error, −3278 (short reply), or `dl_errno`. |
| `WirelessEncrypt` | `void (const char *pw, UInt8 *key, Boolean long)`. `key` receives 13 (long) or 5 bytes of `MD5(pw ‖ S)`, iterated: D1 = MD5(pw‖S), D2 = H(D1), D3 = H(D2), key = D3[0..n). S = 16 bytes `16 EB AD 57 0F F4 E3 DE 7D 74 72 E8 D2 AB A6 A7`. **Caution:** the library calls `MD5Init` only once. Its `MD5Final` memsets the 88-byte context to zero, so the 2nd and 3rd rounds run with an **all-zero chaining state and zero count**, not the standard IV, so H is not standard MD5 [verified from code; check against a known key before relying on it]. If the allocation fails the key is all zero. |
| `WirelessAPEnable` | `WErr (WRef h, const char *ssid, const char *key, UInt16 channel)`: cmd 19 (expect 21); FC04 = ssid; FC03 = channel (0 → best); WEP via 0xd50(key, false); cmd 6 with no wait. |
| `WirelessAPDisable` | `WErr (WRef h)`: cmd 20 (expect 21). |
| `WirelessGetRegulatoryDomains` | `WErr (WRef h, char *out)`: RID 0xFD11, count byte then that many domain bytes, NUL-terminated. |
| `WirelessOpenResFile`, `WirelessCloseResFile` | see §4 |
| `WirelessKickTCPConfig`, `WirelessKickTCPConfigNoDialog` | `return 0` (stubs in the original) |
| `WirelessGetVersionAPI` | same as `WirelessAPIVersion` |
| `WirelessSWAPGetTCPConfig` | `WErr (StringPtr outName)`: reads the current `'tcp4'` configuration record (864 bytes); if record+256 ≠ 0, copies the Pascal name at +0 |
| `WirelessPing` | `(UInt32 ip)` → `WirelessAP_Ping(ip)`: an OT internet-services/UDP exchange with a base station [not traced] |
| `WirelessPogoHangup` | `(UInt32 ip)` → AP_Hangup |
| `WirelessAP_ScriptAppendMenu` | `(MenuHandle m)`: appends the names of `'jgES'` resources in the library file [inferred] |
| `WirelessAP_ScriptBuild` | builds a dial script from a `'jgES'` resource; −2 if `*count < 1` [not traced] |
| `__som_check_new`, `__som_check_ev` | SOM runtime stubs; not needed |

---

## 6. Resources the library must carry

The app loads these with the library's file made current through `WirelessUseResFile`.
The replacement therefore needs a **resource fork with the same IDs**, and an init routine
that records its own FSSpec. Copy them from the original "AirPort Driver" resource fork
(not present in `images/airport`).

* `STR#` **8100** (#1–5, #16), **8101**, **8102** (#2): loaded at app start (some are
  detached).
* `STR#` **8103**: SWAPPossible reason texts.
* `STR#` **8109** (#1–3): #3 only when version ≥ 1.11.
* `DLOG`/`DITL` **8101**: the "Other…" dialog (1 OK, 2 Cancel, 4 password field, 8 name
  field), Appearance edit-text controls.
* `STR ` **151**: the gateway preferences file name (SWAP).
* `'jgES'` resources: AP dial scripts.
* `STR#` 8003/8004 and ALRTs 8102/8105 may belong to the app; check the original forks.

---

## 7. Control strip

See `docs/airport-re/control-strip.md` for the full decode of the strip; the summary below agrees with it.


`AirPort_Control_Strip` imports only Toolbox, OT client and stream calls (`OTGetIndexedPort`,
`stream_open_priv`, `putmsg`, `getmsg`), **never WirelessAPI**. It contains its own copy of
the same routines and sends codes 0x01, 0x03, 0x04, 0x06, 0x09, 0x0D, 0x0F, 0x11, 0x16 and 0x1A. It uses RIDs
FC00, FC02, FC20, FC21, FC81, FCB0, FCB1 and 0xA000, and the 0x809B DLPI bind. It finds the
port by the `'enet'`/`"radio"` rule (§2.1) and uses `SBModalDialogInContext`.

So **a replacement library alone does not make the stock control strip work.** The options:
1. Have the BCM driver register its OT module as `"radio"` (port name `enet…`) and answer the
   `0x5A5A00xx` M_PROTO messages on its STREAMS module with M_PCPROTO replies. That means
   emulating the RIDs above: map FC02 + FC20 + FCB0 + enable to a join, and so on. WPA2 still
   cannot go through this path as built, because the strip's key paths are WEP-only. The
   `"<…>"` → cmd 26 pass-through is the only hook for an arbitrary secret.
2. Replace or patch the strip.
3. Do without it.

The app also checks whether the **current TCP/IP configuration's port module name** is
`"radio"` or `"156,WaveLAN-IEEE"` (app 0x65d8) to decide whether TCP/IP is "using AirPort".
Naming our module `"radio"` keeps that UI logic correct.

---

## 8. Replacement mapping (on top of `bcmctl.h`)

General notes:
* `WRef` = a pointer to a private context `{ short drvRef; … }`. Find `drvRef` by searching
  the unit table or Name Registry for the BCM ndrv. Calls go through
  `PBControlSync`/`PBStatusSync` with the csCodes in `bcmctl.h`. While waiting, loop on
  `kBcmCtlPoll` and yield (`WaitNextEvent`/`SystemTask`), unlike Apple's busy-wait.
* Unit conversions to Hermes units: `level = rssi_dBm + 149`. `noise`: the BCM gives none, so
  use a constant such as −95 dBm, which is 54. `quality = clamp(level − noise, 0, 92)`.
  TX rate: kBcmRate → Mb/s, with 5.5 reported as **6**.
* Keep the prefs (512 bytes, version forced to 5) and the ACL (13312 bytes) in a file in the
  Preferences folder. Apple kept them in the driver; the app only needs read-back
  consistency.
* Items `bcmctl.h` lacks and that should be added: **MAC address** (a status call, or read it
  from DLPI/Name Registry), **radio on/off**, **regulatory channel mask**, and **join by SSID
  with an "any" option**. Join currently takes a BSSID only; the library can pick the
  strongest scan match itself. A finished-scan indicator would also help; MLME state Idle
  after Scanning works for now.

| function | replacement behaviour |
|---|---|
| `WirelessAPIVersion`, `WirelessGetVersionAPI` | return `0x01308000` |
| `WirelessConnect` | find the driver. Not found → −3201; NULL → −50; `flags≠0` → −3201. Allocate the context, `*out = ctx`, return 0. **This must succeed for the app to see a card.** |
| `WirelessDisconnect` | free the context, return 0. Do not disassociate. |
| `WirelessRON` / `WirelessROFF` | keep a refcount and return 0. Optionally hold the radio powered while >0. |
| `WirelessOnOff(on)` | radio on/off (needs a new csCode; until then, off = `kBcmCtlDisconnect` and remember the "off" state). Return 0. Track `radioOff` for Status/LinkQuality. |
| `WirelessStatus` | `flags = (radioOff?1:0) | (driverStarted?0:2) | (portEnabled?0:4)`; `apMode = 0`. Leave bit 2 clear once the driver is up. Return 0. |
| `WirelessGetLinkQuality` | from `kBcmStsGetState`: status low nibble = 1 if `linkUp`, else 2 (disconnected); `| 0x4000` if radio off; **never set 0x1000**; 0x2000 only if the driver is not started. mode = 1, or 4 if we created an IBSS. +10 = bssid, +16 = ssid C string, +0/+2/+4 = quality/level/noise as above, +50 = rate. Return 0. |
| `WirelessGetConfig` | +2 = MAC (required; a failure makes the app show an error at startup). +8 = a station name (e.g. the Sharing Setup computer name or ""), +42 = 1, +44 = 2347, +46 = 3 (auto) [values cosmetic]. Return 0. |
| `WirelessGetPreferredChannels` | mask from the driver's regulatory domain (e.g. 0x7FF for channels 1–11). Return 0. |
| `WirelessScan` / `WirelessScanMerge` | `kBcmCtlScan` (broadcast, default channels). Poll until done, then `kBcmStsGetBssList`. Convert each `BcmStsBssEntry` to a 50-byte `WScanEntry`: channel, noise 54, level = rssi+149, bssid, beaconInterval, capability (802.11 bits; **set 0x0010 when hasRsn/hasWpa/WEP** so the app asks for a password), plus the 0x4000/0x8000 name flags; SSID as a C string at +16. Merge by BSSID over `passes` with `delayTicks` gaps, sort by level descending, apply −3160 truncation. Hidden SSIDs are fine; the app ignores them. **Do not disturb an existing association** (Apple's version rewrote desired-SSID). |
| `WirelessGetBestAPChannel` | same algorithm (§4) on our scan list. Always return a valid channel (fall back to 1, or 11). |
| `WirelessAuthenticate(ssid, pw)` | Scan, pick the strongest BSS whose SSID matches (or the strongest **open** one if `ssid` is ""/NULL). If none, return **−3259**. **RSN/WPA:** if `pw` is 64 hex digits use it as the PMK, else `PMK = PBKDF2-HMAC-SHA1(pw, ssid, 4096, 32)` (bcm/sha1.c already has it), `kBcmCtlSetPmk`, `kBcmCtlJoin(bssid)`, poll `linkUp` until done or ~10 s. A 4-way-handshake failure (wrong passphrase) → **−3152**, so the app shows the "wrong password" alert; association or auth refusal → −3151 or −3259. **Open:** Join and poll. **WEP:** unsupported by the driver → return −3151 (or add WEP later, following §4 for key-format parsing). `pw` empty on a protected network → −3152. Return 0 once linkUp. |
| `WirelessCreateIBSS` | not supported by the BCM driver → return −3167 (kOTNotSupportedErr) or −3151. The app shows its generic alert. |
| `WirelessPromptForOther` | **reimplement exactly** (§4): same DLOG 8101 resource, item numbers, `'text'`/`'pass'` tags, `SBModalDialogInContext` when `fromControlStrip`, return 0 or −128. This is the easiest place for WPA passphrases (pwMax = 64 from the app is enough for 63-char passphrases but **not** for a 64-hex PMK plus NUL; the app's buffer is 64). |
| `WirelessGetPrefs` / `WirelessSetPrefs` | file-backed 512-byte blob. SetPrefs forces bytes 0–1 to `0x0005`. Return 0. If no file exists, return zeros with version 5. |
| `WirelessGetACL` / `WirelessSetACL` | file-backed 13312-byte blob (no AP mode, so it has no effect). Return 0. |
| `WirelessUseResFile` / `WirelessDontUseResFile` / `WirelessOpenResFile` / `WirelessCloseResFile` | identical behaviour on the replacement's own resource fork (§6). Capture the FSSpec in the CFM init routine. |
| `WirelessSWAPPossible` | stub: `*outReason = 2` (gateway software not installed), return **false**. The app then shows STR# 8103 #2 from our resources, so word that string to say the base station is unsupported. |
| `WirelessSWAPEnable` | stub: return −3167, or 0 with no effect (Apple's own code returns 0 when not possible). |
| `WirelessSWAPDisable` | return 0. The app calls it before radio toggles whenever it thinks AP mode is on; we never report AP mode. |
| `WirelessAP_Dial`, `_Hangup`, `_DialDynamic`, `_GetPPPStatus`, `WirelessPing`, `WirelessPogoHangup` | These are hardware-independent UDP routines. Either port them faithfully (§4, §3.7; ~300 lines of OT UDP), or stub them: GetPPPStatus → −3162; Dial/Hangup/DialDynamic → 0. Only users with an Apple hardware base station at 10.0.1.1 notice. |
| `WirelessKickTCPConfig*` | return 0 |
| `WirelessGetInfo` / `WirelessPutInfo` / `WirelessEncrypt` / `WirelessAPEnable` / `WirelessAPDisable` / `WirelessGetRegulatoryDomains` / `WirelessSWAPGetTCPConfig` / `WirelessAP_Script*` | Not imported by the app. Export them for safety: GetInfo/PutInfo → −3167 (or emulate 0xA000/0xA001/0xFC01); Encrypt → implement as specified; AP* → −3167; RegulatoryDomains → `"\x10"`-style list or ""; Script* → 0. |

What the app needs before it believes a card is present and powered:
1. The library resolves under the CFM name **WirelessAPI**, with all 28 imported symbols, and
   `WirelessConnect` returns 0.
2. `WirelessAPIVersion` ≥ 0x01110000.
3. `WirelessStatus` returns 0 and flag **0x2 is clear**, or becomes clear after `WirelessRON`.
4. `WirelessGetLinkQuality` returns 0 with status bits **0x1000 and 0x2000 clear**, and
   0x4000 only when the user turned the radio off. When associated, the low nibble is 1,
   mode is 1, and BSSID/SSID are filled. When not associated, the low nibble is something
   other than 1 (2 is natural).
5. `WirelessGetConfig` returns 0 with a MAC at +2.
6. Resources from §6 are present in the library file. Missing STR# handles would make the app
   crash or show empty strings.
7. For the TCP/IP "using AirPort" logic and the control strip, the OT module name is
   `"radio"` and the port name begins with `enet`.

---

## 9. Open items

* RID 0xFC10 and 0xFD14 meanings (cosmetic, since the app ignores them).
* Link-quality bit 0x1000 source (softc+4 bit 0x2000); "keep clear" is safe.
* What cmd 26 does in the driver (ndrv 0x4070); probably a vendor key or secret setter.
* The exact OT error-constant names for −3259 and −3278 (the values are certain).
* The MD5 zero-state detail of `WirelessEncrypt` should be checked against a real Apple
  base-station password → WEP key pair before relying on it. This only matters for WEP
  compatibility with old Apple base stations.
* The internal TCP/IP switching in SWAPEnable was not traced (the replacement stubs it).
