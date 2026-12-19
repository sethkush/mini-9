# AirPort Control Strip (AirPort 2.0): how it talks to the card

Subject: Apple's "AirPort Control Strip" module (file type `sdev`, creator `1wcs`),
from `images/airport/AirPort_Control_Strip` (35189 bytes, PEF data fork only; the
resource fork with its PICTs and STR#s was not extracted). Addresses below are
code-section offsets from `AirPort_Control_Strip.s`. The driver side was read from
the third PEF container inside `images/airport/AirPort_Driver` (file offset 74640):
the Lucent HCF 4.6 based OT driver ("dle_wput"). `AirPort_Driver.s` holds only the
first container, the WirelessAPI library. Its jump table lives in the driver's data
at TOC+0x720. The scratch disassembly is in
a local disassembly listing (not included).

Confidence tags: **[seen]** read directly in code; **[inferred]** deduced from
the code's behaviour. **[?]** means unknown.

---

## 0. Summary

* The module does not go through WirelessAPI. It carries its own copy of that
  library's protocol code. It opens a raw STREAMS fd on the AirPort Open Transport
  port with `stream_open_priv`. Over that fd it speaks:
  * plain DLPI `DL_BIND_REQ`/`DL_UNBIND_REQ` (SAP 0x809B). This is the "radio
    on/off" reference count.
  * a private Apple primitive family: an M_PROTO whose first long is
    **`0x5A5A00nn`** ("ZZ"). The driver answers with M_PCPROTO `0x5A5A00mm`.
    Most commands are thin wrappers around **Lucent Hermes RIDs**: the CS reads
    and writes firmware configuration records such as 0xFC02 (desired SSID) itself.
* Every reply is read with a **blocking `getmsg` with RS_HIPRI**. A command that
  expects a reply and never gets one hangs the Finder. A reply to a command that
  expects none throws every later exchange out of step.
* To use it with our BCM4306 driver we would have to emulate a Hermes card in the
  OT module and binary-patch the module's port check. Recommendation (section 4):
  write our own control strip module, using this document as the UI and behaviour
  reference. Emulation is the faster alternative if open networks are enough.

---

## 1. Finding the card

### 1.1 Port selection (0x3b10) [seen]
It walks `OTGetIndexedPort(&rec, i)` for i = 0,1,2,... and takes the **first**
port that meets both of these tests:

1. The first four bytes of `fPortName` are `'enet'` (compared as a 32-bit word at
   0x3b78, so "enet", "enet1" and so on all pass), **and**
2. `fModuleName` is exactly `"radio"` or `"156,WaveLAN-IEEE"` (strcmp against
   strings at code+0x7fe0 / 0x7fe6). "radio" is the Name Registry node name of
   the AirPort card. "156,WaveLAN-IEEE" is the Lucent PC Card.

It then calls `stream_open_priv(fPortName, 0 /*blocking*/, otClientContext)`. A
result of -1 is an error, -3201. No port means -3201 as well.

Our port today is `fPortName = "bcmwl"`, `fModuleName = "bcmwl"` (the scanner
log shows `registered port "bcmwl" module "bcmwl"`), so **both tests fail**.

### 1.2 What happens when no card is found [seen]
* **msgInit (0x500).** Gestalt `'pccd'` bit 1 (PC Card machine) together with an
  Extensions file of type `ndrv` creator `1wpc` keeps the module loaded with no
  card. Otherwise a failed open makes `msgInit` return -1. The Control Strip then
  drops the module entirely, so on a desktop without a card it never appears.
* When loaded with no card: width 39 px, PICT 137 ("no card"). The menu has one
  italic item (STR# 8100 index 14). The balloon is STR# 256 index 4.
* **msgTickle** retries the open every 300 ticks (5 s) while the strip is visible.
  It closes the stream when the strip is hidden and reopens it when shown (0x3f0).
* A status reply with flag 0x1000, or a failed status call, closes the stream and
  goes back to the "no card" state (0xcb0).

### 1.3 Files it depends on [seen]
* The menu strings **are not in the module**. At init it scans the Extensions folder
  for a file of type `ndrv` with creator `1wdr` (AirPort Driver) or `1wpc`. It
  opens that file's resource fork and detaches `STR#` 8100, 8101 and 8102 (0x100,
  0x7a4). Without that file it falls back to empty lists, and every fixed menu
  item is blank.
* Its own resource fork supplies `PICT` 129–139, `STR#` 256 (balloon help),
  `pref` 256 (first byte nonzero: draw a number next to the icon), and DLOG/ALRT
  8102–8105.
* AppleEvent and launch targets: the AirPort application, signature `'1wna'`,
  type APPL. It is found by process list, otherwise through the desktop database
  (0x2f10).

---

## 2. Wire protocol

### 2.1 Common rules [seen]
* Requests go out with `putmsg(fd, &ctl, NULL, 0)`: **M_PROTO, control part
  only**. The driver dispatches only on `db_type == M_PROTO` with at least 4 bytes
  and `prim - 0x5A5A0001 <= 25`. Anything else goes to its DLPI code.
* Replies are read with `getmsg(fd, &ctl, NULL, &flags=RS_HIPRI)`: **M_PCPROTO
  only**, control part only. The reply's `ctl.len` must be at least 4, and the CS
  checks the first long. The maximum reply sizes are in the table. A larger reply
  would leave a remainder that breaks the next exchange.
* The driver's generic error reply (0x12d0) is a 16-byte M_PCPROTO
  `{ 5 /*DL_ERROR_ACK*/, failed_prim, dl_errno, unix_errno }`.
* Multi-byte fields in the `0x5A5A` headers are big-endian (native). **Record
  data is Hermes byte order (little-endian)**: the CS byte-reverses every numeric
  value it reads or writes inside a RID.

### 2.2 DLPI part ("WirelessRON/ROFF") [seen]
| Request | Layout | Reply expected |
|---|---|---|
| `DL_BIND_REQ` (0x3160, called as 0x3ed0) | prim=1, sap=**0x809B**, max_conind=0, service_mode=2 (CLDLS), conn_mgmt=0, xidtest=3; 20 bytes | `DL_BIND_ACK` (4) with `dl_sap == 0x809B` (ctl buffer 40 bytes). `DL_ERROR_ACK` (5) means failure. |
| `DL_UNBIND_REQ` (0x32a0) | prim=2 | `DL_OK_ACK` (6), buffer 80 bytes. 5 means failure. |

There is a process-wide count (TOC+628): only the first ON binds and only the
last OFF unbinds. The bind happens at open and the unbind before `stream_close`.
The stream stays bound while the strip is visible. Apple's driver has no special
case for SAP 0x809B. The bind presumably just keeps the hardware powered [?].
EtherTalk Phase 2 is SNAP-encapsulated, so almost no frame ever matches this
Ethernet-II SAP. Any frame that did would sit in the stream head unread, because
the CS only reads high-priority messages.

### 2.3 The `0x5A5A` commands
"Driver" is what Apple's dle_wput handler at that address does.

| nn | Name (WirelessAPI export) | Request after the prim | Reply | CS caller / notes |
|---|---|---|---|---|
| 01 | Scan (`WirelessScan`) | — | **Asynchronous.** `{0x5A5A0002, N × 50-byte entries}`, ctl buffer 1754 (at most 35 entries). On timeout (1000 ms) the driver sends DL_ERROR_ACK `{5,0x5A5A0001,-1,-1}`. | 0x4850. More than 32 entries gives -3160 and the pass is discarded. Driver 0x18f8 issues a Hermes inquiry and parks the queue; 0x3650 replies from the scan info frame. |
| 03 | Radio on (`WirelessOnOff(true)`) | — | `{0x5A5A0005}` exactly; otherwise -3278 | 0x3db0. Driver clears "off", powers and enables, and posts port event 0x25000004. |
| 04 | Radio off (`WirelessOnOff(false)`) | — | `{0x5A5A0005}` | Driver disables the port and posts 0x25000003. |
| 06 | Enable port / apply configuration (internal, lib 0x20) | — | **None** | 0x2fb0. Driver 0x19d0 enables the MAC (which starts association) and clears its last-result field. When the CS waits, it then polls with cmd 0x16. |
| 09 | Disable port (internal, lib 0x150) | — | anything; the driver sends `{0x5A5A000A}` | 0x30c0. The CS reads one message and ignores its contents. |
| 0D | Link quality / status (`WirelessGetLinkQuality`) | — | `{0x5A5A000E, 52-byte struct}` (56 bytes, buffer 80) | 0x4490. See 2.4. |
| 0F | Read RID (`WirelessGetInfo`) | `u16 rid, u16 count` (Hermes length in words, including the rid word) | `{0x5A5A0010, u16 count, u16 rid, (count-1) words of data}` | 0x4270. The CS copies `min(len-4, 2*count+2)` bytes. Driver specials: 0xA000/0xA001 are Apple private blocks, 0xFC01 is the MAC address; everything else is read from the firmware. |
| 11 | Write RID (`WirelessPutInfo`) | `u16 len, u16 rid, data` (len in words, counting the rid word; total size `2*len+6`) | `{0x5A5A0012}`. Otherwise DL_ERROR_ACK, and the CS returns the long at +8 (dl_errno) as the error. | 0x43a0. Driver: rid & 0xF000 == 0xA000 goes to Apple's store, everything else to the firmware. |
| 16 | Status (`WirelessStatus`) | — | `{0x5A5A0017, u16 bits, u16 apMode, u16 link}`: **10 bytes, buffer 10** | 0x3f00. See 2.5. |
| 1A | Authenticate (`WirelessAuthenticate`) | NUL-terminated string | **None** | 0x3a10. Used only when a password is written `<...>`; that path is unreachable from this module's UI. |
| 13/14 → 15, 18, 19 | Software base station on/off; event registration | — | — | Not used by the CS (WirelessAPI and the AirPort app use them). |

Unused numbers (2, 5, 7, 8, 10–12, 14, 16, 18, 21, 23) fall through to the driver's
DLPI code.

### 2.4 Status struct from cmd 0x0D (52 bytes after the prim) [seen]
| Off | Type | Meaning | Driver source |
|---|---|---|---|
| +0 | u16 LE | **comms quality**. The CS swaps it. It sets the icon bar count and the "^0" balloon number. | Hermes RID 0xFD43, word 0 |
| +2 | u16 LE | signal level (not used by the CS) | 0xFD43, word 1 |
| +4 | u16 LE | noise level (not used) | 0xFD43, word 2 |
| +6 | u16 BE | **flags**. Low nibble is the link status (1 = connected; this is the driver's Hermes LinkStatus, see 2.5). 0x1000 = card absent or not ready. 0x2000 = port not running [inferred]. **0x4000 = AirPort turned off**. **0x8000 = software base station active**. If any of 0xE000 is set or the nibble is not 1, the CS zeroes +0..+5. | 0x1a3c–0x1b84 |
| +8 | u16 BE | **mode**. 1 = station, 2 = software base station, 4 = computer-to-computer network created here (driver: RID 0xFC81 ≠ 0). The CS treats 3 like 4 [3 = joined IBSS?]. | driver field +3366 |
| +10..15 | | not used by the CS [?] | driver copies 6 bytes, probably the BSSID |
| +16..+48 | char[] | current SSID, NUL-terminated. The CS makes it a Pascal string in place and forces +49 = 0. "non-specified SSID !!" is treated as no SSID. | |
| +50 | u16 LE | current transmit rate (RID 0xFD44). Drawn as a number next to the icon when 1..10 and `pref` 256 is set. | |

### 2.5 Status from cmd 0x16 [seen]
* `bits` (+4): 0x1 = radio off. 0x2 = port not running [inferred]. **0x4 = port
  disabled**: the scan code then has to switch the port on itself (section 2.6).
* `apMode` (+6): nonzero = software base station active. The connect poll treats
  this as immediate success.
* `link` (+8): Hermes LinkStatus (1 connected, 2 disconnected, 3 AP change,
  4 out of range, 5 in range, 6 association failed) plus Apple's codes from
  authentication responses (driver 0x35f0):
  * **101** = 802.11 status 15 (challenge failure, wrong WEP key). The CS maps it
    to -3152.
  * **102** = status 13 (algorithm not supported). The CS maps it to -3151.
  * 103 = any other status. The CS keeps polling.

**Connect poll (0x2fb0).** Send 0x06. If waiting, up to 100 times: wait 20 ms,
send 0x16, then:
* `apMode` ≠ 0 or `link` == 1: success.
* 101: -3152. 102: -3151.
* Otherwise go round again.
* After about 2 s: **-3259**. The join code then resets everything to "any network"
  and no WEP.

### 2.6 Composite operations (RID numbers are Hermes/Agere) [seen]
**Join (0x3fe0)**, arguments `ssid` (NULL means "") and `password`:
1. Send 0x09.
2. Write 0xFC81 CreateIBSS = 0, 0xFC00 PortType = 1 (BSS), 0xFC02 DesiredSSID = ssid
   (`{u16 LE strlen, chars}`).
3. **No password or empty SSID**: write 0xFC20 WEP = 0 and 0xFC21 Auth = 1 (open),
   then send 0x06 and wait.
4. **Password `<x>`**: send 0x1A with "x", then 0x06 and wait.
5. **Otherwise**: WEP = 1, Auth = 2 (shared key), 0xFCB1 TxKey = 0. Then:
   * If the password is a literal key (`$`+10/26 hex, `0x`+10/26 hex, or `"..."`
     of 5 or 13 characters): write 0xFCB0 (4 keys × {u16 LE len, 14 bytes}; only
     key 0 is filled; 72-byte request), send 0x06 and wait. On -3151, send 0x09,
     set Auth = 1 and send 0x06 without waiting.
   * If not: derive a 40-bit key with Apple's password hash and try it. On -3152,
     try the 104-bit key. Then try the password as plain ASCII or hex. On -3151,
     fall back to open authentication.
6. On final failure: send 0x09, set WEP = 0, Auth = 1 and DesiredSSID = "".

Apple's password hash (0x3c70): `d = MD5(password ‖ salt)`. Then `MD5Update`
and `MD5Final` run twice more over `d` on a context left zeroed by the previous
`MD5Final`; it is **not** re-initialised, so this is not plain MD5. The key is
the first 5 or 13 bytes. The salt is the 16 bytes at code+0x7ff7:
`16 eb ad 57 0f f4 e3 de 7d 74 72 e8 d2 ab a6 a7`. **None of step 5 is
reachable from this module's UI**: networks with the privacy bit go to the
AirPort app instead (section 3.3). Its only caller passes NULL.

**Scan for the menu (0x4ad0)**:
1. Read 0xFC02 (count 18). If it is not empty, write 0xFC02 = "".
2. Send 0x16. If `bits & 4` (port disabled): read 0xFC20 and set it to 0 if
   nonzero; read 0xFC00 and set it to 3 if not 3 (Lucent ad-hoc demo mode); send
   0x06 without waiting.
3. **Two passes**: send cmd 0x01 for up to 32 entries, merge by BSSID, then pump
   `WaitNextEvent` for 5 ticks.
4. Sort by +4 (signal level), strongest first.
5. Restore 0xFC02. If step 2 changed anything, send 0x09 and restore 0xFC00 and
   0xFC20, leaving the port disabled as it was.

**Scan entry (50 bytes, Agere layout)** [seen]:

| Off | Field |
|---|---|
| +0 | u16 LE channel |
| +2 | u16 LE noise |
| +4 | u16 LE signal |
| +6 | BSSID[6] |
| +12 | u16 LE beacon interval |
| +14 | u16 LE capability |
| +16 | u16 LE SSID length (the CS reads the first byte) |
| +18 | SSID[32] |

The CS uses only signal, BSSID, capability and SSID:
* Capability 0x0002 (IBSS) puts the entry in the computer-to-computer section.
* Capability 0x0010 (Privacy) means the network needs a password.
* The CS sets 0x8000 itself when the SSID starts with the last 3 MAC bytes in hex.
* It sets 0x4000 for Apple default names ("AirPort Network ", "AirMac Network ",
  "Apple Network " followed by those hex digits or "XXXXXX").
* It also reads RID **0xA000** (count 257, 512 bytes, Apple's private block).
  Data byte 2 nonzero adds one extra menu item (cmd 2). **If this read fails, the
  menu is only the error number**, so an emulator must answer it.

---

## 3. User interface

### 3.1 Control Strip messages [seen] (main at 0x10f0, table at TOC+0x2a8)
| Message | Behaviour |
|---|---|
| 0 init | Gestalt checks, open the port, bind, status, load PICTs and strings, `RegisterAppearanceClient`. Returns -1 when there is no card and the machine is not a PC Card machine. |
| 1 close | Unbind, `stream_close`, free resources. |
| 2 features | 7: wants mouse clicks, does its own tracking, custom help. |
| 3 width | 96 px with a card, 39 px without. |
| 4 tickle | Visibility tracking. Retries the open every 5 s. Every 300 ticks re-reads status (cmd 0x0D). Redraws when quality, mode or flags change, then returns 4 (help state changed). Returns 1 (resize) when the card comes or goes. |
| 5 draw | Icon, chosen below. |
| 6 click | Builds and tracks the menu (`SBTrackPopupMenu`), then acts on the choice. |
| 7 save | Does nothing. |
| 8 help | STR# 256: 1 = "...^0" with the quality number (connected), 2 = AirPort off, 3 = not connected, 4 = no card. |

### 3.2 Icon (0xa90) [seen]
Checks run in this order; the first match wins:

| Condition | PICT |
|---|---|
| No card | 137 |
| flags & 0x4000 (off) | 130 |
| flags & 0x8000 or mode 2 (base station) | 138 |
| link 1 and mode 3 or 4 (computer-to-computer) | 139 |
| link ≠ 1 | 131 |
| link 1, quality 0 | 131 |
| link 1, quality 1–2 | 132 |
| link 1, quality 3–9 | 133 |
| link 1, quality 10–15 | 134 |
| link 1, quality 16–25 | 135 |
| link 1, quality above 25 | 136 |

### 3.3 Menu (built at 0x1a70; command table at TOC+0x2cc)
Indices are into STR# 8100 unless marked "8102". The texts are in Apple's AirPort
Driver file and were not extracted, so the meanings are inferred.

1. Header, italic, inert: index 4 (on) or 5 (off). If the base station is active
   or mode = 2, an extra italic header (8102 index 2) follows.
2. Separator, then **index 10 → cmd 7 "Open AirPort…"**: `SetFrontProcess` if
   '1wna' is running, otherwise `LaunchApplication` with launchContinue and
   launchNoFileFlags.
3. If on and not a base station:
   * Separator. If the scan is empty: index 6, disabled.
   * One item per unique non-IBSS SSID: **cmd 1**, with the 50-byte scan entry
     attached as menu item property ('1wcs','SCAN'). The current SSID gets a
     check mark (•) while link = 1. If the card's current SSID was not found and
     the mode is not 4, it is still added (inert, checked).
   * If byte 2 of RID 0xA000 is nonzero: index 7 → cmd 2, AppleEvent
     `'aeAP'/'aeCN'` to the app [probably "connect" for dial-up, ?].
   * Computer-to-computer section: italic header index 17, then IBSS SSIDs the
     same way (cmd 1).
   * Index 15 → **cmd 8**, AppleEvent `'aeAP'/'aeIB'` ("Create Network…").
4. If base station: 8102 index 5 → **cmd 6**. When flags & 0x8000, a confirm
   dialog (8103) follows, then `'aeAP'/'aeDS'` with keyDirectObject `bool` false.
5. Separator, then index 1 ("Turn AirPort On") or 2 ("Turn AirPort Off") → **cmd 4**.
   * Turning off while the base station is active shows the confirm dialog, then
     sends `'aeDS'` with true to the app.
   * Otherwise it sends 0x03 or 0x04 directly.
6. If status or RID 0xA000 failed: the menu is just the error number.

**Choosing a network (cmd 1, at 0x1540)**:
* If the entry's capability has 0x0010 (Privacy), send `'aeAP'/'aeSN'` to the app
  with keyDirectObject `TEXT` = SSID. The app asks for the password.
* Otherwise join directly: SSID, no password (2.6).

**AppleEvent and launch details**:
* AppleEvents (0x24b0) are built with a `typeProcessSerialNumber` target of the
  app's PSN and sent with `AESend(..., kAENoReply, ...)`.
* If the app is not running, the module first launches it (0x2920) with
  launchContinue and an 'odoc' AppleEvent coerced to `'appa'`. That event names a
  placeholder FSSpec (all 0xFF) [?: probably a "launched by the strip, stay in the
  background" signal].
* Error alerts:

  | Error | Alert |
  |---|---|
  | -3152 | ALRT 8105 |
  | -43 (app not found) | 8104 |
  | anything else nonzero | 8102 |

* After an action, the module refreshes status at once.

---

## 4. Using it with our BCM4306 driver

### 4.1 What our OT module would have to answer (Hermes emulation)
In `src/ndrv/dlpi.c`, add a vendor branch before the `prim >= 100` drop. That drop
is **dangerous** for this client: the CS would block forever in `getmsg`.

1. **Port match.**
   * Either binary-patch the CS: the 6 bytes at **file offset 0x87c0**
     (`"radio\0"` → `"bcmwl\0"`), plus the two `'enet'` compare immediates at
     code 0x3b7c/0x3b80 (file offsets 0x435c/0x4360) → `'bcmw'`.
   * Or register a port named "enetN" with module "radio". That fights Apple's own
     driver file, which must be present anyway for the strings (1.3).
   * Patching an Apple binary also rules out redistribution.
2. **DLPI.** Accept a second stream binding SAP 0x809B, with `DL_BIND_ACK`
   echoing the SAP, and `DL_UNBIND_REQ` → `DL_OK_ACK`. Both work already, and both
   are M_PCPROTO. Preferably never deliver frames to that stream.
3. **Replies.** M_PCPROTO, with the exact sizes in 2.3:
   * 0x01 → `0x5A5A0002` plus at most 32 entries in the Agere layout (2.6).
     Channel, RSSI and capability come from our BSS list. Replying from a cached
     list at once is fine; a delayed reply is allowed but blocks the Finder.
   * 0x03/0x04 → `0x5A5A0005`, and set or clear the 0x4000 status flag. The radio
     power hook into the driver is optional.
   * **0x06 → no reply.** Start the join with the "RIDs" collected so far, and
     reset `link` to 0.
   * 0x09 → `0x5A5A000A`. Stop or disassociate, or just mark the port disabled.
   * 0x0D → `0x5A5A000E` plus 52 bytes:
     * +0 = quality: SNR in dB fits the CS's thresholds.
     * +6 = 0x0001 when associated, 0x4000 when off, 0x1000 when there is no card.
     * +8 = 1.
     * +16 = SSID, NUL-terminated.
     * +50 = rate.
   * 0x0F: Hermes record emulation for 0xFC00 (port type), 0xFC02 (desired SSID,
     `{u16 LE len, char[32]}`), 0xFC20 (WEP flag), **0xA000 (512 zero bytes)**.
     Reply with `0x5A5A0010` and zeroes for any other RID.
   * 0x11: store 0xFC00, 0xFC02, 0xFC20, 0xFC21, 0xFC81, 0xFCB0 and 0xFCB1, then
     reply `0x5A5A0012`. An empty SSID means "any network". Note that
     DesiredSSID = "" is written before every scan and on join failure.
   * 0x16 → `0x5A5A0017` plus 6 bytes:
     * `bits` 0x4 when not enabled.
     * `apMode` 0.
     * `link` 1 once associated, or 101 or 102 for WEP authentication failures.
     * Association must finish within about **2 s of 0x06**, or the CS resets to
       "any network". Our join path (scan, auth, assoc, then the WPA 4-way
       handshake) can run longer. Option: report link = 1 when 802.11
       association completes and let the WPA handshake finish later.
   * 0x1A → no reply. Ignore.
   * Anything else in 0x5A5A0001..0x5A5A001A → `DL_ERROR_ACK {5, prim,
     DL_NOTSUPPORTED, 0}`. Do not drop it.
4. **Plumbing.** The OT module has to call the driver's scan, join and state
   operations. Today these exist only as PBControl/PBStatus codes in
   `src/bcm/bcmctl.h`, run in the NDRV fragment. The handoff (`07-frame-handoff`)
   would need a request path with completion back to a deferred task. Note that
   `bcmctl.h` deliberately says "WHY NOT DLPI" for this kind of logic.

**Functional limits even when all of the above works:**
* **No WPA from the strip.** The CS knows only open networks and WEP. Any network
  with the Privacy bit is passed to the AirPort application (`'aeSN'`). That app
  goes through WirelessAPI, which speaks the same protocol with more commands and
  is WEP-only.
* Workaround: the emulator clears the Privacy bit for networks whose PMK our
  driver already has (set by our own tool). The CS then joins them as "open", and
  the driver brings in the PMK.
* "Open AirPort…", "Create Network…" and base station items depend on Apple's
  AirPort app.
* The menu text needs Apple's AirPort Driver file in Extensions, or a stub file of
  type `ndrv`/`1wdr` that carries STR# 8100–8102. Without either, the items are
  blank.

### 4.2 Recommendation
**Write our own control strip module.** Use this spec for the UI: the same menu
shape, icon states, 5 s status poll, 300-tick open retry, and bind/close on
show/hide. Talk to the driver through the existing `bcmctl.h` PBControl/PBStatus
calls:
* `kBcmCtlScan` and `kBcmStsGetBssList` for the menu.
* `kBcmCtlJoin` and `kBcmCtlSetPmk` for joining, with a WPA password dialog. The
  PSK→PMK step is PBKDF2-SHA1 with 4096 iterations; `src/bcm/sha1.c` exists. It
  takes about a second on a G4 [?].
* `kBcmStsGetState` for the icon.

Reasons:
* It supports WPA2, which is what networks use today.
* It does not depend on patched Apple binaries or on Apple's driver, app and
  resource files.
* It keeps Wi-Fi control logic out of the STREAMS module, as `bcmctl.h` intends.

**Effort.**
* Own module: about 1.5–2.5 weeks. Most of that is the `sdev` packaging and
  build under Retro68 (an `sdev` resource; PPC code needs a routine-descriptor
  stub [?]), popup menu and help through `ControlStripDispatch` (0xAAF2;
  selectors: 0x0203 open module resources, 0x0408 track popup, 0x040A help,
  0x040D modal dialog, 0x0506 indexed string), icons, and a password dialog.
  Driver work is small, because the control API already exists.
* Hermes emulation in the OT module plus patching Apple's strip: about 3–5 days.
  That covers the vendor dispatch and synthetic RID store (~500–700 lines), the
  driver request path, and testing on the mini.
  * Gives Apple's polished strip quickly, for **open networks** and pre-provisioned
    WPA via the Privacy-bit trick.
  * Leaves the 2 s association deadline, blocking `getmsg`, and dependence on
    Apple files as permanent risks.
  * A reasonable stop-gap only if WPA password entry from the strip is not needed.

### 4.3 Open questions
* The STR# 8100/8102 texts: not extracted, because the resource forks are missing
  locally. The item meanings above follow from code paths and are not confirmed.
* Mode 3 in the 0x0D struct, and `bits` 0x2 in 0x16 / flag 0x2000 in 0x0D: the
  driver derives them from internal flags that were not traced.
* What `'aeCN'` and the 0xA000 block mean.
* Whether the AirPort app (`AirPort.s`) needs more commands (13/14/18/19 and
  Apple RIDs 0xA000/0xA001). Only relevant if we want the app to work too.
