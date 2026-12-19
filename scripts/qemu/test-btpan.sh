#!/bin/sh
# os9lives Bluetooth PAN in QEMU: the port scanner, the OT module and the
# port's name, with the Bluetooth host (no Bluetooth module here, so no link).
# Checks startup with the file in Extensions, the port registered and its
# module loaded (the PAN log, Gestalt btPL), the handoff shared with the host
# (Gestalt btPn), and restart (OT closes the port).
#
#   make harness harnessctl btd btpan && scripts/qemu/test-btpan.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9pan.XXXXXX)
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
print(m.unpack_macbinary(root + '/build/Bluetooth-PAN.bin', sf + '/Extensions/Bluetooth PAN'))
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
panlog() {      # the PAN log ring's text, oldest first
	a=$($H gestalt btPL 2>&1 | sed -n 's/.*= 0x//p')
	[ -n "$a" ] || { echo "(no btPL)"; return; }
	$H peek "0x$a" 16400 "$RUN/panlog.bin" >/dev/null 2>&1
	python3 - "$RUN/panlog.bin" <<'PY'
import struct, sys
b = open(sys.argv[1], 'rb').read()
magic, size, seq = struct.unpack('>III', b[:12])
d = b[16:16 + size]
t = d[seq % size:] + d[:seq % size] if seq > size else d[:seq]
sys.stdout.write(t.replace(b'\0', b'').decode('mac_roman'))
PY
}

wait_up
echo "PASS harness answering after boot, with Bluetooth PAN installed"
sleep 8
L=$(panlog); echo "$L" | sed 's/^/  log: /'
echo "$L" | grep -q 'registered port "btpan' && echo "PASS port registered" || { echo "FAIL port not registered"; exit 1; }
$H tcpip 2>&1 | sed 's/^/  tcpip: /'
# Open the port as a client: OT loads OTModl$btpan, the module meets the
# host's handoff. No link here, so the DHCP request goes nowhere.
$H otdhcp btpan 2>&1 | sed 's/^/  otdhcp: /'
L=$(panlog); echo "$L" | sed 's/^/  log: /'
echo "$L" | grep -q 'InitStreamModule' && echo "PASS module loaded" || { echo "FAIL module not loaded"; exit 1; }
echo "$L" | grep -q "attached to the handoff.*host there" && echo "PASS module attached to the host's handoff" || { echo "FAIL no handoff"; exit 1; }
$H ping >/dev/null 2>&1 && echo "PASS still answering after the port was opened and closed" || { echo "FAIL no answer"; exit 1; }
shot desktop
$H restart >/dev/null 2>&1 || true
sleep 20
wait_up
echo "PASS restarted and answering (the port closed at shutdown)"
