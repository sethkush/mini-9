# 12 — WiFi in everyday use

The mini's TCP/IP runs over the AirPort Extreme card. This is how it fits
together, how to change it, and what went wrong on the way.

## At startup

1. `BCM43xxScanner` registers the card with Open Transport as an Ethernet-type
   port named **radio**. It shows up in the TCP/IP control panel's
   "Connect via" menu as AirPort.
2. **WiFi Autojoin** (`src/autojoin`, a background-only app in Extensions)
   starts at once and runs the driver's start stages: hwtest, chip, core,
   frames. It then loads `Preferences:os9lives-wifi.cfg`, sets the key and
   hands the driver the network's name (`kBcmCtlAutoJoin`). The driver scans,
   joins the strongest access point with that name, and scans again 3 s later
   if it is missing or the join fails (6 scans at most). Autojoin waits for
   the link and quits. Its log is `Preferences:os9lives-autojoin.log`. On the
   mini the link is up about 30 s after power-on.
3. When the link comes up, the OT module tells Open Transport
   (`OTChangePortState`), and TCP/IP asks the router for an address.

**Why the driver joins by itself.** TCP/IP opens the WiFi port at ~23 s, with
the link still down. Apple's **Setup Info Dispatcher** (a background app) then
makes a synchronous network call at ~27–30 s. That call holds the whole Mac
until DHCP answers or gives up, which takes about 20 s. Autojoin used to do
the scan → pick → join steps itself, so if the call came before the join
request, nothing could bring the link up, and every boot that lost the race
stalled until ~49 s. The driver's join runs from frames and timers at
interrupt level, so it carries on during the hold. The link comes up, DHCP
answers, and the hold lasts 2–4 s. Found with the driver log's startup watch:
for 90 s after loading, the driver logs the current application (low-memory
`CurApName`) whenever it changes, from an interrupt timer that keeps running
while the Mac is held. Driver log lines carry the seconds since startup.

**Boot-loop guard:** Autojoin writes `Preferences:os9lives-autojoin-running`
before starting the card and deletes it afterwards. If it finds the file at
launch, the last attempt crashed the Mac, so it skips that boot and deletes the
file. A fault costs one restart, never a loop.

## Saving a network

From linuxbox: `build/harnessctl IP save SSID -` with the passphrase on stdin.
The passphrase stays on linuxbox. Only the derived key (PMK) goes to the mini.

## TCP/IP's port, from the harness

- `tcpip` lists the Open Transport ports and TCP/IP's active configuration:
  port, module, method. It uses the Network Setup Library, which is loaded at
  run time and never linked.
- `tcpip set bcmwl bcmwl` moves TCP/IP to WiFi; `tcpip set enet0 gmac` moves it
  back to the built-in Ethernet.
- Any move away from enet0 is a **trial**. `Preferences:os9lives-tcpip-trial`
  holds the port to go back to, and the harness's next launch reverts to it
  before opening TCP/IP, unless `tcpip keep` confirmed the move. Add `boot` to
  the `set` command to let the trial survive exactly one restart.

With TCP/IP on WiFi, the harness is reached over **raw Ethernet** (EtherType
0x88B6) on the cable to linuxbox, which works whatever TCP/IP is doing:

    ssh user@linuxbox.local 'cd os9lives && sudo -n build/harnessctl eth:enp4s0f0 ping'

It is also faster than UDP ever was: about 7.8 MB/s for installs. UDP to the
WiFi address (192.168.1.88) works too.

## The crash that caused a restart loop

The first switch to WiFi crashed the Mac in `OTStrLength` the moment TCP/IP
plumbed onto the port. Each restart crashed again, because something at
startup (the harness, Time Synchronizer) opens TCP/IP.

The cause: `OpenTransportProtocol.h` wraps `module_info` in
`#pragma options align=power`. gcc ignores that pragma, so the struct kept the
header's surrounding `pack(2)`, and `mi_idname` ended up at offset 2. Open
Transport reads the name at offset 4. It took half the pointer plus two zero
bytes (R3 = B15E0000 in StdLog) and faulted. The OT module now declares its own
`module_info` with the natural layout and checks it with `_Static_assert`.
`module_info` is the only struct in the OT headers that sits in an
`align=power` block.

## Ping times

Pings between the mini and another WiFi device stall for 1–8 s. The driver's
latency trace (`trace`, then `log`) shows each frame crossing the mini in
about 1 ms; the requests arrive late, in bursts. Measured side by side
from the MacBook (60 pings each, 0.5 s apart, all at once):

| to | median | 90th pct | worst | over 1 s |
|---|---|---|---|---|
| router | 12 ms | 15 ms | 16 ms | 0 |
| mini (OS 9, this driver) | 605 ms | 2133 ms | 3646 ms | 21 |
| linuxbox (Linux) | 586 ms | 2106 ms | 3627 ms | 20 |

The mini behaves exactly like a Linux client: WiFi-to-WiFi traffic through
this router stalls for everyone, so it is not the driver. (Pings *from* linuxbox
are slow even to the router -- its own power saving -- so measure from the
MacBook.)
