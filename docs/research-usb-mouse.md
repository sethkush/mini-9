# Research: an OS 9 USB mouse driver (1a81:1021, control-click, wheel)

Desk research only. Nothing here has been tried on the mini. Items marked
**[verify]** are inferences that need a hardware test.

## 1. Driver structure and matching

A USB class driver is a CFM shared library: file type `'ndrv'` (USB 1.4 also
accepts `'usbd'`/`'usbs'` files), creator `'usbd'` in Apple's samples, placed in
the Extensions folder. It needs a `'cfrg'` resource, as our NDRV does
(`src/ndrv/driver.r`). It exports two data symbols:

- `TheUSBDriverDescription` (`USBDriverDescription`, signature `'usbd'`,
  version `kInitialUSBDriverDescriptor`). From USB 1.4.6 it may be an array.
- `TheClassDriverPluginDispatchTable` (`pluginVersion = kClassDriverPluginVersion`,
  then validateHW, initializeDevice, initializeInterface, finalize, notify).

Interface match ranking, from the DDK technote, highest first:
1. vendor + product + **interface number** (a release-number match adds 1);
2. vendor-specific interface class + vendor ID + subclass (a protocol match adds 1);
3. class/subclass/protocol, unless `kUSBDoNotMatchGenericDevice` is set;
4. class/subclass with `kUSBProtocolMustMatch` clear.

Apple's mouse module matches at level 3 (3/1/2, `kUSBProtocolMustMatch`), so a
level-1 description beats it. Fill in:

```
usbDeviceInfo    = { 0x1A81, 0x1021, 0, 0 }   /* host byte order, as in USBKeypad */
usbInterfaceInfo = { 1 /*config*/, 1 /*iface*/, 3, 1, 2 }
usbDriverType    = { "\pOS9LGtechMouse", 3, 1, version }
usbDriverLoadingOptions = kUSBInterfaceMatchOnly
```

`kUSBInterfaceMatchOnly` is required. Without it the vendor and product IDs
would also match the whole device at device level, outranking Apple's
Composite driver, and the keyboard on interface 0 would get no driver.

Startup caveat: Q&A USB04 says that at boot, matching once used only the drivers
in ROM. The 1.3.5 notes say a ROM storage driver was not replaced by a disk
driver at startup. **[verify]** on 9.2.2. If Apple's ROM mouse driver still
wins at boot, a helper (Mouse Fix) can call `USBAddDriverForFSSpec(ifaceRef,
&spec)`. That is the documented way to force a disk driver. Holding Shift at
startup disables disk-based USB drivers (1.4.1).

## 2. InitializeInterface and the read loop

All dispatch procs except notify run "synchronously at System Task time". The
completions run at **secondary interrupt / deferred task** time: "the class
driver operates at deferred task time, under interrupt conditions". At that
level a driver may re-queue USL calls, use USBExpertStatus, CDM calls (§3) and
low-memory writes. No Memory Manager, File Manager, QuickDraw or Toolbox calls
that move memory. Allocate everything at init time (`USBAllocMem` or
`NewPtrSys` there). Never retry `kUSBAbortedError` in a completion.

Apple's MouseModule (DDK sample) is a state machine driven by `pb.usbRefcon`,
one `USBPB` embedded at the head of a per-interface struct:

`kConfigureInterface` (USBConfigureInterface) → `kSetProtocol` (bmRequestType
0x21, bRequest 11, wValue 0, wIndex = iface) → [`kSetIdle`, optional] →
`kFindPipe` (USBFindNextPipe, `usbFlags=kUSBIn`, `usbClassType=kUSBInterrupt`;
the pipe ref comes back in `usbReference`, max packet in `usb.cntl.WValue`) →
`kReadInterruptPipe` (USBIntRead into a buffer, `usbReqCount` = max packet = 8),
which re-queues itself from its own completion.

On an error it counts down 3 retries and clears a stalled pipe with
`USBClearPipeStallByReference`. A read error does `LMSetMouseButtonState(0x80)`
so a button can't stay held. Notify `kNotifyDriverBeingRemoved` aborts the pipe
(`USBAbortPipeByReference`) and returns `kUSBDeviceBusy` while a completion is
pending. USB 1.4+: set `kUSBDebugAwareFlag` on the read if the MacsBug
behaviour of Q&A USB06 is wanted.

## 3. How Apple's driver moves the pointer

