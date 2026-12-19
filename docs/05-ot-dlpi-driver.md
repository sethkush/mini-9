# Milestone 4: what an Open Transport PCI network driver actually is

My earlier plan for this phase was wrong. `docs/02` assumed we would "expose a
bare DLPI Style 1 provider so Open Transport can bind to us" from inside the
NDRV, treating DLPI as something layered onto the driver-description mechanism.
That is not how Open Transport works, and the correction came from two places:
Apple's own headers, and the wireless driver already sitting on this OS 9 install.

## The prior art nobody mentioned

`System Folder/Extensions/AirPort Driver` is a **working Mac OS 9 wireless DLPI
driver** — for the 1999 Lucent/Orinoco card, not Broadcom, but structurally it is
exactly what this project has to build. Its `cfrg` declares three fragments:

| fragment | size | role |
|---|---|---|
| `WirelessAPI` | 73284 | userland-facing API library (links `OTClientLib`, `OTCfg*` prefs calls) |
| `OTPortCfg$radio` | 1341 | port configurator (`OTGetUserPortName`, `OTGetPortIcon`) |
| `OTModl$radio` | 65261 | **the driver itself** |

The `OTModl$radio` fragment's symbols name its whole architecture:

```
GetOTInstallInfo   InitStreamModule   TerminateStreamModule   ValidateHardware
TheDriverDescription
FindCard   Reset   PrepFirmware   LoadMyMacAdrs   EnableQueues   TimerTick
```

It imports `OTKernelLib`, `OTKernelUtilLib` and `DriverServicesLib`, and uses
`OTChangePortState`, `OTFindPortByDev`, `OTAllocMem`/`OTFreeMem`,
`OTCreateDeferredTask`/`OTScheduleDeferredTask`, `OTEnterInterrupt`/
`OTLeaveInterrupt` and `InstallInterruptFunctions`. It contains the string
`dle_wput_ud_error: dlpi_err %d, unix_err %d`, so it sits on OT's DLPI-Ethernet
("dle") helper layer.

Note `PrepFirmware`: that card also needed a firmware upload, so even the
awkward part of milestone 3 has a precedent to compare against.

This is the closest prior art the project will get, and it says the brief's
"no prior art exists" is too pessimistic for the OS 9 side.

## The contract

From `OpenTransportKernel.h` (which absorbed `OpenTptPCISupport.h`). A PCI card
driver is **both** an NDRV *and* an OT STREAMS driver: same file, same
`TheDriverDescription`, plus the OT exports below.

> **The "same file" part does not work, at least not this way.** The Code
> Fragment Manager does not register the fragments of an Extensions file of type
> `'ndrv'` under their names, so Open Transport can never find `OTModl$…` inside
> one. Established by experiment further down; the module now ships as its own
> `'shlb'`. Read the rest of this section as Apple's documented intent, not as
> what this project does.

### Required and optional exports

```c
install_info * GetOTInstallInfo(void);                  /* required */
OTResult       ValidateHardware(OTPCIInfo *param);      /* called once at boot,
                                                           BEFORE the driver is
                                                           installed into the OT
                                                           module registry */
Boolean        InitStreamModule(void *portInfo);        /* optional; false = do not load */
void           TerminateStreamModule(void *portInfo);   /* optional */
```

For PCI drivers the `void *portInfo` cookie is an `OTPCIInfo *`, which "can also
be interpreted as a `RegEntryIDPtr`" — so the driver gets its Name Registry entry
handed to it, exactly as `DriverInitInfo.deviceEntry` does in milestone 2.

```c
struct OTPCIInfo {
    RegEntryID fTheID;
    void      *fConfigurationInfo;
    ByteCount  fConfigurationLength;
};
```

`ValidateHardware` may return `kOTPCINoErrorStayLoaded` (1) to load but stay
resident.

### install_info

```c
struct install_info {
    streamtab *install_str;      /* the STREAMS entry points */
    UInt32     install_flags;
    UInt32     install_sqlvl;    /* synchronisation level */
    char      *install_buddy;    /* shared-writer list buddy */
    long       ref_load;         /* set to 0 */
    UInt32     ref_count;        /* set to 0 */
};
```

Flags, per the header's own instructions for PCI cards:

