#!/usr/bin/env python3
"""Rename the file inside a MacBinary II file, fixing its header CRC.
  macbin-rename.py FILE.bin "New Name" [bundle]
With "bundle", also set the Finder's hasBundle flag, so that an application
shows the icon its BNDL names."""
import sys

def crc16(b):
    c = 0
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) if c & 0x8000 else c << 1
            c &= 0xFFFF
    return c

path, name = sys.argv[1], sys.argv[2].encode('mac_roman')
assert 1 <= len(name) <= 31
d = bytearray(open(path, 'rb').read())
d[1] = len(name)
d[2:65] = name.ljust(63, b'\0')
if len(sys.argv) > 3 and sys.argv[3] == 'bundle':
    d[73] |= 0x20                       # fdFlags high byte: hasBundle
d[124:126] = crc16(d[:124]).to_bytes(2, 'big')
open(path, 'wb').write(d)
