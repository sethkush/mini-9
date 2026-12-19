#!/bin/sh
# Smoke test for Mini Sound Enabler in plain QEMU (no sound hardware):
# does it load at startup without hanging, stay resident, publish its status,
# and leave the Mac usable? Sound levels need real hardware or a QEMU with
# the screamer device; this checks only what would cost a trip to the mini.
#
#   make harnessctl && scripts/qemu/test-sound.sh "PATH/Mini Sound Enabler.bin"
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
EXT=$1
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9sound.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
V=/Volumes/MacOS9Lives
rm -f "$V/Shutdown Check"
python3 -I - "$ROOT" "$EXT" "$V/System Folder" <<'EOF'
import importlib.util, sys, glob, os
root, ext, sf = sys.argv[1:]
spec = importlib.util.spec_from_file_location('itv', root + '/scripts/install-to-volume.py')
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
for old in glob.glob(sf + '/Startup Items/os9lives-*') + glob.glob(sf + '/Extensions/Mini Sound Enabler*'):
    os.remove(old)
print(m.unpack_macbinary(root + '/build/os9lives-harness.bin', sf + '/Startup Items/os9lives-harness'))
print(m.unpack_macbinary(ext, sf + '/Extensions/Mini Sound Enabler'))
EOF
hdiutil detach "$V" >/dev/null

sh scripts/qemu/run-vm.sh > "$RUN/qemu.out" 2>&1 &
shot() {
	python3 scripts/qemu/mon.py "screendump $RUN/$1.ppm" >/dev/null 2>&1 &&
	sips -s format png "$RUN/$1.ppm" --out "$RUN/$1.png" >/dev/null 2>&1 &&
	echo "screen: $RUN/$1.png"
}
stop() {
	python3 scripts/qemu/mon.py quit >/dev/null 2>&1 || true
	wait
	if [ "${KEEP:-0}" = 1 ]; then echo "kept $RUN"; else rm -rf "$RUN"; fi
}
trap stop EXIT

i=0
until $H ping >/dev/null 2>&1; do
	i=$((i + 1)); [ $i -lt 90 ] || { echo "no answer: did startup hang?" >&2; shot hung; exit 1; }
done
echo "harness answering after boot"
$H gestalt sysv
$H gestalt sysv 16 || true          # not a pointer: must refuse, not crash
$H gestalt MmAf 368 > "$RUN/mmaf.txt"
python3 -I scripts/sound-status.py < "$RUN/mmaf.txt"
sleep 20
$H ping | grep uptime              # still alive 20 s later
shot desktop