| flag | value | for us |
|---|---|---|
| `kOTModIsDriver` | 0x00000001 | **required** |
| `kOTModUpperIsDLPI` | 0x00002000 | **yes** — we speak DLPI upward |
| `kOTModUsesInterrupts` | 0x08000000 | yes — "only valid if kOTModIsDriver is set and the driver is a PCI-card driver using the Name Registry" |
| `kOTModIsModule` | 0x00000002 | **never** for a PCI driver |
| `kOTModPushAlways` | — | **never** for a PCI driver |

Synchronisation level is one of `SQLVL_QUEUE` (1), `SQLVL_QUEUEPAIR` (2),
`SQLVL_MODULE` (3, also `SQLVL_DEFAULT`), `SQLVL_GLOBAL` (4). Start at
`SQLVL_MODULE`: it serialises all entry points for the module, which is the
forgiving choice while nothing is known to work.

### STREAMS plumbing

Plain SVR4 shapes (`module_info`, `qinit`, `streamtab`), visible only when
compiled with `OTKERNEL` defined. `module_info` has a deliberately different
alignment on PowerPC — the header sets `#pragma options align=power` around it
and explains why — so it must be compiled through Apple's header, never
re-declared.

### The service type in TheDriverDescription

```c
#define OTPCIServiceType(devType, framingFlags, isTPI, isDLPI) \
    ((devType << 16) | (((framingFlags) & 0xff) << 8) | (isTPI ? 2 : 0) | (isDLPI ? 1 : 0))
```

For 802.11 presenting as Ethernet-like: `devType = kOTEthernetDevice` (10),
`framingFlags = kOTFramingEthernet` (0x01), `isTPI = false`, `isDLPI = true`.
Maximum 20 services per module (`kMaxServices`), or OT ignores the module.

### Fragment naming is mandatory

```c
#define kOTModulePrefix     "OTModl$"      /* OpenTransport.h */
#define kPortConfigLibPrefix "OTPortCfg$"  /* OpenTransportProtocol.h */
```

So the `cfrg` fragment must be named `OTModl$<port>` — matching `OTModl$radio`
in the AirPort driver. The driver's `nameInfoStr` stays the *device node* name
(`radio` there); the fragment name carries the *OT port* name. Two different
namespaces that look confusingly similar.

## Consequences for this project

- Milestone 2's NDRV is the right foundation, not a detour: the OT driver is the
  same file with more exports.
- `MATCH_NAME` on real hardware is very likely `"\x05radio"`, since that is what
  Apple's own AirPort driver claims — to be confirmed by `src/probe` on the Mini,
  because the Broadcom card is a different device from the Orinoco one.
- The AirPort driver is worth continuing to mine. Its DLPI-Ethernet helper usage
  in particular may save writing a DLPI state machine from scratch.

## Experimental results so far

The skeleton in `src/ndrv/otmodule.c` compiles against Apple's kernel headers and
exports all four OT entry points alongside the NDRV pair. What has been learned
by running it in the emulator:

### Declaring only an OT service stops the driver loading

First attempt replaced the service entry with
`{ kServiceCategoryOpenTransport, OTPCIServiceType(...) }`. Result: the driver
still appeared in the loader's `ExtFolderDriversDetailed` list, claiming both
`pci10ec,8139` and `OTModl$bcmwl` — so it was *registered* — but `DriverStart`
never ran and nothing was published. Declaring the OT service moves the driver
out of the plain-NDRV load path.

### Declaring both services restores it

`driverdesc.c` now declares two services: `kServiceCategoryNdrvDriver` /
`kNdrvTypeIsNetworking` **and** `kServiceCategoryOpenTransport` / the OT type.
`DriverServiceInfo service[1]` is documented as "at least one" and the OS reads
`nServices`, so a longer array is expected rather than a trick. With both,
`DriverStart` runs exactly as in milestone 2.

### Open Transport still does not call us

With both services declared, the driver's log contains its eight milestone-2
lines and **no `ot:` lines whatsoever** — `ValidateHardware`,
`GetOTInstallInfo`, `InitStreamModule` and `TerminateStreamModule` were never
invoked.

Leading hypothesis: **Open Transport is demand-loaded.** Nothing in the test boot
used networking — the guest has no TCP/IP configuration and the probe does not
open a network provider — so OT may never have initialised, let alone scanned for
driver modules. The next experiment is to force it: have the startup tool call
`InitOpenTransport()` before dumping the log, and see whether the `ot:` lines
appear.

