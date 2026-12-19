#!/bin/sh
# Apple's AirPort application on our WirelessAPI library, in QEMU: the
# emulator build of the driver (rtl8139 stand-in), our library in Extensions,
# Apple's "AirPort Driver" moved to Extensions (Disabled) -- where the library
# still finds its strings and the "Other..." dialog. Launches the application
# and screenshots it; the radio cannot start on the stand-in card, so this
# checks that the application sees a card and draws its window, not a join.
#
#   make emu BUILD=build/emu && make wirelessapi harness && scripts/qemu/test-airport.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone; HOLD=1
# leaves the VM running.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9airport.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
V=/Volumes/MacOS9Lives
SF="$V/System Folder"
rm -f "$V/Shutdown Check"
python3 scripts/install-to-volume.py "$V" --build build/emu >/dev/null
mkdir -p "$SF/Extensions (Disabled)"
[ -e "$SF/Extensions/AirPort Driver" ] && mv "$SF/Extensions/AirPort Driver" "$SF/Extensions (Disabled)/"
mkdir -p "$SF/Control Strip Modules (Disabled"
[ -e "$SF/Control Strip Modules/AirPort Control Strip" ] &&
	mv "$SF/Control Strip Modules/AirPort Control Strip" "$SF/Control Strip Modules (Disabled/"
python3 -I - "$ROOT" "$SF" <<'EOF'
import importlib.util, sys, glob, os
root, sf = sys.argv[1:]
spec = importlib.util.spec_from_file_location('itv', root + '/scripts/install-to-volume.py')
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
for old in glob.glob(sf + '/Startup Items/os9lives-*'):
    os.remove(old)
print(m.unpack_macbinary(root + '/build/os9lives-harness.bin', sf + '/Startup Items/os9lives-harness'))
print(m.unpack_macbinary(root + '/build/WirelessAPI.bin', sf + '/Extensions/os9lives AirPort Extreme'))
print(m.unpack_macbinary(root + '/build/AirPortStrip.bin', sf + '/Control Strip Modules/os9lives AirPort'))
EOF
hdiutil detach "$V" >/dev/null

sh scripts/qemu/run-vm.sh --restartable > "$RUN/qemu.out" 2>&1 &
mon() { python3 scripts/qemu/mon.py "$@"; }
shot() {
	mon "screendump $RUN/$1.ppm" >/dev/null 2>&1 &&
	sips -s format png "$RUN/$1.ppm" --out "$RUN/$1.png" >/dev/null 2>&1 &&
	echo "screen: $RUN/$1.png"
}
stop() {
	touch "$RUN/stop"
	mon quit >/dev/null 2>&1 || true
	wait
	if [ "${KEEP:-0}" = 1 ]; then echo "kept $RUN"; else rm -rf "$RUN"; fi
}
trap stop EXIT

i=0
until $H ping >/dev/null 2>&1; do
	i=$((i + 1)); [ $i -lt 90 ] || { echo "no answer: did startup hang?" >&2; shot hung; exit 1; }
done
echo "harness answering after boot"
sleep 5
if [ "${RESTART:-0}" = 1 ]; then $H restart; sleep 5; fi
for f in WirelessAPI OTPortCfg\$radio OTModl\$radio; do $H wapi frag "$f" || true; done
$H wapi scan || true
$H launch "MacOS9Lives:Applications (Mac OS 9):Apple Extras:AirPort:AirPort"
sleep 15
python3 scripts/qemu/act.py click 12 140 >/dev/null      # its window, in front of the harness's
sleep 3
shot airport
$H ping | grep uptime
$H launch "MacOS9Lives:System Folder:Control Panels:TCP/IP" || true
sleep 10
shot tcpip
if [ "${HOLD:-0}" = 1 ]; then
	trap - EXIT
	echo "VM left running: OS9LIVES_RUNDIR=$RUN; stop with: touch $RUN/stop; OS9LIVES_RUNDIR=$RUN python3 scripts/qemu/mon.py quit"
fi
