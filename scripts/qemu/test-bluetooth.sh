#!/bin/sh
# os9lives Bluetooth (the HID host) and its Control Strip module in QEMU.
# QEMU has no Bluetooth module, so this checks what it can: startup with the
# host in the Extensions folder, the host running and publishing its control
# block, and the strip module drawn.
#
#   make harness harnessctl btd btstrip && scripts/qemu/test-bluetooth.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9bt.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
V=/Volumes/MacOS9Lives
rm -f "$V/Shutdown Check"
python3 -I - "$ROOT" "$V/System Folder" <<'PY'
import importlib.util, sys, glob, os
root, sf = sys.argv[1:]
spec = importlib.util.spec_from_file_location('itv', root + '/scripts/install-to-volume.py')
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
for old in glob.glob(sf + '/Startup Items/os9lives-*'):
    os.remove(old)
print(m.unpack_macbinary(root + '/build/os9lives-harness.bin', sf + '/Startup Items/os9lives-harness'))
print(m.unpack_macbinary(root + '/build/os9lives-Bluetooth.bin', sf + '/Extensions/os9lives Bluetooth'))
print(m.unpack_macbinary(root + '/build/BluetoothStrip.bin', sf + '/Control Strip Modules/os9lives Bluetooth'))
PY
hdiutil detach "$V" >/dev/null

sh scripts/qemu/run-vm.sh > "$RUN/qemu.out" 2>&1 &
mon() { python3 scripts/qemu/mon.py "$@"; }
shot() {
	mon "screendump $RUN/$1.ppm" >/dev/null 2>&1 &&
	sips -s format png "$RUN/$1.ppm" --out "$RUN/$1.png" >/dev/null 2>&1 &&
	echo "screen: $RUN/$1.png"
}
stop() {
	mon quit >/dev/null 2>&1 || true
	wait
	if [ "${KEEP:-0}" = 1 ]; then echo "kept $RUN"; else rm -rf "$RUN"; fi
}
trap stop EXIT

i=0
until $H ping >/dev/null 2>&1; do
	i=$((i + 1)); [ $i -lt 90 ] || { echo "no answer: did startup hang?" >&2; shot hung; exit 1; }
done
echo "PASS harness answering after boot, with os9lives Bluetooth installed"
sleep 8
$H ui move 100 100 >/dev/null 2>&1; sleep 1
shot strip
# Redraws: the menu opened and closed a few times must leave the mark as it was.
for n in 1 2 3; do $H ui click 292 467 >/dev/null 2>&1; sleep 1; $H ui type esc >/dev/null 2>&1 || $H ui click 100 100 >/dev/null 2>&1; sleep 1; done
$H ui move 100 100 >/dev/null 2>&1; sleep 1
shot strip2
python3 - "$RUN" <<'PY' || exit 1
import sys
def rd(f):
    h = open(f, 'rb').read().split(b'\n', 3); return int(h[1].split()[0]), h[3]
w, a = rd(sys.argv[1] + '/strip.ppm'); _, b = rd(sys.argv[1] + '/strip2.ppm')
blue = sum(1 for y in range(440, 480) for x in range(270, 320) if a[(y*w+x)*3+2] > 180 and a[(y*w+x)*3] < 80)
same = all(a[(y*w+x)*3:(y*w+x)*3+3] == b[(y*w+x)*3:(y*w+x)*3+3] for y in range(440, 480) for x in range(270, 320))
print(("PASS" if blue > 60 else "FAIL") + " the Bluetooth mark drawn (%d blue pixels)" % blue)
print(("PASS" if same else "FAIL") + " the mark unchanged after the menu opened and closed 3 times")
sys.exit(0 if blue > 60 and same else 1)
PY
if $H processes | grep -q "os9lives Bluetooth"; then echo "PASS the host is running"; else echo "FAIL the host is not running"; exit 1; fi
if $H gestalt btCt | tail -1 | grep -q "= 0x"; then echo "PASS control block published"; else echo "FAIL no control block"; exit 1; fi
# The Sound Manager output: no headphones here, so the sound is paced out
# and thrown away; it must take its own length, twice over (open, close, open).
for n in 1 2; do
	out=$($H sdevplay 2 2>&1 | tail -1)
	t=$(echo "$out" | sed -n 's/.*: 0, took \([0-9]*\) ticks/\1/p')
	if [ -n "$t" ] && [ "$t" -ge 100 ] && [ "$t" -le 220 ]; then echo "PASS sound through Bluetooth Audio, $t ticks for 2 s"
	else echo "FAIL sound through Bluetooth Audio: $out"; exit 1; fi
done
$H ping >/dev/null 2>&1 && echo "PASS still answering after the sound output closed" || { echo "FAIL no answer after sound"; exit 1; }