### Forcing OT, and asking it what ports it has

The probe now does two things before it dumps the driver log (order matters —
anything OT logs on the way up has to be in the ring before the ring is read):

1. calls `InitOpenTransport()`, so OT being demand-loaded can be ruled in or out
   rather than assumed;
2. walks OT's own port registry with `OTGetIndexedPort`, printing each
   `OTPortRecord`.

The second is the more informative half. `OTPortRecord.fModuleName` is exactly
the string OT prefixes with `kOTModulePrefix` to get a fragment name, so a port
whose `fModuleName` is `bcmwl` is OT stating an intention to load
`OTModl$bcmwl`. That splits the remaining hypotheses cleanly:

| observation | reading |
|---|---|
| port exists, `ot:` lines appear | it was only demand-loading; the contract works |
| port exists, still no `ot:` lines | the fragment or `install_info` is being rejected |
| no port for us | the port scanner never created one — `OTPortCfg$` becomes the prime suspect |

The enumeration also shows what OT made of the stand-in Ethernet card, which is
the nearest thing to a known-good reference on this machine.

### Result: not demand-loading. There is no port.

`InitOpenTransport()` succeeds, OT comes up, and it reports four ports:

| port | module | resource | flags |
|---|---|---|---|
| `IPCP` | `IPCP` | `IPCPScannerHelper` | — |
| `enet0` | `gmac` | `enet` | DLPI, system-registered |
| `ddp1` | `ddp` | — | DLPI |
| `adev802x1` | `adev802x` | — | DLPI |

`OTFindPort("bcmwl")` finds nothing, and the driver log still holds only its
eight milestone-2 lines. So **the demand-load hypothesis is wrong**: OT was
running, and it had still never heard of us. The two ranked fallbacks that
followed it were wrong too, for the reasons below.

Not a wasted run, though — it also cost a wasted one. `make all` builds with the
default `MATCH_NAME` of `pci14e4,4318`, which cannot match anything in the
emulator, so the first attempt produced a driver that never loaded and a report
whose missing log looked like an OT symptom. There is now a `make emu` target
that applies the stand-in match string, so the default build can no longer be
used against QEMU by accident.

### Where ports actually come from

Nothing in the driver contract registers a port. `OpenTransportKernel.h` is
explicit: ports are created by **port scanners**, which are separate shared
libraries, named with the prefix `kOTPortScannerPrefix` (`"ot:pScnr$"`),
exporting `OTScanPorts` (`kOTScanPortsID`):

```c
typedef CALLBACK_API_C(void, PortScanProcPtr)(UInt32 scanType); /* kOTInitialScan | kOTScanAfterSleep */
OSStatus OTRegisterPort(OTPortRecord *portInfo, void *ref);     /* kernel-side */
```

The sequence is therefore: a scanner runs, calls `OTRegisterPort` with an
`OTPortRecord` whose `fModuleName` is `bcmwl`, and only *then* does OT prefix
`kOTModulePrefix` to that name, load `OTModl$bcmwl`, and call the entry points
the driver exports. We have been waiting at the end of a chain whose first link
does not exist.

This also kills the `OTPortCfg$` theory, and it was a misreading on my part:
that prefix is applied to `fResourceInfo`, not to the port name, and the library
it names is a *client-side* helper supplying a user-visible name and an icon to
the control panels. It cannot gate loading, because nothing consults it until a
port already exists. (`gmac`'s `fResourceInfo` is `enet`, so its helper is
`OTPortCfg$enet` — the AirPort driver's `OTPortCfg$radio` says its port's
resource info is `radio`, not that its port is called that.)

### How the built-in Ethernet does it

The `gmac` node is the one working example on this machine, and it differs from
ours by exactly one property:

```
lanLib,AAPL,MacOS,PowerPC   4a 6f 79 21 70 65 66 66 ...  (28134 bytes)
```

`4a6f7921 70656666` is `Joy!peff` — a whole PEF, carried as a Name Registry
property. That is the OT module for the port, supplied by the platform rather
than by a file in Extensions. Both nodes otherwise look alike: our driver
publishes `driver,AAPL,MacOS,PowerPC` (our 7266-byte PEF), a 140-byte
`driver-descriptor`, `driver-ptr`, `driver-ref` and `driver-ist`, just as the
`gmac` node does, so the Device Manager side is demonstrably complete.

