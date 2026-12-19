#!/bin/sh
# The USB mouse driver in QEMU: QEMU's usb-mouse (0627:0001) on the mac99's
# OHCI, driven from the monitor. Checks that the driver loads at startup and
# owns the interface, that motion moves the pointer, that a right click is a
# control-click (contextual menu on the desktop -- see the screenshot), and
# that the wheel is counted.
#
#   make harnessctl && make -C src/usbmouse QEMU=1 && scripts/qemu/test-usbmouse.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
DRV=${1:-build/USB-Mouse-QEMU.bin}
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9mouse.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
V=/Volumes/MacOS9Lives
rm -f "$V/Shutdown Check"
python3 -I - "$ROOT" "$DRV" "$V/System Folder" <<'EOF'
import importlib.util, sys, glob, os
root, drv, sf = sys.argv[1:]
spec = importlib.util.spec_from_file_location('itv', root + '/scripts/install-to-volume.py')
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
for old in glob.glob(sf + '/Startup Items/os9lives-*') + glob.glob(sf + '/Extensions/os9lives USB Mouse*'):
    os.remove(old)
print(m.unpack_macbinary(root + '/build/os9lives-harness.bin', sf + '/Startup Items/os9lives-harness'))
print(m.unpack_macbinary(drv, sf + '/Extensions/os9lives USB Mouse'))
for extra in os.environ.get('EXTRA', '').split(':'):
    if extra:
        print(m.unpack_macbinary(extra, sf + '/Extensions/' + os.path.basename(extra)[:-4].replace('-', ' ')))
EOF
hdiutil detach "$V" >/dev/null

OS9LIVES_QEMU_ARGS="-usb -device usb-mouse,id=um ${OS9LIVES_QEMU_ARGS:-}" \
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
echo "harness answering after boot"
sleep 5
status() { $H gestalt GtMs 80 | tail -n +2 | python3 -I scripts/usbmouse-status.py; }
mouse() {       # the pointer, from the low-memory global Mouse ($830: v, h)
	$H peek 0x830 4 "$RUN/m.bin" >/dev/null &&
	python3 -I -c 'import struct,sys; v,h=struct.unpack(">hh",open(sys.argv[1],"rb").read()); print("pointer at", h, v)' "$RUN/m.bin"
}
status
if [ "${HOLD:-0}" = 1 ]; then       # leave the VM up for driving by hand
	trap - EXIT
	echo "VM left running: OS9LIVES_RUNDIR=$RUN; stop with: OS9LIVES_RUNDIR=$RUN python3 scripts/qemu/mon.py quit"
	exit 0
fi
mon "info usb" "info mice"
# The USB mouse is the one QEMU names "QEMU HID Mouse"; send it the events.
idx=$(mon "info mice" | sed -n 's/^[ *]*Mouse #\([0-9]*\): QEMU HID Mouse.*/\1/p' | head -n 1)
[ -n "$idx" ] && mon "mouse_set $idx" >/dev/null
mouse
mon "mouse_move 40 30" "mouse_move 40 30" >/dev/null
sleep 1
mouse
status
# Onto the empty desktop, and click it so the Finder is in front.
mon "mouse_move 60 60" "mouse_move 60 60" "mouse_move 60 60" "mouse_move 30 40" >/dev/null
sleep 1
mouse
mon "mouse_button 1" "mouse_button 0" >/dev/null
sleep 2
shot before-right
mon "mouse_button 2" >/dev/null
sleep 2
shot right-held     # the Finder's contextual menu should be open
# While a menu is tracked, background apps (the harness) get no time:
# release first, then ask.
mon "mouse_button 0" >/dev/null
sleep 2
status
mon "mouse_move 0 0 1" "mouse_move 0 0 1" "mouse_move 0 0 -1" >/dev/null
sleep 1
status
$H peek 0x174 16 "$RUN/k.bin" >/dev/null && od -An -tx1 "$RUN/k.bin" | sed 's/^/KeyMap after release:/'
$H ping | grep uptime
# Another pointing device coming and going (on the mini: the Bluetooth module
# restarting) changes the Cursor Device Manager's list; the driver makes its
# cursor device again, and the pointer must still follow our mouse.
moved() {       # move our mouse, report whether the pointer followed
	[ -n "$idx" ] && mon "mouse_set $idx" >/dev/null
	a=$(mouse); mon "mouse_move 25 0" "mouse_move 25 0" >/dev/null; sleep 1; b=$(mouse)
	mon "mouse_move -25 0" "mouse_move -25 0" >/dev/null; sleep 1
	if [ "$a" != "$b" ]; then echo "PASS $1: pointer followed ($a -> $b)"; else echo "FAIL $1: pointer stayed ($a)"; fi
}
mon "device_add usb-mouse,id=um2" >/dev/null; sleep 6
moved "second mouse added"
mon "device_del um2" >/dev/null; sleep 6
moved "second mouse removed"
status | grep renewals
