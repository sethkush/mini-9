#!/bin/sh
# What the radio link to linuxbox's fake headphones carries: the host sends
# audio as fast as the module takes it (control block devFlags 4) for one
# 3 s sound; prints how many times real time that is at the current SBC
# settings. usage: capacity.sh [label]
cd "$(dirname "$0")/../.."
f=$(sh scripts/bt/btstate.sh | awk '/^devFrag/{print $6}')
sh scripts/hw.sh h gpoke btCt 1156 "$(printf %08x $(( ${f:-0} | 4 )))" >/dev/null
ssh linuxbox.local 'cd ~/bt && (sudo -n nohup python3 fakesink.py 60 > /tmp/sink.log 2>&1 &)'
sleep 1
sh scripts/hw.sh h sdevplay 3 >/dev/null 2>&1
sleep 2
ssh linuxbox.local 'sudo -n pkill -TERM -f "python3 [f]akesink"'
sh scripts/hw.sh h gpoke btCt 1156 "$(printf %08x $(( ${f:-0} & ~4 )))" >/dev/null
sleep 2
scp -q linuxbox.local:/tmp/a2dp.times /tmp/tp.times; scp -q linuxbox.local:/tmp/a2dp.sbc /tmp/tp.sbc
python3 - "$1" <<'PY'
import sys
sys.path.insert(0, "scripts/bt"); from sbcframes import frames
t = [float(l.split()[0]) for l in open("/tmp/tp.times")]
f = frames(open("/tmp/tp.sbc", "rb").read())
per = len(f) / len(t)
k = t[len(t) // 10:]
pps = (len(k) - 1) / (k[-1] - k[0])
print("%s: %d packets, %.1f packets/s, %.0f kbit/s of SBC, %.2f x real time" % (sys.argv[1] if len(sys.argv) > 1 else "", len(t), pps, pps * per * (12 + 2 * sum(f) / len(f)) * 8 / 1000, pps * per * 128 / 44100))
PY
