"""Make linuxbox's controller behave as other chips do on a live link to the
Mac (an ACL connection must be up: run a fake alongside). Raw HCI on hci0;
every command's status and the events that follow are printed.

usage (root): linkstress.py ACTION [...]
  role master|slave     ask to switch roles (headphones often want master)
  pkt single|multi|dm1  limit packet types: single-slot DM1/DH1 only (as a
                        chip juggling several links), all again, or DM1
                        only (the slowest, most robust)
  sniff [MS]            ask for sniff mode, interval MS (default 22.5)
  active                leave sniff
  encrypt off|on        turn encryption off / on (1.2-era chips around a
                        role switch)
  vanish SECS           the radio goes silent for SECS (adapter powered
                        off without disconnecting: out of range), then
                        back; the Mac finds out by supervision timeout
  disconnect [REASON]   end the link (0x13 user ended, 0x15 power off)
  info                  the link's handle, role, mode
Options: --mac ADDR (default the mini)"""
import fcntl, os, select, socket, struct, subprocess, sys, time

args = sys.argv[1:]
MAC = __import__("os").environ["MINI_BDADDR"]
if "--mac" in args: i = args.index("--mac"); MAC = args[i + 1]; del args[i:i + 2]
if not args: sys.exit(__doc__)
T0 = time.time()
def log(*a): print("%6.2f" % (time.time() - T0), *a, flush=True)

SOL_HCI, HCI_FILTER = 0, 2
s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI)
s.bind((0,))
s.setsockopt(SOL_HCI, HCI_FILTER, struct.pack("<IIIH2x", 1 << 4, 0xFFFFFFFF, 0xFFFFFFFF, 0))   # all events

def conninfo():
    ba = bytes(int(x, 16) for x in reversed(MAC.split(":")))
    req = bytearray(ba + bytes([1]) + bytes(17))
    fcntl.ioctl(s.fileno(), 0x800448D5, req)                 # HCIGETCONNINFO
    handle, _, _, out, state, mode = struct.unpack("<H6sBBHI", bytes(req[8:24]))
    return handle, out, mode
try: H, OUT, MODE = conninfo()
except OSError: sys.exit("no link to %s: start a fake first" % MAC)
BA = bytes(int(x, 16) for x in reversed(MAC.split(":")))

EVENTS = {0x03: "connection complete", 0x05: "disconnection complete", 0x08: "encryption change",
          0x0E: "command complete", 0x0F: "command status", 0x12: "role change", 0x14: "mode change",
          0x1D: "packet type changed", 0x30: "encryption key refresh complete", 0x1B: "max slots change"}
def events(secs):
    end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([s], [], [], end - time.time())
        if not r: return
        p = s.recv(260)
        if p[0] != 4: continue
        ev, body = p[1], p[3:]
        name = EVENTS.get(ev, "event %02x" % ev)
        if ev == 0x0F: name += " status %02x for %04x" % (body[0], struct.unpack("<H", body[2:4])[0])
        elif ev == 0x0E: name += " %04x status %02x" % (struct.unpack("<H", body[1:3])[0], body[3] if len(body) > 3 else 0)
        elif ev == 0x12: name += " status %02x, linuxbox is now %s" % (body[0], "master" if body[7] == 0 else "slave")
        elif ev == 0x14: name += " status %02x, mode %s, interval %.1f ms" % (body[0], {0: "active", 1: "hold", 2: "sniff"}.get(body[3], body[3]), struct.unpack("<H", body[4:6])[0] * 0.625)
        elif ev == 0x08: name += " status %02x, encryption %s" % (body[0], "on" if body[3] else "off")
        elif ev == 0x1D: name += " status %02x, types %04x" % (body[0], struct.unpack("<H", body[3:5])[0])
        elif ev == 0x05: name += " status %02x, reason %02x" % (body[0], body[3])
        elif ev == 0x1B: name += ", max slots %d" % body[2]
        elif ev in (0x13, 0x0B, 0x07, 0x02): continue          # completed packets, remote features, names, inquiry
        log("  <-", name)

def cmd(ogf, ocf, params, what, wait=4):
    op = (ogf << 10) | ocf
    s.send(bytes([1]) + struct.pack("<HB", op, len(params)) + params)
    log("->", what)
    events(wait)

a = args[0]
if a == "info":
    log("handle %d, linuxbox %s, link mode %08x" % (H, "made the link" if OUT else "was called", MODE))
elif a == "role":
    cmd(2, 0x0B, BA + bytes([0 if args[1] == "master" else 1]), "switch role: linuxbox %s" % args[1], 6)
elif a == "pkt":
    t = {"single": 0x0008 | 0x0010, "dm1": 0x0008, "multi": 0x0008 | 0x0010 | 0x0400 | 0x0800 | 0x4000 | 0x8000}[args[1]]
    t |= 0x3306                                                   # EDR types: "may not be used" bits set
    cmd(1, 0x0F, struct.pack("<HH", H, t), "packet types %s (%04x)" % (args[1], t))
elif a == "sniff":
    slots = int(float(args[1] if len(args) > 1 else 22.5) / 0.625)
    cmd(2, 0x03, struct.pack("<HHHHH", H, slots, max(2, slots // 2), 2, 1), "sniff %.1f ms" % (slots * 0.625))
elif a == "active":
    cmd(2, 0x04, struct.pack("<H", H), "exit sniff")
elif a == "encrypt":
    cmd(1, 0x13, struct.pack("<HB", H, 1 if args[1] == "on" else 0), "encryption %s" % args[1], 6)
elif a == "vanish":
    secs = float(args[1])
    # HCI Reset straight to the controller: its links end with no LMP
    # detach, as when headphones go out of range (powering off through
    # Linux would disconnect politely first). Linux is resynced by a power
    # cycle afterwards; its link keys stay.
    s.send(bytes([1]) + struct.pack("<HB", (3 << 10) | 0x03, 0))
    log("controller reset: radio silent, nothing said to the Mac, for %.0f s" % secs)
    events(1)
    time.sleep(max(0, secs - 1))
    for c in (["power", "off"], ["power", "on"], ["ssp", "off"], ["connectable", "on"]):
        subprocess.run(["btmgmt"] + c, stdout=subprocess.DEVNULL)
    log("radio back (connectable)")
elif a == "disconnect":
    r = int(args[1], 0) if len(args) > 1 else 0x13
    cmd(1, 0x06, struct.pack("<HB", H, r), "disconnect, reason %02x" % r)
else:
    sys.exit(__doc__)
