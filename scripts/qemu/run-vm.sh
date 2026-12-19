#!/bin/sh
# Launch the Mac OS 9 guest.
#
#   scripts/qemu/run-vm.sh              boot the installed hard disk
#   scripts/qemu/run-vm.sh --cd         also attach the installer ISO and boot it
#
# Headless with VNC on 127.0.0.1:5901 and a monitor socket, so the host tooling
# in this directory can screenshot and drive it. -device rtl8139 is the stand-in
# for the AirPort card: it is the one PCI device in a mac99 machine that OS 9 has
# no driver for, so our NDRV can claim it uncontested.
#
# -device sungem is the debug channel: Apple's built-in Ethernet, which OS 9 has
# a driver for. User-mode networking lets the guest send UDP to the host at
# 10.0.2.2 without any bridge or tap setup. The relay sends log lines there;
# the host runs host/udp-log-listener.sh to receive them.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
RUNDIR="${OS9LIVES_RUNDIR:-$ROOT/images/qemu}"
HD="$RUNDIR/os9hd.img"
ISO="$ROOT/images/Mac-OS-9.2.2-Unsupported-G4s.iso"

[ -f "$HD" ] || { echo "no disk image at $HD"; exit 1; }
if mount | grep -q '/Volumes/MacOS9Lives'; then
	echo "refusing to start: /Volumes/MacOS9Lives is mounted on the host." >&2
	echo "Run: hdiutil detach /Volumes/MacOS9Lives" >&2
	exit 1
fi

rm -f "$RUNDIR/monitor.sock"
CD="${1:-}"      # read before "set --" below replaces the arguments
DBGNET="${OS9LIVES_DBGNET:-1}"
set -- -M mac99,via=pmu -m 512 \
	-drive "file=$HD,format=raw,media=disk,if=ide,index=0" \
	-device rtl8139 \
	-g "${OS9LIVES_QEMU_DISPLAY:-1024x768x32}" -display none -vnc 127.0.0.1:1 \
	-monitor "unix:$RUNDIR/monitor.sock,server,nowait"
if [ "$DBGNET" = "1" ]; then
	set -- "$@" -netdev user,id=dbgnet,hostfwd=udp::9009-:9009 \
	            -device sungem,netdev=dbgnet
fi
if [ "$CD" = "--cd" ]; then
	set -- "$@" -drive "file=$ISO,format=raw,media=cdrom,if=ide,index=1" -boot d
fi
echo "starting qemu (vnc 127.0.0.1:5901, monitor $RUNDIR/monitor.sock)"
# Firmware messages land here. OS9LIVES_QEMU_ARGS adds options without editing.
set -- "$@" -serial "file:$RUNDIR/serial.log" ${OS9LIVES_QEMU_ARGS:-}

# QEMU's firmware hangs on a warm reset once OS 9 has run, with or without our
# driver installed. So for testing restarts, --restartable turns each guest
# reset into a cold start. To stop it: touch $RUNDIR/stop, then quit QEMU.
if [ "$CD" = "--restartable" ]; then
	rm -f "$RUNDIR/stop"
	while [ ! -f "$RUNDIR/stop" ]; do
		rm -f "$RUNDIR/monitor.sock"
		qemu-system-ppc "$@" -action reboot=shutdown || exit 1
		echo "guest reset or shut down at $(date +%T)"
		sleep 1
	done
	exit 0
fi
exec qemu-system-ppc "$@"
