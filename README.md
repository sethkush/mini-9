# mini-9

Drivers and system extensions that make Mac OS 9.2.2 a complete operating
system on the Mac mini G4.

Mac OS 9 was never released for the Mac mini. The MacOS9Lives community made
9.2.2 boot on it, but with no AirPort Extreme driver, no Bluetooth, and with
sleep, NVRAM and some USB mice not working. This project fills those gaps:

- **WiFi**: an Open Transport driver for the AirPort Extreme card, with Apple's
  own AirPort application and a Control Strip module driving it. WPA2, WPA and
  WEP; joins the saved network at startup.
- **Bluetooth**: a Bluetooth host for the built-in module.
  - Mice and keyboards (HID), connecting when they are switched on or clicked.
  - Bluetooth Audio (A2DP): headphones and speakers as a sound output.
  - Headsets (Hands-Free and Headset profiles): the microphone as a sound
    input and the earpiece as a sound output, under the headset's name.
  - PAN: TCP/IP over Bluetooth, through a network access point.
  - A serial port for OS 9 applications (RFCOMM): paired devices can call
    it, and it dials the device chosen in the control panel.
  - File Exchange (OBEX Object Push): files sent to the Mac land on the
    Desktop; File > Send File in the control panel sends one to the
    selected device, with progress and a Stop button.
  - A control panel and a Control Strip module for pairing and connecting.
