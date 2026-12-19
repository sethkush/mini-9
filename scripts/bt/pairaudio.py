# linuxbox as new headphones waiting to be paired: discoverable with the audio
# device class, legacy PIN 0000, and an A2DP sink (fakesink.py) listening.
# usage (root): pairaudio.py [SECONDS]
import ctypes, os, select, socket, struct, subprocess, sys, time
T = int(sys.argv[1]) if len(sys.argv) > 1 else 90
def mgmt(*a): subprocess.run(["btmgmt"] + list(a), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
mgmt("power", "off"); mgmt("ssp", "off"); mgmt("bondable", "on"); mgmt("connectable", "on")
mgmt("class", "4", "24"); mgmt("name", "linuxbox headphones"); mgmt("power", "on"); mgmt("discov", "yes")
sink = subprocess.Popen([sys.executable, os.path.dirname(os.path.abspath(__file__)) + "/fakesink.py", str(T)],
                        stdout=open("/tmp/sink.log", "w"), stderr=subprocess.STDOUT)
libc = ctypes.CDLL(None, use_errno=True)
fd = libc.socket(31, socket.SOCK_RAW | socket.SOCK_CLOEXEC, 1)
a = struct.pack("<HHH", 31, 0xFFFF, 3)
if libc.bind(fd, a, len(a)) < 0: sys.exit("mgmt bind failed")
print("waiting to be paired (discoverable as 'linuxbox headphones')", flush=True)
end = time.time() + T
while time.time() < end and sink.poll() is None:
    r, _, _ = select.select([fd], [], [], 1)
    if fd in r:
        ev = os.read(fd, 300)
        code, idx, ln = struct.unpack("<HHH", ev[:6])
        if code == 0x000E:                          # PIN Code Request
            addr = ev[6:13]
            os.write(fd, struct.pack("<HHH", 0x0016, idx, 24) + addr + bytes([4]) + b"0000" + bytes(12))
            print("PIN asked by", ":".join("%02X" % b for b in reversed(addr[:6])), "- gave 0000", flush=True)
        elif code == 0x0009: print("new link key stored", flush=True)
        elif code == 0x0011: print("authentication failed", flush=True)
mgmt("discov", "no"); mgmt("ssp", "on")
print(open("/tmp/sink.log").read())