In Apple's sample, `InterfaceEntry` (task time) calls `CursorDeviceNewDevice`,
`SetAcceleration(1.0)`, `SetButtons(3)`, `ButtonOp(i, kButtonSingleClick)` for
all three buttons (so every button is a plain click) and `UnitsPerInch(400)`.
Then every read completion calls `CursorDeviceMove(dx, dy)` and
`CursorDeviceButtons(mask & 7)`, straight from the completion chain. So Apple
calls the CDM at deferred-task level, and copying that is safe.

The sample also exports `TheHIDModuleDispatchTable` (`USBHIDModuleDispatchTable`).
If the ADB Shim installs its ISR through `USBHIDInstallInterrupt`, the module
disposes of its CDM device and hands each report to the shim as `USBHIDData`
instead ("demo mode" off). Recommendation: **don't export the HID module
table.** Drive the CDM directly so the driver owns button semantics. The cost
is no mouse in MacsBug, per USB06.

## 4. Right button → control-click

Every OS 9 driver emulated control-click (TidBITS; TheMouse2B). Mechanism: the
Event Manager fills `modifiers` "at the time the event was posted", from the
KeyMap low-memory global. Control is key code 0x3B, which is byte 7 of KeyMap
($174), so **$17B, mask 0x08**. Sequence in the completion:

1. Right button pressed: if Control isn't already physically down, set $17B
   |= 0x08 and remember that we set it. Then `CursorDeviceButtonDown`.
2. Right button released: `CursorDeviceButtonUp`, then clear the bit only if
   we set it.

Use ButtonDown/Up on the OR of the left and right buttons, not
`CursorDeviceButtons`, so that pressing both doesn't give two downs.

Pitfalls:
- Keep the bit set for the whole press. The Contextual Menu Manager checks the
  event (`IsShowContextualMenuClick`), and some apps also poll `GetKeys`.
- Clear it on error, unplug and finalize, or Control stays stuck.
- A keyboard report that changes Control during the press can clear the bit
  **[verify]**.
- Avoid `kButtonCustom`: its UPP is a 68k register-based callback.
- `PPostEvent` plus `evtQModifiers` is the alternative, but the CDM posts the
  button events itself.

## 5. Scroll wheel

What the OS 9 drivers did (Mozilla bugs 7347 and 63463, where Microsoft, Logitech
and Kensington behaviour was reverse-engineered):

- **IntelliPoint, MouseWorks, Logitech, USB Overdrive:** find a visible native
  scroll-bar control (with sane min/max) in the window under the pointer and
  **fake mouse clicks on its up/down arrow**. Mozilla had to add a hidden
  2-pixel "phantom" scroll bar for this to work at all. Overdrive scrolls one
  line per slow notch and a page per fast flick, and only in the window under
  the cursor.
- **Arrow keys:** optional in some drivers ("works for me"). They move the
  caret or selection in CodeWarrior, the Finder and Logic, so they don't fit.
- **Page Up/Down keys:** the Overdrive "Press Key" mode. Exact pages, but only
  where the app supports them.
- **`kEventMouseWheelMoved`:** exists in CarbonLib, but reaches only Carbon
  apps with Carbon event loops. Finder 9, Logic 6 and the classic CodeWarrior
  IDE wouldn't see it.

**Recommendation: scroll-arrow click emulation, at task time.** Split it in
two:
- The driver only adds wheel deltas to a shared struct. Each notch is ±1 from
  byte 3 of the 4-byte boot report.
- A small 68k INIT (Retro68 also ships `m68k-apple-macos-gcc`) owns that
  struct, publishes it with `NewGestalt`, and installs a `jGNEFilter`. That
  runs in the foreground app's context.

On a null event with a pending delta, the filter:
1. Runs `FindWindow` at the mouse position and uses only the front window.
2. Walks its control list for a visible, active vertical scroll bar with max >
   min.
3. Rewrites the event as a `mouseDown` on the up or down arrow, with the
   Mouse/RawMouse/MTemp globals pointed there and MBState up. `TrackControl`
   then calls the app's action proc once, which is one line.
4. Restores the cursor on the next pass, one notch per event.
5. Falls back to Page Up/Down when there's no scroll bar.

Keep a per-app option to turn it off. This is the hard part: get control-click
and the pointer working first.

## 6. Retro68 pitfalls

- `USB.h`, `HID.h` and `CursorDevices.h` use `pack(push,2)`, which matches
  Apple's mac68k layout. Checked with gcc: `sizeof(USBDriverDescription)` = 64,
  options at offset 60, dispatch table 24, `USBPB` 72. Add `_Static_assert`s.
