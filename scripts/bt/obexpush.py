#!/usr/bin/env python3
"""Send a file to a device by OBEX Object Push over RFCOMM, as a phone's
"send via Bluetooth" does. Usage: obexpush.py ADDR CHANNEL FILE [NAME] [PKT]
(PKT: the largest packet we send; default what the server allows)."""
import os, socket, struct, sys, time

addr, ch, path = sys.argv[1], int(sys.argv[2]), sys.argv[3]
name = sys.argv[4] if len(sys.argv) > 4 else os.path.basename(path)
data = open(path, "rb").read()

s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
s.settimeout(30)
s.connect((addr, ch))

def recv_packet():
    h = b""
    while len(h) < 3:
        h += s.recv(3 - len(h))
    n = struct.unpack(">H", h[1:3])[0]
    b = h
    while len(b) < n:
        b += s.recv(n - len(b))
    return b

def hdr_unicode(hi, text):
    v = text.encode("utf-16-be") + b"\0\0"
    return bytes([hi]) + struct.pack(">H", len(v) + 3) + v

s.sendall(bytes([0x80]) + struct.pack(">HBBH", 7, 0x10, 0, 0x2000))
r = recv_packet()
print(f"CONNECT -> {r[0]:02x}, their max {struct.unpack('>H', r[5:7])[0]}")
pmax = struct.unpack(">H", r[5:7])[0]
if len(sys.argv) > 5:
    pmax = min(pmax, int(sys.argv[5]))

t0 = time.time()
first = hdr_unicode(0x01, name) + bytes([0xC3]) + struct.pack(">I", len(data))
off = 0
while True:
    room = pmax - 3 - (len(first) if first else 0) - 3
    chunk = data[off:off + room]
    off += len(chunk)
    last = off >= len(data)
    body = bytes([0x49 if last else 0x48]) + struct.pack(">H", len(chunk) + 3) + chunk
    pkt = (first or b"") + body
    op = 0x82 if last else 0x02
    s.sendall(bytes([op]) + struct.pack(">H", len(pkt) + 3) + pkt)
    first = None
    r = recv_packet()
    if last:
        print(f"PUT final -> {r[0]:02x}")
        break
    if r[0] != 0x90:
        print(f"PUT -> {r[0]:02x} at {off}"); break
dt = time.time() - t0
print(f"{len(data)} bytes in {dt:.2f} s: {len(data) * 8 / dt / 1000:.0f} kbit/s")
s.sendall(bytes([0x81, 0, 3]))
r = recv_packet()
print(f"DISCONNECT -> {r[0]:02x}")
s.close()