- **Sound**: the built-in speaker and headphone output, with a volume that
  follows a decibel curve and ramps instead of clicking (Mini Sound Enabler,
  in `src/minisound`: a fork of
  [MiniSoundEnabler](https://github.com/VikSn0w/MiniSoundEnabler)). The
  startup chime follows OS 9's volume, and the volume and mute are kept
  across restarts.
- **Sleep and wake**: Special > Sleep and Energy Saver idle sleep, with wake by
  keyboard, power button, alarm, Wake-on-LAN, and a click or key on a paired
  Bluetooth mouse or keyboard.
- **NVRAM**: Startup Disk, PRAM and Open Firmware settings saved from OS 9 now
  stick.
- **USB mice**: fixes for mice OS 9 misreads, a right button that
  control-clicks, and a scroll wheel.
- **Apple Cinema HD Display**: a brightness slider in the Control Strip that
  follows the display's own touch buttons, and no more "Unnamed Device" alert.

Everything is written in C and built with the Retro68 cross-compiler. In the
source the project is still called os9lives, its working name.

## Supported hardware

- Mac mini G4 (A1103, PowerMac10,1).
- Its AirPort Extreme card: Broadcom BCM4306, PCI ID 14e4:4320. The driver
  claims only that device.
- Its built-in Bluetooth module: CSR, Bluetooth 1.2, USB 05ac:8204 in HCI mode
  (05ac:1000 in its HID proxy mode).
- Mac OS 9.2.2 as distributed by MacOS9Lives for the mini.
- Optional: the 23" Apple Cinema HD Display (aluminium, USB 05ac:9223) for
  brightness control.

Other Macs are not supported. The sleep fixes and the NVRAM fix check every
piece of code they patch and change nothing on a machine where it does not
match, but they were written for, and tested on, the mini only.

## Installing

The build writes MacBinary files (`build/*.bin`) that carry both forks and the
file type. Copy them to the Mac and decode them there (StuffIt Expander does
it), or, for the three WiFi driver files, use `scripts/install-to-volume.py`
from macOS with the OS 9 volume mounted. A copy that loses its resource fork
will not load. Install each group, then restart.

The names below are the Mac file names; the `build/` file is in brackets.

### WiFi

You need Apple's AirPort 2.x software for Mac OS 9 installed first (the
AirPort application, the "AirPort Driver" file, and the AirPort Control Strip
module): its application is the user interface, and its files supply the menu
text and icons.

Extensions:

| File | What it is |
|---|---|
| `BCM43xx.ndrv` [BCM43xx.ndrv.bin] | the driver; build it with `make fwdriver` (see Building) |
| `BCM43xxOT` [BCM43xxOT.bin] | its Open Transport module |
| `BCM43xxScanner` [BCM43xxScanner.bin] | registers the card with Open Transport as the port "radio" |
| `os9lives AirPort Extreme` [WirelessAPI.bin] | replaces the WirelessAPI library inside Apple's AirPort Driver, so Apple's AirPort application drives this card |
| `WiFi Autojoin` [WiFi-Autojoin.bin] | joins the saved network at startup, then quits |

Move Apple's "AirPort Driver" to Extensions (Disabled). Keep it on disk, as
its resources are still read from there.

Control Strip Modules: `os9lives AirPort` [AirPortStrip.bin]. Move Apple's
AirPort Control Strip module to the disabled modules folder; its icons and
help text are read from there.

Then choose the network in the AirPort application or the strip. The network
you join is saved in the Preferences folder (`os9lives-wifi.cfg`), and WiFi
Autojoin joins it at each startup. In the TCP/IP control panel, choose AirPort
under "Connect via". See [docs/12-wifi-in-use.md](docs/12-wifi-in-use.md).

### Bluetooth

| File | Folder | What it is |
|---|---|---|
| `os9lives Bluetooth` [os9lives-Bluetooth.bin] | Extensions | the Bluetooth host: HID, audio, headsets, PAN, serial and File Exchange |
| `Bluetooth` [Bluetooth-Panel.bin] | Control Panels | paired devices, Pair New Device, name, Discoverable, On/Off |
| `Bluetooth` [BluetoothStrip.bin] | Control Strip Modules | paired devices and Connect Devices |
| `Bluetooth-PAN` [Bluetooth-PAN.bin] | Extensions | needed only for TCP/IP over Bluetooth |
| `Bluetooth Serial` [Bluetooth-Serial.bin] | Extensions | needed only for the serial port |

The control panel and the strip module have the same file name, so copy each
into its folder directly.

- Devices paired under Mac OS X on the same mini keep working: their keys are
  stored in the module. New devices are paired from the control panel or the
  strip.
- Bluetooth Audio appears as an output in the Sound control panel.
- Headsets: tick "Use for sound input" for the headset in the control panel.
  It then appears in the Sound control panel under its own name, as an input
  and an output. The headset is called when a sound plays or something
  records, and the call ends 10 s after. A headset that connects to the Mac
  itself (when switched on) stays connected; then sound starts at once and
  only the audio stops after 10 s. Unticking it removes both, and if the
  headset was the chosen output, Built-in is chosen again.
- PAN: choose the access point in the control panel ("Use for TCP/IP
  (Bluetooth)"), then choose Bluetooth under "Connect via" in TCP/IP. The
  connection is made when TCP/IP sends and dropped 10 s after TCP/IP leaves
  the port.
- Serial: the port is "Bluetooth Serial" (drivers `.BtIn`/`.BtOut`) in any
  application that lists serial ports.
- Received files go to the Desktop, with a notice.
- The host's log is "os9lives Bluetooth Log" in the Preferences folder.

### Sound

- Extensions: `Mini Sound Enabler` [Mini-Sound-Enabler.bin], built by
  `make minisound`. It switches on the output amplifiers OS 9's driver
  leaves off, switches between speaker and headphones, and does the volume
  in software (the mini has no hardware volume). See
  [src/minisound/README.md](src/minisound/README.md). It replaces any
  MiniSoundEnabler or MacMini Audio Fix already installed: remove those first.
- Extensions: `Startup Chime Volume` [Startup-Chime-Volume.bin]. It makes the
  startup chime follow OS 9's volume (mute means a silent chime) and restores
  the volume and mute at startup.

### Sleep and wake

The sleep fixes are part of the WiFi driver, `BCM43xx.ndrv`: they are applied
when the AirPort card is put to sleep, which is the first thing the Power
Manager does. So sleep needs the WiFi driver installed and the card present.
What they fix is listed at the top of
[src/ndrv/sleepfix.c](src/ndrv/sleepfix.c). Use Energy Saver from the mini's
OS 9 CD for idle sleep.

### NVRAM and startup disk

Extensions: `Mini NVRAM Fix` [Mini-NVRAM-Fix.bin]. The mini's boot flash is an
AMD part, and OS 9's NVRAM code only knows Sharp/Intel commands, so nothing
OS 9 saved reached the chip. The fix redirects the two flash routines to an
AMD version that can only write the two NVRAM banks. See
[docs/11-nvram.md](docs/11-nvram.md).

### USB mice

| File | Folder | What it is |
|---|---|---|
| `Mouse Fix` [Mouse-Fix.bin] | Extensions | asks known mis-read mice (now only the Gtech 1a81:1021 receiver) for the boot protocol, so the pointer moves in both directions |
| `os9lives USB Mouse` [USB-Mouse.bin] | Extensions | a driver for the Gtech receiver: right button = control-click, wheel counted |
| `os9lives Scroll Wheel` [Scroll-Wheel.bin] | Extensions | turns wheel notches from that driver into clicks on the front window's scroll arrows |

See [docs/research-usb-mouse.md](docs/research-usb-mouse.md).

### Cinema HD Display brightness

| File | Folder | What it is |
|---|---|---|
| `os9lives Cinema Display` [CinemaDisplay.bin] | Extensions | a driver for the display's USB monitor-control device: sets and reads brightness |
| `Brightness` [BrightnessStrip.bin] | Control Strip Modules | a sun whose rays show the level; click it for a slider, as Sound Volume does |

The display's touch buttons send nothing over USB, so the module asks the
display for its brightness every 1/3 s, and 20 times a second for 2 s after a
change. The level is saved and set again at startup.

## Building

You need macOS (or Linux) with:

- **Retro68**, built from source. See [docs/01-toolchain.md](docs/01-toolchain.md).
  On macOS: `brew install boost cmake gmp mpfr libmpc bison texinfo`, with
  Homebrew's `bison` ahead of Apple's on `PATH`.
- **Apple's Universal Interfaces 3.4**, which you supply. They are in MPW 3.5
  Golden Master and cannot be redistributed. Retro68's
  `install-universal-interfaces.sh` installs them.

```sh
cd toolchain && mkdir -p Retro68-build && cd Retro68-build
../Retro68/build-toolchain.bash          # Retro68 checked out in toolchain/Retro68
cd ../..

make test                                # host tests; needs only a C compiler

scripts/fetch-openfwwf.sh                # download and pack the WiFi firmware
make fwdriver                            # BCM43xx.ndrv with firmware, BCM43xxOT, BCM43xxScanner, tools
make wirelessapi autojoin airportstrip   # the rest of WiFi
make btd btpanel btstrip btpan btserial  # Bluetooth
make chimevol nvfix mousefix usbmouse cinemadisp brightstrip scrollwheel
```

Pass `RETRO68=/path/to/toolchain` if the toolchain is somewhere other than
`toolchain/Retro68-build/toolchain`. `make help` lists every target.

A plain `make` builds a driver without firmware: it loads and finds the card,
then reports that it has no firmware. The firmware is
[OpenFWWF](http://netweb.ing.unibs.it/~openfwwf/) 5.2, fetched from Fedora's
`b43-openfwwf` package with a fixed checksum; it is GPL-2.0 (see License).

## Known limits

- **WiFi**: 2.4 GHz 802.11b/g only, the card's own limit. Encryption is done in
  software because OpenFWWF has no hardware crypto. Open, WEP, WPA (TKIP) and
  WPA2-Personal (CCMP) networks work; WPA2-Enterprise, WPA3 and networks that
  require management frame protection do not. Apple's software base station
  is supported only with an Ethernet uplink, not a modem.
- **WiFi wake**: if the card fails to come back after sleep three times,
  WiFi stays off until a restart.
- **Bluetooth**: the module is Bluetooth 1.2, so pairing uses a PIN (no
  Secure Simple Pairing). Keyboards, phones and computers get a six-digit PIN
  shown in Pair New Device, to type on the device; mice and headphones use
  0000. Headphones with a different fixed PIN cannot be paired. The radio link
  carries about 310 kbit/s, which Bluetooth Audio shares with the mouse and
  keyboard; the audio bitrate adjusts to fit. Bluetooth Audio has been tested
  against a Linux A2DP sink, not yet against real headphones. File Exchange
  sends at about 70 kbit/s, and has been tested against a Linux Object Push
  receiver, not yet a phone. Only paired devices can send files or use
  the serial port; others are refused with a note saying to pair them first.
- **Fan**: nothing controls the fan under OS 9; it runs at the PMU's default.

## How it was tested

- `make test`: host-native unit tests of the chip, 802.11, WPA, DHCP, OBEX
  and other logic, some under the address and undefined-behaviour sanitizers.
- `test/hwsim`: the WiFi station code against Linux's hostapd, and its base
  station against wpa_supplicant, over `mac80211_hwsim` radios.
- QEMU (`scripts/qemu/`): OS 9 in an emulator for everything that does not
  need the real hardware, with a stand-in network card and synthetic frames
  for the Open Transport path.
- A real Mac mini G4, driven from a Linux machine over Ethernet by a test
  harness application (`src/harness`, `harnessctl`). A USB Bluetooth adapter
  on the Linux machine played the mouse, keyboard, headphones, access point
  and file sender (`scripts/bt/`). The user-facing paths were then checked at
  the Mac itself.

The harness is a development tool and is **not authenticated**: anyone who
can reach it can install software on the Mac. Do not run it on a shared
network.

## Documentation

- [docs/01-toolchain.md](docs/01-toolchain.md): Retro68 and the Universal Interfaces
- [docs/03-driver-loading.md](docs/03-driver-loading.md): how OS 9 finds and loads a PCI driver
- [docs/05-ot-dlpi-driver.md](docs/05-ot-dlpi-driver.md): what an Open Transport network driver is
- [docs/06-bcm43xx.md](docs/06-bcm43xx.md): the Broadcom chip, and the firmware choice
- [docs/07-frame-handoff.md](docs/07-frame-handoff.md): moving frames from interrupt level to Open Transport
- [docs/10-mini-hardware.md](docs/10-mini-hardware.md): the mini's hardware as found
- [docs/11-nvram.md](docs/11-nvram.md): the NVRAM fix
- [docs/12-wifi-in-use.md](docs/12-wifi-in-use.md): WiFi at startup and in use
- [docs/research-bluetooth.md](docs/research-bluetooth.md), [docs/research-bt-proxy-pairing.md](docs/research-bt-proxy-pairing.md): the Bluetooth module
- [docs/research-sleep-fan.md](docs/research-sleep-fan.md): sleep on the mini
- [docs/airport-re/](docs/airport-re/): Apple's AirPort software interfaces
- [docs/02-debug-harness.md](docs/02-debug-harness.md), [docs/04-emulation-harness.md](docs/04-emulation-harness.md), [docs/08-hardware-bringup.md](docs/08-hardware-bringup.md): the test setup

## Credits

- [MacOS9Lives](https://macos9lives.com), for Mac OS 9.2.2 on the Mac mini.
- [MiniSoundEnabler](https://github.com/VikSn0w/MiniSoundEnabler) (Vittorio
  Picone), from Matouš Pikous's MacMiniAudioFix: the base of `src/minisound`.
- FreeBSD's `bwn` driver (Weongyo Jeong, Landon Fuller, The FreeBSD
  Foundation): the radio code in `src/bwn`.
- The bcm-v4 specifications at bcm-v4.sipsolutions.net and the Linux `b43`
  driver, for documenting the Broadcom chips.
- OpenFWWF (University of Brescia), the open firmware for the 802.11 core.
- [Retro68](https://github.com/autc04/Retro68), the cross-compiler.
- Elliot Nunn's [classicvirtio](https://github.com/elliotnunn/classicvirtio),
  for the NDRV build recipe and linker script.

Bluetooth is a registered trademark of Bluetooth SIG, Inc. Apple, Mac OS,
AirPort and Mac mini are trademarks of Apple Inc. This project is not
affiliated with either.

## License

- The project: [ISC](LICENSE), except where a file or directory says otherwise.
- `src/bwn`: BSD-2-Clause, as stated in each file. Its license requires a
  NO WARRANTY disclaimer with any binary of the driver.
- `src/ndrv/ndrv.lds`: MIT (classicvirtio).
- The WiFi firmware, OpenFWWF: GPL-2.0 ([LICENSES/GPL-2.0.txt](LICENSES/GPL-2.0.txt)).
  It is not in this repository and not covered by the ISC license.
  `make fwdriver` compiles it into `BCM43xx.ndrv`, so binary releases of that
  driver contain it; each such release has the firmware's exact source
  attached.
- Retro68's runtime library carries the GCC Runtime Library Exception, so it
  adds no conditions to the built files.
- `src/minisound`: GPL-3.0 ([src/minisound/LICENSE](src/minisound/LICENSE)),
  as a fork of MiniSoundEnabler. The ISC license does not apply to it, and
  its built extension is GPL-3.0 too.

See [NOTICE](NOTICE) for details.
