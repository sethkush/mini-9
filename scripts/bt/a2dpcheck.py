"""Decode /tmp/a2dp.sbc and check a tone: 440 Hz left, 1 kHz right (the
driver's test tone) or the frequencies given (harness sdevplay: 660 1320)."""
import math, struct, subprocess, sys
FL, FR = (float(sys.argv[1]), float(sys.argv[2])) if len(sys.argv) > 2 else (440.0, 1000.0)
subprocess.run(["sbcdec", "-f", "/tmp/a2dp.au", "/tmp/a2dp.sbc"], check=True)
a = open("/tmp/a2dp.au", "rb").read()
off, = struct.unpack(">I", a[4:8]); ch, = struct.unpack(">I", a[20:24]); rate, = struct.unpack(">I", a[16:20])
y = struct.unpack(">%dh" % ((len(a) - off) // 2), a[off:off + (len(a) - off) // 2 * 2])
print("%d Hz, %d channels, %.2f s" % (rate, ch, len(y) / ch / rate))
for c, f in ((0, FL), (1, FR)):
    x = [v for v in y[c::ch]]
    on = [i for i, v in enumerate(x) if abs(v) > 3000]          # where the tone is
    x = x[on[0] + 4410:on[-1] - 4410] if len(on) > 10000 else x[4410:]
    print("  tone present for %.2f s" % ((on[-1] - on[0]) / rate if on else 0))
    w = 2 * math.pi * f / rate
    # least-squares fit of a sine at f: the rest is noise
    n = len(x)
    s = sum(v * math.sin(w * i) for i, v in enumerate(x)) * 2 / n
    k = sum(v * math.cos(w * i) for i, v in enumerate(x)) * 2 / n
    err = sum((v - s * math.sin(w * i) - k * math.cos(w * i)) ** 2 for i, v in enumerate(x))
    sig = n * (s * s + k * k) / 2
    print("%s: %.0f Hz amplitude %.0f, SNR %.1f dB" % ("left" if c == 0 else "right", f, math.hypot(s, k), 10 * math.log10(sig / max(err, 1e-9))))
