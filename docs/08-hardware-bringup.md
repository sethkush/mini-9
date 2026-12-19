# Hardware bring-up

```
this Mac ──ssh──> Linux box (192.168.1.x) ──harnessctl, UDP 9009──> Mac mini
```

The mini runs one application, `os9lives-harness`. You start it once. After that
everything goes over Ethernet: installing the driver, restarting, reading logs,
and replacing the harness itself.

## Once, at the mini

The short version, with the Linux box steps too, is
[09-at-the-mini.md](09-at-the-mini.md).

1. Install Mac OS 9 and set the TCP/IP control panel to Ethernet, using DHCP.
2. In the General Controls panel, turn off the warning about improper shutdown.
   Otherwise, after any crash, the Mac waits for a click before it starts the
   harness. (This also skips the automatic disk check after a crash.)
3. Put the harness on it. `scripts/make-harness-cd.sh` writes
   `build/os9lives-harness.iso`; burn it to a CD. A plain download or `scp` loses
   the resource fork, and the application will not launch without it.
4. Open the disc and double-click `os9lives-harness`.
5. Read the IP address off its window.

The harness then copies itself into Startup Items when told to `update`.

## Then, from the Linux box

`scripts/hw.sh` on this Mac does all of this through ssh and keeps every run in
`docs/reports/hw-DATE.log`: `setup`, then `h cards`, `push`, `h driver build`,
`h restart`, `h start chip`, and so on.

`harnessctl` is plain C. Copy `src/harness` and `src/bcm/sha1.[ch]` over with the
same layout and run `make -C src/harness host`. A macOS build will not run there.

| Command | What it does |
|---|---|
| `harnessctl IP cards` | PCI IDs of every card. Do this first; it needs no driver |
| `harnessctl IP update os9lives-harness.bin` | install the harness in Startup Items, restart |
| `harnessctl IP driver DIR` | install all three driver files from one build |
| `harnessctl IP install FILE.bin [FOLDER]` | install one file: `extensions` (default), `startup`, `system`, `macsbug` |
| `harnessctl IP remove NAME [FOLDER]` | delete a file from that folder |
| `harnessctl IP crash [trap\|access]` | crash the Mac on purpose, to check that crashes recover by themselves |
| `harnessctl IP gestalt SEL [BYTES]` | a Gestalt value, and the bytes it points at if in RAM: other extensions' state |
| `harnessctl IP wait [SECONDS]` | wait until the harness starts again, after a crash or a power cycle |
| `harnessctl IP fetch PATH [OUT]` | copy a file back, path from the disk's root, e.g. `StdLog` |
| `harnessctl IP start [STAGE]` | start the card, stage by stage; the log arrives as it is written |
| `harnessctl IP restart` | restart, and wait until it is really back |
| `harnessctl IP test` | check everything harmless; exit status 1 if any check fails |
| `harnessctl IP log all` | the driver's log since it loaded |
| `harnessctl IP connect SSID PASSPHRASE` | scan, join, wait for the link |

## The first session, in order

Everything below is already on the Linux box (`scripts/hw.sh push`). Each line
is `scripts/hw.sh h ...` unless it says otherwise.

1. `scripts/hw.sh setup`: finds the mini's address in the DHCP leases.
2. `update build/os9lives-harness.bin`: the copy on the install CD predates
   `gestalt`. Then `ping`, `cards`: the AirPort card must show as `14e4:4320` (a BCM4306 rev 3; see docs/10-mini-hardware.md).
   If it shows a different ID, stop: the driver will not match it.
3. `install build/MacsBug.bin system`, `install build/os9lives-macsbug.bin macsbug`,
   `restart`, then `crash`, then `wait`. If it comes back by itself, crashes are
   free from then on. If not, ask for the power button, then `remove MacsBug system`.
