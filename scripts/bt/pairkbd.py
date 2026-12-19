# The Linux machine as a new keyboard waiting to be paired with a typed PIN, like a real
# Bluetooth keyboard paired for the first time: discoverable with the
# keyboard class, legacy PIN pairing (SSP off). When the Mac asks, it
# "types" the PIN found in /tmp/kbdpin (written by whoever reads it off the
# Mac: btstate.sh shows it), waiting up to 25 s for that file, as a person
# would take time to type. Then it takes the HID channels and types a line.
# usage (root): pairkbd.py [SECONDS]
import ctypes, os, select, socket, struct, subprocess, sys, time
T = int(sys.argv[1]) if len(sys.argv) > 1 else 120
PINFILE = "/tmp/kbdpin"
def mgmt(*a): subprocess.run(["btmgmt"] + list(a), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
try: os.unlink(PINFILE)
except FileNotFoundError: pass
mgmt("power", "off"); mgmt("ssp", "off"); mgmt("bondable", "on"); mgmt("connectable", "on")
mgmt("class", "5", "64"); mgmt("name", "test keyboard"); mgmt("power", "on"); mgmt("discov", "yes")
libc = ctypes.CDLL(None, use_errno=True)
fd = libc.socket(31, socket.SOCK_RAW | socket.SOCK_CLOEXEC, 1)
a = struct.pack("<HHH", 31, 0xFFFF, 3)
if libc.bind(fd, a, len(a)) < 0: sys.exit("mgmt bind failed")
def l2srv(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.bind(("00:00:00:00:00:00", psm)); s.listen(1); return s
ctl, intr = l2srv(0x11), l2srv(0x13)
chans = {}
print("waiting to be paired (discoverable as 'test keyboard')", flush=True)
end = time.time() + T
while time.time() < end:
    r, _, _ = select.select([fd, ctl, intr], [], [], 1)
    if fd in r:
        ev = os.read(fd, 300)
        code, idx, ln = struct.unpack("<HHH", ev[:6])
        if code == 0x000E:                          # PIN Code Request: the person types it
            addr = ev[6:13]
            print("PIN asked by", ":".join("%02X" % b for b in reversed(addr[:6])), "- waiting for", PINFILE, flush=True)
            t0 = time.time()
            while not os.path.exists(PINFILE) and time.time() - t0 < 25: time.sleep(0.2)
            pin = open(PINFILE).read().strip().encode() if os.path.exists(PINFILE) else b"0000"
            os.write(fd, struct.pack("<HHH", 0x0016, idx, 24) + addr + bytes([len(pin)]) + pin.ljust(16, b"\0"))
            print("typed a %d-digit PIN after %.1f s" % (len(pin), time.time() - t0), flush=True)
        elif code == 0x0009: print("new link key stored", flush=True)
        elif code == 0x0011: print("authentication failed", flush=True)
    for s, n in ((ctl, "control"), (intr, "interrupt")):
        if s in r:
            c, peer = s.accept(); chans[n] = c; print(n, "channel from", peer[0], flush=True)
    if len(chans) == 2:
        time.sleep(1.5)
        for ch in "paired ok\n":
            k = 4 + ord(ch) - ord("a") if ch.isalpha() else 0x2C if ch == " " else 0x28
            chans["interrupt"].send(bytes([0xA1, 1, 0, 0, k, 0, 0, 0, 0, 0])); time.sleep(0.03)
            chans["interrupt"].send(bytes([0xA1, 1, 0, 0, 0, 0, 0, 0, 0, 0])); time.sleep(0.03)
        print("typed 'paired ok'", flush=True)
        time.sleep(2); break
mgmt("discov", "no"); mgmt("ssp", "on")
