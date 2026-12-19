#!/bin/sh
# The mini's live Bluetooth log (Gestalt btLg), oldest first; [N] last lines.
cd "$(dirname "$0")/../.."
a=$(sh scripts/hw.sh h gestalt btLg 2>&1 | sed -n 's/.*= 0x//p')
[ -n "$a" ] || { echo "no btLg"; exit 1; }
sh scripts/hw.sh h peek "0x$a" 12016 /tmp/btlg.bin >/dev/null
scp -q linuxbox.local:/tmp/btlg.bin /tmp/btlg.$$
python3 - /tmp/btlg.$$ "${1:-80}" <<'PY'
import struct, sys
b = open(sys.argv[1], "rb").read()
n, wraps = struct.unpack(">II", b[8:16])
t = b[16:16 + 12000]
t = t.replace(b"\0", b""); text = (t[n:].split(b"\n", 1)[-1] if wraps else b"") + t[:n]
lines = text.decode("mac_roman").split("\n")
print("\n".join(lines[-int(sys.argv[2]):]))
PY
rm -f /tmp/btlg.$$
