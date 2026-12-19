#!/usr/bin/env python3
"""Ask a device's SDP server which RFCOMM channel serves a UUID (raw L2CAP,
no BlueZ tools needed). Usage: sdpq.py ADDR [UUID16 ...] (default 1101 1105)."""
import socket, struct, sys

addr = sys.argv[1] if len(sys.argv) > 1 else __import__("os").environ["MINI_BDADDR"]
uuids = [int(u, 16) for u in sys.argv[2:]] or [0x1101, 0x1105]

def de(b, i):
    """Decode one data element at b[i]: (value, next index)."""
    t, s = b[i] >> 3, b[i] & 7
    i += 1
    if s < 5:
        n = 0 if (t == 0) else (1 << s)
    elif s == 5:
        n = b[i]; i += 1
    elif s == 6:
        n = struct.unpack(">H", b[i:i + 2])[0]; i += 2
    else:
        n = struct.unpack(">I", b[i:i + 4])[0]; i += 4
    v = b[i:i + n]
    if t in (6, 7):
        out, j = [], 0
        while j < n:
            x, j2 = de(v, j); out.append(x); j = j2
        return out, i + n
    if t in (1, 2, 3):
        return ("uuid" if t == 3 else "int", int.from_bytes(v, "big")), i + n
    if t == 4:
        return v.decode("latin-1"), i + n
    return v, i + n

s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
s.settimeout(10)
s.connect((addr, 1))
tid = 1
for u in uuids:
    pattern = bytes([0x35, 3, 0x19]) + struct.pack(">H", u)
    attrs = bytes([0x35, 5, 0x0A, 0, 0, 0xFF, 0xFF])
    params = pattern + struct.pack(">H", 0xFFFF) + attrs + b"\0"
    s.send(struct.pack(">BHH", 6, tid, len(params)) + params)
    r = s.recv(1024)
    tid += 1
    if r[0] != 7:
        print(f"{u:04x}: error pdu {r.hex()}"); continue
    lists, _ = de(r, 7)
    print(f"{u:04x}: {len(lists)} record(s)")
    for rec in lists:
        for k in range(0, len(rec), 2):
            print(f"   {rec[k][1]:04x} = {rec[k + 1]}")
