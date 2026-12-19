#!/usr/bin/env python3
"""os9shot.py IN OUT.png -- convert the harness's `ui shot` dump to PNG.

Header: 'O9SH', then width, height, rowBytes, depth (big-endian 16-bit);
a 256-entry RGB colour table when depth <= 8; then rows of (w*depth+7)/8
bytes. 32-bit pixels are xRGB, 16-bit are x1R5G5B5."""
import struct, sys, zlib

def main(src, dst):
    d = open(src, "rb").read()
    if d[:4] != b"O9SH":
        sys.exit("not a harness screen shot")
    w, h, rb, depth = struct.unpack(">4H", d[4:12])
    p = 12
    clut = None
    if depth <= 8:
        clut = d[p:p + 768]; p += 768
    stride = (w * depth + 7) // 8
    raw = bytearray()
    for y in range(h):
        row = d[p + y * stride: p + (y + 1) * stride]
        raw.append(0)
        if depth == 32:
            for x in range(w):
                raw += row[x * 4 + 1: x * 4 + 4]
        elif depth == 16:
            for x in range(w):
                v = row[x * 2] << 8 | row[x * 2 + 1]
                raw += bytes((((v >> 10) & 31) * 255 // 31, ((v >> 5) & 31) * 255 // 31, (v & 31) * 255 // 31))
        else:
            per = 8 // depth
            for x in range(w):
                b = row[x // per]
                i = (b >> (8 - depth * (x % per + 1))) & ((1 << depth) - 1)
                raw += clut[i * 3: i * 3 + 3]
    def chunk(t, b):
        return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    open(dst, "wb").write(png)
    print("%dx%d, %d bits -> %s" % (w, h, depth, dst))

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
