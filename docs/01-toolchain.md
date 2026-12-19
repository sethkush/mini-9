# Toolchain: Retro68 is sufficient for the driver, CodeWarrior is not required

## The question

The project brief inherited an assumption from a sibling project (restoring OS 9
audio on this same Mac mini G4): Retro68 cannot emit a resident PowerPC `INIT`
code resource, therefore the low-level component needs real CodeWarrior on a
PowerPC Mac or in SheepShaver, and Retro68 is only good for userland tools. The
brief asked for this to be confirmed early "rather than assuming Retro68 will
carry the whole project — it would change the whole dev environment plan if
wrong in either direction."

It is wrong in this direction, and that is good news.

## The finding

The `INIT` limitation is real but does not generalise. An `INIT` is a resident
68k **code resource** in a resource fork; a native driver is a **PEF container**
of PowerPC code, which is a different output format entirely — and one Retro68
supports, via its `MakePEF` tool.

The proof is an existing, working project: Elliot Nunn's
[classicvirtio](https://github.com/elliotnunn/classicvirtio) ships PowerPC
NDRVs for Classic Mac OS built entirely with Retro68. Its build recipe is:

```
powerpc-apple-macos-gcc -Os -ffunction-sections -fdata-sections \
    -T ndrv.lds -Wl,-bE:ndrv.exp -Wl,--gc-sections -Wl,--gc-keep-exported \
    <sources> -lDriverServicesLib -lNameRegistryLib -lPCILib \
    -lDriverLoaderLib -lInterfaceLib ...
MakePEF -o driver driver.so
```

with `ndrv.exp` exporting exactly the two symbols the Mac OS driver loader
looks for:

```
DoDriverIO
TheDriverDescription
```

That is the whole NDRV contract. This repository's `Makefile` and
`src/ndrv/ndrv.lds` are modelled directly on it (`ndrv.lds` is copied, MIT
licensed, attribution retained in the file header).

`classicvirtio` is also a useful correctness reference beyond the build: it is
known-working code against real Mac OS for Name Registry lookup, PCI config
space access via `ExpMgrConfigRead*`, BAR resolution from the
`assigned-addresses` / `AAPL,address` properties, and interrupt installation.
`src/ndrv/pci.c` follows its BAR-resolution logic rather than my reconstruction
of the documentation, on the principle that proven code beats a plausible
reading of a spec.

## What this changes

- No CodeWarrior, no SheepShaver, no PowerPC Mac needed to build the driver.
- One toolchain for both the driver and the userland tools.
- Development happens on the host machine; `qemu-system-ppc` can run the guest
  OS, which matters because it is the only iteration loop available while the
  Mac mini is not set up.

## The one real prerequisite: Universal Interfaces 3.4

Retro68 bundles the open-source **Multiversal Interfaces**, which are
incomplete. Checked against this project's needs:

| Need | Multiversal | Retro68 `ImportLibraries/` |
|---|---|---|
| `NameRegistry.h`, `PCI.h`, `DriverServices.h` | **absent** | `libNameRegistryLib.a`, `libPCILib.a`, `libDriverServicesLib.a` present |
| `OpenTransport.h` and the DLPI headers | **absent** (Retro68's README says so explicitly) | `libOpenTransportLib.a`, `libOpenTptInternetLib.a` present |

So the *link* side is fully covered out of the box — `ImportLibraries/` contains
symbol-name-only stubs generated from UI 3.4.1, which Retro68 ships freely on
the basis that a list of exported symbols is not copyrightable. The gap is
strictly **headers**.

Apple's Universal Interfaces 3.4 are no longer downloadable from Apple and the
licence does not permit redistribution, which is why Retro68 does not include
them. They ship inside **MPW 3.5 Golden Master**, which is widely archived.
Retro68 has a purpose-built ingest path:

```
./install-universal-interfaces.sh <tempdir> <MPW-image-filename>   # MacBinary disk image
# then re-run interfaces-and-libraries.sh / rebuild
```

Drop the result in `toolchain/Retro68/InterfacesAndLibraries/` and it is picked
up automatically.

**Recommendation: obtain UI 3.4 rather than hand-writing headers.** A driver is
bound by binary ABI: `RegEntryID`, `DriverDescription`, and especially the DLPI
and STREAMS message structures have to match the OS byte for byte. Hand-written
declarations would compile and link and then fail in ways that look like
hardware faults. The small surface needed for milestone 2 could be hand-declared
if absolutely necessary; the Open Transport surface needed for milestone 4
realistically cannot.

## Status

- Retro68 built from source at `toolchain/Retro68-build/toolchain`, from master
  (`f99ecb5`, 2026-07-21) — comfortably past the 2023-12-16 bugfix that
  `classicvirtio` warns is required.
- The published 2019 Retro68 releases are too old to use and carry no binary
  assets, so a from-source build is unavoidable.
- Prerequisites on macOS: `brew install boost cmake gmp mpfr libmpc bison
  texinfo`. Homebrew's `bison` is keg-only and **must** be ahead of Apple's
  bison 2.3 on `PATH`, or the GCC build fails.

## Sources

- [autc04/Retro68](https://github.com/autc04/Retro68) — README prerequisites,
  Multiversal vs Universal Interfaces, `ImportLibraries/README.txt`
- [elliotnunn/classicvirtio](https://github.com/elliotnunn/classicvirtio) —
  working Retro68-built NDRVs
