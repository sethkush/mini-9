# Software Base Station (SWBS) — how Apple's pieces fit together

Reverse-engineered from three binaries:
* `images/airport/AirPort_Driver`: the WirelessAPI library. Disassembly is in `AirPort_Driver.s`, resources in `rsrc/AirPort_Driver.rsrc`.
* `images/airport/AirPort_AP`: the gateway, data fork only.
* `images/airport/AirPort_AP_Support`: the STREAMS modules.

Read `wirelessapi.md` first (prefs layout, command table, RIDs). Markers: **[verified]** means read in the code, **[inferred]** means deduced, **[?]** means unresolved.

How the two PEFs were disassembled: a small PEF loader handled the relocations and decompressed the pidata. Capstone did the PPC disassembly. AirPort_AP keeps Metrowerks **traceback tables with full C++ names** (2515 functions, e.g. `.PlumbLinkStack__17CInterfacesActionFP14InterfaceEntry`), so function names below are Apple's own. Gateway offsets are code-section offsets, TOC = data+0x8000.

---

## 0. Components

| file | type/creator | what it is |
|---|---|---|
| AirPort Driver | shlb | WirelessAPI library and OT driver. Holds SWAPPossible/Enable/Disable and APEnable/APDisable. |
| AirPort AP | `appe`/`IPnl`, in Extensions | Sustainable Softworks **IPNetRouter**, rebranded (PowerPlant app; strings `CIPRouterApp`, `IPNR`). Does NAT, a DHCP server, DNS forwarding, port mapping and IP filtering. Background-only [inferred: `main` checks `STR 128` == `"fbal"` and then skips the full Toolbox init. The resource fork is missing.] |
| AirPort AP Support | shlb, OT STREAMS | Two STREAMS pieces: **`Proxym`**, a module pushed between IP and each DLPI driver (NAT, filters), and **`Proxy`**, a pseudo-device the gateway opens for control. Exports `InitProxymStreamModule`, `GetOTProxymInstallInfo`, `InitProxyStreamModule`, `GetOTProxyInstallInfo`. |

The library's resources (`AirPort_Driver.rsrc`) [verified]:

| res | value | use |
|---|---|---|
| `STR ` 151 | `AirPort AP Configuration` | gateway config file, in the Preferences folder |
| `STR ` 153 | `AirPort AP` | name of the TCP/IP configuration that SWAPEnable creates (§1.4) |
| `STR ` 150/152/154 | `AirPort Prefs`, `AirPort Station`, `AirPort Network` | not used by SWBS |
| `STR#` 8102 / 8103 | SWBS menu/confirm texts / SWAPPossible reasons 1–7 | app |

---

## 1. WirelessSWAPEnable (code 57d0) [verified]

```
SWAPPossible(h, &gwSpec, &reason, checkPrefs=1)  → false: return 0
GetPrefs(h, prefs)                      ; 512-byte blob, wirelessapi.md §3.5
if IPnl running: quit it (§1.6)
configs = all 'tcp4' configurations (OTCfg, 864-byte records)   [0x79c0]
cur     = the current 'tcp4' config [0x4a70]; cur+256 == 0 → return -1
info    = parse(cur) (1392-byte struct)                        [0xa9f0]
list    = scan OT ports (§1.1)                                  [0x4c20]
assign addresses to list entries (§1.2)                          [0x5140]
write "AirPort AP Configuration" (§1.3)                          [0x3ed0]
ssid = prefs+28 or "Software Base Station"; ch = prefs+92 or 11
WirelessRON(h); err = WirelessAPEnable(h, ssid, prefs+60, ch)
if uplinkIsPPP && airportPortFound:  TCP/IP switch (§1.4)
else                                prefs+96 = ""   (TCP/IP is left alone)
if err == 0: prefs+94 = 1; SetPrefs
LaunchApplication(gwSpec, flags 0x4A00) ; err = launch result
wait while IPnl is running, at most 300 ticks (polls every 30, WaitNextEvent)
return err
```

Notes:
* The APEnable error is **overwritten** by the LaunchApplication result. The function returns early only on failures before APEnable.
* Launch flags 0x4A00 = launchContinue | launchNoFileFlags | launchDontSwitch.
* The final loop runs **while** the gateway process exists, so a successful enable always takes about 5 s.

### 1.1 Port scan (0x4c20) [verified]

