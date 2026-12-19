#!/usr/bin/env python3
"""Pack a file with its resource fork and Finder info into MacBinary II, the
form harnessctl sends. On macOS only: it reads the fork through ..namedfork.

    macbinary.py SOURCE OUT.bin [MAC-NAME]
"""
import os, struct, sys


def crc16(data):  # CRC-16/XMODEM, as MacBinary II uses
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def pack(src, out, name=None):
    data = open(src, 'rb').read()
    try:
        rsrc = open(src + '/..namedfork/rsrc', 'rb').read()
    except OSError:
        rsrc = b''
    try:
        finfo = os.getxattr(src, 'com.apple.FinderInfo')
    except (OSError, AttributeError):
        import subprocess
        hexs = subprocess.run(['xattr', '-px', 'com.apple.FinderInfo', src],
                              capture_output=True, text=True).stdout
        finfo = bytes.fromhex(hexs.replace(' ', '').replace('\n', '')) if hexs else b'\0' * 32
    name = (name or os.path.basename(src)).encode('mac_roman')[:31]
    h = bytearray(128)
    h[1] = len(name)
    h[2:2 + len(name)] = name
    h[65:73] = finfo[0:8]            # type, creator
    h[73] = finfo[8]                 # Finder flags, high byte
    h[75:81] = finfo[10:16]          # location, folder
    struct.pack_into('>II', h, 83, len(data), len(rsrc))
    h[101] = finfo[9]                # Finder flags, low byte
    h[122] = 129                     # written by MacBinary II
    h[123] = 129                     # readable by MacBinary II
    struct.pack_into('>H', h, 124, crc16(bytes(h[:124])))
    pad = lambda b: b + b'\0' * (-len(b) % 128)
    open(out, 'wb').write(bytes(h) + pad(data) + pad(rsrc))


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    pack(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
