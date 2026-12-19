# Writing a pairing into the mini's Bluetooth HID-proxy table (research, 2026-12)

Sections 1-4 are desk research. Section 0 was measured on the mini from OS 9. Tags:
**[src]** a cited source says it, **[repo]** we observed it, **[infer]** our
reasoning, untested. Follows on from `docs/research-bluetooth.md`.

## Bottom line

- **Broadcom:** the command *names* are public. Their parameter formats are
  not. Broadcom's own GPL BTE headers define OGF 0x3F vendor commands
  [src: B1]:
  `0x0033 READ_USER_DEFINED_NVRAM`, **`0x0036 GET_HID_DEVICE_LIST`,
  `0x0037 ADD_HID_DEVICE`, `0x0038 WRITE_HID_DEVICE_NVRAM`,
  `0x0039 DELETE_HID_DEVICE`**, `0x003B ENABLE_USB_HID_EMULATION`
  (0 = Bluetooth, 1 = HID) [src: B1, B2, B3]. Full opcodes are 0xFC36–0xFC39
  and 0xFC3B. We found no code anywhere that builds the parameters for
  0x36–0x39. Every hit was a copy of the same header.
- **CSR:** we found no public HID-proxy command set for the 2003–05 BlueCore
  proxy firmware. The nearest public work is for the later CSR8510 proxy
  firmware, where pairings are plain PS keys written with BCCMD (below).
- **Likely chipset of our module is CSR, not Broadcom** [infer; evidence in
  section 3]. If that holds, the Broadcom opcodes do not apply, and Tiger
  captures (section 4) are the only way to get the real write sequence.

## 0. Measured from OS 9, 2026-12-12 (supersedes the guesses below)

Done from the harness with no Tiger and no Linux; everything was read-only.
The tools are `scripts/hw.sh h bt ...` and `scripts/bt-bccmd.py`.

**Switch and identity**
- The vendor request 0x40/0/wValue 0/wIndex 0 to 05ac:1000 (BlueZ's
  `hid2hci --method=csr`) works. The proxy drops off the bus and comes back
  as **05ac:8204** (not 8205), class E0/01/01, release 15.38. It has one
  configuration with 3 interfaces: 0 is HCI (3 pipes, interrupt-in max
  packet 16); 1 and 2 are the SCO interfaces.
- OS 9 loads no driver for it, so it does not appear in
  USBGetNextDeviceByClass's list. Its deviceRef is in the Name Registry at
  `Devices:device-tree:pci:usb:hub:interface`.
- A restart of the Mac puts the module back in proxy mode (boot mode 1).
- HCI_Read_Local_Version reports HCI 1.2 rev 0x0602, LMP 1.2 subversion
  0x0602, and **manufacturer 10 = CSR**. BCCMD build ID is **1538**, which
  is the bcdDevice.
- BD_ADDR is 00:0D:93:xx:xx:xx.

**Pairing state**
- HCI_Read_Stored_Link_Key (read all) returns one key out of 16 slots, for
  **00:A0:96:xx:xx:xx**. That prefix is Mitsumi's, the maker of the radio
  in Apple's 2003-05 wireless keyboard and mouse.

**PS store, factory layer (PSF, stores=2, 31 keys)**

| Key | BlueZ name | Value / meaning |
|---|---|---|
| 0x0001 | BDADDR | 00xx xxxx 0093 000d (= 00:0D:93:xx:xx:xx) |
| 0x0003 | CLASSOFDEVICE | 0 |
| 0x00c9 | FREE_KEY_PIGEON_HOLE | 0001: link-key slot 0 in use |
| 0x00ca | LINK_KEY_BD_ADDR0 | 12 words: address 00xx xxxx 0096 00a0, then the 16-byte link key as 8 little-endian words (the same bytes Read_Stored_Link_Key returns) |
| 0x00dc, 0x00dd | (undefined) | 14-word UTF-16 strings, "L2CAP1.2" and "uter" |
| 0x00ee | (undefined) | 0008 |
| 0x015e-0x0162 | DFUENC_VMAPP_PK_* | firmware-update signing key; not pairing |
| 0x01f6 | ANA_FTRIM | 0028 |
| 0x01f9 | HOST_INTERFACE | 2 = USB |
| 0x01fd | BCCMD_SECURITY_ACTIVE | 1 |
| 0x0229/0240/0251 | DEEP_SLEEP_STATE / TX_PRE_LVL / CPU_IDLE_MODE | 2 / 4 / 4 |
| **0x028a** | **USR0** | **00xx xxxx 0096 00a0: the address the proxy pages** |
| 0x02be/02bf | USB_VENDOR_ID / PRODUCT_ID | 05ac / 8204 (the HCI mode) |
| 0x02c5/02c6 | USB_ATTRIBUTES / MAX_POWER | 00e0 / 0x32 (100 mA) |
| 0x03cc | ONCHIP_HCI_CLIENT | 0 |
| 0x03cd | INITIAL_BOOTMODE | 1 |
| 0x04b1 | (boot mode 1 key list) | 02bd 02bf 03cc 02d8 02c5 |
| 0x04f8-04fc | (boot mode 1 values, in that order) | class codes 0/0/0, **PID 1000**, **on-chip HCI client 1**, EP0 size 0x40, attributes 00e0 |

