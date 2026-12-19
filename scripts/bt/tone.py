#!/usr/bin/env python3
"""Tones in a recording: by default the 400 Hz tone (fakehs.py's) in a
recording the harness saved ("record SECS RATE SIZE": os9lives-record.raw,
big-endian, signed, mono). With "le", little-endian 16-bit, as fakehs.py
saves what the Mac sends the earpiece (/tmp/hs-in.raw, 8 kHz); then name
the frequencies (sdevplay's tone, mixed to mono: 660 and 1320 Hz).
  tone.py FILE RATE SIZE [le] [FREQ...]"""
import math, struct, sys
f, r, size = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
rest = sys.argv[4:]
le = bool(rest) and rest[0] == "le"
freqs = [float(v) for v in rest[le:]] or [400.0]
b = open(f, 'rb').read()
x = struct.unpack(('<' if le else '>') + '%dh' % (len(b) // 2), b[:len(b) // 2 * 2]) if size == 16 else [v * 256 for v in struct.unpack('%db' % len(b), b)]
thr = max(500, max(abs(v) for v in x) // 10)      # above the voice link's faint noise
first = next((i for i, v in enumerate(x) if abs(v) > thr), None)
if first is None: sys.exit("silence only")
last = max(i for i, v in enumerate(x) if abs(v) > thr)
y = x[first + r // 10:last - r // 10] if last - first > r // 2 else x[first:last + 1]
# Each tone's amplitude in quarter seconds (a slipped sample on the link
# turns the phase, so one sum over the whole sound would read low): the
# median, and the lowest.
def amp(seg, fq):
    c = s = 0.0
    for i, v in enumerate(seg):
        a = 2 * math.pi * fq * i / r; c += v * math.cos(a); s += v * math.sin(a)
    return 2 * math.hypot(c, s) / len(seg)
q = r // 4
segs = [y[i:i + q] for i in range(0, len(y) - q + 1, q)] or [y]
out, left = [], []
for seg in segs:
    e = sum(v * v for v in seg) / len(seg)
    for fq in freqs: e -= amp(seg, fq) ** 2 / 2
    left.append(math.sqrt(max(e, 0)))
for fq in freqs:
    a = sorted(amp(seg, fq) for seg in segs)
    out.append("%g Hz amplitude %.0f (lowest %.0f)" % (fq, a[len(a) // 2], a[0]))
print("sound from %.2f s to %.2f s (%.2f s measured): %s; the rest rms %.0f"
      % (first / r, last / r, len(y) / r, ", ".join(out), sorted(left)[len(left) // 2]))
