#!/bin/sh
# The Bluetooth headset's earpiece as a sound output, in QEMU (no radio):
# with btCt devFlags 8, btd registers the output as "Test Headset" with a
# pretend voice link that takes the earpiece ring at 8 kHz. Checks that no
# output is there without it, that one comes, that a 3 s tone plays through
# it in real time and reaches the pretend link loud, and that it goes when
# the flag is cleared. The real call is tested on the mini.
#
#   make harness harnessctl btd && scripts/qemu/test-btear.sh
#
# Works on a clone of images/qemu/os9hd.img. KEEP=1 keeps the clone.
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9ear.XXXXXX)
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
btlog() {
	a=$($H gestalt btLg 2>&1 | sed -n 's/.*= 0x//p')
	[ -n "$a" ] || { echo "(no btLg)"; return; }
	$H peek "0x$a" 12016 "$RUN/btlg.bin" >/dev/null 2>&1
	python3 - "$RUN/btlg.bin" <<'PY'
import struct, sys
b = open(sys.argv[1], "rb").read()
n, wraps = struct.unpack(">II", b[8:16])
t = b[16:16 + 12000].replace(b"\0", b"")
text = (t[n:].split(b"\n", 1)[-1] if wraps else b"") + t[:n]
sys.stdout.write(text.decode("mac_roman"))
PY
}
fail() { echo "FAIL $*"; btlog | tail -25 | sed 's/^/  log: /'; shot fail; exit 1; }

wait_up
echo "PASS harness answering after boot"
sleep 12
P=$($H sdevplay 1 hs 2>&1 || true); echo "  $P"
echo "$P" | grep -q "no Bluetooth sound output" && echo "PASS no earpiece output with no headset" || fail "an earpiece output with no headset"
$H gpoke btCt 1156 00000008 >/dev/null 2>&1 || true
sleep 14
btlog | grep -q '"Test Headset" is a sound output' && echo "PASS registered as Test Headset" || fail "not registered"
P=$($H sdevplay 3 hs 2>&1 || true); echo "  $P"
echo "$P" | grep -q "through the earpiece: 0" && echo "PASS played" || fail "play"
t=$(echo "$P" | sed -n 's/.*took \([0-9]*\) ticks.*/\1/p')
[ -n "$t" ] && [ "$t" -ge 170 ] && [ "$t" -le 240 ] && echo "PASS real time ($t ticks for 3 s)" || fail "not real time ($t ticks)"
sleep 2
L=$(btlog | grep -E "earpiece" | tail -6); echo "$L" | sed 's/^/  log: /'
n=$(echo "$L" | sed -n 's/.*test link: took \([0-9]*\) samples, peak \([0-9]*\).*/\1 \2/p' | tail -1)
set -- $n
[ "${1:-0}" -ge 22000 ] && echo "PASS the pretend link took ${1} samples (24000 = 3 s)" || fail "took ${1:-?}"
[ "${2:-0}" -ge 4000 ] && echo "PASS loud at the link (peak ${2})" || fail "quiet at the link (peak ${2:-?})"
echo "$L" | grep -q "runs dry" && { d=$(echo "$L" | sed -n 's/.*, \([0-9]*\) runs dry.*/\1/p' | tail -1); [ "${d:-9}" -le 2 ] && echo "PASS ring ran dry $d times" || fail "ring ran dry $d times"; }
# Chosen in the Sound control panel (Output: the third row, after
# "Bluetooth Audio" and "Built-in"), then taken away: the default output
# goes back to Built-in, at once and for the next startup.
$H launch "MacOS9Lives:System Folder:Control Panels:Sound" >/dev/null 2>&1 || true
sleep 5; $H ui front Sound >/dev/null 2>&1 || true; sleep 1
$H ui click 275 66 >/dev/null 2>&1 || true; sleep 2
$H ui click 190 177 >/dev/null 2>&1 || true; sleep 2
shot chosen
I=$($H sdevinfo o9hs hmap list 2>&1 || true); echo "$I" | sed 's/^/  /'
echo "$I" | grep -q "count 0, handle" && echo "PASS answers the speaker map (no Balance slider)" || fail "speaker map"
$H ui type cmd q >/dev/null 2>&1 || true; sleep 3
L=$($H sdevlist 2>&1 || true); echo "$L" | sed 's/^/  /'
echo "$L" | grep -q "Test Headset  (default)" && echo "PASS chosen as the default output in the Sound control panel" || fail "not the default"
$H gpoke btCt 1156 00000000 >/dev/null 2>&1 || true
sleep 12        # with no module here, btd looks every 10 s
L=$($H sdevlist 2>&1 || true); echo "$L" | sed 's/^/  /'
echo "$L" | grep -q "Built-in  (default)" && echo "PASS the default output is Built-in again" || fail "default output not put back"

P=$($H sdevplay 1 hs 2>&1 || true); echo "  $P"
echo "$P" | grep -q "no Bluetooth sound output" && echo "PASS gone when the flag is cleared" || fail "still registered"
$H gpoke btCt 1156 00000008 >/dev/null 2>&1 || true
sleep 3
shot desktop
$H restart >/dev/null 2>&1 || true
sleep 20
wait_up
echo "PASS restarted (with an earpiece output registered) and answering"
L=$($H sdevlist 2>&1 || true); echo "$L" | sed 's/^/  /'
echo "$L" | grep -q "Built-in  (default)" && echo "PASS Built-in is still the default output after the restart" || fail "default output after restart"
