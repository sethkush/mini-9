#!/bin/sh
# Does a crash look after itself? Installs MacsBug and the os9lives macros
# through the harness, restarts, crashes the Mac on purpose, and expects it to
# write StdLog, restart by itself, and hand the log back.
#
#   make loopback && make harnessctl && scripts/fetch-macsbug.sh && scripts/qemu/test-macsbug.sh [trap|access]
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone for a look.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
HOW=${1:-trap}
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
[ -f build/MacsBug.bin ] || { echo "run scripts/fetch-macsbug.sh first" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9macsbug.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
rm -f "/Volumes/MacOS9Lives/Shutdown Check"
python3 scripts/install-to-volume.py /Volumes/MacOS9Lives --startup os9lives-harness >/dev/null
hdiutil detach /Volumes/MacOS9Lives >/dev/null

sh scripts/qemu/run-vm.sh --restartable > "$RUN/qemu.out" 2>&1 &
shot() {
	python3 scripts/qemu/mon.py "screendump $RUN/$1.ppm" >/dev/null 2>&1 &&
	sips -s format png "$RUN/$1.ppm" --out "$RUN/$1.png" >/dev/null 2>&1 &&
	echo "screen: $RUN/$1.png"
}
stop() {
	touch "$RUN/stop"
	python3 scripts/qemu/mon.py quit >/dev/null 2>&1 || true
	wait
	if [ "${KEEP:-0}" = 1 ]; then echo "kept $RUN"; else rm -rf "$RUN"; fi
}
trap stop EXIT

up() {   # wait for an answer
	i=0
	until $H ping >/dev/null 2>&1; do
		i=$((i + 1)); [ $i -lt 90 ] || { echo "no answer" >&2; return 1; }
	done
}

up
$H install build/MacsBug.bin system
$H install build/os9lives-macsbug.bin macsbug
$H restart || { shot after-install-restart; exit 1; }
up
$H status | head -5           # answering after boot: no restart loop
s1=$($H ping | grep session); sleep 20
[ "$($H ping | grep session)" = "$s1" ] || { echo "it restarted by itself" >&2; exit 1; }
$H crash "$HOW"
$H wait 400 || { shot after-crash; exit 1; }
for p in "Desktop Folder:StdLog" "StdLog"; do
	if $H fetch "$p" "$RUN/StdLog" 2>/dev/null; then
		echo "StdLog found at \"$p\""
		head -c 1500 "$RUN/StdLog" | LC_ALL=C tr '\r' '\n'
		echo
		echo "macsbug test passed"
		exit 0
	fi
done
echo "the Mac restarted but no StdLog was found" >&2
exit 1