The scan walks `OTGetIndexedPort`. It skips ports with `fPortFlags & 6` (disabled or unavailable), ports where `!OTIsPortCompatibleWith(port,"tcp")`, and device types 3 (LocalTalk) and 16 (IrDA). Each surviving port gets a 598-byte entry:

| off | field |
|---|---|
| +0 | next |
| +4 | user port name (`OTGetUserPortNameFromPortRef`), e.g. "AirPort", "Built-in Ethernet" |
| +260 | Pascal copy of `fModuleName`, e.g. `radio` |
| +294/+298 | inside ("alias") IP / mask |
| +302/+306/+310 | outside IP / mask / router |
| +314/+318 | DHCP pool first / last |
| +322/+326/+330 | DNS 1–3 |
| +334 | domain name (Pascal) |
| +590 | **external**: user port name == current TCP/IP config's port name |
| +591 | Ethernet share: `fPortName` starts `enet`, type 10/14, prefs+350 set, first such port only |
| +592 | PPP: device type 12 |
| +593 | **AirPort**: module `"radio"` or `"156,WaveLAN-IEEE"`. The OT port record is kept for §1.4. |
| +594 / +595 | write routes / run the DHCP server on this interface |

* *uplinkIsPPP* = the external entry is also a PPP entry.
* If the external port is not PPP, the in-memory prefs+351 (DHCP on the Ethernet share) is forced to 0.
* PPP entries go at the tail of the list, all others at the head.

### 1.2 Addresses (0x5140) [verified]

| entry | inside IP | DHCP pool | flags |
|---|---|---|---|
| AirPort | **10.0.1.1/24** | **10.0.1.2 – 10.0.1.50** | route + DHCP server. DNS and domain are copied from the current TCP/IP config. |
| external | 10.0.2.1/24 if it is also the Ethernet share, else none | — | outside IP, mask and router from the current config; route on, no DHCP |
| Ethernet share (not external) | 10.0.2.1/24 | 10.0.2.2 – 10.0.2.50 | route and DHCP both = prefs+351 |

### 1.3 The gateway config file [verified]

The file is `Preferences:AirPort AP Configuration`, created as `TEXT`/`IPnl` if missing. It is overwritten with SetEOF and then FlushVol. The text is IPNetRouter's own export format: CR line ends, fields separated by `\`. Example lines below use the default uplink-on-Ethernet case.

```
! AP 1.1.1
#addOnly
#forwardingAutomatic
#dialOnDemandOff
#PPPName=<info+4>                      only if non-empty [? which string]
#DHCPServerOn                          if any entry has +595
+interface\<userPortName>\<module>0\<ip>\<mask>\masquerading\     external (+590), ip = +302
+interface\<userPortName>\<module>0:1\10.0.2.1\255.255.255.0\     external that is also the Ethernet share
+interface\AirPort\radio0\10.0.1.1\255.255.255.0\                 +594 entries with +294 ≠ 0
+route\Direct\<net>\<ip>\              per +594 entry, for +302/306 and +294/298
+route\Default-Gateway\0.0.0.0\<router>\
+dhcpDynamic\10.0.1.1\10.0.1.2\10.0.1.50\
+dhcpLeaseOptions\10.0.1.1\255.255.255.0\10.0.1.1\[10.0.1.1,]0.0.0.0[,dns…]\00001518\076A7000\<domain>\
+map\tcp\<outsideIP>:<port>\<insideIP>:<port>\0\     per prefs+352 entry {u16 outPort, u16 inPort, u32 inIP}, until outPort = 0
#end
```

* Each line ends in CR. Every field, including the last, is followed by `\`.
* The `10.0.1.1,` DNS prefix appears only when the uplink is PPP.
* Lease values are hex [inferred: default 0x1518 = 5400 s, maximum 0x076A7000].

Interface names are **`fModuleName` + instance digit**. The gateway uses the same rule (§3.2), so `radio0` is the AirPort port.

### 1.4 TCP/IP switching [verified]

This happens **only when the uplink is PPP** (modem or Remote Access) and an AirPort port exists:
* prefs+96 = the current config's name.
* Look for an inactive `'tcp4'` config with all of: its link module name equal to the AirPort entry's module (`radio`), manual addressing (+264 = 0), IP 10.0.1.1, mask 255.255.255.0, and a 4-byte DNS list containing 10.0.1.1. If one exists, make it current (0x7a40) and wait 60 ticks.
* Otherwise create one (0x48b0):
  * name = STR 153 "AirPort AP", made unique with a numeric suffix (0x3820)
  * port = the AirPort port ref and port name, plus the device type
  * manual addressing, IP 10.0.1.1/24, router 10.0.1.1, DNS 10.0.1.1
  * then make it current.

TCP/IP itself then runs on AirPort as 10.0.1.1, and the gateway dials PPP (`#PPPName=`) and NATs it.

