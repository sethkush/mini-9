# linuxbox as a new mouse waiting to be paired: discoverable, legacy PIN pairing
# (SSP off, PIN 0000 like a mouse), then takes the HID channels the mini opens
# and moves the pointer. usage (root): pairpeer.py [SECONDS]
import ctypes, os, select, socket, struct, subprocess, sys, time
T = int(sys.argv[1]) if len(sys.argv) > 1 else 120
def mgmt(*a): subprocess.run(["btmgmt"] + list(a), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
mgmt("power", "off"); mgmt("ssp", "off"); mgmt("bondable", "on"); mgmt("connectable", "on")
mgmt("class", "5", "128"); mgmt("name", "linuxbox mouse"); mgmt("power", "on"); mgmt("discov", "yes")
libc = ctypes.CDLL(None, use_errno=True)
fd = libc.socket(31, socket.SOCK_RAW | socket.SOCK_CLOEXEC, 1)
a = struct.pack("<HHH", 31, 0xFFFF, 3)
if libc.bind(fd, a, len(a)) < 0: sys.exit("mgmt bind failed")
def l2srv(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.bind(("00:00:00:00:00:00", psm)); s.listen(1); return s
ctl, intr = l2srv(0x11), l2srv(0x13)
chans = {}
print("waiting to be paired (discoverable as 'linuxbox mouse')", flush=True)
end = time.time() + T
while time.time() < end:
    r, _, _ = select.select([fd, ctl, intr], [], [], 1)
    if fd in r:
        ev = os.read(fd, 300)
        code, idx, ln = struct.unpack("<HHH", ev[:6])
        if code == 0x000E:                          # PIN Code Request
            addr = ev[6:13]
            os.write(fd, struct.pack("<HHH", 0x0016, idx, 24) + addr + bytes([4]) + b"0000" + bytes(12))
            print("PIN asked by", ":".join("%02X" % b for b in reversed(addr[:6])), "- gave 0000", flush=True)
        elif code == 0x0009: print("new link key stored", flush=True)
        elif code == 0x0011: print("authentication failed", flush=True)
    for s, n in ((ctl, "control"), (intr, "interrupt")):
        if s in r:
            c, peer = s.accept(); chans[n] = c; print(n, "channel from", peer[0], flush=True)
    if len(chans) == 2:
        time.sleep(1.5)
        for _ in range(10): chans["interrupt"].send(bytes([0xA1, 2, 0, 0, 8])); time.sleep(0.05)
        for _ in range(10): chans["interrupt"].send(bytes([0xA1, 2, 0, 0, 0xF8])); time.sleep(0.05)
        print("moved the pointer down and back", flush=True)
        time.sleep(2); break
mgmt("discov", "no"); mgmt("ssp", "on")