The implementation layer (PSI, stores=1) is empty.

**What this means for pairing [infer, strongly suggested]**
- Proxy mode is not separate firmware. It is boot mode 1 of the same
  build: the PID becomes 0x1000 and the on-chip HCI client is turned on.
  That client reads its targets from **USR0** and uses the ordinary
  link-key store.
- Pairing a device for the proxy therefore takes three steps, all from
  OS 9:
  1. Pair over plain HCI in mode 0 (Create_Connection,
     Authentication_Requested, answering the PIN code request) and take
     the key from Link_Key_Notification.
  2. Store the key with standard HCI_Write_Stored_Link_Key (0x0C11), or a
     BCCMD psset of 0x00ca-0x00d9 plus 0x00c9.
  3. Write the address into USR0 with a BCCMD SETREQ on varid 0x7003, then
     send a warm reset (varid 0x4002).
- **Open question:** where a second device (keyboard *and* mouse) goes.
  Possibly USR0 grows to 8 words, possibly USR1 is used. With only one
  device paired today, the layout can't be read off. A Tiger capture of
  pairing a second device settles it. So does pairing two devices in mode 0
  and watching what the firmware itself writes, if anything (it may not:
  the old Mac OS X stack wrote these keys).
- Nothing has been written to the module yet.

**Pairing procedure, ready to try with a device in hand (all from OS 9)**

All of it has been run up to the point where a device answers: a scan, and
a page of the old Mitsumi address (page timeout, status 4), with the module
fine afterwards.

    python3 scripts/bt-bccmd.py up              # HCI mode, open
    scripts/hw.sh h bt scan 10; scripts/hw.sh h bt log   # device in pairing mode
    scripts/hw.sh h bt pair AA:BB:CC:DD:EE:FF 0000       # a keyboard: pick a PIN,
    scripts/hw.sh h bt log                       # type it on the keyboard + Return
    scripts/hw.sh h bt keep                      # Write_Stored_Link_Key (flash)
    python3 scripts/bt-bccmd.py --write proxy AA:BB:CC:DD:EE:FF   # USR0, RAM only
    python3 scripts/bt-bccmd.py --write reset    # warm reset: proxy mode, new target
    # the device should now type/point with no driver; if it does:
    python3 scripts/bt-bccmd.py up; python3 scripts/bt-bccmd.py --write proxy AA:BB:CC:DD:EE:FF 1

- The first USR0 write goes to the RAM store, which disappears at power-off;
  the factory layer stays as it was. Whether RAM-store keys survive a warm
  reset is BlueZ folklore, so check it.
- `bt keep` writes the link-key store. It uses a standard HCI command;
  the firmware decides where the key lands, presumably the next free
  0x00ca+ slot and the 0x00c9 bitfield. Check with `bt-bccmd.py keys`.
- For two devices: pair both, then try USR0 as 8 words (both addresses)
  versus USR0 + USR1. Keep the one that brings both up after a warm reset.

## 1. Commands, by vendor

**Broadcom (BCM2035/2045/2046 "UHE" = USB HID Emulation).**
- Opcodes as above [src: B1]. BlueZ btmon and Wireshark decode only 0x3B
  [src: B2, B3].
- Inferred use sequence: pair in HCI mode, then send `ADD_HID_DEVICE`
  (BD_ADDR, link key, probably CoD/flags), then `WRITE_HID_DEVICE_NVRAM` to
  commit it, then `ENABLE_USB_HID_EMULATION(1)` or a reset [infer from names].
  `GET_HID_DEVICE_LIST` can be used to read back the table. Parameter layouts
  are unknown; a capture is needed.
