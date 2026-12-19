"""Peak per quarter second of a 16-bit WAV, (use an FFT for that: audiotest.py): what bluez.sh rec captured. usage: wavpeak.py FILE"""
import struct, sys, wave, math
w = wave.open(sys.argv[1]); r, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
d = w.readframes(n); d = d[:len(d) // (2 * ch) * 2 * ch]; n = len(d) // (2 * ch)   # a cut-short recording: its header says more
x = struct.unpack("<%dh" % (n * ch), d)[::ch]
q = r // 4
peaks = [max((abs(v) for v in x[i:i + q]), default=0) for i in range(0, len(x), q)]
print("%d Hz, %d ch, %.2f s; peak %d" % (r, ch, n / r, max(peaks or [0])))
print("peak per 1/4 s:", peaks)