4. Sound: `install build/MiniSoundEnabler.bin extensions`, `restart`, then
   `gestalt MmAf 368 | scripts/sound-status.py` on the box (resident, amp
   monitor, wrapper, the equalizer captured). Ask for one listening check:
   speaker, headphones, the slider from top to bottom, and the same alert
   ten times at half volume (it must not get quieter each time). Then the
   plug: with sound playing, plug headphones in (the speaker should go quiet
   within about half a second) and pull them out (the speaker comes back);
   run the status line after each, it should say "headphones in", then
   "out". If anything is wrong: `remove "Mini Sound Enabler" extensions`.
5. `driver build` (the `make hwtest` build, with firmware), `restart`.
6. `start hwtest`, `start chip`, `start core`, `start frames`, one at a time,
   reading each log before the next. After a hang: ask for the power button,
   `wait`, `status`.
7. `scan`, then `connect SSID PASSPHRASE`.

## Starting the card

The driver does nothing to the card when Mac OS loads it. `start` runs the
stages in order, stopping at the first that fails: `hwtest` (the smoke test, only
in `make hwtest` builds), `chip`, `core` (firmware and radio), `frames` (DMA and
interrupts). `start core` stops after the core.

Before each stage the harness writes a flag file naming it. The driver calls
the harness back after every log line it writes during a stage, and the harness
appends the line to a file on disk, flushed at once, and sends it to
`harnessctl`. If the Mac hangs or crashes, press its power button. The next boot
is harmless, because nothing starts the card until asked, and `status` then says
`previous start: DIED during stage ...`, followed by the last lines saved.

Whether the lines also reach the Linux box *during* a stage is not settled. On
the emulator, nothing else runs while a stage is busy, so no timer and no
Ethernet transmit. Open Transport holds the lines until the stage returns. The
disk copy does not have this problem. `start` prints how early the first line
arrived, so the first run on the mini will show whether it behaves differently.

A stage that fails cannot be run again until the Mac restarts. For a driver that
starts the card at boot with no harness, build with `-DSTART_AT_BOOT`. This is
not done in any build yet.

## Crashes that look after themselves

`scripts/fetch-macsbug.sh` fetches Apple's MacsBug 6.6.3 (free, not
redistributable, never committed) and builds two files: MacsBug itself, and a
macro file (`src/macsbug/macros.r`) that makes every crash write Apple's
standard crash report to `StdLog` and then restart. Install both over the
cable, then restart:

    harnessctl IP install build/MacsBug.bin system
    harnessctl IP install build/os9lives-macsbug.bin macsbug

After that a crash costs nobody a trip: the Mac restarts, the harness comes
back, and `fetch` brings the report over. A hard freeze still needs the power
button. MacsBug 6.6.3 predates the mini; older MacsBugs hung on entry on
machines newer than themselves, so `harnessctl IP crash` is the first thing to
try on the mini. If it hangs, `remove MacsBug system` takes it out again.

Shown in QEMU: install over the cable, restart with no restart loop, a crash
on purpose, StdLog on the desktop, an automatic restart, the log fetched back.
QEMU shows a white screen while MacsBug works; give it a minute.

Always build from clean: object files do not track which flavour they were built
for, and an emulator driver must not go on the mini.

## What has and has not been shown

Shown in QEMU, with one packet in five lost: first launch from the CD, driver
install and removal, restart, self-update, log, scan timers, frames through Open
Transport in both directions, the crash flag, and log lines arriving while a
stage is still running.

Shown on the development machine only, against a fake chip: the radio code in
`src/bwn`, which is FreeBSD's (see its README), and the rest of chip setup. That
shows it runs to the end without tripping its own checks. It does not show that
the radio works.

Not shown anywhere: anything that touches the card. The firmware
(OpenFWWF, from `scripts/fetch-openfwwf.sh`) is packed and parses, but has not
been loaded into a chip. `make fwdriver` builds the driver with it; plain
`make all` has none, and then the card can be identified but not used.

QEMU cannot warm-restart OS 9. Its firmware hangs, with or without our driver, so
tests use `run-vm.sh --restartable`, which is a cold start each time. A true warm
restart will first be seen on the mini.

## Rules

- Never mount the disk image while the VM is running.
- Raw UDP, not file sharing, for the debug channel.
- The harness has no password. Keep the mini on its private cable.
- Firmware cut from Apple's or Broadcom's drivers is never committed.