- Apple's stack has Broadcom lineage from 10.4 on. Tiger's `Bluetooth.h`
  labels OGF 0x3F "Vendor Specific (from Broadcom HCI Programmer's Reference
  Guide)" [src: A1].
- Later kernel headers name `SetHIDEmulation`, `disableHIDEmulation`,
  `ModuleIsInUHEMode` and a field `mNumConfiguredHIDDevices` [src: A2, A3].
  That field is already in the 10.4u `IOBluetoothHCIController.h` [src: A1h].
  So the Tiger driver counts "configured HID devices", which is the proxy
  table [infer].
- On Broadcom parts the HID functions and the HCI function sit behind a
  built-in hub: 0a5c:4500 hub, 4502 keyboard, 4503 mouse; on Apple parts,
  05ac:820a/820b plus an HCI PID [src: U1].

**CSR BlueCore.**
- Mode switch: USB vendor request 0x40/0/wValue = mode
  (`hid2hci --method=csr`). BlueZ's udev rule files 05ac:1000 under "CSR
  devices", next to CSR's own 0a12:1000 "HID proxy mode" [src: Z1, U1].
- Newer CSR proxy firmware (CSR8510, PID 0a12:100b) takes HID class
  SET_REPORT feature reports with ID 1. The command byte is 0x05 for
  switch-to-HCI and 0x06 for clear pairings [src: C1; BlueZ `csr2` method
  sends the same 0x01 0x05 report, Z1].
- On CSR8510 the pairing is a PS key (`PSKEY_USR42` 0x02B4: addr + 0x1482 +
  EDIV + Rand + LTK for BLE). Then `PSKEY_INITIAL_BOOTMODE` (0x03CD) is set
  to 2 = HID proxy, using `bccmd psload`/`psset` (BCCMD over HCI, OGF 0x3F
  OCF 0, channel 0xC2) [src: C2, C3]. A malformed entry bricked a dongle
  [src: C2].
- BlueCore stores persistent link keys in `PSKEY_LINK_KEY_BD_ADDR0..15`
  (0x00CA–0x00D9, type `LM_LINK_KEY_BD_ADDR_T`) [src: Z2]. HCI
  Write_Stored_Link_Key on CSR goes to those keys [infer].
- The 2005 proxy firmware may read its table from those keys or from USR
  keys [infer]. Unconfirmed.

## 2. What an entry holds

- Minimum needed: BD_ADDR plus link key (BR/EDR legacy PIN pairing, 16
  bytes). Possibly also CoD or keyboard/mouse type and a flags byte [infer].
- Proxy firmware exposes only fixed boot-protocol keyboard and mouse
  interfaces (our lsusb: one config, two HID interfaces, subclass 1,
  protocol 1/2) [repo: images/minihw/root/lsusb-v.txt]. So it almost
  certainly stores **no HID report descriptor**. It forces boot protocol
  [infer]. The PIN is not stored, only the derived link key [infer].
- Number of entries: CSR's PS store has 16 link-key slots [src: Z2]. The
  proxy table size is unknown. One keyboard plus one mouse is the safe
  assumption. The CSR8510 firmware holds about one pairing per slot key
  [src: C2, D1].

## 3. Which chipset is the mini's 05ac:1000

- Our descriptor: bcdUSB 1.10, **bcdDevice 0x1538**, no strings, self-powered
  plus remote wakeup, two boot HID interfaces, no hub
  [repo: lsusb-v.txt, dmesg]. Model is PowerMac10,1 [repo: docs/10].
- The single device with no hub and PID 0x1000 matches the CSR proxy
  layout, not Broadcom's hub-based UHE [infer from U1, Z1].
- An Apple Community thread (now dead, seen in a search snippet) quotes a
  1.5 GHz Mac mini G4 System Profiler line: "Manufacturer: Cambridge Silicon
  Radio, Firmware Version: 3.1965". It also gives 0x8205 as the HCI Product ID
  of the PowerBook G4 internal module [src: S1, unverified copy].
- Expected HCI-mode PID: **05ac:8205** [infer from S1]. Alternatives listed
  in usb.ids: 8203/8204/8206 [src: U1].
- Apple service part for the board: **922-6530** "Bluetooth Board, Mac mini
  G4 (A1103)" [src: P1]. eBay also shows board 820-1696-A [src: P2].
