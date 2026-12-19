# The Mac mini G4 in hand: what its hardware actually is

Read on Dec 11 2026 from Adélie Linux 1.0-beta6 (kernel 6.6.58) booted on the
mini, over SSH from linuxbox. The raw collection (device tree, PCI config space,
USB/HID descriptors, SPROM, EDID, NVRAM, kernel log) is in `images/minihw/`
(not committed: it holds serial numbers). To collect again:
`scripts/linux/collect-hw.sh` (any user; root adds SPROM, config space, NVRAM)
and `scripts/linux/regdump.py` (root: I2C, and card registers if the kernel
allows it; see "Not yet read" below).

## Machine

| | |
|---|---|
| Model | PowerMac10,1 (Mac mini G4), NewWorld, `MacRISC3` |
| CPU | 7447A rev 1.2 (PVR 8003 0102), 1.42 GHz, AltiVec, 512 KB L2 |
| Timebase | 41.620997 MHz |
| RAM | 1 GB (one DDR module; SPD readable on I2C `uni-n 0` at 0x50) |
| PMU | firmware version 55, "server mode" on: **it powers back up after a power cut**, so a smart plug can power-cycle it |
| Disk | 512 GB M.2 SATA SSD on a PATA adapter, master on the ATA-6 bus at UDMA/100 (LBA48: 1,000,215,216 sectors) |
| Optical | MATSHITA CW-8123 CD-RW, slave on the same bus, UDMA/33 |

## The AirPort Extreme card is a BCM4306, not a BCM4318

- PCI `0001:00:12.0`, **14e4:4320 rev 03**, subsystem **106b:004e** (Apple
  AirPort Extreme). Device tree: `/pci@f2000000/pci80211@12`,
  `compatible = "pci106b,4e" "pci14e4,4320" "pciclass,028000"`.
- Backplane: chip **0x4306 rev 3**, package 0. Cores: 802.11 (0x812) rev 5,
  V90 modem (0x807) rev 2.
- PHY: **G-PHY rev 2**, analog 2. Radio: **0x2050 rev 2**, manufacturer 0x17F,
  version 0. (The BCM4318 has G-PHY rev 7 and radio 2050 rev 8; the bwn code
  this driver ports handles both, but rev 2 takes different branches, e.g. the
  `rf_rev <= 5` paths in `if_bwn_phy_g.c`.)
- BAR0: 8 KB at 0x80084000. IRQ 52.
- **OpenFWWF (5.2, "410.31754") works on this card**: b43 loaded it, scanned,
  and joined the home WPA2 network (channel 11, -60 dBm average, DHCP, 0%
  ping loss; software crypto, as OpenFWWF has none in hardware).
- But slowly, and the transmit side is why: from the mini 33 KB/s, to it
  55 KB/s (both measured to linuxbox, itself on wifi). Linux's rate control sat
  at 54 Mbit/s with 3,600 retries; pinning the rates at 24 Mbit/s or below
  gave 88 KB/s, still with about one retry per five frames. So rate control
  must not trust OpenFWWF's TX status blindly, and something else (firmware,
  radio tuning, or the room) costs the rest. A target for our driver to beat.
