"""Round trip: tones -> sbcref encoder (measured analysis) -> sbcdec -> SNR."""
import json, math, sys
sys.path.insert(0, "/tmp")
from sbcref import frame, decode, zeros, BLOCKS, SB
h = json.load(open("/tmp/sbc_basis.json"))
L = 80
FR = BLOCKS * SB                                   # 128 samples a frame
N = FR * 300                                       # ~0.87 s
x = [[0.4 * 32767 * math.sin(2 * math.pi * 1000 * n / 44100) + 0.2 * 32767 * math.sin(2 * math.pi * 3100 * n / 44100) for n in range(N)],
     [0.5 * 32767 * math.sin(2 * math.pi * 440 * n / 44100) for n in range(N)]]
bitpool = int(sys.argv[1]) if len(sys.argv) > 1 else 53
out = b""
for f in range(N // FR):
    smp = zeros(2)
    for c in range(2):
        for b in range(BLOCKS):
            t0 = f * FR + b * SB
            for k in range(SB):
                acc = 0.0
                for i in range(L):
                    n = t0 + i
                    if n < N: acc += x[c][n] * h[k][i]
                smp[c][b][k] = acc / 8.0
    out += frame(smp, bitpool, 2)
y = decode(out)
yl, yr = y[0::2], y[1::2]
for name, xc, yc in (("left", x[0], yl), ("right", x[1], yr)):
    lo, hi = 2000, min(len(xc), len(yc)) - 2000
    sig = sum(v * v for v in xc[lo:hi]); err = sum((xc[i] - yc[i]) ** 2 for i in range(lo, hi))
    print("%s: SNR %.1f dB (bitpool %d, %d frames of %d bytes)" % (name, 10 * math.log10(sig / err), bitpool, N // FR, len(out) // (N // FR)))