**With an Ethernet uplink, TCP/IP stays on Ethernet** and prefs+96 = "". The gateway adds `radio0` itself as a second IP interface (§3.3). When TCP/IP is already on AirPort, SWAPPossible reason 7 blocks the whole feature.

### 1.5 WirelessSWAPDisable (code 5470) [verified]

1. If IPnl is running, quit it (§1.6).
2. Open the config file, read all of it, **insert the Pascal string `"#quit\r#end\r"` at offset 0** (Munger), and write it back. The old content stays after the new first lines.
3. GetPrefs, then `WirelessAPDisable`. If that returns 0: prefs+94 = 0 and SetPrefs.
4. If prefs+96 is non-empty: search the configs from last to first for that name (EqualString). Make the match current and wait 60 ticks.
5. Return the APDisable result.

### 1.6 Finding and quitting the gateway [verified]

* Finding it (0x35c0): `GetNextProcess` / `GetProcessInformation`, matching creator `IPnl` with type `appe` or `APPL`.
* Quitting it (0x36a0): `AECreateDesc(typeProcessSerialNumber)`, `AECreateAppleEvent('aevt','quit')`, `AESend(kAENoReply)`. Then poll every 10 ticks, for at most 300 ticks, until the process is gone.

---

## 2. WirelessAPEnable / WirelessAPDisable [verified]

`WirelessAPEnable(h, ssid, key, channel)` (code 1630) does these steps in order and stops at the first error:

| # | action |
|---|---|
| 1 | putmsg `0x5A5A0013` (19); getmsg must return `0x5A5A0015` (21), else −3278 |
| 2 | channel == 0 → `WirelessGetBestAPChannel` |
| 3 | RID **0xFC04** OWN_SSID = ssid (helper 0x640) |
| 4 | RID **0xFC03** OWN_CHANNEL = channel |
| 5 | WEP helper 0xd50(key, long = **false**), below |
| 6 | putmsg `0x5A5A0006` (enable), **no reply, no wait** |

WEP helper 0xd50 [verified]:
* Empty or NULL key: FC20 = 0 (WEP off), FC21 = 1 (Open System).
* Otherwise: FC20 = 1 and **FC21 = 2 (Shared Key)**. Then PutInfo RID **0xFCB0** (LTV 33 words), with key 0 = `{u16 len LE, bytes}`. Then FCB1 = 0. The key bytes depend on the form of the key:
  * `$`/`0x` + 10 or 26 hex digits: those bytes.
  * `"…"` of total length 7 or 15: the 5 or 13 ASCII bytes.
  * Anything else: `WirelessEncrypt` (Apple hash) cut to **5 bytes**, i.e. WEP-40. AP mode always passes long = false.

`WirelessAPDisable` (code 1540) is only putmsg `0x5A5A0014` (20), expecting reply 21.

