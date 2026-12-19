#!/usr/bin/env python3
"""A phone taking files: an SDP server (no bluetoothd needed) with an OBEX
Object Push record on RFCOMM channel CH, and an OBEX server on it that saves
each pushed file under /tmp/opp/ and prints its name, size and MD5. With
"refuse" it answers every PUT with Forbidden, to test the Mac's message.
Run as root (PSM 1). Usage: fakeopp.py [SECS] [CH] [refuse]
On the Mac: select the device in the Bluetooth control panel, File > Send File."""
import hashlib, os, socket, struct, sys, threading, time

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 300
ch = int(sys.argv[2]) if len(sys.argv) > 2 else 9
refuse = len(sys.argv) > 3 and sys.argv[3] == "refuse"
os.makedirs("/tmp/opp", exist_ok=True)

def record():
    def attr(i, v): return b"\x09" + struct.pack(">H", i) + v
    def seq(b): return bytes([0x35, len(b)]) + b
    def u16(u): return b"\x19" + struct.pack(">H", u)
    r = attr(0x0000, b"\x0a" + struct.pack(">I", 0x10003))
    r += attr(0x0001, seq(u16(0x1105)))
    r += attr(0x0004, seq(seq(u16(0x0100)) + seq(u16(0x0003) + bytes([0x08, ch])) + seq(u16(0x0008))))
    r += attr(0x0100, bytes([0x25, 10]) + b"OBEX Push ")
    r += attr(0x0303, seq(b"\x08\xff"))
    return seq(r)

def sdp_server():
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("00:00:00:00:00:00", 1))
    s.listen(2)
    while True:
        c, a = s.accept()
        try:
            while True:
                q = c.recv(1024)
                if not q:
                    break
                if len(q) < 5 or struct.unpack(">H", q[3:5])[0] != len(q) - 5:   # as BlueZ and phones: the length must be right
                    c.send(bytes([0x01]) + q[1:3] + b"\x00\x02\x00\x04"); print("SDP: request length wrong: Invalid PDU Size", flush=True); continue
                has = b"\x19\x11\x05" in q
                lists = bytes([0x35, len(record())]) + record() if has else b"\x35\x00"
                p = struct.pack(">H", len(lists)) + lists + b"\x00"
                c.send(bytes([0x07]) + q[1:3] + struct.pack(">H", len(p)) + p)
                print("SDP asked by", a[0], "- Object Push" if has else "- nothing", flush=True)
        except OSError:
            pass
        c.close()

def headers(b):
    out, i = {}, 0
    while i < len(b):
        hi = b[i]
        kind = hi >> 6
        if kind in (0, 1):
            n = struct.unpack(">H", b[i + 1:i + 3])[0]
            out.setdefault(hi, b"")
            out[hi] += b[i + 3:i + n]
            i += n
        elif kind == 2:
            out[hi] = b[i + 1:i + 2]; i += 2
        else:
            out[hi] = b[i + 1:i + 5]; i += 5
    return out

def recv_packet(c):
    h = b""
    while len(h) < 3:
        d = c.recv(3 - len(h))
        if not d:
            return None
        h += d
    n = struct.unpack(">H", h[1:3])[0]
    b = h
    while len(b) < n:
        d = c.recv(n - len(b))
        if not d:
            return None
        b += d
    return b

threading.Thread(target=sdp_server, daemon=True).start()
r = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
r.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
r.bind(("00:00:00:00:00:00", ch))
r.listen(1)
r.settimeout(secs)
print(f"Object Push on RFCOMM channel {ch}, SDP on PSM 1{' (refusing)' if refuse else ''}", flush=True)
end = time.time() + secs
while time.time() < end:
    try:
        c, a = r.accept()
    except socket.timeout:
        break
    print("connected:", a[0], flush=True)
    name, body, length, t0 = "", b"", None, time.time()
    while True:
        try:
            p = recv_packet(c)
        except OSError:
            p = None
        if p is None:
            print("closed", flush=True)
            break
        op = p[0]
        if op == 0x80:                                 # CONNECT
            print("CONNECT, their max", struct.unpack(">H", p[5:7])[0], flush=True)
            c.send(bytes([0xA0, 0, 7, 0x10, 0]) + struct.pack(">H", 0x2000))
        elif op in (0x02, 0x82):                       # PUT
            h = headers(p[3:])
            if 0x01 in h:
                name = h[0x01].decode("utf-16-be").rstrip("\0")
            if 0xC3 in h:
                length = struct.unpack(">I", h[0xC3])[0]
            body += h.get(0x48, b"") + h.get(0x49, b"")
            if refuse:
                c.send(bytes([0xC3, 0, 3])); print("refused", repr(name), flush=True); continue
            if op == 0x82:
                fn = os.path.join("/tmp/opp", os.path.basename(name) or "unnamed")
                open(fn, "wb").write(body)
                dt = time.time() - t0
                print("got %r: %d bytes (Length said %s) in %.2f s, %.0f kbit/s, md5 %s" %
                      (name, len(body), length, dt, len(body) * 8 / 1000 / max(dt, 1e-3), hashlib.md5(body).hexdigest()), flush=True)
                c.send(bytes([0xA0, 0, 3]))
                name, body, length = "", b"", None
            else:
                c.send(bytes([0x90, 0, 3]))
        elif op == 0x81:                               # DISCONNECT
            c.send(bytes([0xA0, 0, 3])); print("DISCONNECT", flush=True)
        elif op == 0xFF:                               # ABORT
            print("ABORT after %d bytes" % len(body), flush=True)
            c.send(bytes([0xA0, 0, 3])); name, body = "", b""
        else:
            c.send(bytes([0xD1, 0, 3]))
    c.close()