- MAC 00:11:24:xx:xx:xx (SPROM and the device tree's `local-mac-address`).
- SPROM revision 1, 128 bytes, CRC 0xA1 (valid): board rev 0x50, board flags
  0x000a (PA control, RSSI), PA0 b0/b1/b2 = 10bd fbed fe76, max power 0x3c
  (15 dBm), idle TSSI 0x3e, antenna gain unset. The words are in
  `test/test_sprom.c`, which checks the driver decodes them.
- The driver matched `pci14e4,4318` until this was found; it now matches
  `pci14e4,4320` (`src/ndrv/driverdesc.c`, `src/scanner/scanner.c`).

## Everything on the buses

```
0000:00:0b.0  UniNorth 2 AGP bridge                106b:0034
0000:00:10.0  Radeon 9200 (RV280)                  1002:5962 rev 01   OF: ATY,RockHopper2
0001:00:0b.0  UniNorth 2 PCI bridge                106b:0035
0001:00:12.0  BCM4306 AirPort Extreme              14e4:4320 rev 03
0001:00:17.0  KeyLargo/Intrepid mac-io             106b:003e
0001:00:18/19/1a.0  KeyLargo USB 1.1 OHCI ×3       106b:003f   (18, 19 disabled by firmware)
0001:00:1b.0/1  NEC USB 1.1 OHCI ×2                1033:0035 rev 43
0001:00:1b.2  NEC USB 2.0 EHCI                     1033:00e0 rev 04
0002:00:0b.0  UniNorth 2 internal PCI bridge       106b:0036
0002:00:0d.0  UniNorth/Intrepid ATA/100            106b:003b
0002:00:0e.0  UniNorth 2 FireWire (OHCI)           106b:0031 rev 81
0002:00:0f.0  UniNorth 2 GMAC (Sun GEM), PHY BCM5221   106b:0032 rev 80
```

The external USB ports are on the NEC controller (OS 9 drives it as OHCI, so
USB 1.1 speed). Bluetooth sits on a KeyLargo OHCI as 05ac:1000 (HID proxy).

## Sound

- `i2s-a` on mac-io, `sound` node: `AOAKeylargo`, **layout-id 58**, no codec
  with controls (Linux: `snd-aoa-codec-toonie`), one playback and one capture
  stream. Volume has to be done in software, as MiniSoundEnabler does.
- GPIOs (mac-io GPIO block at 0x50), all active-low:
  `0x67` headphone-detect (extint-gpio15, interrupt), `0x6F` headphone-mute,
  `0x70` amp-mute (the internal speaker).
- Checked by plugging headphones in and out under Linux, which switches the
  outputs itself. Register bits: 2 = output enable, 0 = output level, 1 =
  input level.

  | | 0x67 detect | 0x70 speaker | 0x6F headphones |
  |---|---|---|---|
  | headphones out | 0x82 (input 1) | 0x07 (on) | 0x04 (muted) |
  | headphones in  | 0x80 (input 0) | 0x04 (muted) | 0x07 (on) |

## Fan and temperatures

- One fan, `/via-pmu/pmu-pwm-fans/fan`: `micro-pwm-fan`, control-id 0, "MAIN
  ENCLOSURE". **The PMU drives it by PWM**; there is no fan controller chip.
- One sensor, a **MAX6642** at I2C address 0x48 on the PMU's bus (`pmu 1`;
  OF `temp-monitor@190`): local = "CPU BOTTOMSIDE", remote = "CPU ON DIE",
  polled every 5 s in Apple's setup. Read under Linux at rest: 42 °C local,
  38 °C remote.
- `/sep` (`aapl,sep-1`) ties the two together for Mac OS X's platform plugin.
  Nothing does that under OS 9, so the fan runs at whatever the PMU defaults to.
  Under Linux, where nothing commands it either, the fan ran **quiet** (at
  42/38 °C): the PMU's own default is fine. It was loud at some earlier point
  (OS 9 from the CD, Open Firmware, or heat; not yet pinned down), so
  something may be turning it up rather than nothing turning it down.
  Making it quieter means an extension that reads the MAX6642 and sends the PMU
  its PWM command (`PMgrOp`); the command itself is not yet known.

## Sleep

- Linux will not sleep this model: `/dev/pmu` answers CAN_SLEEP = 0, and only
  `s2idle` is offered. Its board table marks PowerMac10,1 "may sleep", not "can
  sleep", so the Linux path was never enabled for it. OS X sleeps it, so the
  reference is Apple's: in `images/refs/darwin/` (not committed),
  `AppleKeyLargo::turnOffIntrepidIO()` (the FCR0-FCR4 bits Intrepid sets and
  clears for sleep), `MacRISC2CPU.cpp` (CPU nap off, the PMU handshake, the
  wake sequence), `UniN.cpp` (Intrepid clock stop), and xnu 1228.15.4's
  `osfmk/ppc` for the processor's own sleep and wake. Linux's PowerMac code
  (`images/refs/linux/`: feature.c, sleep.S, via-pmu.c) does the same steps for
  the PowerBooks.
- Open Firmware platform functions the OS is meant to run:
  `platform-do-wor-enable/disable` (wake on ring, KeyLargo register 0x38
  bit 3), modem power and reset, `platform-do-clockspreading` on UniNorth's
  hw-clock; the USB controllers say `sleep-power-state = D3cold`.
- Register state while running (`images/minihw/power.txt`): UniNorth version
  0xd2 (Intrepid), clock control 0x07, register 0x20 = 0x000371df, 0x40 =
  0x5f980180; KeyLargo FCR0-FCR5 = 86001009 40348001 070083c0 40d60000
  00000000 34000000; GPIOs from 0x50, including 0x67 = 0x82, 0x6f = 0x04,
  0x70 = 0x07 (the audio lines). A sleep implementation has to put these back.
