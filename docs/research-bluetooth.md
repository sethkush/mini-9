# Bluetooth under OS 9 on the mini (research note, 2026-12)

Desk research only. Nothing was run against the mini. Each claim is tagged
**[src]** (a source below says it), **[repo]** (we saw it ourselves) or
**[infer]** (our own reasoning, not yet tested).

## 1. What 05ac:1000 "HID proxy" is

- At power-on the module enumerates as a plain USB HID device with a boot
  keyboard and a boot mouse interface. Its own firmware runs the Bluetooth HID
  host and passes reports from paired devices up as USB reports. This lets a
  Bluetooth keyboard work before any OS stack loads (BIOS/Open Firmware, boot
  picker, startup keys). CSR announced this "HID proxy" firmware in 2003: "once
  the main OS loads, a special command switches the dongle from HID proxy to a
  Bluetooth HCI mode" [src: electronicstalk]. Apple shipped it through
  Bluetooth Firmware Updater 1.0.1/1.0.2 (Oct 2003), for D-Link rev B2+ and
  Apple's internal PowerBook/Power Mac modules, to "allow Bluetooth keyboards
  and mice to use snag keys during the boot sequence" [src: MacRumors].
- Under OS 9 the mini already enumerates the module as 05ac:1000 on the
  KeyLargo OHCI, so it is in proxy mode when OS 9 runs [repo: docs/10].
- **Switching modes.** BlueZ's udev rule runs `hid2hci --method=csr` for
  `05ac|0a12|0458:1000`. That sends one vendor control request:
  bmRequestType 0x40, bRequest 0, wValue = mode (0 = HCI, 1 = HID), wIndex 0.
  The device then drops off the bus and comes back as an HCI device with a
  different PID [src: bluez hid2hci.rules, hid2hci.c]. FreeBSD's `ubthidctl`
  table lists the same 05ac:1000 [src]. Broadcom chips also have an HCI vendor
  command, OCF 0x003B "Enable USB HID Emulation" (0 = Bluetooth, 1 = HID)
  [src: Wireshark dissector]. Linux sends HCI_Reset first on Broadcom parts so
  that "all HID Proxy versions will automatically work" [src: kernel commit].
- **Where pairings are stored.** No public document describes this. What we
  can observe: Mac OS X pairs the device in HCI mode and writes it into the
  module's proxy table, so after a reboot the module brings the device up on
  its own. That is why Apple wireless keyboards work at the boot picker
  [infer from src: MacRumors, tinkerdifferent]. On the D-Link, re-pairing
  after a forced firmware reflash from Mac OS X was what made the mouse work
  in OS 9 [src: tinkerdifferent]. Open Firmware has no pairing UI.
- **Does OS X put it back?** Nothing explicit is documented. A reset or power
  cycle returns the module to its power-on default, HID proxy, and OS X sends
  the HCI switch again on every boot. So after OS X restarts, OS 9 sees
  05ac:1000 again [infer; matches what we see in repo]. The later
  `bluetoothHostControllerSwitchBehavior` NVRAM variable only picks between
  the internal and an external controller (Lion and later), so it does not
  apply to Tiger [src: MacRumors forums].

## 2. Bluetooth software for classic Mac OS

None exists. Apple's 2002 Bluetooth preview was for Mac OS X 10.1.3+ only
[src: Apple PR], and reports from the time said Apple would not add Bluetooth
to OS 9. D-Link shipped Mac OS X drivers only [src: search summary of
period coverage]. We found no third-party OS 9 HCI stack. Every OS 9 success
story we found goes through HID proxy and Apple's stock USB HID drivers.

## 3. Recommended path

1. Install Tiger. Pair the keyboard and mouse in Bluetooth Setup Assistant /
   System Preferences, and check they work in OS X.
2. If they do not work at the boot picker (hold Option at the chime), rerun
   Apple's Bluetooth Firmware Updater (1.2 runs on 10.4.3+). Option-clicking
   Update forces a reflash. Then pair again [src: tinkerdifferent, MacRumors].
