#!/bin/sh
# os9lives -- full build-install-boot-read cycle
#
# Does everything the emulator iteration loop needs in one command:
#   1. Build (make emu)
#   2. Mount the disk image
#   3. Install driver + tools + probe as startup item
#   4. Unmount
#   5. Boot QEMU (headless)
#   6. Wait for QEMU to exit (probe calls ShutDwnPower)
#   7. Mount again
#   8. Extract and print the driver log from the probe report
#   9. Unmount
#
# The SimpleText "too large" dialog blocks ShutDwnPower, so this script
# also runs a background watcher that dismisses it via VNC automation.
#
# Usage:
#   scripts/qemu/cycle.sh              # full cycle
#   scripts/qemu/cycle.sh --skip-build # skip make, just install and boot
#   scripts/qemu/cycle.sh --log-only   # just mount, print log, unmount

set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
cd "$ROOT"

HD="images/qemu/os9hd.img"
VOLUME="/Volumes/MacOS9Lives"
REPORT="$VOLUME/System Folder/Startup Items/os9lives-probe.txt"

die() { echo "FATAL: $*" >&2; exit 1; }

mount_image() {
    if mount | grep -q "$VOLUME"; then
        echo "already mounted"
        return
    fi
    hdiutil attach -imagekey diskimage-class=CRawDiskImage "$HD" > /dev/null \
        || die "hdiutil attach failed"
    echo "mounted $VOLUME"
}

unmount_image() {
    if ! mount | grep -q "$VOLUME"; then return; fi
    hdiutil detach "$VOLUME" > /dev/null || die "hdiutil detach failed"
    echo "unmounted"
}

print_driver_log() {
    if [ ! -f "$REPORT" ]; then
        echo "no probe report found"
        return
    fi
    echo ""
    echo "=== DRIVER LOG ==="
    # Print everything between the LAST "driver output follows" and its "--- end"
    awk '
        /--- driver output follows ---/ { buf=""; capture=1; next }
        capture && /--- end/ { capture=0; last=buf; next }
        capture { buf = buf $0 "\n" }
        END { if (last != "") printf "%s", last }
    ' "$REPORT"
    echo "=== END ==="
}

dismiss_simpletext() {
    # Background: poll for the SimpleText dialog and dismiss it
    (
        sleep 60  # give the probe time to run
        for i in $(seq 1 60); do
            if ! pgrep -f qemu-system-ppc > /dev/null 2>&1; then break; fi
            python3 scripts/qemu/act.py click 451 191 > /dev/null 2>&1 || true
            sleep 5
        done
    ) &
    DISMISS_PID=$!
}

kill_dismiss() {
    if [ -n "${DISMISS_PID:-}" ]; then
        kill "$DISMISS_PID" 2>/dev/null || true
        wait "$DISMISS_PID" 2>/dev/null || true
    fi
}

# --- main ---

case "${1:-}" in
    --log-only)
        mount_image
        print_driver_log
        unmount_image
        exit 0
        ;;
    --skip-build)
        ;;
    *)
        echo "building..."
        make emu > /dev/null 2>&1 || die "make emu failed"
        echo "build OK"
        ;;
esac

# Refuse if QEMU is already running
if pgrep -f qemu-system-ppc > /dev/null 2>&1; then
    die "QEMU is already running"
fi

# Repair the volume before mounting. An ungraceful QEMU exit leaves the HFS+
# journal dirty, which (a) causes macOS to mount read-only and (b) makes OS 9
# show the "improper shutdown" dialog that blocks ShutDwnPower. fsck_hfs
# clears the dirty bit and replays the journal, fixing both.
echo "repairing volume..."
fsck_hfs -fy "$HD" > /dev/null 2>&1 || true

mount_image
echo "installing..."
python3 scripts/install-to-volume.py "$VOLUME" --startup os9lives-probe \
    2>&1 | grep -E 'Extensions/|Startup|os9lives/' | sed 's/^/  /'
unmount_image

echo "booting QEMU..."
scripts/qemu/run-vm.sh &
QEMU_PID=$!

# Wait for QEMU to be ready, then start the dialog dismisser
sleep 3
dismiss_simpletext

echo "waiting for probe to finish..."
wait "$QEMU_PID" 2>/dev/null || true
kill_dismiss

echo "QEMU exited"

mount_image
print_driver_log
unmount_image

echo "done"
