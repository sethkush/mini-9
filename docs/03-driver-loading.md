# How the driver actually gets loaded

The AirPort card has no declaration ROM of its own — Apple's driver lived in the
OS. So this project depends on Mac OS loading a **disk-based** native driver and
matching it to a device node it did not previously have a driver for. Worth
confirming rather than assuming, because if OS 9 only loaded NDRVs out of card
ROMs, the whole delivery mechanism would need to be something else (a loader
Extension calling `InstallDriverFromFile`).

It does load from disk, and the matching rule is more forgiving than expected.

## The matching rule

From *Designing PCI Cards and Drivers for Power Macintosh Computers*,
["Matching Drivers With Devices"](https://developer.apple.com/library/archive/documentation/Hardware/DeviceManagers/pci_srvcs/pci_cards_drivers/PCI_BOOK.89.html):

> When a device node has a name property that was supplied by the FCode in a
> device's expansion ROM, Mac OS checks the name property against all disk-based
> drivers and finds the first matching driver with the latest version number. If
> there is no match against the name property, then Mac OS attempts a match
> against each name string in the device's `compatible` property. The comparison
> is always against the `nameInfoStr` parameter in the driver description
> structure for each disk-based driver.

and on ordering:

> Sort this list based on whether the driver matched using the device's name or a
> compatible name. Those matched with the device name are put at the head of the
> list.

## Why this matters here

Two useful consequences:

1. **Matching is two-stage: `name`, then every string in `compatible`.** Apple
   does not consistently name AirPort nodes `pciVVVV,DDDD` — on several models
   the node is called something like `radio`. Under a name-only rule that would
   be fatal to a guessed `nameInfoStr`. Under this rule, the generic
   `pci14e4,4318` form should still match via `compatible`, which is where Open
   Firmware puts the PCI ID form regardless of the node's name. So
   `driverdesc.c`'s default is a reasonable bet, and the real unknown is the
   **device ID**, not the node name.

2. **Version number decides between competing drivers**, and drivers matched on
   `name` outrank those matched on `compatible`. Nothing else claims this device
   under OS 9, so it is not a contest today — but it does mean bumping the
   version in `driverdesc.c` is how a replacement build wins over one already
   installed, which will matter during iteration.

## Confirmed on a running system

All of the following was verified in the QEMU harness (see
[04-emulation-harness.md](04-emulation-harness.md)), with the driver built to
claim an emulated RTL8139 standing in for the AirPort card.

### A PEF with file type 'ndrv' is NOT enough — you need a 'cfrg'

This cost a full debug cycle and is the single most important fact here. The
driver was installed with a correct PEF data fork and file type `'ndrv'`, and
Mac OS ignored it completely: no load, no error, nothing. It never even appeared
in the loader's own list of candidates.

The missing piece is a resource fork containing a **`'cfrg'` resource**, which is
what tells the Code Fragment Manager that the data fork holds a code fragment.
Survey of the 20 shipping `'ndrv'` files on this OS 9 install: every one has a
non-empty resource fork. Ours was the only one that didn't.

The `cfrg` field values in `src/ndrv/driver.r` were read back out of shipping
drivers rather than guessed, because one wrong byte reproduces the same silent
non-load:

| field | value | note |
|---|---|---|
| `archType` | `pwpc` | |
| `usage` | `0` — `kImportLibraryCFrag` | **not** `kDropInAdditionCFrag`, which is what you would guess |
| `where` | `1` — `kDataForkCFragLocator` | the PEF lives in the data fork |
| `offset`/`length` | `0` / `0` (`kWholeFork`) | single-fragment file |

`kImportLibraryCFrag` is counter-intuitive for something that is not a library,
but `Apple Enet`, `AirPort Driver`, `Nomad II USB Driver` and
`iPod FireWire Enabler` all use it. The consumer is the driver loader, not the
application launcher.

File type `'ndrv'` with any creator does appear to be correct — that part of the
earlier inference held.

### The two-stage match really does fall through to `compatible`

The stand-in device's node is named **`rtl8139`**, not `pci10ec,8139`. The driver
declared `nameInfoStr = "pci10ec,8139"` and was loaded anyway, logging:

```
node: matched "rtl8139"
```

So the fall-through to the `compatible` property is real and load-bearing. This
is exactly the case that matters for AirPort, whose node is *not* named after its
PCI ID.

### The diagnostic that made this tractable

The Name Registry's `Devices` node carries **`ExtFolderDriversDetailed`**, the
loader's own record of every native driver it found in Extensions and the names
each one claims. `src/probe` dumps it. This distinguishes "the loader never saw
the file" from "the loader saw it and declined to match it" — two problems that
are otherwise indistinguishable, since neither produces any error anywhere.

After adding the `cfrg`, our driver duly appeared in that list alongside its two
claimed names, `pci10ec,8139` and `BCM43xx`.

### What the existing AirPort driver tells us about phase 4

The same list shows the shipping `AirPort Driver` (for the original 1999
Lucent/Orinoco card) claiming:

```
AirPort Driver
  radio
  OTModl$radio
```

and its `cfrg` declares three fragments: `WirelessAPI`, `OTPortCfg$radio` and
`OTModl$radio`.

Two things follow, both of which reshape later phases:

1. **The AirPort node on Apple hardware is named `radio`**, confirming the
   suspicion in `driverdesc.c`. On the real Mac mini, `MATCH_NAME` should very
   likely be `"\x05radio"` — though `src/probe` must confirm it on the actual
   machine, since the Broadcom card is a different device from the Orinoco one
   this driver was written for.
2. **An Open Transport network driver is loaded as an OT module, not as a plain
   NDRV.** The `OTModl$<port>` / `OTPortCfg$<port>` fragment naming is Open
   Transport's port scheme. Milestone 4 will need to follow that convention
   rather than assuming a DLPI provider can be exposed through the NDRV
   driver-description mechanism alone.