- Not published by Apple: the PMU driver and IOPlatformPluginFamily (which has
  the mini's thermal profile, i.e. the fan PWM command). Their binaries are in
  Mac OS X 10.4/10.5 for PowerPC, if we need to read them.
- To find where OS 9 goes wrong: trigger sleep under OS 9 with MacsBug's
  automatic logging (docs/08), then read the ROM's sleep path for this machine.

## Display

- Apple **Cinema HD** (EDID vendor 0610, product 9223), 1920×1200 at
  154.00 MHz preferred, EDID 1.3 plus one extension block. Its DDC answers on
  the Radeon's **`CRT2_DDC`** bus: the mini's DVI is wired to the second CRTC.
  The display's own USB hub is 05ac:9131, its HID 05ac:9223.

## Input devices seen (and why the boot keys fail)

| ID | What | Where |
|---|---|---|
| 3434:0311 | Keychron V1 keyboard (QMK) | NEC OHCI, direct |
| 046d:c52b | Logitech Unifying receiver; its mouse sends 12-bit X/Y with a report ID | display hub |
| 2a7a:6a08 | keyboard with media keys (no mouse interface) | display hub |
| 05ac:1000 | internal Bluetooth, HID proxy mode | KeyLargo OHCI |

**The mouse with no vertical movement under OS 9** is the mouse half of a
Gtech "Lenovo Eos wireless KM combo" dongle, **1a81:1021**, interface 1
(subclass 1 protocol 2, so it claims boot support). In report protocol it sends
8-byte reports: report ID 1, buttons, X as 16 bits, Y as 16 bits, wheel, pan.
Reading each axis as 8 bits takes Y from X's high byte, which is the symptom.
Asked for the boot protocol (SET_PROTOCOL 0 on interface 1) it obeys and sends
plain 4-byte reports: buttons, X, Y, wheel. So a small OS 9 USB driver matching
1a81:1021 that sets the boot protocol would fix it. Captures of both:
`images/minihw/badmouse-*.txt`.

Open Firmware's USB keyboard support is minimal; composite keyboards like a
QMK board, and anything behind the display's hub, are the usual reasons the
boot keys do nothing. HID report descriptors are in `images/minihw/root/hid/`.

## Open Firmware settings that matter

`boot-device` was `enet:bootp` after the Tiger installer's Startup Disk chose a
network disk; `boot-command=mac-boot`, `auto-boot?=true`, `input-device=keyboard`.
With nothing answering the netboot, the mini falls through to the CD after a
timeout. Netbooting it into OpenBSD's installer from linuxbox works (see
`scripts/linux/nfs2d.py` and the mini's lines in linuxbox's
`/etc/dnsmasq-ethshare.conf`, currently commented out).

## Seen from Mac OS X 10.4.11 (2026-12-13)

Collected with the OS X harness (system_profiler, ioreg, kextstat); the raw
files stay out of the repository (they carry serial numbers and addresses).

- **Boot ROM 4.8.9f1**, PowerMac10,1, 1 GB, 167 MHz bus, ATY,RV280.
- **Sound:** AppleOnboardAudio 2.5.6b5 drives layout 58 with its **"Toonie"**
  plugin over i2s-a: no codec control at all. The layout's only controls are
  Mute and Master, both in software. 16-bit and 24-bit stereo at 32, 44.1, 48,
  88.2 and 96 kHz. For the internal speaker it runs a software EQ (six
  filters) and a fixed gain of about 0.71 per channel, and it mutes the amp when
  the clock stops (`MuteAmpWhenClockInterrupted`, `UIMutesAmps`). An OS 9
  sound driver can do the same: I2S out, volume and EQ on the samples.
- **Fan:** no fan or thermal driver loads (no PlatformMonitor, IOHWSensor or
  AppleFan; only ApplePMU 2.3.4d1). On this model the PMU runs the fan on
  its own under OS X as well, so OS 9 is not missing a driver Tiger has.
- **AirPort:** AppleAirPort2 405.1, firmware 3.90.34.0.p18, card locale USA,
  country set to Canada. Tiger scans the same network our driver does.
- **Bluetooth:** CSR, HCI/LMP version 2, firmware 2.1538.

## Not yet read

- The card's registers with b43 running it (MMIO window, PHY and radio
  registers): this kernel has `IO_STRICT_DEVMEM`, which refuses mapping a
  region a driver holds. Booting Linux with `iomem=relaxed` (netboot it with
  that on the command line) would allow `regdump.py` to read them.
- The PMU's fan PWM command (in IOPlatformPluginFamily, unpublished).
- Mac OS X's I/O Registry (`ioreg -l`) on this machine, which would add the
  power tree and every driver's view; needs Tiger installed.
- The Radeon's video BIOS: its PCI ROM reads as an I/O error (Apple's cards
  keep their Open Firmware driver in the boot ROM instead).
