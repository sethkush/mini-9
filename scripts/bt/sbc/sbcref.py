"""Reference SBC encoder for os9lives (44.1 kHz, 16 blocks, 8 subbands, SNR
allocation), used to design and check src/btd's C encoder. The analysis
filterbank is measured from the reference decoder (sbcdec): each subband's
synthesis waveform, which an (near) orthogonal filterbank's analysis
correlates against. Run on a box with sbcdec (linuxbox)."""
import math, os, struct, subprocess, sys, tempfile

FS_CODE, BLOCKS, SB = 2, 16, 8                  # 44.1 kHz, 16 blocks, 8 subbands

def crc8(bits):
    c = 0x0F
    for b in bits:
        top = (c >> 7) & 1
        c = (c << 1) & 0xFF
        if top ^ b: c ^= 0x1D
    return c

class Bits:
    def __init__(s): s.b = []
    def put(s, v, n):
        for i in range(n - 1, -1, -1): s.b.append((v >> i) & 1)
    def bytes(s):
        b = s.b + [0] * (-len(s.b) % 8)
        return bytes(int("".join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))

def allocate(sf, bitpool, nch):
    """SNR allocation (A2DP spec 12.6.3); stereo shares the bitpool."""
    need = [[sf[c][s] for s in range(SB)] for c in range(nch)]
    mx = max(max(r) for r in need)
    bitcount = slicecount = 0
    bitslice = mx + 1
    while True:
        bitslice -= 1
        bitcount += slicecount
        slicecount = 0
        for c in range(nch):
            for s in range(SB):
                if bitslice + 1 < need[c][s] < bitslice + 16: slicecount += 1
                elif need[c][s] == bitslice + 1: slicecount += 2
        if bitcount + slicecount >= bitpool: break
    if bitcount + slicecount == bitpool:
        bitcount += slicecount; bitslice -= 1
    bits = [[0 if need[c][s] < bitslice + 2 else min(need[c][s] - bitslice, 16) for s in range(SB)] for c in range(nch)]
    order = [(c, s) for s in range(SB) for c in range(nch)]
    for c, s in order:
        if bitcount >= bitpool: break
        if 2 <= bits[c][s] < 16: bits[c][s] += 1; bitcount += 1
        elif need[c][s] == bitslice + 1 and bitpool > bitcount + 1: bits[c][s] = 2; bitcount += 2
    for c, s in order:
        if bitcount >= bitpool: break
        if bits[c][s] < 16: bits[c][s] += 1; bitcount += 1
    return bits

def frame(samples, bitpool, nch, sf=None):
    """samples[c][blk][s] (decoder units) -> one SBC frame (mono or stereo)."""
    if sf is None:
        sf = [[0] * SB for _ in range(nch)]
        for c in range(nch):
            for s in range(SB):
                m = max(abs(samples[c][b][s]) for b in range(BLOCKS))
                x = 0
                while x < 15 and m >= 2 ** (x + 1): x += 1
                sf[c][s] = x
    bits = allocate(sf, bitpool, nch)
    mode = 0 if nch == 1 else 2
    h1 = (FS_CODE << 6) | (3 << 4) | (mode << 2) | (1 << 1) | 1
    crcbits = Bits(); crcbits.put(h1, 8); crcbits.put(bitpool, 8)
    for c in range(nch):
        for s in range(SB): crcbits.put(sf[c][s], 4)
    body = Bits()
    for c in range(nch):
        for s in range(SB): body.put(sf[c][s], 4)
    for b in range(BLOCKS):
        for c in range(nch):
            for s in range(SB):
                n = bits[c][s]
                if not n: continue
                lv = (1 << n) - 1
                scale = 2.0 ** (sf[c][s] + 1)
                q = int(((samples[c][b][s] / scale) + 1.0) * lv / 2.0)
                body.put(max(0, min(lv, q)), n)
    return bytes([0x9C, h1, bitpool, crc8(crcbits.b)]) + body.bytes()

def decode(sbc):
    with tempfile.TemporaryDirectory() as d:
        i, o = os.path.join(d, "x.sbc"), os.path.join(d, "x.au")
        open(i, "wb").write(sbc)
        subprocess.run(["sbcdec", "-f", o, i], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        a = open(o, "rb").read()
    off, = struct.unpack(">I", a[4:8])
    n = (len(a) - off) // 2
    return list(struct.unpack(">%dh" % n, a[off:off + 2 * n]))

def zeros(nch): return [[[0.0] * SB for _ in range(BLOCKS)] for _ in range(nch)]

def measure():
    """Synthesis waveform of each subband: one sample, mono, decoded."""
    h = []
    A = 16384.0
    for k in range(SB):
        smp = zeros(1); smp[0][0][k] = A
        sf = [[14 if s == k else 0 for s in range(SB)]]
        y = decode(frame(smp, 16, 1, sf) + frame(zeros(1), 16, 1, [[0] * SB]))
        h.append([v / A for v in y])
    return h

if __name__ == "__main__":
    h = measure()
    sup = [i for i in range(len(h[0])) if any(abs(h[k][i]) > 1e-4 for k in range(SB))]
    print("support of block-0 waveforms: samples %d..%d" % (sup[0], sup[-1]))
    print("energies:", ["%.4f" % sum(v * v for v in hk) for hk in h])
    # Shift check: a sample in block 1 should be the same waveform 8 later.
    smp = zeros(1); smp[0][1][3] = 16384.0
    y = decode(frame(smp, 16, 1, [[14 if s == 3 else 0 for s in range(SB)]]) + frame(zeros(1), 16, 1, [[0] * SB]))
    err = max(abs(y[i + 8] / 16384.0 - h[3][i]) for i in range(len(h[3]) - 8))
    print("block shift 8 samples: max difference %.5f" % err)
    import json
    json.dump(h, open("/tmp/sbc_basis.json", "w"))