The library writes **no port-type RID**. What the library expects of the driver [verified in Apple's ndrv, wirelessapi.md §2.2]:
* cmd 19 disables the MAC, sets AP mode (softc port type 2, flags6 0x2000) and reconfigures.
* cmd 6 starts beaconing with the RIDs written so far.
* cmd 20 returns to station mode (port type 1).
* While in AP mode:
  * `WirelessStatus` returns apMode = 1.
  * `WirelessGetLinkQuality` returns status `0x8000` and mode = 2. The app and control strip use these to show "Software Base Station: On" and to call SWAPDisable before radio toggles.
  * The driver applies the ACL (RID 0xA001) to stations that want to associate (ndrv 0x3698).
* The DLPI port keeps passing traffic as an ordinary Ethernet port. The AP host is a member of its own BSS.

---

## 3. The gateway (AirPort AP)

### 3.1 Launch sequence [verified]

| step | where | effect |
|---|---|---|
| 1 | `main` (0x30) | Faceless check (STR 128). Requires Gestalt `'otvr'` ≥ 0x01118000, else an alert and ExitToShell. |
| 2 | `Initialize` (0x2468) | Constructs the data and action singletons: log, interfaces, routes, port map, filter, ARP, DHCP, gateway, proxy, DNS, resident-interface. **Their constructors do no OT I/O.** `CLogFile::Init` creates or truncates the log (§3.5). A Component Manager call follows. Then **`CStartupThread`** starts. |
| 3 | `CStartupThread::Run` (0x5e84) | `Startup0`: an `LPreferencesFile` ("IPNetRouter Prefs" name in data; overridable). Then **`CProxyControl::SetupStream`** (§3.4): `InitOpenTransport` plus Network Setup database access, but **no endpoints**. `Startup1`/`2`/`3`: licence and expiry checks, no network. **`LThread::Sleep(1500 ms)`** (2000 ms on another path), then `BeginEvents`. |
| 4 | the app's event loop waits for `BeginEvents`, then gets `'oapp'` → `StartUp` (0x3dac) | `STR# 131` #3 `ConfigFileName=` [inferred: "AirPort AP Configuration"] and #4 `PPPName=`. FindFolder(Preferences); if the file exists, open the document; if not, cmd_Quit when background-only. |
| 5 | `CConfigDocument` constructor (0x5dba4) | `CDeviceData::LoadDataDeviceArray` scans the port registry (§3.2) and logs it. `InvokeWindow` is a no-op when faceless. Then `OpenFile` → `ImportFromText`. |
| 6 | `OpenFile` (0x5e154) | Runs `ImportFromText` over the whole file. `#delete` → FSpDelete. **`#quit` → `ObeyCommand(cmd_Quit)`**, return. Otherwise the configuration is applied, which ends in `CResidentIfInfo::DoRestore` → `CRestoreThread`. |
| 7 | `CRestoreThread::Run` (0xac014) | Only when the config is applied. If background-only and launched at startup: logs "CRestoreThread - Pause for system startup" and sleeps **15 s**. Then UpdateInterfacesData (asks IP), LoadFilterConfig, `ip_forwarding`, **LoadIfConfig** (plumbs interfaces, §3.3), and so on. |
| 8 | `DoQuit` (0x4c4c) | `RemoveAll` interfaces only if `AnyNewInterfaces()`, which is false right after `#quit`. Then the singletons are destroyed. |

`#quit` is a parser keyword like the others. It only sets doc+0x195, and `OpenFile` acts on it after the **whole** file has been parsed into the data objects. Nothing parsed is applied.

### 3.2 Finding interfaces [verified]

`LoadDataDeviceArray` (0x803b8) walks `OTGetIndexedPort` and skips `fPortFlags & 4`. It keeps device types 10, 14, 17, 5, 16, 15, 2, 50 and 12, plus module `ddp` (MacIP). Each kept port gets:
* interface name = **`fModuleName` + count of earlier ports with the same module name**, so the first is `radio0`;
* the port name (`fPortName`);
* the user port name.

There is **no `radio`/AirPort string anywhere in AirPort AP**. The `+interface` parser looks up both name fields with `FindDataDeviceArray`.

### 3.3 Adding the AirPort IP interface [verified]

`CInterfacesAction::PlumbLinkStack` (0x86874) does the job of OT TCP/IP's own plumbing:
1. `OTCreateConfiguration(fPortName)`. For PPP the string is `"<port>(ipAddr=\"a.b.c.d\")"`.
2. `OTCfigPushParent(cfg,"ipm")`, `OTConfigureChildren`, `OTCreateStream`: an IP stream **opened on the driver itself**.
3. `I_LIST` (0x4116). If `Proxym` is not on the stream, `I_PUSH` it. `I_STR` ioctls 0x6b42/0x6b43/0x6b47 set the address and fetch PPP DNS. `ip_ddp` is pushed only for MacIP.
4. A second stream on the port with `arpm`/`arp_ddp`.
5. Then `ProxyConnect` (opens the `Proxy` pseudo-port; registers an OT port named "Proxy", device type 0x3ff, if it is missing), and `CPortMapAction::Init` and `CFilterAction::Init`.

The gateway uses only OT and STREAMS:
* **no Device Manager calls** (`OpenDriver` is used only for the PPP driver);
* **no 0x5A5A codes**;
* **no AirPort-specific ioctls**.

### 3.4 TCP/IP prefs patch on every launch [verified]

This runs in `SetupStream` → `NSInsertModule` (0x896cc), before `#quit` is seen.
* **Check** (`PFCheckModule`, 0x8a0d0): open the legacy `TCP/IP Preferences` file. Read `ccfg` 1, then that config's `crpt` (does it equal `Proxym`? bit 0) and its `blip` list (does it contain `Proxym`? bit 1). If either bit is set, stop (unless the Option key is down).
* **Otherwise:**
  1. Open the Network Setup database (`OTCfgOpenDatabase` …) and find the current TCP/IP entity.
  2. On OT ≥ 2.5, append `Proxym` to its **`blip`** list (modules pushed between IP and the DLPI driver); before 2.5, set `crpt` = `Proxym`.
  3. **Commit**, and log "Proxy Services may not be available until after restart".

From then on TCP/IP pushes `Proxym` onto **every** interface stream it opens, including ours, whether or not SWBS is on.

### 3.5 Log [verified]

* The file name comes from `STR# 131` #2 `LogFileName=` [inferred: "AirPort AP.log"]. It lives in Preferences as `TEXT`/`IPnl` and is **truncated on every launch**. Each message is appended with FSWrite.
* Typical first lines:
  * `IPNetRouter <vers 1> PPC`
  * `Scanning OT port registry:` with `User Port Name:` / `Port Name:` / `Interface Name:` for each port
* After that it logs `Building link stack for:` and `PlumbLinkStack: …` errors, `CRestoreThread - …`, NAT (`Masquerading started.`), DHCP (`DHCP Action: Start Serving`) and DNS messages.
* **No timestamps.**

### 3.6 Config keywords the parser accepts [verified, `ImportFromText` 0x5ed2c]

* `#` keywords:
  * `#auto` `#configureDisplay` `#configureOnly`
  * `#forwardingAlways|Automatic|Never` `#ExposedHostNone|Gateway|Address=`
  * `#dialupDNS[Off]` `#remainConnected` `#disconnectAtQuit[Off]` `#disconnect` `#connect`
  * `#PPPName=` `#showPPPdialogs[Off]` `#enableLocalNAT[Off]` `#DNSForwarding[Off]`
  * `#LimitMTUForPPPoE[Off]` `#TRCableModem[Off]` `#dialOnDemand[Off]` `#addOnly` `#delete`
  * **`#quit`** `#DHCPServerOn` `#DHCPVerboseLogging` `#end`
* `+`/`-` records:
  * `interface`, with options `masquerading`, `unnumbered`, `dhcp`, `nogateway`, `static`, `mtu=`
  * `route` (`Direct`, `Point-to-Point`, `Default-Gateway`, `Network`, `Host`)
  * `map` (tcp, udp, icmp, gre)
  * filter lines (`Rcv`, `Block`, `Reject`, `NoDial`, `Ack`)
  * `dhcpStatic`, `dhcpDynamic`, `dhcpLeaseOptions`

---

## 4. Question 4: does the boot launch with `#quit` touch TCP/IP? [verified]

**No.** Before it quits, the gateway does the following:
* `InitOpenTransport`;
* reads the TCP/IP Preferences file and the Network Setup database (read-only unless `Proxym` is missing);
* a port-registry scan (`OTGetIndexedPort`, `OTGetUserPortNameFromPortRef`);
* truncates and writes its log;
* a cooperative **1.5 s thread sleep**.

It opens no endpoint and sends no ioctl to IP, so it does not load the TCP/IP stack. The 15 s "pause for system startup" and all interface plumbing happen only when the config is applied, never on the `#quit` path.

So it is unlikely to cause a ~21 s stall, with two exceptions:
* **The first run** after the TCP/IP config lacks `Proxym`: the gateway commits a TCP/IP change (§3.4), which can make TCP/IP reconfigure.
* **The lasting side effect:** `Proxym` sits in the TCP/IP `blip` list, so TCP/IP pushes it onto the `radio` stream every boot. If the stall follows the WiFi port, check whether TCP/IP's stack (with `Proxym` in it) is the thing waiting on DHCP. Test by removing `Proxym` from `blip`, or by removing AirPort AP and AirPort AP Support from Extensions. [inferred]

**Measured on the mini (2026-12-13):** the gateway was not the cause. The stall came and went with timing, with or without the gateway files. The application holding the Mac was Apple's Setup Info Dispatcher, waiting on DHCP before the link was up. See docs/12-wifi-in-use.md, "Why the driver joins by itself". The one exception is the first-run TCP/IP commit above: it does reconfigure TCP/IP once, and that boot can end with a self-assigned address.

---

## 5. Question 5: what could stop it on a non-Apple driver

| requirement | from | our status |
|---|---|---|
| OT port `fModuleName` = `radio` (the library's AirPort detection, and the `radio0` interface name) | lib 0x4c20, gw 0x803b8 | done |
| `fPortName` starts `enet` (WirelessConnect only), and `OTIsPortCompatibleWith(port,"tcp")` | lib | Ethernet-class port |
| device type in the gateway's list (use 10, kOTEthernetDevice) and not `fPortFlags & 4/6` | gw, lib | check: the port must stay available while in AP mode |
| **several streams open at once**: WirelessAPI control, the gateway's IP stream and ARP stream, and TCP/IP's own when the uplink is PPP | gw §3.3 | must work |
| standard Ethernet DLPI: DL_BIND SAP 0x800/0x806 (Ethernet II, SAP ≥ 0x5DD), DL_UNITDATA_REQ/IND, DL_INFO/PHYS_ADDR | Proxym, ip/arp | |
| `DL_IOC_HDR_INFO` (0x6c0a) fast path: `Proxym` reads the header length from the M_IOCACK. Without it, the DL_UNITDATA path is used. | Proxym 0x4d0 | optional |
| AP mode through cmds 19/20/6 with the RIDs of §2, and the status bits | lib | to implement |

Nothing in AirPort AP or AirPort AP Support checks for Apple's driver, opens `.AirPort`, or uses 0x5A5A codes [verified by import list and strings]. `Proxym` is generic DLPI. It uses `OTFindPortByDev` and parses Ethernet II [inferred from the constants].

---

## 6. Checklist

**Our WirelessAPI library** (replacing Apple's SWAP stubs):
1. Carry `STR ` 151 `AirPort AP Configuration` and 153 `AirPort AP` (and STR# 8102/8103) in its resource fork.
2. `SWAPPossible`: find `appe`/`IPnl` in Extensions (fill in the FSSpec) and apply reasons 1–7 from the current `'tcp4'` config (wirelessapi.md). Reason 7 = TCP/IP already on `radio`.
3. `SWAPEnable`:
   * Quit IPnl (AE `quit` to the process, then wait).
   * Scan the ports and write the config file exactly as in §1.3.
   * For a PPP uplink only: save the config name to prefs+96, then select or create the "AirPort AP" 10.0.1.1 config on the radio port.
   * `RON`, then `APEnable(prefs+28‖"Software Base Station", prefs+60, prefs+92‖11)`.
   * prefs+94 = 1, SetPrefs.
   * `LaunchApplication(0x4A00)`, then wait ≤ 300 ticks.
4. `SWAPDisable`: quit IPnl, prepend `"#quit\r#end\r"`, `APDisable`, prefs+94 = 0, restore the prefs+96 config.
5. `APEnable`/`APDisable` → new private driver commands: SSID, channel (0 → best), WEP-40 key, and Shared-Key auth when a key is set.
6. Report AP mode: `WirelessStatus` apMode = 1; link quality status 0x8000, mode 2, `0x1000/0x2000` clear.

**Our driver:**
1. AP mode on the BCM4306:
   * beacons and probe responses for the SSID and channel;
   * open authentication, and shared-key (WEP-40) when a key is set;
   * association, with the ACL check optional;
   * relay frames between client stations;
   * bridge client ↔ host frames as Ethernet II on the DLPI port.
2. Keep the DLPI port online and bindable in AP mode even with no stations associated. Allow several concurrent streams.
3. Standard Ethernet DLPI, with DL_IOC_HDR_INFO preferred.

**Reusable unchanged:**
* **AirPort AP** (gateway, NAT, DHCP 10.0.1.2–50, DNS)
* **AirPort AP Support** (`Proxym`/`Proxy`)
* the **AirPort app**, and the Control Strip (it reads apMode/0x8000 through the driver protocol, control-strip.md)

None of them needs Apple's driver. Only the library's SWAP and AP code and the driver's AP mode are ours to write.
