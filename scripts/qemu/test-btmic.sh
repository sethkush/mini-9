#!/bin/sh
# The Bluetooth headset microphone in QEMU: btd installs the sound input
# driver .BtMic at startup; it is listed as a sound input only while a
# paired headset is chosen for it, and there is no Bluetooth module here, so
# never. Checks the shared block (Gestalt btMc), that the input list has no
# headset, that the harness's "record" says so, startup and restart. The
# rest (listing, recording) is tested on the mini.
#
#   make harness harnessctl btd && scripts/qemu/test-btmic.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9mic.XXXXXX)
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
check() {
	a=$($H gestalt btMc 2>&1 | sed -n 's/.*= 0x//p')
	[ -n "$a" ] && echo "PASS driver installed, shared block at 0x$a" || { echo "FAIL no btMc"; shot nobtmc; exit 1; }
	L=$($H record list 2>&1 || true)
	echo "$L" | sed 's/^/  /'
	echo "$L" | grep -q "input 1:" && echo "PASS the other inputs still listed" || echo "FAIL no inputs at all"
	[ "$(echo "$L" | grep -c "input [0-9]")" = 1 ] && echo "PASS no headset input with no headset chosen" || { echo "FAIL a headset input with none chosen"; exit 1; }
	R=$($H record 2 2>&1 || true); echo "  $R"
	echo "$R" | grep -q "no headset is a sound input" && echo "PASS recording says no headset is chosen" || { echo "FAIL record"; exit 1; }
}

wait_up
echo "PASS harness answering after boot"
sleep 10
check
shot desktop
$H restart >/dev/null 2>&1 || true
sleep 20
wait_up
echo "PASS restarted and answering"
sleep 10
check
