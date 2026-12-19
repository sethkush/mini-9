#!/bin/sh
# os9lives Bluetooth Serial in QEMU: the startup code installs .BtIn/.BtOut and
# registers the port with the Communications Resource Manager. No Bluetooth
# module here, so no link; this checks startup, the shared block (Gestalt
# btSP), and restart.
#
#   make harness harnessctl btd btserial && scripts/qemu/test-btserial.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9ser.XXXXXX)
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
print(m.unpack_macbinary(root + '/build/Bluetooth-Serial.bin', sf + '/Extensions/Bluetooth Serial'))
PY
hdiutil detach "$V" >/dev/null

sh scripts/qemu/run-vm.sh --restartable > "$RUN/qemu.out" 2>&1 &
mon() { python3 scripts/qemu/mon.py "$@"; }
shot() {
	mon "screendump $RUN/$1.ppm" >/dev/null 2>&1 &&
	sips -s format png "$RUN/$1.ppm" --out "$RUN/$1.png" >/dev/null 2>&1 &&
	echo "screen: $RUN/$1.png"
}
stop() {
	touch "$RUN/stop"       # --restartable: quitting would start it again otherwise
	mon quit >/dev/null 2>&1 || true
	wait
	if [ "${KEEP:-0}" = 1 ]; then echo "kept $RUN"; else rm -rf "$RUN"; fi
}
trap stop EXIT
wait_up() {
	i=0
	until $H ping >/dev/null 2>&1; do
		i=$((i + 1)); [ $i -lt 90 ] || { echo "FAIL no answer: did startup hang?" >&2; shot hung; exit 1; }
	done
}
# The shared block's fields, at their PowerPC offsets (btserial.h).
block() {
	a=$($H gestalt btSP 2>&1 | sed -n 's/.*= 0x//p')
	[ -n "$a" ] || { echo "no btSP"; return 1; }
	$H peek "0x$a" 132 "$RUN/sp.bin" >/dev/null 2>&1
	python3 - "$RUN/sp.bin" <<'PY'
import struct, sys
b = open(sys.argv[1], 'rb').read()
magic, ver, length = struct.unpack('>III', b[:12])
hostPresent, = struct.unpack('>I', b[20:24])
inOpen, outOpen, dtr = struct.unpack('>III', b[40:52])
unknown, last = struct.unpack('>Ih', b[84:90])
connected, = struct.unpack('>I', b[92:96])
installed, inRef, outRef, err = struct.unpack('>Ihhi', b[120:132])
print(f"magic {magic:08x} version {ver} length {length} host {hostPresent} "
      f"open {inOpen}/{outOpen} dtr {dtr} connected {connected} unknown {unknown} last {last} "
      f"installed {installed} refnums {inRef} {outRef} err {err}")
PY
}

wait_up
echo "PASS harness answering after boot, with Bluetooth Serial installed"
sleep 8
B=$(block) || { echo "FAIL $B"; shot desktop; exit 1; }
echo "  block: $B"
echo "$B" | grep -q "installed 1 " && echo "PASS drivers installed" || { echo "FAIL drivers not installed"; shot desktop; exit 1; }
echo "$B" | grep -q " err 0" && echo "PASS no install error" || echo "FAIL install error"
shot desktop
$H restart >/dev/null 2>&1 || true
sleep 20
wait_up
echo "PASS restarted and answering"
