#!/usr/bin/env python3
"""A headset for the Mac to call: an SDP server (no bluetoothd needed) with a
Hands-Free (or Headset) record on RFCOMM channel CH, the hands-free side of
the AT dialogue, and a voice (SCO) link that sends a 400 Hz tone as the
microphone and saves what the Mac sends to /tmp/hs-in.raw (16-bit LE mono,
8 kHz). Run as root (PSM 1).
With MAC (the Mac's address) it also calls the Mac first, as a headset does
when it is switched on: finds the Mac's audio gateway with SDP, connects,
sets up the call and stays connected (the Mac opens the voice link when it
has sound). Touch /tmp/hs-button to press the headset's button.
Usage: fakehs.py [SECS] [CH] [hfp|hsp] [MAC]"""
import math, os, socket, struct, sys, threading, time

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 120
ch = int(sys.argv[2]) if len(sys.argv) > 2 else 5
mode = sys.argv[3] if len(sys.argv) > 3 else "hfp"
dial = sys.argv[4] if len(sys.argv) > 4 else None
svc = 0x111E if mode == "hfp" else 0x1108

def record():
    def attr(i, v): return b"\x09" + struct.pack(">H", i) + v
    def seq(b): return bytes([0x35, len(b)]) + b
    def u16(u): return b"\x19" + struct.pack(">H", u)
    r = attr(0x0000, b"\x0a" + struct.pack(">I", 0x10000))
    r += attr(0x0001, seq(u16(svc) + u16(0x1203)))
    r += attr(0x0004, seq(seq(u16(0x0100)) + seq(u16(0x0003) + bytes([0x08, ch]))))
    r += attr(0x0009, seq(seq(u16(svc) + b"\x09" + struct.pack(">H", 0x0105 if mode == "hfp" else 0x0102))))
    r += attr(0x0100, bytes([0x25, 11]) + b"test headset")
    if mode == "hfp":
        r += attr(0x0311, b"\x09\x00\x00")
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
                tid = q[1:3]
                has = struct.pack(">BH", 0x19, svc) in q
                lists = bytes([0x35, len(record())]) + record() if has else b"\x35\x00"
                p = struct.pack(">H", len(lists)) + lists + b"\x00"
                c.send(bytes([0x07]) + tid + struct.pack(">H", len(p)) + p)
                print("SDP asked by", a[0], "- " + mode if has else "- nothing", flush=True)
        except OSError:
            pass
        c.close()

stats = {"in": 0, "out": 0, "peak": 0}

def voice():
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_SCO)
    s.bind("00:00:00:00:00:00")
    s.listen(1)
    while True:
        c, a = s.accept()
        print("voice link from", a, flush=True)
        out = open("/tmp/hs-in.raw", "wb")
        stop = []
        def tx():
            n, t0 = 0, time.time()
            while not stop:
                buf = b"".join(struct.pack("<h", int(8000 * math.sin(2 * math.pi * 400 * (n + i) / 8000))) for i in range(24))
                try:
                    c.send(buf)
                except OSError:
                    break
                n += 24
                stats["out"] += len(buf)
                d = t0 + n / 8000 - time.time()
                if d > 0:
                    time.sleep(d)
        threading.Thread(target=tx, daemon=True).start()
        while True:
            try:
                d = c.recv(256)
            except OSError:
                break
            if not d:
                break
            out.write(d)
            stats["in"] += len(d)
            for i in range(0, len(d) - 1, 2):
                stats["peak"] = max(stats["peak"], abs(struct.unpack_from("<h", d, i)[0]))
        stop.append(1)
        out.close()
        print("voice link closed", flush=True)

def report():
    while True:
        time.sleep(2)
        print("voice: in %d bytes, out %d bytes, peak in %d" % (stats["in"], stats["out"], stats["peak"]), flush=True)

threading.Thread(target=sdp_server, daemon=True).start()
threading.Thread(target=voice, daemon=True).start()
threading.Thread(target=report, daemon=True).start()
r = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
r.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
r.bind(("00:00:00:00:00:00", ch))
r.listen(1)
r.settimeout(secs)
print(f"{mode} headset on RFCOMM channel {ch}, SDP on PSM 1", flush=True)
end = time.time() + secs

def de(b, i):
    """One SDP data element at b[i]: (value, next index)."""
    t, sz = b[i] >> 3, b[i] & 7
    i += 1
    if sz < 5: n = 0 if t == 0 else (1 << sz)
    elif sz == 5: n = b[i]; i += 1
    elif sz == 6: n = struct.unpack(">H", b[i:i + 2])[0]; i += 2
    else: n = struct.unpack(">I", b[i:i + 4])[0]; i += 4
    v = b[i:i + n]
    if t in (6, 7):
        out, j = [], 0
        while j < n:
            x, j = de(v, j); out.append(x)
        return out, i + n
    if t in (1, 2, 3): return int.from_bytes(v, "big"), i + n
    return v, i + n

def gateway_channel(addr):
    """The RFCOMM channel of the Mac's Hands-Free (or Headset) audio gateway."""
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(10); s.connect((addr, 1))
    u = 0x111F if mode == "hfp" else 0x1112
    params = bytes([0x35, 3, 0x19]) + struct.pack(">H", u) + struct.pack(">H", 0xFFFF) + bytes([0x35, 5, 0x0A, 0, 0, 0xFF, 0xFF]) + b"\0"
    s.send(struct.pack(">BHH", 6, 1, len(params)) + params)
    r = s.recv(1024); s.close()
    if r[0] != 7: return None
    recs, _ = de(r, 7)
    for rec in recs:
        a = dict(zip(rec[0::2], rec[1::2]))
        for proto in a.get(0x0004, []):
            if proto and proto[0] == 0x0003 and len(proto) > 1: return proto[1]
    return None

def at(c, cmd):
    c.send(cmd.encode() + b"\r")
    got = b""
    while b"OK\r\n" not in got and b"ERROR" not in got:
        try:
            d = c.recv(256)
        except (socket.timeout, OSError):
            break
        if not d:
            break
        got += d
    print(cmd, "->", repr(got), flush=True)

calling = False
dialed = False
while time.time() < end:                 # one call after another
    if dial and not dialed:              # first, call the Mac
        dialed = calling = True
        gw = gateway_channel(dial)
        print("the Mac's audio gateway: RFCOMM channel", gw, flush=True)
        if not gw: break
        c = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
        c.settimeout(10); c.connect((dial, gw)); a = (dial,)
    else:
        calling = False
        r.settimeout(max(1, end - time.time()))
        try:
            c, a = r.accept()
        except socket.timeout:
            break
    print("connected:", a[0], flush=True)
    c.settimeout(3)
    if mode == "hfp":
        for cmd in ("AT+BRSF=27", "AT+CIND=?", "AT+CIND?", "AT+CMER=3,0,0,1", "AT+CLIP=1", "AT+CMEE=1",
                    "AT+VGS=10", "AT+VGM=10"):
            at(c, cmd)
    elif not calling:
        at(c, "AT+CKPD=200")
    c.settimeout(1)
    while time.time() < end:
        if os.path.exists("/tmp/hs-button"):
            os.remove("/tmp/hs-button"); print("button pressed", flush=True)
            c.send(b"AT+CKPD=200\r")
        try:
            d = c.recv(256)
        except socket.timeout:
            continue
        except OSError:
            break
        if not d:
            print("closed by the Mac", flush=True)
            break
        print("got", repr(d), flush=True)
    c.close()
