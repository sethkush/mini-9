"""Bluetooth audio quality, end to end: a test signal played on the Mac through
Bluetooth Audio, captured by linuxbox's fake headphones (fakesink.py), decoded
with libsbc's sbcdec, and compared with the original, sample by sample. The
same signal through libsbc's own encoder at the Mac's settings (SBC stereo,
16 blocks, 8 subbands, SNR allocation, bitpool 53) is the yardstick: the
Mac's chain should be as good as the reference encoder.

Run with build/venv/bin/python (numpy, scipy):
  audiotest.py make OUT.aiff          the test signal (23 s, see SEGMENTS)
  audiotest.py ref SIGNAL.aiff [BP]   reference: encode with sbcenc on linuxbox
                                      (bitpool BP, default 53),
                                      decode, analyze
  audiotest.py analyze SIGNAL.aiff CAPTURE.au [REF.au]
                                      measure a decoded capture
"""
import struct, subprocess, sys
import numpy as np
from scipy import signal as sg

R = 44100
# (name, start s, end s)
SEGMENTS = [("silence", 0, 1), ("sweep L", 1, 6), ("sweep R", 6, 11), ("997 Hz -6 dBFS", 11, 14),
            ("997 Hz -60 dBFS", 14, 16), ("multitone", 16, 19), ("pink noise", 19, 22), ("silence end", 22, 23)]


def make():
    n = 23 * R
    x = np.zeros((n, 2))
    t = lambda a, b: np.arange(int((b - a) * R)) / R
    def put(a, b, l, r):
        i = int(a * R); x[i:i + len(l), 0] = l; x[i:i + len(r), 1] = r
    def fade(y, ms=10):
        k = int(ms * R / 1000); w = np.sin(np.linspace(0, np.pi / 2, k)) ** 2
        y = y.copy(); y[:k] *= w; y[-k:] *= w[::-1]; return y
    tt = t(1, 6); f0, f1, T = 20.0, 20000.0, 5.0
    sweep = 0.5 * np.sin(2 * np.pi * f0 * T / np.log(f1 / f0) * (np.exp(tt / T * np.log(f1 / f0)) - 1))
    sweep = fade(sweep)
    put(1, 6, sweep, 0 * sweep); put(6, 11, 0 * sweep, sweep)
    tt = t(11, 14); s = fade(0.5 * np.sin(2 * np.pi * 997 * tt)); put(11, 14, s, s)
    tt = t(14, 16); s = fade(0.001 * np.sin(2 * np.pi * 997 * tt)); put(14, 16, s, s)
    tt = t(16, 19)
    fr = np.geomspace(31.5, 16000, 28) * (1 + 0.013 * np.arange(28) / 28)        # off the bins' grid
    rng = np.random.default_rng(9)
    ml = sum(np.sin(2 * np.pi * f * tt + p) for f, p in zip(fr, rng.uniform(0, 6.28, 28)))
    mr = sum(np.sin(2 * np.pi * f * tt + p) for f, p in zip(fr, rng.uniform(0, 6.28, 28)))
    k = 0.5 / max(abs(ml).max(), abs(mr).max())
    put(16, 19, fade(k * ml), fade(k * mr))
    m = 3 * R                                    # pink noise: 1/f by filtering white noise
    w = rng.standard_normal((m, 2))
    b, a = [0.049922035, -0.095993537, 0.050612699, -0.004408786], [1, -2.494956002, 2.017265875, -0.522189400]
    p = sg.lfilter(b, a, w, axis=0); p *= 0.25 / np.sqrt((p ** 2).mean())
    p = np.clip(p, -0.95, 0.95)
    put(19, 22, fade(p[:, 0]), fade(p[:, 1]))
    return np.round(x * 32767).astype(np.int16)


def write_aiff(path, x):
    pcm = x.astype(">i2").tobytes()
    # 80-bit extended 44100
    rate = bytes.fromhex("400EAC44000000000000")
    comm = b"COMM" + struct.pack(">IhIh", 18, 2, len(x), 16) + rate
    ssnd = b"SSND" + struct.pack(">III", 8 + len(pcm), 0, 0) + pcm
    body = b"AIFF" + comm + ssnd
    open(path, "wb").write(b"FORM" + struct.pack(">I", len(body)) + body)


