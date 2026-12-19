#!/usr/bin/env python3
"""Connect to a device's serial port service over RFCOMM, send TEXT, print
whatever comes back for SECS seconds. Usage: rfser.py ADDR CHANNEL TEXT [SECS]"""
import socket, sys, time

addr, ch, text = sys.argv[1], int(sys.argv[2]), sys.argv[3]
secs = float(sys.argv[4]) if len(sys.argv) > 4 else 5
s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_STREAM, socket.BTPROTO_RFCOMM)
s.settimeout(20)
s.connect((addr, ch))
print("connected")
s.sendall(text.encode("latin-1"))
print(f"sent {len(text)} bytes")
s.settimeout(0.5)
end = time.time() + secs
got = b""
while time.time() < end:
    try:
        b = s.recv(4096)
        if not b:
            print("closed by the Mac"); break
        got += b
    except socket.timeout:
        pass
print(f"received {len(got)} bytes: {got[:200]!r}")
s.close()
