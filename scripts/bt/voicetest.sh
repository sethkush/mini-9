#!/bin/sh
# One headset call to linuxbox's fakehs.py (start it first: fakehs.py SECS 5 hfp):
# tone both ways, 4 s of the microphone saved on the Mac; both directions
# measured. usage: voicetest.sh [ADDR-HEX]
cd "$(dirname "$0")/../.."
addr=${1:-00AABBCCDDEE}
h() { sh scripts/hw.sh h "$@" >/dev/null; }
seq=$(sh scripts/bt/btstate.sh | awk '/^voiceSeq/{print $2}')
hang=$(sh scripts/bt/btstate.sh | sed -n 's/.*hangSeq \([0-9]*\).*/\1/p')
h gpoke btCt 1448 0100; h gpoke btCt 1448 0101
h gpoke btCt 1360 "$addr"
h gpoke btCt 1356 "$(printf %08x $(( ${seq:-0} + 1 )))"
sleep 14
h gpoke btCt 1444 "$(printf %08x $(( ${hang:-0} + 1 )))"
sleep 3
sh scripts/bt/btlog.sh 30 | grep -a "voice: stopped\|link open\|voice: ended" | tail -3
f=$(sh scripts/hw.sh fetch "System Folder:Preferences:os9lives Mic Test" 2>&1 | sed -n 's/^saved //p')
scp -q linuxbox.local:/tmp/hs-in.raw /tmp/hs-in.$$
python3 - "$f" /tmp/hs-in.$$ <<'PY'
import struct, math, sys
def analyse(path, endian, name, f0):
    b = open(path, 'rb').read(); n = len(b) // 2
    s = struct.unpack(endian + '%dh' % n, b[:n * 2])[800:8800]
    rms = math.sqrt(sum(x * x for x in s) / len(s))
    w = 2 * math.pi * f0 / 8000; c = 2 * math.cos(w); a = b2 = 0
    for x in s: a, b2 = x + c * a - b2, a
    amp = 2 * math.sqrt(a * a + b2 * b2 - c * a * b2) / len(s)
    noise = math.sqrt(max(rms * rms - amp * amp / 2, 0))
    print("%s: %d Hz tone at %.0f of 8000, noise rms %.0f (%s)" % (name, f0, amp, noise, "clean" if noise < amp / 4 else "NOISY"))
analyse(sys.argv[1], '>', 'microphone (headset to Mac)', 400)
analyse(sys.argv[2], '<', 'earpiece (Mac to headset)', 500)
PY
rm -f /tmp/hs-in.$$
