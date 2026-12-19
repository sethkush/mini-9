#!/bin/sh
# Test the harness the way it will be used: boot Mac OS 9 in QEMU, then do
# everything over emulated Ethernet, losing one packet in five.
#
# Works on a CLONE of images/qemu/os9hd.img, so the real image is only read.
# The image must already have a harness in Startup Items.
#   make loopback && make -C src/harness && scripts/qemu/test-harness.sh
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
pgrep -x qemu-system-ppc >/dev/null && { echo "a VM is already running" >&2; exit 1; }
RUN=$(mktemp -d /tmp/os9harness.XXXXXX)
export OS9LIVES_RUNDIR="$RUN"
H="build/harnessctl 127.0.0.1"
cp -c images/qemu/os9hd.img "$RUN/os9hd.img"; chmod u+w "$RUN/os9hd.img"
hdiutil attach -imagekey diskimage-class=CRawDiskImage "$RUN/os9hd.img" >/dev/null
# Left behind by an unclean shutdown. With it there, OS 9 checks the disk and then
# waits for a click before it opens Startup Items.
rm -f "/Volumes/MacOS9Lives/Shutdown Check"
python3 scripts/install-to-volume.py /Volumes/MacOS9Lives --startup os9lives-harness
# As if the last boot had died inside the core stage.
printf core > "/Volumes/MacOS9Lives/System Folder/Preferences/os9lives-start"
printf 'seeded line one\nseeded last line\n' > "/Volumes/MacOS9Lives/System Folder/Preferences/os9lives-start.log"
hdiutil detach /Volumes/MacOS9Lives >/dev/null

sh scripts/qemu/run-vm.sh --restartable > "$RUN/qemu.out" 2>&1 &
stop() {
	touch "$RUN/stop"
	python3 scripts/qemu/mon.py quit >/dev/null 2>&1 || true
	wait
	rm -rf "$RUN"
}
trap stop EXIT
i=0
until $H ping 2>/dev/null; do
	i=$((i + 1)); [ $i -lt 60 ] || { echo "the harness never answered" >&2; exit 1; }
done
$H cards
$H status | tee "$RUN/out"
grep -q "DIED during stage core" "$RUN/out" || { echo "the crash flag was not reported" >&2; exit 1; }
grep -q "seeded last line" "$RUN/out" || { echo "the saved log lines were not shown" >&2; exit 1; }
$H test loopback

# On the emulator the chip stage refuses the stand-in card, after two slow
# seconds, logging as it goes.
$H start > "$RUN/out" 2>&1 && { cat "$RUN/out"; echo "start should fail here" >&2; exit 1; }
cat "$RUN/out"
grep -q "slow step 8 of 8" "$RUN/out" || { echo "no stage log" >&2; exit 1; }
grep -Eq "^streamed: [1-9][0-9]* lines" "$RUN/out" || { echo "nothing streamed" >&2; exit 1; }
grep -Eq "and [1-9][0-9]* bytes saved to disk" "$RUN/out" || { echo "nothing saved" >&2; exit 1; }
# Two seconds of slow steps. On the emulator Open Transport holds the lines
# until the stage returns (nothing runs while task-level code is busy), so how
# early they arrived is printed, not required. Each was also written to disk,
# synchronously, inside the stage: getting here at all shows that works.
$H status | tee "$RUN/out"
grep -q "DIED" "$RUN/out" && { echo "the crash flag outlived a start" >&2; exit 1; }
grep -q "card: stage chip FAILED" "$RUN/out" || { echo "no stage state" >&2; exit 1; }
$H start chip && { echo "a failed stage ran again" >&2; exit 1; }
$H fetch "System Folder:Preferences:os9lives-start.log" > "$RUN/startlog"
grep -q "slow step 8 of 8" "$RUN/startlog" || { echo "the saved start log is wrong" >&2; exit 1; }

HARNESS_DROP=20 $H driver build
$H remove BCM43xxScanner
$H remove BCM43xxScanner && { echo "removed twice" >&2; exit 1; }
$H remove os9lives-harness startup && { echo "the harness removed itself" >&2; exit 1; }
HARNESS_DROP=20 $H driver build
# Several pieces, with losses: the driver as installed must come back intact.
HARNESS_DROP=20 $H fetch "System Folder:Extensions:BCM43xx.ndrv" "$RUN/ndrv"
cmp "$RUN/ndrv" build/BCM43xx.pef || { echo "fetch damaged the file" >&2; exit 1; }
$H fetch "No Such File" && { echo "fetched a file that is not there" >&2; exit 1; }
HARNESS_DROP=20 $H update build/os9lives-harness.bin
$H test loopback
echo "harness test passed"