3. Boot OS 9 (Startup Disk, or Option at the chime). If the boot picker
   accepts the keyboard, OS 9's USB HID drivers should see the same boot
   keyboard and mouse [infer].

Known limits [src: tinkerdifferent, Apple Discussions]:
- Apple devices of that era work best (Apple Wireless Keyboard, Wireless
  Mighty Mouse). One user had no luck with Magic Mouse 2 or a Logitech BT
  mouse, and one had an aluminium A1314 keyboard fail on an eMac but work on
  another machine. Generic BT keyboards and mice are hit-or-miss. Proxy
  firmware tends to accept only boot-protocol HID, and newer devices may need
  Secure Simple Pairing, which BT 1.x/2.0 proxy firmware may not do.
- The mouse may need a click to wake before it connects. There is no wheel or
  extra buttons beyond boot protocol [infer].
- Only HID. No audio, file transfer or tethering.
- We do not know the table size (probably a handful, one keyboard plus one
  mouse is the safe assumption).
- Several period posts say devices paired in OS X then worked in OS 9
  [src: Apple Discussions 2218602]. We found no report specific to the mini
  G4, but the mechanism is the same one Apple used across its G4/G5
  modules [infer].

Things to check on our side once Tiger is in:
- Our OS 9 USB keyboard and mouse path. It must claim 05ac:1000's interfaces
  the way it claims any boot keyboard or mouse.
- The boot-key issue in docs/10.

## 4. Writing our own stack (only if HID proxy falls short)

Pieces needed:
- An OS 9 USB class driver that switches the module to HCI (the control
  request above) and then matches the HCI PID. It needs the HCI command and
  event interrupt pipe, and bulk ACL.
- HCI management: inquiry, connect, authentication and link keys, stored in
  our NVRAM banks or a prefs file.
- L2CAP with signalling, two channels (HID control PSM 0x11, interrupt
  0x13), and fragmentation.
- Minimal SDP, legacy PIN pairing (SSP for newer devices), and a HID report
  parser that feeds the Cursor/ADB-keyboard path the way our mousefix does.
- A pairing UI (control panel).

BTstack's HID host shows the minimal shape. We estimate 5–8k lines of C plus
a control panel: weeks of work, with no gain for Apple-era devices that proxy
mode already covers. It only pays if we want devices that proxy firmware
rejects, or non-HID profiles.

## Sources

- https://old.electronicstalk.com/news/cam/cam142.html (CSR HID proxy, 2003)
- https://macrumors.com/2003/10/15/apple-bluetooth-firmware-updater-1-0-2
- https://www.macrumors.com/2006/01/03/apple-bluetooth-firmware-update-1-2/
- https://raw.githubusercontent.com/bluez/bluez/master/tools/hid2hci.rules
- https://raw.githubusercontent.com/bluez/bluez/master/tools/hid2hci.c
- https://dyn.manpages.debian.org/trixie/bluez/hid2hci.1.en.html
- https://socsvn.freebsd.org/socsvn/mirror/FreeBSD/user/rpaulo/ubthidctl/ubthidtbl
- https://www.wireshark.org/docs/dfref/b/bthci_vendor.broadcom.html
- https://source.puri.sm/Librem5/linux/-/commit/6c9d435d359898868f71e8ba03f8d5f1cbccaa69
- https://www.apple.com/newsroom/2002/03/20Apple-Previews-Bluetooth-Wireless-Connectivity-for-Mac-OS-X/
- https://tinkerdifferent.com/threads/bluetooth-using-d-link-dongle-in-os9.3546/post-30176
- https://discussions.apple.com/thread/2218602 (now redirects; was cited in search results)
- https://discussions.apple.com/thread/1339119 (DBT-120 on both X and OS 9)
- https://forums.macrumors.com/threads/how-do-i-revert-back-to-the-internal-bluetooth-controller.2245329
- https://www.insanelymac.com/forum/topic/346766-hid-proxy-mode-and-native-apple-bt/
