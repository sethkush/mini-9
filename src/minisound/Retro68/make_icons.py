#!/usr/bin/env python3
"""make_icons.py OPEN_TRANSPORT OUT.r -- Mini Sound Enabler's icons as Rez
source: ICN#, icl4, icl8 (32x32) and ics#, ics4, ics8 (16x16) for IDs 128
(working), 129 (failed) and 130 (fallback fix only).

Each is the puzzle-piece tile of Mac OS 9's Open Transport extension icon
(family 128 of System Folder:Extensions:Open Transport), the tile Mac OS 9
shows for its own extensions at startup, with Open Transport's symbol
cleared off its face and a speaker and its sound drawn there instead:
three waves, one wave and two dimmed, or a red X. Everything outside the
face is taken pixel for pixel, masks included. OPEN_TRANSPORT is the file
as MacBinary (hcopy -m) or its bare resource fork (..namedfork/rsrc).
Plain Python. The output is checked in as Icons.r, so building does not
need this."""
import struct, sys

# ---- colour tables ----------------------------------------------------------

def mac_clut8():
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

CLUT8 = mac_clut8()
CLUT4 = [(0xFF, 0xFF, 0xFF), (0xFC, 0xF3, 0x05), (0xFF, 0x64, 0x02), (0xDD, 0x08, 0x06),
         (0xF2, 0x08, 0x84), (0x46, 0x00, 0xA5), (0x00, 0x00, 0xD4), (0x02, 0xAB, 0xEA),
         (0x1F, 0xB7, 0x14), (0x00, 0x64, 0x11), (0x56, 0x2C, 0x05), (0x90, 0x71, 0x3A),
         (0xC0, 0xC0, 0xC0), (0x80, 0x80, 0x80), (0x40, 0x40, 0x40), (0x00, 0x00, 0x00)]

def nearest(clut, rgb):
    """Exact match first (all the colours below are in the 8-bit table)."""
    if rgb in clut:
        return clut.index(rgb)
    r, g, b = rgb
    return min(range(len(clut)), key=lambda i: (clut[i][0] - r) ** 2 * 3 + (clut[i][1] - g) ** 2 * 4 + (clut[i][2] - b) ** 2 * 2)

def grey(v):
    return (v, v, v)

BLACK = grey(0x00)
NAVY = (0x33, 0x33, 0x66)               # outline of the cone, as Apple's symbols
LAV_LT = (0xCC, 0xCC, 0xFF)             # the cone, light to dark
LAV = (0x99, 0x99, 0xFF)
LAV_DK = (0x66, 0x66, 0xCC)
RED = (0xDD, 0x00, 0x00)
RED_DK = (0x88, 0x00, 0x00)

# ---- the tile -----------------------------------------------------------------

TILE_ID = 128                           # Open Transport's icon family
# The tile's face, where Open Transport's symbol is: cleared to the face grey
FACE_BOX = {32: (5, 2, 26, 29), 16: (2, 2, 11, 12)}     # x0, y0, x1, y1
FACE8 = 246                             # #DDDDDD in the 8-bit table