`gmac`'s port ref is `0x040a0000`, which decodes through `OTCreatePortRef` as
bus 4 (`kOTPCIBus`), device type 10 (`kOTEthernetDevice`), slot 0 — the same
device type our service already declares.

### What this makes the next step

Write the port scanner: a CFM shared library `ot:pScnr$bcmwl` in Extensions,
exporting `OTScanPorts`, which finds our Name Registry node and calls
`OTRegisterPort` with `fModuleName = "bcmwl"` and a PCI port ref built for
`kOTEthernetDevice`. It is a third file in the build, but a small one, and it is
the documented path for a third-party card.

The alternative — synthesising a `lanLib,AAPL,MacOS,PowerPC` property so Apple's
own PCI scanner adopts us — needs an OT module PEF to put *in* that property,
which is the same fragment we already build, and depends on undocumented
behaviour of a scanner we cannot read. Worth keeping as a fallback, not as a
first attempt.

One caveat to carry to the Mac mini: Apple's AirPort Driver ships no `ot:pScnr$`
fragment, so something already registers the `radio` port on machines with an
AirPort card. If the real card's node arrives with a `lanLib` property or an
Apple scanner already covering it, the scanner below may turn out to be
emulator-only scaffolding. That is fine — it is the only way to exercise the OT
path at all without hardware.

## The second piece of prior art: Apple Enet DLPI Support

`System Folder/Extensions/Apple Enet DLPI Support` turns out to be a closer
model than the AirPort driver, because it contains the missing piece. Its `cfrg`
declares three fragments in one file:

| fragment | size | role |
|---|---|---|
| `OTModl$USBEnet` | 78770 | the DLPI driver module |
| `OTPortCfg$USBEnetCfgHelper` | 998 | control-panel name and icon |
| `OTKrnl$USBOTPortScanner` | **1672** | **the port scanner** |

1672 bytes. The whole scanner imports five routines from `OTKernelUtilLib` —
`OTRegisterPort`, `OTUnregisterPort`, `OTCreatePortRef`, `OTStrCopy`,
`OTMemzero` — plus CFM's `GetSharedLibrary`/`FindSymbol` to locate its USB shim,
and exports `OTScanPorts`. That is the entire job.

### How OT finds a scanner: the cfrg extension

Not by the fragment name. `OTKrnl$USBOTPortScanner` matches no constant in any
header, and `kOTPortScannerCFMTag` is `OTKrnl$pScnr`, which is not a name any
shipping fragment uses. The answer is in the `cfrg` **member extension**, which
`DeRez`-ing the resource makes plain:

```
kind 0x30ee, size 48:  'otan'  "OTKrnl$pScnr"  ""  ""  "USB/Enet OTPortScanner"
```

`'otan'` is `kOTCFMClass` from `OpenTransport.h`; `OTKrnl$pScnr` is
`kOTPortScannerInterfaceID`, which `OpenTransportKernel.h` describes as "what
you need to add to your export file for the `interfaceID =` clause". So the
declaration OT keys on is an interface ID inside the `cfrg`, and the fragment
name is convention only.

This is emitted by Rez's *extended* `cfrg` entry, available only when
`cfrg_RezTemplateVersion` is defined as 1 before including `CodeFragments.r`.
Retro68's Rez implements it: the built resource is structurally identical to
Apple's (`kind=0x30ee class='otan' interfaceID='OTKrnl$pScnr'`).

Worth noting for later, from the same dump: `OTModl$radio` in the AirPort driver
carries an extension too, of class `'ndrv'`. Our driver's `cfrg` has none, and
it loads fine, so it is not required by the Device Manager — but it is a
difference from shipping prior art, and a candidate if the OT half still refuses
to load once a port exists.

## The scanner