def read_aiff(path):
    b = open(path, "rb").read()
    i = 12
    while i < len(b):
        ck, n = b[i:i + 4], struct.unpack(">I", b[i + 4:i + 8])[0]
        if ck == b"SSND":
            off = i + 16 + struct.unpack(">I", b[i + 8:i + 12])[0]
            return np.frombuffer(b[off:i + 8 + n], ">i2").reshape(-1, 2).astype(float)
        i += 8 + n + (n & 1)


def write_au(path, x):
    open(path, "wb").write(struct.pack(">6I", 0x2E736E64, 24, 0xFFFFFFFF, 3, R, 2) + x.astype(">i2").tobytes())


def read_au(path):
    b = open(path, "rb").read()
    off, = struct.unpack(">I", b[4:8]); ch, = struct.unpack(">I", b[20:24])
    rate, = struct.unpack(">I", b[16:20])
    assert rate == R and ch == 2, (rate, ch)
    n = (len(b) - off) // 4 * 4
    return np.frombuffer(b[off:off + n], ">i2").reshape(-1, 2).astype(float)


def align(src, out):
    """Lag of src within out (out[lag + i] ~ src[i]), by cross-correlation."""
    a = src.sum(1); b = out.sum(1)
    c = sg.correlate(b, a, mode="full", method="fft")
    lag = int(np.argmax(c)) - (len(a) - 1)
    return lag


def db(v):
    return 20 * np.log10(max(v, 1e-12))


def seg(x, name, trim=0.05):
    for n, a, b in SEGMENTS:
        if n == name:
            return x[int((a + trim) * R):int((b - trim) * R)]


def thdn(y, f=997.0):
    """THD+N: fit and remove the fundamental, 20 Hz-20 kHz residual over the total."""
    t = np.arange(len(y)) / R
    A = np.stack([np.sin(2 * np.pi * f * t), np.cos(2 * np.pi * f * t), np.ones_like(t)], 1)
    c, *_ = np.linalg.lstsq(A, y, rcond=None)
    res = y - A @ c
    bb, aa = sg.butter(4, [20, 20000], "bandpass", fs=R)
    res = sg.filtfilt(bb, aa, res)
    return db(np.sqrt((res ** 2).mean()) / np.sqrt((y ** 2).mean())), np.hypot(c[0], c[1])


def bands():
    fc = 1000 * 2 ** (np.arange(-17, 14) / 3)        # 1/3 octave 20 Hz .. 20 kHz
    return fc[(fc >= 20) & (fc <= 20000)]