def resources(path):
    """{(type, id): data} from a MacBinary file or a bare resource fork."""
    d = open(path, "rb").read()
    if d[0] == 0 and d[74] == 0 and 0 < d[1] < 64:      # MacBinary header
        dl, rl = struct.unpack(">II", d[83:91])
        r = d[128 + (dl + 127) // 128 * 128:][:rl]
    else:
        r = d
    do, mo = struct.unpack(">II", r[:8])
    m = r[mo:]
    t = m[struct.unpack(">H", m[24:26])[0]:]
    out = {}
    for i in range(struct.unpack(">H", t[:2])[0] + 1):
        typ, cnt, ro = struct.unpack(">4sHH", t[2 + i * 8:10 + i * 8])
        for j in range(cnt + 1):
            e = t[ro + j * 12:ro + j * 12 + 12]
            rid = struct.unpack(">h", e[:2])[0]
            ao = struct.unpack(">I", e[4:8])[0] & 0xFFFFFF
            ln = struct.unpack(">I", r[do + ao:do + ao + 4])[0]
            out[(typ.decode("mac_roman"), rid)] = r[do + ao + 4:do + ao + 4 + ln]
    return out

def tile(rs, w):
    """The tile as {(x, y): [ink, mask, icl4, icl8]} for every pixel: the
    icon as it is, with the face box cleared to the plain face."""
    n1, n4, n8 = ("ICN#", "icl4", "icl8") if w == 32 else ("ics#", "ics4", "ics8")
    one, four, eight = (rs[(n, TILE_ID)] for n in (n1, n4, n8))
    rb = w // 8
    bit = lambda data, off, x, y: data[off + y * rb + x // 8] >> (7 - x % 8) & 1
    out = {}
    for y in range(w):
        for x in range(w):
            i = y * w + x
            out[(x, y)] = [bit(one, 0, x, y), bit(one, w * rb, x, y),
                           four[i // 2] >> (4 if i % 2 == 0 else 0) & 15, eight[i]]
    x0, y0, x1, y1 = FACE_BOX[w]
    face4 = out[(x0, y0)][2]            # its corner is plain face in every depth
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            out[(x, y)] = [0, 1, face4, FACE8]
    return out

# ---- the speaker ------------------------------------------------------------
# A magnet block at the back and a cone flaring out to the right, lit from
# the top, outlined in navy like Apple's symbols; then its sound as arcs,
# dark in the middle and lighter towards the ends, or a red X. All of it
# stays on the tile's plain face.

def speaker32():
    """{(x, y): (colour, ink, part)}: the speaker on the 32x32 tile."""
    out = {}
    x0, y0, x1, y1 = 6, 12, 11, 18              # magnet box, outline included
    ramp = [grey(0xBB), grey(0xBB), grey(0xAA), grey(0x88), grey(0x77)]
    for y in range(y0, y1 + 1):
        for x in range(x0, x1 + 1):
            if x in (x0, x1) or y in (y0, y1):
                out[(x, y)] = (BLACK, True, "magnet outline")
            else:
                out[(x, y)] = (ramp[y - y0 - 1], True, "magnet")
    neck, mouth = 11, 17                        # the cone, one row more each way per column
    for x in range(neck, mouth + 1):
        grow = min(x, mouth - 1) - neck
        top, bot = y0 - grow, y1 + grow
        for y in range(top, bot + 1):
            if x in (neck, mouth) or y in (top, bot):
                out[(x, y)] = (NAVY, True, "cone outline")
            else:
                t = (y - top) / (bot - top)
                c = LAV_LT if t < 0.4 else LAV if t < 0.75 else LAV_DK
                out[(x, y)] = (c, False, "cone")
    return out

def arc(cx, cy, r, spread=0.62):
    """A one-pixel, 8-connected arc of radius r about (cx, cy), opening to
    the right, |dy| up to spread * r: {(x, y): t}, t 0 in the middle, 1 at
    the ends. One pixel per row, joined across where a row steps sideways."""
    rows = {}
    for y in range(32):
        dy = y + 0.5 - cy
        if abs(dy) <= spread * r:
            rows[y] = int(cx + (r * r - dy * dy) ** 0.5)
    pts = {}
    ys = sorted(rows)
    for y in ys:
        t = abs(y + 0.5 - cy) / (spread * r)
        pts[(rows[y], y)] = t
        for ny in (y - 1, y + 1):               # fill sideways steps
            if ny in rows and abs(rows[ny] - rows[y]) > 1:
                step = 1 if rows[ny] > rows[y] else -1
                for x in range(rows[y] + step, rows[ny], step):
                    if abs(x - rows[y]) <= abs(x - rows[ny]):
                        pts[(x, y)] = t
    return pts

def ramp_wave(t):
    return grey(0x11) if t < 0.6 else grey(0x44)

def marks32(state):
    pix = speaker32()
    waves = [arc(13.5, 15.5, r) for r in (7.0, 9.75, 12.75)]
    x_mark = (20, 12, 7, 2)
    return pix, waves, x_mark

# 16x16: too small for arcs, so the speaker and its waves are set by hand.
#   K magnet (black)  N cone outline  l m cone light, mid  1 2 waves (1 dark,
#   2 its lighter ends)  a b the second wave
SMALL = [
    "....N...b",
    "...NN...a",
    "KKNlN.1.a",
    "KKNlN.1.a",
    "KKNmN.1.a",
    "KKNmN.1.a",
    "...NN...a",
    "....N...b",
]
SMALL_AT = (3, 4)                               # top left of SMALL on the tile

def marks16(state):
    pix, waves = {}, [{}, {}]
    for y, row in enumerate(SMALL):
        for x, c in enumerate(row):
            p = (SMALL_AT[0] + x, SMALL_AT[1] + y)
            if c == "K": pix[p] = (BLACK, True, "magnet")
            elif c == "N": pix[p] = (NAVY, True, "cone outline")
            elif c == "l": pix[p] = (LAV_LT, False, "cone")
            elif c == "m": pix[p] = (LAV, False, "cone")
            elif c == "1": waves[0][p] = 0.0
            elif c == "a": waves[1][p] = 0.0
            elif c == "b": waves[1][p] = 1.0
    return pix, waves, (8, 6, 4, 1)

def marks(state, w):
    """The speaker and its marks: {(x, y): (colour, ink, part)}."""
    pix, waves, (x0, y0, n, thick) = marks32(state) if w == 32 else marks16(state)
    if state in ("ok", "skip"):
        for i, wv in enumerate(waves):
            for p, t in wv.items():
                if state == "skip" and i > 0:   # working, but only the basic fix
                    pix[p] = (grey(0xAA), (p[0] + p[1]) % 2 == 0, "dimmed wave %d" % (i + 1))
                else:
                    pix[p] = (ramp_wave(t), True, "wave %d" % (i + 1))
    else:                                       # a red X where the sound would be
        pts = set()
        for i in range(n):
            for j in range(thick):
                pts.add((x0 + i + j, y0 + i)); pts.add((x0 + n - 1 - i + j, y0 + i))
        for (x, y) in pts:
            edge = w == 32 and ((x + 1, y) not in pts or (x, y + 1) not in pts)
            pix[(x, y)] = (RED_DK if edge else RED, True, "red X")
    return pix

def compose(rs, state, w):
    """The real tile with the marks on it; and the marks, for checking."""
    px = tile(rs, w)
    m = marks(state, w)
    for p, (colour, ink, part) in m.items():
        px[p] = [int(ink), 1, nearest(CLUT4, colour), nearest(CLUT8, colour)]
    return px, m

# ---- Rez output -------------------------------------------------------------

def family(px, w):
    def bits(k):
        out = bytearray()
        for y in range(w):
            for x in range(0, w, 8):
                byte = 0
                for b in range(8):
                    byte = byte << 1 | px[(x + b, y)][k]
                out.append(byte)
        return bytes(out)
    one = bits(0) + bits(1)
    v4 = [px[(x, y)][2] for y in range(w) for x in range(w)]
    four = bytes(v4[i] << 4 | v4[i + 1] for i in range(0, len(v4), 2))
    eight = bytes(px[(x, y)][3] for y in range(w) for x in range(w))
    return one, four, eight

def rez(t, rid, name, data):
    hexs = data.hex().upper()
    lines = ['\t$"%s"' % hexs[i:i + 64] for i in range(0, len(hexs), 64)]
    return "data '%s' (%d, \"%s\") {\n%s\n};\n\n" % (t, rid, name, "\n".join(lines))

STATES = ((128, "ok", "OK Icon"), (129, "fail", "Fail Icon"), (130, "skip", "Skip Icon"))

def main(src, dst):
    rs = resources(src)
    out = ("/* Mini Sound Enabler's icons, made by Retro68/make_icons.py from the\n"
           "   Open Transport extension's icon tile (do not edit by hand). */\n\n")
    for rid, state, name in STATES:
        for w, n1, n4, n8 in ((32, "ICN#", "icl4", "icl8"), (16, "ics#", "ics4", "ics8")):
            one, four, eight = family(compose(rs, state, w)[0], w)
            out += rez(n1, rid, name, one) + rez(n4, rid, name, four) + rez(n8, rid, name, eight)
    open(dst, "w").write(out)

if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
