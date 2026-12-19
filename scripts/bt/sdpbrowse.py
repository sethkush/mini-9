"""Browse every SDP record the Mac offers, as BlueZ does after pairing
(service search attribute request for the public browse group, all
attributes), in parts of MAX bytes (default 64) to exercise continuation.
usage (root): sdpbrowse.py [MAX] [--mac ADDR]"""
import socket, struct, sys
args = sys.argv[1:]
MAC = __import__("os").environ["MINI_BDADDR"]
if "--mac" in args: i = args.index("--mac"); MAC = args[i + 1]; del args[i:i + 2]
MAX = int(args[0]) if args else 64
def de(b, i):
    t, sz = b[i] >> 3, b[i] & 7; i += 1
    if sz < 5: n = 0 if t == 0 else (1 << sz)
    elif sz == 5: n = b[i]; i += 1
    elif sz == 6: n = struct.unpack(">H", b[i:i + 2])[0]; i += 2
    else: n = struct.unpack(">I", b[i:i + 4])[0]; i += 4
    v = b[i:i + n]
    if t in (6, 7):
        out, j = [], 0
        while j < n: x, j = de(v, j); out.append(x)
        return out, i + n
    if t in (1, 2, 3): return int.from_bytes(v, "big"), i + n
    if t == 4: return v.decode("utf-8", "replace"), i + n
    return v, i + n
s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
s.settimeout(10); s.connect((MAC, 1))
data, cont, parts, tid = b"", b"\0", 0, 1
while True:
    params = bytes([0x35, 3, 0x19, 0x10, 0x02]) + struct.pack(">H", MAX) + bytes([0x35, 5, 0x0A, 0, 0, 0xFF, 0xFF]) + cont
    s.send(struct.pack(">BHH", 6, tid, len(params)) + params); tid += 1
    r = s.recv(1024)
    if r[0] != 7: sys.exit("error response %s" % r.hex())
    n = struct.unpack(">H", r[5:7])[0]
    if n > MAX: print("PROBLEM: part of %d bytes, asked at most %d" % (n, MAX))
    data += r[7:7 + n]; cont = r[7 + n:]; parts += 1
    if cont[0] == 0: break
    if parts > 50: sys.exit("too many parts")
recs, end = de(data, 0)
print("%d bytes in %d parts, %d records%s" % (len(data), parts, len(recs), "" if end == len(data) else " (TRAILING BYTES)"))
for rec in recs:
    a = dict(zip(rec[0::2], rec[1::2]))
    print("  %08x %-18s classes %s" % (a.get(0, 0), a.get(0x100, "?"), ",".join("%04x" % c for c in a.get(1, []))))
