# The emulation harness

A Mac OS 9 guest under QEMU, driven entirely from the host. This is the
iteration loop the project actually develops against: the Mac mini is not
required to make progress on anything up to and including chip bring-up
mechanics, and a crash here costs 90 seconds rather than a walk to the machine
and a power cycle.

## It boots

The MacOS9Lives 9.2.2 "Unsupported G4s" image, modified ROM 10.2.1MR, runs under
`qemu-system-ppc -M mac99`. That was the open question and the answer is yes. The
guest reports itself as `PowerMac3,1` / `MacRISC2`.

Install procedure (per the image's own Read Me) is Drive Setup to initialise the
disk, then Apple Software Restore to lay down `MacOS9LivesMR.img`. Both were
driven through the GUI once; the resulting `images/qemu/os9hd.img` is now the
boot disk and does not need redoing.

```sh
qemu-system-ppc -M mac99,via=pmu -m 512 \
  -drive file=images/qemu/os9hd.img,format=raw,media=disk,if=ide,index=0 \
  -device rtl8139 \
  -g 1024x768x32 -display none -vnc 127.0.0.1:1 \
  -monitor unix:images/qemu/monitor.sock,server,nowait
```

## The loop that matters: no GUI at all

The whole cycle runs from the host without touching the guest's interface:

1. `make` — build the driver and tools.
2. `hdiutil attach -imagekey diskimage-class=CRawDiskImage images/qemu/os9hd.img`
   — **macOS still mounts HFS+ read/write**, and the restored volume is HFS+.
3. `python3 scripts/install-to-volume.py /Volumes/MacOS9Lives --startup os9lives-probe`
4. `hdiutil detach`, boot the VM.
5. The probe runs from **Startup Items**, writes its report, and calls
   `ShutDwnPower()`. The VM powers itself off after about 90 seconds.
6. Re-mount and read
   `System Folder/Startup Items/os9lives-probe.txt`.

Two details make this work:

- **`hfsutils` is useless for the boot volume.** It speaks HFS, not HFS+; on an
  HFS+ volume it sees only the wrapper's placeholder file
  (`Where_have_all_my_files_gone?`). macOS's own HFS+ support is what saves us.
  `hfsutils` is still the right tool for reading the *installer ISO*, which is
  plain HFS.
- **The probe shuts the machine down itself.** Killing QEMU instead risks losing
  the report to an unflushed HFS+ cache; `ShutDwnPower()` flushes volumes on the
  way down. It also removes the mouse from the loop entirely — see below for why
  that is worth a lot.

## GUI automation: works, but avoid depending on it

`images/qemu/` contains a VNC client (`vnc.py`), closed-loop cursor positioning
(`cursor.py`), a convenience wrapper (`act.py`) and screenshot helpers. They work,
and they were needed for the one-time install. But they fought two problems worth
recording:

**The guest mouse is relative ADB with nonlinear acceleration.** Absolute VNC
coordinates do not land where you ask. Measured gain from virtual to guest
pixels: about **1.15 at 640x480 but 1.42–1.54 at 1024x768**, varying with step
size on top of that. Worse, deltas below roughly 10px often produce *zero*
motion, so a naive correction loop stalls. `cursor.py` handles this by parking
the cursor in a corner (large negative deltas clamp at the screen edge, giving a
known origin), then measuring its true position by differencing the framebuffer
and iterating with an adaptive gain estimate.

It raises rather than returning its best effort. An earlier version silently
returned a stalled position, and `click()` duly pressed the wrong button — a much
worse failure than an exception.

**Menus cannot be driven, currently.** Opening a menu then calling `goto()` for
the item fails, because `goto()` starts with `park()`, and slamming the cursor to
a corner dismisses the open menu. Working around this needs a no-park variant
that references the menu-open frame. Not built, because Startup Items made it
unnecessary.

Other facts established the hard way:

- **Command is VNC keysym `Super_L` (0xffeb).** `Meta_L`, `Alt_L` and `Control_L`
  were each tested and do nothing.
- **Button presses must be held ~0.2s.** The ADB mouse is polled at about 60 Hz
  and a shorter press is never seen at all.
- **Cancel is the default button** in both Drive Setup's and ASR's destructive
  confirmation dialogs, so pressing Return cancels. Verified the hard way when an
  "Initialize" that appeared to succeed had written nothing — the host-side image
  was still entirely sparse zeros, which is how it was caught.
- **Read coordinates off the framebuffer, never off a screenshot by eye.** An
  early estimate of an icon's position was 22px out, which quietly produced
  clicks on empty desktop. `cursor.py` can dump a region as ASCII for exactly
  this purpose.

## Standing in for the AirPort card

QEMU has no BCM43xx model, and every PCI device in a stock `mac99` already has an
OS 9 driver (`mac-io`, `usb`, `QEMU,VGA`, `ethernet`/gmac), so there is nothing
uncontested to claim. Adding `-device rtl8139` gives an unclaimed device — OS 9
has no RTL8139 driver — whose node is named `rtl8139` with
`compatible = "pci10ec,8139"`.

Build the driver to claim it with:

```sh
make emu
```

which is `make MATCH='-DMATCH_NAME=\"\\x0cpci10ec,8139\" -DMATCH_NAME_LEN=12' all`.
Use it for anything aimed at QEMU. A plain `make all` builds the driver to claim
`pci14e4,4318`, which nothing in the emulator answers to, and the failure is
silent in a genuinely misleading way: the driver installs, appears in the
loader's list, claims its names, and simply never loads. That looked like an
Open Transport fault for one whole boot cycle before the match string turned out
to be the cause.

This validates everything except the Broadcom hardware itself: driver loading and
matching, `DriverStart`, PCI config-space reads via `ExpMgrConfigRead*`, BAR
resolution from `assigned-addresses` / `AAPL,address`, ring-buffer publication
through the Name Registry, and the reader draining it from a separate process.

What it cannot validate: anything that touches real BCM43xx registers, DMA, or
firmware. Those stay unknown until the Mac mini is available.

## Synthetic frames: the Open Transport path without a radio

The list above understates what the emulator can reach, and the gap mattered:
the handoff ring, the deferred task, `allocb`/`putnext`, the DLPI provider and
the transmit hook had all been written and none had executed. **None of them
depend on a BCM43xx card.** They depend on Open Transport, on the two code
fragments finding each other, and on the interrupt-level discipline docs/07
established — all of which QEMU can exercise, given frames.

`src/ndrv/synth.c` manufactures them. It stages into the same `BcmHandoff` the
real receive path uses and calls the same notify hook; there is no second path,
because the point is to drive the real one.

Two design points carry the value:

**It runs on a timer at secondary interrupt level.** `SetInterruptTimer` takes a
`SecondaryInterruptHandler2` — the same type, at the same level, as the real
bottom half. Staging frames from `DriverStart` at task time instead would hide
every level-related bug the design exists to avoid: `OTScheduleDriverDeferredTask`
would be called from a context where it did not need to be, the DV45
immediate-execution trap could not fire, and a stray `allocb` at interrupt level
would work fine. A test that cannot fail the way production fails is not testing
the thing that matters.

**The frames are broadcast ARP requests**, because ARP is the only cheap frame
that provokes a *reply*. A frame that is merely delivered leaves the transmit half
untested; an ARP request that comes back as `DL_UNITDATA_REQ` through our own
transmit hook proves the whole round trip in one observation — that OT adopted
this driver at all (still unproven), that the fragments found each other, that
the notify hook reached a deferred task, that `allocb`/`putnext` worked there,
that TCP/IP accepted the frame, and that it answered. Broadcast destination
deliberately: the frame needs no knowledge of our own MAC, which matters because
the SPROM decode fails on the emulator and the driver has no real address.

Compiled **only** under `EMU_SYNTH_FRAMES`, which only `make emu` sets. This is
not tidiness — a manufactured frame is indistinguishable from a received one to
the stack above, which is exactly what makes it useful and exactly why on a real
card it would be an invented packet presented to TCP/IP as though it came off the
air. `nm` on a real build finds zero synth symbols.

### Reading the result

Three numbers, in two fragments, and they answer different questions:

| Line | Means |
|---|---|
| `synth: ticks=N staged=N` | the timer fired and the frames were well-formed |
| `synth: ... delivered=N` | the OT fragment's deferred task **drained the ring** |
| `dlpi: rx delivered=N no-listener=N` | a bound client actually took them |

The middle one is the trap. `BcmHandoffRelease` advances the tail whether or not
anything upstream took the frame — it must, or a full upstream queue would wedge
the receive path — so `delivered` counts frames that reached the OT fragment and
nothing more. `staged > 0, delivered = 0` means the OT module never attached or
its deferred task never ran; `delivered = staged` with `dlpi: no-listener` high
means the chain works and nothing is bound to our SAP. Those are different faults
and both present as "the network does not work".

### It ran, and the whole chain works

**2026-08-07.** Excerpt from the run's transcript (the full log is not published).

```
synth: ARMED -- 300 ARP requests for 192.168.9.9 every 1000ms
synth: ethertype 88b5 (NOT ARP -- aimed at a bound SAP to prove delivery)
ot: GetOTInstallInfo -> flags=08002001 sqlvl=3
ot: InitStreamModule(portInfo=0x00000000)
handoff: attached at 0x006a9978 (mac unknown, link down)
ot: receive path ready -- deferred task 8729940, handoff 0x006a9978
ot: open(dev=0x0087be40 sflag=2)
dlpi: <- DL_INFO_REQ
dlpi: -> DL_INFO_ACK state=0 sap=0 mac=02:4f:39:4c:47:01
dlpi: <- DL_BIND_REQ sap=34997 service_mode=2
dlpi: -> DL_BIND_ACK sap=34997
handoff: detached -- staged=39 delivered=39 dropped=7
dlpi: rx delivered=39 no-listener=0 runt=0
ot: deferred runs=25 schedule-failed=0 at-interrupt=0 notify-at-task=1
```

and in the probe, a userland Open Transport client:

```
RECEIVED 28 bytes sap=0x88b5 from 02:4f:39:53:59:4e
  payload 00 01 08 00 06 04 00 01
received 39 frames while holding open
```

Everything in that transcript was unproven before it ran:

- **Open Transport adopts this driver.** `GetOTInstallInfo` is called, the module
  loads, `wlOpen` runs. This had been the largest open question since milestone 4.
- **The two fragments find each other.** The driver published the handoff at
  `0x006a9978`; the OT module attached to that same address.
- **`OTCreateDeferredTask` works**, returning a non-zero cookie — the headers'
  "Non-Carbon CFM: not available" was wrong, as docs/07 §5 argued from `nm`.
- **The DLPI control plane round-trips**: `DL_INFO_REQ`→`ACK`, `DL_BIND_REQ`→`ACK`.
- **The full receive chain delivers.** 39 frames, staged at secondary interrupt
  level, drained by a deferred task, `allocb`'d into a `DL_UNITDATA_IND` plus
  `M_DATA`, `putnext`'d, routed by SAP, and received intact by a client. The
  payload is exactly what `synthframe.c` writes, the source MAC is the imaginary
  peer's, and 28 bytes is the SDU with the 14-byte Ethernet header stripped —
  which is what DLPI is supposed to hand up.
- **`dropped=7`** is correct: the ring filled before the OT module attached.
- **`deferred runs=25` for 39 frames** — batching works; one task drains several.

**`at-interrupt=0` settles DV45.** docs/07 §6 chose to measure the
immediate-execution trap rather than defend against it. Across 25 runs the
deferred task never once executed at interrupt level, so OT's own scheduler
genuinely defers and the `SetInterruptMask(7)` workaround is not needed here.
That was a real risk taken deliberately, and it came out clean.

`notify-at-task=1` is a small surprise worth recording: one of the notify calls
saw `OTIsAtInterruptLevel()` return false even though it came from a
`SecondaryInterruptHandler2`. Harmless — scheduling a deferred task from task
level is legal — but it means OT's idea of "interrupt level" and the Driver
Services' do not coincide exactly. Not chased.

### Both directions, with no radio and no TCP/IP configuration

**2026-08-20.** (The run's transcript is not published.)

The receive run above left the transmit half untested (`tx sent=0`), and the
plan was to reach it by configuring the guest's TCP/IP so an ARP request would
provoke a reply. That turned out to be unnecessary. **A bound endpoint can
simply send.** `OTSndUData` needs no IP address, no configuration and no radio,
and it exercises the same downward path an ARP reply would -- with far less
setup and one fewer thing able to go wrong.

Built with `make emu SYNTH='-DEMU_SYNTH_LOOPBACK'`, the probe sends four frames
and gets all four back:

```
OTSndUData(64 bytes) -> 0
sent 4 of 4 frames downward
RECEIVED 64 bytes sap=0x88b5 from 02:4f:39:4c:47:01
  payload a0 a1 a2 a3 a4 a5 a6 a7
received 4 frames while holding open
```

```
handoff: detached -- staged=4 delivered=4 dropped=0
dlpi: rx delivered=4 no-listener=0 runt=0
dlpi: tx sent=4 refused=0
ot: deferred runs=4 schedule-failed=0 at-interrupt=0 notify-at-task=4
```

The full path, both fragment crossings, in one observation:

```
OTSndUData -> DlpiWritePut -> DL_UNITDATA_REQ -> sendFrame
  -> handoff.transmit -> HandoffTransmit          [into the driver fragment]
  -> SynthLoopback -> BcmHandoffStage -> notify
  -> OTScheduleDriverDeferredTask                 [back into the OT fragment]
  -> deferred task -> BcmHandoffPeek
  -> DlpiDeliverFrame -> allocb + putnext -> OTRcvUData
```

Two details confirm it is the real path rather than a shortcut. The payload
returns byte-for-byte (`a0 a1 a2...` is what the probe wrote), and the source
address on the received frame is **our own** `02:4f:39:4c:47:01` -- because
`sendFrame` overwrites the source with `OurMacAddr()` on the way down, exactly
as it will when the frames are going to a real radio.

`tx sent=4 refused=0` is the counter that had never been non-zero.

**The two synthetic modes are mutually exclusive, and that is a correctness
requirement rather than a convenience.** The handoff ring is single-producer,
which is the whole reason it needs no lock. The timer produces at secondary
interrupt level; the loopback produces at STREAMS write level. Both at once
would be two writers to `head` at two different levels -- the exact race the
design exists to avoid, and one that would corrupt frames rather than crash. So
`EMU_SYNTH_LOOPBACK` suppresses the timer and says so in the log.

`notify-at-task=4` -- all four, here -- is consistent with the mode: in loopback
the producer runs at STREAMS write level, not interrupt level, so
`OTIsAtInterruptLevel()` returning false is correct rather than surprising. It
also explains the stray `notify-at-task=1` from the timer run less well, which
is still unexplained and still not chased.

### One prerequisite that is not built

`kSynthTargetIp` must be the address the guest is configured to own **on our
interface**, or TCP/IP correctly ignores the request and a configuration mismatch
reads as a delivery failure. That means the guest's TCP/IP control panel has to
select our port and hold a static address — one-time GUI work, in the same
category as the disk install, and **not yet done**. Override without editing
code:

```sh
make emu SYNTH='-DkSynthTargetIp=0xC0A80909 -DkSynthSenderIp=0xC0A80901'
```

Until that configuration exists, the receive half is still fully observable
(staged/drained/no-listener); only the ARP *reply* needs it.

## The UDP log channel

The file-based loop at the top of this document costs a full shutdown per
iteration, and the harness rule that the image is **never mounted while the VM
is running** makes that unavoidable. The UDP channel eliminates the shutdown:
the relay streams log lines to the host in real time.

### Pieces

| Piece | File | Status |
|---|---|---|
| Ring buffer in driver BSS | `src/ndrv/log.c` | tested, runs in emulator |
| Ring reader | `src/common/ringread.c` | tested (29 assertions) |
| Relay (finds ring, forwards over OT/UDP) | `src/relay/relay.c` | compiles, **never executed** |
| Relay config (listener IP for QEMU) | `src/relay/relay.cfg` | `10.0.2.2 9009` |
| Host-side listener | `host/udp-log-listener.sh` | never run against a real sender |
| QEMU networking | `run-vm.sh` | `-netdev user` + `sungem` |

### QEMU networking

`run-vm.sh` now passes `-netdev user,id=dbgnet -device sungem,netdev=dbgnet`.
The `sungem` is Apple's built-in Ethernet controller — Mac OS 9 has a driver for
it. QEMU's user-mode networking (SLIRP) NATs the guest behind `10.0.2.x`:

```
  guest 10.0.2.15  ──UDP──►  gateway 10.0.2.2  ──NAT──►  host 127.0.0.1
```

The relay sends to `10.0.2.2:9009` (from `relay.cfg`); SLIRP forwards to the
host. The listener runs on the host at port 9009. No bridge, no tap, no root.

The `sungem` and the `rtl8139` are separate PCI devices on separate netdevs.
The `rtl8139` has no backend (it is a stand-in for the AirPort card); the
`sungem` has the SLIRP backend. OS 9 drives the sungem with its built-in
"Apple Built-In Ethernet" driver and ignores the rtl8139 (no driver), which is
exactly the split we want.

### Guest TCP/IP configuration (one-time, manual)

The guest needs TCP/IP configured on the Ethernet interface before the relay
can open a UDP endpoint. This is a one-time operation through the TCP/IP
control panel:

1. Apple Menu → Control Panels → TCP/IP
2. **Connect via:** Ethernet
3. **Configure:** Manually
4. **IP Address:** `10.0.2.15`
5. **Subnet mask:** `255.255.255.0`
6. **Router address:** `10.0.2.2`
7. Cmd-S to save, Cmd-W to close

The settings persist in `System Folder:Preferences:TCP/IP Preferences` and
survive reboots. This is the same prerequisite the ARP-reply path needs (see
"One prerequisite that is not built" above); configuring it unblocks both.

### Running the relay

**Host side** (start first):

```sh
./host/udp-log-listener.sh           # listens on udp/9009, timestamps + logs
```

**Guest side** (after TCP/IP is configured):

Double-click `os9lives-relay` in the `os9lives` folder on the hard drive. It
reads `relay.cfg` from the same folder, opens a UDP endpoint to `10.0.2.2:9009`,
finds the driver's log ring via the Name Registry, and starts streaming lines.
If it cannot find the ring (driver not loaded), it polls every 100ms and says so
every 5 seconds.

**Startup Item deployment** (optional, recommended):

```sh
python3 scripts/install-to-volume.py /Volumes/MacOS9Lives \
    --startup os9lives-relay
```

This copies the relay into `System Folder:Startup Items` so it launches
automatically at boot, before the Finder. The relay waits for the driver's ring
to appear, so launch order does not matter.

Note: the relay.cfg for Startup Item mode needs to be in the Startup Items
folder (the app's "current directory" on classic Mac OS is its own folder).
The install script copies it to `os9lives/` alongside the relay binary; for
the Startup Item copy, place a second `relay.cfg` in `System Folder:Startup
Items:` manually, or symlink — HFS+ supports aliases but not POSIX symlinks,
so a copy is simpler.

### For the Mac mini (real hardware)

Replace `relay.cfg` with the Void Linux box's IP:

```
192.168.1.5 9009
```

The mini's built-in 10/100 Ethernet is a separate subsystem from the AirPort
card, so it stays working while the wifi driver misbehaves. The relay uses
whichever Ethernet interface TCP/IP is configured on — the same control panel,
different IP.