def analyze(src, out, label=""):
    rep = {}
    lag = align(src, out)
    rep["lag"] = lag
    if lag < 0:
        out = np.vstack([np.zeros((-lag, 2)), out]); lag = 0
    y = out[lag:lag + len(src)]
    if len(y) < len(src):
        rep["short by"] = len(src) - len(y)
        y = np.vstack([y, np.zeros((len(src) - len(y), 2))])
    print("%s aligned at %d samples (%.1f ms into the capture)" % (label, lag, lag / R * 1000))
    # the whole thing: null test
    e = y - src
    print("  overall SNR (null test, both channels): %.1f dB" % db(np.sqrt((src ** 2).mean()) / np.sqrt((e ** 2).mean())))
    # glitches: 10 ms windows whose error is far above what the codec does there
    W = 441
    k = len(src) // W
    se = (src[:k * W] ** 2).reshape(k, W, 2).mean(1).sum(1)
    ee = (e[:k * W] ** 2).reshape(k, W, 2).mean(1).sum(1)
    bad = [i for i in range(k) if ee[i] > 1e4 and ee[i] > 0.1 * se[i]]   # error over -10 dB of the signal
    print("  10 ms windows with gross errors (glitches/dropouts): %d of %d%s" % (len(bad), k,
          (": at " + ", ".join("%.2f s" % (i * W / R) for i in bad[:12])) if bad else ""))
    rep["glitches"] = len(bad)
    for nm in ("silence", "silence end"):
        s = seg(y, nm)
        print("  %-12s peak %d, rms %.2f (LSB)" % (nm, abs(s).max(), np.sqrt((s ** 2).mean())))
    g = seg(y, "997 Hz -6 dBFS"); s0 = seg(src, "997 Hz -6 dBFS")
    for c, ch in ((0, "L"), (1, "R")):
        v, amp = thdn(g[:, c]); _, amp0 = thdn(s0[:, c])
        print("  997 Hz -6 dBFS %s: gain %+.3f dB, THD+N %.1f dB (%.4f%%)" % (ch, db(amp / amp0), v, 100 * 10 ** (v / 20)))
        rep["thdn6" + ch] = v; rep["gain" + ch] = db(amp / amp0)
    g = seg(y, "997 Hz -60 dBFS"); s0 = seg(src, "997 Hz -60 dBFS")
    for c, ch in ((0, "L"), (1, "R")):
        v, amp = thdn(g[:, c]); _, amp0 = thdn(s0[:, c])
        print("  997 Hz -60 dBFS %s: gain %+.2f dB, THD+N %.1f dB" % (ch, db(amp / amp0), v))
    # crosstalk: the silent channel during the other's sweep
    for nm, c, o in (("sweep L", 0, 1), ("sweep R", 1, 0)):
        s = seg(y, nm)
        print("  %s: other channel %.1f dB below (peak %d LSB)" % (nm, db(np.sqrt((s[:, c] ** 2).mean()) / max(np.sqrt((s[:, o] ** 2).mean()), 1e-9)), abs(s[:, o]).max()))
    # frequency response: sweeps, output over input level in 1/3-octave bands
    resp = []
    for nm, c in (("sweep L", 0), ("sweep R", 1)):
        a = seg(src, nm, 0)[:, c]; b = seg(y, nm, 0)[:, c]
        f, P1 = sg.welch(a, R, nperseg=8192); _, P2 = sg.welch(b, R, nperseg=8192)
        r = []
        for fc in bands():
            m = (f >= fc / 2 ** (1 / 6)) & (f < fc * 2 ** (1 / 6))
            r.append(10 * np.log10(P2[m].sum() / P1[m].sum()))
        resp.append(r)
    resp = np.array(resp)
    print("  frequency response (sweeps), dB re input, 1/3 octave:")
    for i, fc in enumerate(bands()):
        if i % 3 == 0 or fc > 14000:
            print("    %6.0f Hz  L %+6.2f  R %+6.2f" % (fc, resp[0, i], resp[1, i]))
    lo = bands() <= 16000
    print("  20 Hz-16 kHz: within %+.2f / %+.2f dB; 20 kHz band %+.1f dB" % (resp[:, lo].min(), resp[:, lo].max(), resp[:, -1].mean()))
    rep["resp"] = (resp[:, lo].min(), resp[:, lo].max())
    # pink noise and multitone: SNR per segment
    for nm in ("multitone", "pink noise", "sweep L", "sweep R"):
        a = seg(src, nm); b = seg(y, nm)
        print("  %-11s segment SNR %.1f dB" % (nm, db(np.sqrt((a ** 2).mean()) / np.sqrt(((b - a) ** 2).mean()))))
    return rep


def sh(cmd, inp=None):
    return subprocess.run(["ssh", "linuxbox.local", cmd], input=inp, capture_output=True, check=True).stdout


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "make":
        x = make()
        write_aiff(sys.argv[2], x)
        print("wrote %s: %.1f s, peak %d" % (sys.argv[2], len(x) / R, abs(x).max()))
    elif cmd == "ref":
        src = read_aiff(sys.argv[2])
        write_au("/tmp/at_src.au", src)
        subprocess.run(["scp", "-q", "/tmp/at_src.au", "linuxbox.local:/tmp/at_src.au"], check=True)
        bp = int(sys.argv[3]) if len(sys.argv) > 3 else 53
        sh("sbcenc -S -b %d -B 16 -s 8 /tmp/at_src.au > /tmp/at_ref.sbc && sbcdec -f /tmp/at_ref.au /tmp/at_ref.sbc" % bp)
        subprocess.run(["scp", "-q", "linuxbox.local:/tmp/at_ref.au", "/tmp/at_ref.au"], check=True)
        print("reference (libsbc sbcenc, SNR allocation, bitpool %d):" % bp)
        analyze(src, read_au("/tmp/at_ref.au"), "reference")
    elif cmd == "analyze":
        src = read_aiff(sys.argv[2])
        analyze(src, read_au(sys.argv[3]), "capture")