- Ways to confirm:
  - Under Tiger, System Profiler shows Manufacturer.
  - From OS 9 after the switch, HCI_Read_Local_Version_Information gives
    the manufacturer (10 = CSR, 15 = Broadcom).
  - On CSR, a BCCMD GETREQ for varid 0x2819 (build ID) answers; Broadcom
    rejects it [infer].

## 4. Capture plan under Tiger (10.4 PPC)

1. **Static first (no hardware needed).** Tiger kexts ship as normal Mach-O
   binaries with symbols. Copy these off the install media:
   - `IOBluetoothFamily.kext` and its plugins (the USB HCI controller kexts)
   - `/usr/sbin/blued`
   - `IOBluetooth.framework`
   - the Bluetooth Firmware Updater app

   Then run `nm -m`/`otool -tV` on them. Look for: 0xFC36–0xFC3B; 0xFC00 with
   0xC2 BCCMD payloads (varid 0x7003 PS write); PS key numbers 0x00CA–0x00D9,
   0x028A+ or 0x03CD; strings "HID", "Proxy", "UHE", "Configured" [infer].
2. **PacketLogger.** Apple shipped it with the Bluetooth SDK 1.5.3 on
   10.3.9 in 2005 [src: T1]. On Tiger it comes with the Xcode 2.x Bluetooth
   tools under `/Developer/Applications/Utilities/Bluetooth/` [infer; check
   the Xcode 2.5 package]. It logs every HCI command and event the host
   sends, vendor ones included.
   - Start logging *before* opening Bluetooth Setup Assistant.
   - Pair the keyboard, then the mouse. Then quit and restart blued (or
     reboot).
   - Look for OGF 0x3F commands right after Link_Key_Notification and
     around power-off or sleep. Also look for Write_Stored_Link_Key
     (0x0C11).
   - Save the .pklg file. Wireshark reads it.
3. **USB level.** A table write sent as a USB vendor or SET_REPORT control
   transfer, not as HCI, will not show in PacketLogger.
   - USB Prober (`/Developer/Applications/Utilities/USB Prober`) with the
     USB Debug Kit's logging IOUSBFamily for the exact 10.4.x build, at log
     level 5–7, shows control requests to the module [infer].
   - Note any request to 05ac:8205/1000 that is not HCI.
4. **Before/after diff.** After pairing in Tiger, boot OS 9 and dump the
   module as it is: does the keyboard work? Then, from our OS 9 driver in HCI
   mode, read the table with Read_Stored_Link_Key (and, on CSR, PS reads of
   0x00CA–0x00D9). Compare with a dump taken before pairing [infer].

## 5. What Tiger actually does (measured 2026-12-13)

Read from the mini's own Tiger 10.4.11. `/usr/sbin/blued` was disassembled
with Tiger's `otool -oV`/`-tV`; Apple binaries stay out of the repo.

- `blued` has `writeLinkKeyToHardwareForDevice:` (imp 0x19e1c). It calls
  `BluetoothHCIWriteStoredLinkKey`, i.e. standard HCI Write_Stored_Link_Key
  (0x0C11). On this CSR module that lands in the link-key PS store (0x00CA+,
  §2).
- `addDeviceToHIDEmulationMode:` (imp 0x19ea8) picks the slot from the
  device's class of device. Major class 5 (peripheral) with minor 0x20
  (mouse) gets PS key **0x028B**; minor 0x10 (keyboard) gets **0x028A**.
  One keyboard and one mouse, matching the `HIDEmulationKeyboard`/`Mouse`
  prefs and their `...WasWrittenInHardware` flags.
- It writes only if the controller's manufacturer is 10 (CSR), its
  subversion is above 0x035F, and its vendor ID is 0x05AC. The mini's module
  is CSR, subversion 0x0602, Apple: it qualifies.
- The write is one raw HCI command through `BluetoothHCISendRawCommand`,
  28 bytes:
  - opcode 0xFC00 (CSR BCCMD channel), length 0x19, descriptor 0xC2;
  - BCCMD words, little-endian: type 2 (SETREQ), length 12, seqno 1,
    varid 0x7003 (PS), status 0;
  - then PS key 0x028A or 0x028B, length 4, stores 0 (default);
  - then four data words built from the 6-byte address a[0..5], in this
    order: a[3], a[4]<<8 | a[5], a[2], a[0]<<8 | a[1]. That is LAP high,
    LAP low, UAP and NAP, as in CSR's bdaddr PS layout [infer from the
    byte order].
