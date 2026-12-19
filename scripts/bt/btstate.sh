#!/bin/sh
# The mini's Bluetooth control block (Gestalt btCt), decoded: devices, pairing,
# audio, settings. Run from this Mac: sh scripts/bt/btstate.sh
cd "$(dirname "$0")/../.."
a=$(sh scripts/hw.sh h gestalt btCt 2>&1 | sed -n 's/.*= 0x//p')
[ -n "$a" ] || { echo "no btCt (host not running?)"; exit 1; }
sh scripts/hw.sh h peek "0x$a" 1452 /tmp/btct.bin >/dev/null
scp -q linuxbox.local:/tmp/btct.bin /tmp/btct.$$ && python3 scripts/bt/btstate.py /tmp/btct.$$; rm -f /tmp/btct.$$
