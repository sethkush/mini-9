#!/bin/sh
# A2DP throughput for one setting: the host's ACL fragment size and SBC frames
# per packet (control block tuning; 0 = its own choice), measured as audio
# seconds delivered per second over a 6 s tone. Must reach 1.00 for
# headphones not to run dry. usage: throughput.sh FRAG PER
cd "$(dirname "$0")/../.."
sh scripts/hw.sh h gpoke btCt 1148 "$(printf %08x "$1")" >/dev/null
sh scripts/hw.sh h gpoke btCt 1152 "$(printf %08x "$2")" >/dev/null
ssh linuxbox.local 'cd ~/bt && (sudo -n nohup python3 fakesink.py 60 > /tmp/sink.log 2>&1 &)'
sleep 1
sh scripts/hw.sh h sdevplay 6 >/dev/null 2>&1
sleep 2
ssh linuxbox.local 'sudo -n pkill -TERM -f "python3 [f]akesink"'
sleep 2
scp -q linuxbox.local:/tmp/a2dp.times /tmp/tp.times; scp -q linuxbox.local:/tmp/a2dp.sbc /tmp/tp.sbc
python3 - "$1" "$2" <<'PY'
import sys
sys.path.insert(0, "scripts/bt"); from sbcframes import frames
t = [float(l.split()[0]) for l in open("/tmp/tp.times")]
n = len(t); f = frames(open("/tmp/tp.sbc", "rb").read())
per = len(f) / n
# steady part: drop the first 0.3 s burst
t0 = t[0] + 0.3; k = [x for x in t if x >= t0]
rate = (len(k) - 1) * per * 128 / 44100 / (k[-1] - k[0])
print("frag %s per %s -> %.1f frames/packet, %d packets, %.3f audio s per s%s; bitpool %d-%d, mean %.1f" % (sys.argv[1], sys.argv[2], per, n, rate, "" if rate >= 0.99 else "  (falls behind)", min(f), max(f), sum(f) / len(f)))
PY
