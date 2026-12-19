#!/usr/bin/env python3
"""A serial port device for the Mac to dial: an SDP server (no bluetoothd
needed) with a Serial Port record on RFCOMM channel CH, and a listener on that
channel that answers each line it gets with "echo: LINE". Run as root (PSM 1).
Usage: fakespp.py [SECS] [CH]
On the Mac: tick "Use for Bluetooth Serial" for this device in the Bluetooth
control panel, then open the Bluetooth Serial port (harness: serial SECS TEXT)."""
import socket, struct, sys, threading, time

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 120
ch = int(sys.argv[2]) if len(sys.argv) > 2 else 3

def record():
    def attr(i, v): return b"\x09" + struct.pack(">H", i) + v
    def seq(b): return bytes([0x35, len(b)]) + b
    def u16(u): return b"\x19" + struct.pack(">H", u)
    r = attr(0x0000, b"\x0a" + struct.pack(">I", 0x10000))
    r += attr(0x0001, seq(u16(0x1101)))
    r += attr(0x0004, seq(seq(u16(0x0100)) + seq(u16(0x0003) + bytes([0x08, ch]))))
    r += attr(0x0100, bytes([0x25, 11]) + b"linuxbox port")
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
                has = b"\x19\x11\x01" in q
                lists = bytes([0x35, len(record())]) + record() if has else b"\x35\x00"
                p = struct.pack(">H", len(lists)) + lists + b"\x00"
                c.send(bytes([0x07]) + tid + struct.pack(">H", len(p)) + p)
                print("SDP asked by", a[0], "- serial port" if has else "- nothing", flush=True)
        except OSError:
            pass
        c.close()

threading.Thread(target=sdp_server, daemon=True).start()
r = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
r.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
r.bind(("00:00:00:00:00:00", ch))
r.listen(1)
r.settimeout(secs)
print(f"serial port on RFCOMM channel {ch}, SDP on PSM 1", flush=True)
end = time.time() + secs
try:
    c, a = r.accept()
except socket.timeout:
    sys.exit("nobody called")
print("connected:", a[0], flush=True)
c.settimeout(1)
buf = b""
while time.time() < end:
    try:
        d = c.recv(1024)
    except socket.timeout:
        continue
    except OSError:
        break
    if not d:
        print("closed by the Mac", flush=True)
        break
    print("got", repr(d), flush=True)
    buf += d
    while b"\r" in buf:
        line, buf = buf.split(b"\r", 1)
        c.send(b"echo: " + line + b"\r")
