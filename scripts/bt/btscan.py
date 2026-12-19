# What other devices see of the mini, from linuxbox: an inquiry (is it
# discoverable?), then a remote name request (its name, read as UTF-8) and
# whether it answers a page at all. usage (root): btscan.py [ADDR] [SECONDS]
import socket, struct, sys, time
MINI = (sys.argv[1] if len(sys.argv) > 1 else __import__("os").environ["MINI_BDADDR"]).upper()
SECS = int(sys.argv[2]) if len(sys.argv) > 2 else 10
s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI)
s.bind((0,))
s.setsockopt(0, 2, struct.pack("<IIIH2x", 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0))   # HCI_FILTER: all events
def cmd(op, p=b""): s.send(bytes([1]) + struct.pack("<HB", op, len(p)) + p)
def addr(b): return ":".join("%02X" % x for x in reversed(b))
le = bytes(int(x, 16) for x in reversed(MINI.split(":")))

cmd(0x0401, bytes([0x33, 0x8B, 0x9E, max(1, min(0x30, int(SECS / 1.28))), 0]))   # GIAC
found = set()
end = time.time() + SECS + 5
s.settimeout(1)
while time.time() < end:
    try: e = s.recv(300)
    except socket.timeout: continue
    if e[0] != 4: continue
    code, p = e[1], e[3:]
    if code in (0x02, 0x22, 0x2F):
        n = p[0] if code != 0x2F else 1
        for i in range(n): found.add(addr(p[1 + i * 6 if code != 0x2F else 1:][:6]))
    elif code == 0x01: break
print("discoverable:", "yes" if MINI in found else "no", "(%d devices answered the inquiry)" % len(found), flush=True)

cmd(0x0419, le + bytes([1, 0, 0, 0]))
end = time.time() + 15
while time.time() < end:
    try: e = s.recv(300)
    except socket.timeout: continue
    if e[0] != 4: continue
    code, p = e[1], e[3:]
    if code == 0x07 and p[1:7] == le:
        if p[0] == 0:
            raw = p[7:].split(b"\0")[0]
            print("name: %r (bytes %s)" % (raw.decode("utf-8", "replace"), raw.hex()))
        else:
            print("name: no answer (status %d: not connectable)" % p[0])
        break
    if code == 0x0F and p[0] and struct.unpack("<H", p[2:4])[0] == 0x0419:
        print("name request refused: status %d" % p[0]); break
else:
    print("name: no answer in 15 s")