- Headers with `#pragma options align=power` (`DriverServices.h`, OT's
  `module_info`) get pack(2) under gcc. That has already bitten us
  (`docs/12-wifi-in-use.md`). Don't embed power-aligned structs in shared
  layouts.
- USB descriptor fields are little-endian. Compare with `USB_CONSTANT16(0x1A81)`
  (Apple's sample does this). The driver description takes host order.
- The CDM calls are 68k traps (`_CursorDeviceDispatch` 0xAADB), "not available"
  to CFM. Link `-lCursorDevicesGlue -lInterfaceLib`. The glue calls `Gestalt`
  once to pick InterfaceLib's `CrsrDev*` or `CallUniversalProc`. Make the first
  CDM call (`NewDevice`) at task time, never first from a completion.
- Export with `-Wl,-bE:usbmouse.exp` (two symbols) and `--gc-keep-exported`,
  like the NDRV.

## Skeleton

```
TheUSBDriverDescription / TheClassDriverPluginDispatchTable
ValidateHW = NULL; InitializeDevice -> return error (interface-only)
InitializeInterface(num, ifd, dd, ref)  [task]: alloc state; CursorDeviceNewDevice,
    SetButtons(3), UnitsPerInch(400); find wheel Gestalt; state=CONFIG; Kick()
Kick(st): switch(st) CONFIG->USBConfigureInterface | SETPROTO->USBDeviceRequest(0x21,11,0,1)
    | SETIDLE->(0x21,10,0,1) | FINDPIPE->USBFindNextPipe | READ->USBIntRead(8)
Completion(pb) [deferred]: err? retry/clear stall/LMSetMouseButtonState(0x80), drop ctrl
    : advance state; READ -> HandleReport(buf, actCount); Kick()
HandleReport: dx,dy = (SInt8)b[1],b[2]; CursorDeviceMove; buttons: left|right edge ->
    ctrl-bit dance + ButtonDown/Up; wheel += (SInt8)b[3]
Notify(kNotifyDriverBeingRemoved): abort pipe, kUSBDeviceBusy if pending
Finalize [task]: clear ctrl if ours; CursorDeviceDisposeDevice
```

## Sources

- DDK driver technote (matching, exports, execution levels): https://discmaster.textfiles.com/file/31920/Disc.iso/SDKs/Mac%20OS%20USB%20DDK_v1.0.1/Writing%20a%20USB%20Driver/USBDriversTechnote.html
- DDK MouseModule sample (MouseModule.c, MouseModuleHeader.c, HIDEmulation.c): https://discmaster.textfiles.com/browse/32772/Dev.CD%20Jul%2099%20SDK2.toast/Development%20Kits/Hardware/Mac%20OS%20USB%20DDK/Examples/MouseModule
- USBKeypad sample (vendor-specific description, 'ndrv'/'usbd'): same Examples folder, USBKeypad
- USB API reference v26: https://developer.apple.com/legacy/library/documentation/hardware/DeviceManagers/usb/usb_ref/usb_api_ref_v26.pdf
- Q&A USB04, startup vs hot-plug matching: https://developer.apple.com/library/archive/qa/usb/usb04.html
- Q&A USB06, ADBShim, TheHIDModuleDispatchTable, MacsBug: https://developer.apple.com/library/archive/qa/usb/usb06.html
- USB change history (array descriptors, USBAddDriverForFSSpec, Shift): https://discmaster.textfiles.com/view/32811/Dev.CD%20Nov%2000%20TC%20Disk%201.toast/What's%20New%3f/Development%20Kits/Mac%20OS/USB%20DDK%201.4.6f4/Documentation/Mac%20OS%20USB%20Change%20History
- CursorDevices glue source: https://developer.apple.com/library/archive/samplecode/ModifyMouseAccl/Listings/CursorDevices_Glue_c.html
- Event Manager, modifiers at post time; PPostEvent evtQModifiers: https://developer.apple.com/library/archive/documentation/mac/Toolbox/Toolbox-37.html
- Mozilla 7347 (fake scroll-arrow clicks, arrow keys): https://bugzilla.mozilla.org/show_bug.cgi?id=7347
- Mozilla 63463 (MouseWorks phantom scroll bar): https://bugzilla.mozilla.org/show_bug.cgi?id=63463
- TidBITS on OS 9 mouse drivers: https://tidbits.com/1999/11/22/pointing-the-way-with-usb-mice-part-2/ ; control-click emulation: https://tidbits.com/2009/12/18/clicking-the-right-button/
- TheMouse2B: https://www.macintoshrepository.org/2047-themouse2b-1-1