- A second branch sends opcode **0xFC37** (23-byte payload, a 16-byte buffer
  that is zeroed and then filled by copies). This is likely the Broadcom
  variant of the same thing (§1, the 0xFC36–0xFC3B family) [infer: not
  traced which chip takes it].


**Confirmed by capture (2026-12-13).** PacketLogger on Tiger while a Magic
Mouse (USB-C model, address 04:41:a5:xx:xx:xx) was paired in Bluetooth Setup
Assistant:

- `0x0C12` Delete_Stored_Link_Key for the address, then Create_Connection.
- Legacy pairing: PIN request, then Tiger answers `0x040D` PIN_Code_Reply
  with "0000" by itself. The 2024 mouse accepted legacy PIN pairing.
- Link_Key_Notification, then `0x0C11` Write_Stored_Link_Key (1 key; status
  0, 1 written). The key itself is left out here.
- Then the BCCMD, exactly as predicted:
  `00 fc 19 | c2 02 00 0c 00 01 00 03 70 00 00 | 8b 02 04 00 00 00 | 8a 00 df 62 a5 00 41 04`.
  That is SETREQ, seqno 1, varid 0x7003, PS key 0x028B, 4 words, stores 0,
  data 0x00xx 0xxxxx 0x00A5 0x0441 for 04:41:a5:xx:xx:xx. The module
  answers GETRESP with status 0.
- No other vendor commands (no 0xFC37, no USB-level request seen at HCI).
  The pointer works in Tiger.

**Works in OS 9 (2026-12-13).** After that pairing, a restart into OS 9: the
module comes up in proxy mode (05ac:1000), reconnects to the Magic Mouse on
its own, and the pointer and clicks work in OS 9 with no Bluetooth software
of ours. The same should hold for a keyboard in slot 0x028A, in Open
Firmware too [infer].

**So for OS 9:** with the module in HCI mode, pair the device, store its link
key with Write_Stored_Link_Key, and write its address into PS 0x028A
(keyboard) or 0x028B (mouse) with the BCCMD above. After a reset the proxy
firmware should then bring the device up by itself. PS writes need the user
there (project rule). A PacketLogger capture of a Tiger pairing would confirm
the exact bytes; PacketLogger is already installed under
`/Developer/Applications/Utilities/Bluetooth/`.

## Sources

- B1 Broadcom BTE `hcidefs.h` (GPL, © 2011 Broadcom), e.g.
  https://github.com/yodaos-project/yodaos/blob/master/hardware/bt/ampak/btusb/inc/hcidefs.h
  (same header in jclehner/bcmdrivers-gpl-bcm963xx, khadas btusb)
- B2 https://github.com/wireshark/wireshark/blob/master/epan/dissectors/packet-bthci_vendor_broadcom.c
- B3 https://github.com/bluez/bluez/blob/master/monitor/broadcom.c
- A1 https://github.com/phracker/MacOSX-SDKs/blob/master/MacOSX10.4u.sdk/System/Library/Frameworks/IOBluetooth.framework/Versions/A/Headers/Bluetooth.h
- A1h …/MacOSX10.4u.sdk/System/Library/Frameworks/Kernel.framework/Versions/A/Headers/IOKit/bluetooth/IOBluetoothHCIController.h (same repo)
- A2 https://github.com/acidanthera/MacKernelSDK/blob/master/Headers/IOKit/bluetooth/IOBluetoothHostController.h
- A3 https://github.com/AppleBluetooth/IOBluetoothFamily (decompiled; UHE log strings)
- Z1 https://github.com/bluez/bluez/blob/master/tools/hid2hci.c and hid2hci.rules
- Z2 https://github.com/bluez/bluez/blob/5.50/tools/csr.h
- C1 https://github.com/chancefavorsthepreparedmind/csr_clear_pairings_cmd (btusbcmd.c)
- C2 https://github.com/wmertens/textblade-dongler (README, src/make-hid.sh)
- C3 https://manpages.ubuntu.com/manpages/bionic/man1/bccmd.1.html
- D1 https://deskthority.net/viewtopic.php?t=24162
- U1 http://www.linux-usb.org/usb.ids (05ac, 0a12, 0a5c)
- S1 https://discussions.apple.com/thread/1577987 (dead; seen as a search snippet)
- P1 http://www.powerbookmedic.com/parts/922-6530/Bluetooth-Board.html
- P2 https://www.ebay.com/itm/155084573726
- T1 https://lists.apple.com/archives/bluetooth-dev/2005/Apr/msg00002.html