`src/scanner/scanner.c` (built by `make scanner` into an Extensions file of type
`shlb`/`cfrg`, as Apple's is) finds our Name Registry node by `name` or
`compatible`, and registers a port with `fModuleName = "bcmwl"` so that OT will
prefix `kOTModulePrefix` and load `OTModl$bcmwl`.

Two details worth keeping:

- **`OTCreatePortRef`, not a literal.** The built-in Ethernet's ref is
  `0x040a0000`, and decoding that by inspection was ambiguous — device type 10
  is clearly in there, but the top byte is 4 while `kOTPCIBus` is 3, and the
  pseudo-devices' refs (`0x03ff0001`) read more naturally as a 12-bit
  `kOTPseudoDevice`. Rather than guess a bit layout, use the documented
  constructor.
- **One log, not two.** The scanner is a separate fragment, so it links its own
  copy of `log.c` and would keep its own separate ring. Instead it reads the
  driver's ring pointer out of the `os9lives-log` property and calls the new
  `LogAttach`, so both fragments write one transcript in real order. `LogAttach`
  refuses any pointer that is not already a valid ring, because in a system with
  no memory protection a stale pointer here is a reboot.

### It works: there is a port

```
| --- enumeration complete, not touching the radio ---
| scan: OTScanPorts(initial)
| scan: registered port "bcmwl" module "bcmwl" ref=0c0a0100
| scan: OT should now load "OTModl$bcmwl"
```

`OTGetIndexedPort` now lists five ports instead of four, and
`OTFindPort("bcmwl")` succeeds. The unified transcript above is the driver and
the scanner writing into one ring, in order, from two separate fragments.

### The OTPortRef layout, settled

The registered ref came back as `0x0c0a0100`, and since we know exactly what was
passed to `OTCreatePortRef(kOTPCIBus, kOTEthernetDevice, 1, 0)`, the encoding
falls out:

```
OTPortRef = busType << 26 | deviceType << 16 | slot << 8 | other
```

| port | ref | bus | device type | slot |
|---|---|---|---|---|
| `bcmwl` | `0x0c0a0100` | 3 (PCI) | 10 (Ethernet) | 1 |
| `enet0` | `0x040a0000` | 1 (motherboard) | 10 (Ethernet) | 0 |
| `IPCP` | `0x000c0005` | 0 | 12 (PPP) | 0 |
| `ddp1` | `0x03ff0001` | 0 | 1023 (pseudo) | 0 |

Which explains the earlier confusion: `gmac`'s top byte was never a PCI bus
number, because the built-in Ethernet is on the *motherboard* bus.

### Still no ot: lines, and one loose end

OT has the port and has not loaded `OTModl$bcmwl`. Also worth noting: the
registered port's `fPortFlags` reads back as `0`, although the scanner passes
`kOTPortIsDLPI`. `gmac`'s reads `1`. Either OT ignores the field on registration
and derives it from the loaded module's `install_info`, or our value is being
dropped — and those two have different fixes, so it should not be guessed at.

The next explanation that costs nothing to test is that **OT loads a DLPI module
on demand, when something opens the port**, rather than at registration.
Registration would then be exactly as far as a machine gets when nothing has any
reason to open the port — which describes every boot so far.

The probe therefore now ends by calling `OTOpenEndpoint("bcmwl")`. This is the
first thing in the project that can plausibly hang the machine: the driver's
write-side put routine is a stub that logs and returns, so an open waiting for a
`DL_INFO_ACK` waits forever. That is why the call is last, after everything else
is written and `FlushVol`ed — and a hang there is not a failure of the
experiment, it is a positive result, since it means OT loaded the module.

### Result: OT tries, and cannot find the fragment

```
OTCreateConfiguration succeeded.
OTOpenEndpoint returned ep=0x0 err=-3201
```

No hang, and still no `ot:` lines. But `-3201` is not a generic failure:
`OpenTransport.h` defines `E2OSStatus(x) == -3199 - x`, so −3201 is Unix errno
2, `ENOENT` — *no such file*. Open Transport accepted the configuration, went
looking for `OTModl$bcmwl` on demand exactly as predicted, and the Code Fragment
Manager did not have it.

So demand-loading was right after all; it just happens at *open*, not at
registration, and nothing before this experiment ever opened the port. The
earlier "demand-load" hypothesis was refuted only in its details.

### Why CFM cannot find it: the missing libKind

An Extensions-folder file of type `'ndrv'` is not a shared library, so its
fragments are not registered under their names the way a `'shlb'` file's are.
Both shipping analogues say so in their `cfrg`, by declaring a libKind extension
matching their container:

| file | type | module fragment | libKind |
|---|---|---|---|
| Apple Enet DLPI Support | `shlb` | `OTModl$USBEnet` | `'shlb'` |
| AirPort Driver | `ndrv` | `OTModl$radio` | `'ndrv'` |
| BCM43xx.ndrv (before) | `ndrv` | `OTModl$bcmwl` | *none* |

`src/ndrv/driver.r` now declares `'ndrv'`, copying the AirPort driver as the
same kind of file, and the built resource matches Apple's byte layout
(`0x30ee`, size 24, `'ndrv'`, fragment name repeated as the display string).

### libKind is not enough; the file type is the gate

Declaring `'ndrv'` changed nothing — still `-3201`. So the next test isolated the
one remaining variable: the *identical* PEF and `cfrg`, repackaged only as file
type `'shlb'`, installed alongside the real driver.

The probe hung. Its report ends mid-section at `OTCreateConfiguration
succeeded.`, with nothing after it, which is precisely the signal that section
was written to produce: OT found `OTModl$bcmwl`, loaded it, called into it, and
is waiting for a `DL_INFO_ACK` that the stub never sends.

**The fragments of an Extensions file of type `'ndrv'` are not registered with
the Code Fragment Manager under their names. A `'shlb'` file's are.** That
contradicts the plain reading of `OpenTransportKernel.h` ("same file") and the
apparent shape of the AirPort Driver, and it is the reason four boots produced
silence. How the AirPort Driver's `OTModl$radio` is reached on real hardware is
still unknown — something in the AirPort extensions may load it explicitly by
`GetDiskFragment` rather than by name — and that is worth re-checking on the
Mac mini, where an AirPort card actually exists to trigger it.

## Current packaging

Three files, following Apple Enet DLPI Support rather than the AirPort driver:

| file | type | fragment | contents |
|---|---|---|---|
| `BCM43xx.ndrv` | `ndrv` | `BCM43xxDriver` | `DoDriverIO`, `TheDriverDescription` |
| `BCM43xxOT` | `shlb` | `OTModl$bcmwl` | the four OT entry points and the STREAMS stubs |
| `BCM43xxScanner` | `shlb` | `OTKrnl$bcmwlPortScanner` | `OTScanPorts` |

All three link their own copy of `log.c`; the scanner and the OT module both
`LogAttach` to the ring the driver published, so there is still one transcript.

The probe's open is now **asynchronous**. The synchronous form does not return —
the process that would print the evidence is the one that is stuck — so
`OTAsyncOpenEndpoint` plus a bounded `OTIdle` loop hands control back and lets
the log be read whether or not the open ever completes.

## Open Transport is calling the driver

```
| --- os9lives BCM43xx NDRV 0.0.1d1, refNum=-57 ---
| node: matched "rtl8139"
| ...
| scan: registered port "bcmwl" module "bcmwl" ref=0c0a0100
| scan: OT should now load "OTModl$bcmwl"
| ot: GetOTInstallInfo -> flags=08002001 sqlvl=3
| ot: InitStreamModule(portInfo=0x00000000)
| ot: open(dev=0x00836460 sflag=2)
| ot: wput type=131
```

Three fragments, one transcript, in order. `0x83` is `M_PCPROTO` — the
high-priority protocol message that carries `DL_INFO_REQ`, which is the first
thing any DLPI open sends. Open Transport loaded the module, took its
`install_info`, initialised it, opened a stream, and asked it to identify
itself.

The discovery phase of milestone 4 is finished. What is left is no longer
finding out how OS 9 is wired; it is implementing DLPI.

### Two things the transcript says about the split

- **`ValidateHardware` is never called**, and `InitStreamModule` gets
  `portInfo = NULL` rather than an `OTPCIInfo`. Both make sense: those are the
  *PCI card driver* path, and packaging the module as a plain shared library
  means we no longer take it. The consequence is real — the OT module is not
  handed its Name Registry entry, so when it needs the card it will have to find
  the node itself, the same way `src/common/findlog.c` already finds the log.
- **`flags=08002001`** is `kOTModUsesInterrupts | kOTModUpperIsDLPI |
  kOTModIsDriver` read back from our own `install_info`, confirming OT took the
  structure we handed it, and `sqlvl=3` is `SQLVL_MODULE`.

## The stack above us is tpi8022x, not enet

The first DLPI build got primitive **107** — which is `T_INFO_REQ`, from TPI, not
DLPI at all. `OTOpenEndpoint("bcmwl")` builds a *transport* endpoint directly on
our module, so with nothing in between, the client's TPI arrives raw. A DLPI
driver belongs underneath a converter. Five candidate configuration paths in one
boot settled which:

| configuration | result |
|---|---|
| `bcmwl` | opens, arrives as TPI — no converter |
| `enet,bcmwl` | `-3201` (`ENOENT`) at open |
| `bcmwl,enet` | `-3201` |
| `enet(bcmwl)` | not even parsed |
| **`tpi8022x,bcmwl`** | **opens; `T_OPENCOMPLETE`, result 0** |
| `enet` | opens the built-in card — control, does not involve us |

`kT8022Name` ("tpi8022x", module 7100) is the 802.2 TPI module. `kEnetName`
("enet", 7101) is the raw-Ethernet provider bound to the *default* port, which
is why it opens successfully without touching our driver at all — a useful
control, and a trap if mistaken for success.

The driver's put routine now recognises the TPI range (primitives ≥ 100) and
says so rather than replying `DL_ERROR_ACK`, which the client would not
understand: the fault in that case is the stack wiring above us, not the
message.

## A working DLPI provider

```
ot: open(dev=0x00836340 sflag=2)
dlpi: <- DL_INFO_REQ
dlpi: -> DL_INFO_ACK state=0 sap=0 mac=02:4f:39:4c:47:01
ot: close
ot: TerminateStreamModule(portInfo=0x00000000)
```

Open Transport opened a stream on the driver, asked what it was, accepted the
answer, completed the client's open with result 0, and closed cleanly. That is
the whole control-plane handshake working, on a driver for a card that does not
exist, on an OS that has never seen an 802.11 device.

### What dlpi.c declares

Style 1 (the PPA is implicitly bound at open — there is one card), `DL_ETHER`
rather than `DL_CSMACD` (802.11 presents as Ethernet, which is the entire reason
this can carry TCP/IP at all), `DL_CLDLS`, max SDU 1500, and
`dl_sap_length = -2`: the negative sign says the 2-byte SAP *follows* the 6-byte
address in the DLSAP. Getting that sign wrong is the classic DLPI bug — the
client then reads the SAP out of the first two bytes of the MAC.

The MAC address is a placeholder with the locally-administered bit set so it
cannot collide with a real vendor assignment. Milestone 3 replaces it from the
SPROM; anything that ships with `02:4F:39:4C:47:01` is a bug.

### Still unexplained

Our port's `fPortFlags` reads back `0` even after the module has loaded, where
`gmac` reads `1` (`kOTPortIsDLPI`) — so `OTRegisterPort` is not keeping what the
scanner passes. It has not blocked anything yet: `tpi8022x` stacks on us
regardless. Worth understanding before anything depends on port flags.

## The control plane, end to end

```
ot: open(dev=0x00836390 sflag=2)
dlpi: <- DL_INFO_REQ
dlpi: -> DL_INFO_ACK state=0 sap=0 mac=02:4f:39:4c:47:01
dlpi: <- DL_BIND_REQ sap=34997 service_mode=2
dlpi: -> DL_BIND_ACK sap=34997
ot: close
ot: TerminateStreamModule(portInfo=0x00000000)
```

`34997` is `0x88B5` and `service_mode=2` is `DL_CLDLS`; the client's `OTBind`
completed with result 0. Open, identify, bind, close — every step accepted by
Open Transport.

Getting the bind to happen at all took one correction: `OTBind(ep, NULL, NULL)`
returns `-3150`, which decodes through `XTI2OSStatus(x) = -3149 - x` as
`TBADADDR`, and never reaches the driver. The 802.2 module rejects it above us,
because an 802.2 endpoint binds to a *SAP*. Supplying a `T8022Address` with
`fAddrFamily = AF_8022` and a SAP produces the real `DL_BIND_REQ`. The SAP used
is `0x88B5`, IEEE's local-experimental EtherType, which cannot collide with a
real protocol.

## What is left

The control plane is as complete as it can be without hardware. What remains is
the data plane — `DL_UNITDATA_REQ` for transmit and an upward path for receive —
and neither can be written honestly against a stand-in Ethernet card that will
never carry an 802.11 frame. Those belong with milestone 3, on the Mac mini.

The emulator has now given everything it can: driver loading, the `cfrg`
requirement, the `compatible` fall-through, port registration, module packaging,
the converter stack, and the DLPI handshake. From here the project is blocked on
hardware rather than on knowledge, which is a much better place to be stuck.
