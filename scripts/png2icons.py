#!/usr/bin/env python3
"""png2icons.py IN.png ID OUT.r -- a Mac OS 8.5/9 icon family as Rez source:
ICN# icl8 ics# ics8 (for every Finder) and il32 l8mk is32 s8mk it32 t8mk
(Icon Services' 32-bit icons with alpha). Needs Pillow."""
import sys
from PIL import Image

def mac_palette():
    p = []
    for i in range(215):
        p.append(((5 - i // 36) * 51, (5 - (i // 6) % 6) * 51, (5 - i % 6) * 51))
    ramp = [0xEE, 0xDD, 0xBB, 0xAA, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11]
    for v in ramp: p.append((v, 0, 0))
    for v in ramp: p.append((0, v, 0))
    for v in ramp: p.append((0, 0, v))
    for v in ramp: p.append((v, v, v))
    p.append((0, 0, 0))
    return p

PAL = mac_palette()

def nearest(rgb):
    r, g, b = rgb
    return min(range(256), key=lambda i: (PAL[i][0] - r) ** 2 + (PAL[i][1] - g) ** 2 + (PAL[i][2] - b) ** 2)

def flat(im, bg=(255, 255, 255)):
    out = []
    for r, g, b, a in im.get_flattened_data():
        out.append(((r * a + bg[0] * (255 - a)) // 255, (g * a + bg[1] * (255 - a)) // 255, (b * a + bg[2] * (255 - a)) // 255, a))
    return out

def bits(vals, w):
    out = bytearray()
    for y in range(len(vals) // w):
        row = vals[y * w:(y + 1) * w]
        for x in range(0, w, 8):
            byte = 0
            for k in range(8):
                byte = byte << 1 | (1 if row[x + k] else 0)
            out.append(byte)
    return bytes(out)

def rle(chan):
    out = bytearray(); i = 0; n = len(chan)
    while i < n:
        run = 1
        while i + run < n and run < 130 and chan[i + run] == chan[i]: run += 1
        if run >= 3:
            out += bytes([0x80 + run - 3, chan[i]]); i += run; continue
        j = i; lit = bytearray()
        while j < n and len(lit) < 128:
            if j + 2 < n and chan[j] == chan[j + 1] == chan[j + 2]: break
            lit.append(chan[j]); j += 1
        out += bytes([len(lit) - 1]) + lit; i = j
    return bytes(out)

def rgb32(px):
    return b"".join(rle(bytes(p[c] for p in px)) for c in range(3))

def rez(t, rid, data):
    hexs = data.hex().upper()
    lines = ['\t$"%s"' % hexs[i:i + 64] for i in range(0, len(hexs), 64)]
    return "data '%s' (%d) {\n%s\n};\n\n" % (t, rid, "\n".join(lines))

def main(src, rid, dst):
    rid = int(rid)
    base = Image.open(src).convert("RGBA")
    out = ""
    for size, n1, n8, n32, m8 in ((32, "ICN#", "icl8", "il32", "l8mk"), (16, "ics#", "ics8", "is32", "s8mk")):
        im = base.resize((size, size), Image.LANCZOS)
        px = flat(im)
        mask = [p[3] > 100 for p in px]
        dark = [m and (p[0] * 3 + p[1] * 6 + p[2]) / 10 < 140 for p, m in zip(px, mask)]
        out += rez(n1, rid, bits(dark, size) + bits(mask, size))
        out += rez(n8, rid, bytes(nearest(p[:3]) if m else 0 for p, m in zip(px, mask)))
        raw = list(im.get_flattened_data())
        out += rez(n32, rid, rgb32(raw))
        out += rez(m8, rid, bytes(p[3] for p in raw))
    im = base.resize((128, 128), Image.LANCZOS)
    raw = list(im.get_flattened_data())
    out += rez("it32", rid, b"\0\0\0\0" + rgb32(raw))
    out += rez("t8mk", rid, bytes(p[3] for p in raw))
    open(dst, "w").write(out)

if __name__ == "__main__":
    main(*sys.argv[1:4])
