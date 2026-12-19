#!/bin/sh
# Scroll Wheel + the USB mouse driver in QEMU. Opens the System Folder (list
# view, 36 items) and rolls the wheel over it. Every step checks that the list
# moved as it should, and then that nothing was left behind: the button reads
# up, no press of ours is on, neither safety path had to end a press, and the
# pointer still goes where it is sent. Then a stress run (fast turns mixed with
# pointer moves), a roll over the desktop (nothing may happen), and a real
# click.
#
#   make harnessctl usbmouse scrollwheel && scripts/qemu/test-scrollwheel.sh
#
# Positions are for the stock os9hd.img desktop (640x480, disk icon at the
# top right, System Folder window where the Finder last left it).
set -eu
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
cd "$ROOT"
out=$(HOLD=1 EXTRA=build/Scroll-Wheel.bin sh scripts/qemu/test-usbmouse.sh 2>&1)
RUN=$(printf '%s\n' "$out" | sed -n 's/^VM left running: OS9LIVES_RUNDIR=\([^;]*\);.*/\1/p')
[ -n "$RUN" ] || { printf '%s\n' "$out"; echo "the VM did not come up" >&2; exit 1; }
export OS9LIVES_RUNDIR="$RUN"
stop() { python3 scripts/qemu/mon.py quit >/dev/null 2>&1 || true; sleep 2; [ "${KEEP:-0}" = 1 ] && echo "kept $RUN" || rm -rf "$RUN"; }
trap stop EXIT
P() { python3 -I scripts/qemu/pointer.py "$@"; }
H="build/harnessctl 127.0.0.1"
shot() { python3 scripts/qemu/mon.py "screendump $RUN/$1.ppm" >/dev/null; }
fail() { echo "FAIL: $*" >&2; shot fail; KEEP=1; exit 1; }
# Hash of the list's name column (x 10..200, y 90..250); the pointer stays
# out of it, in the date column.
region() {
	python3 -I - "$RUN/$1.ppm" <<'EOF'
import sys, hashlib
d = open(sys.argv[1], 'rb').read()
parts = d.split(b'\n', 3)          # P6, size, maxval, pixels (no comments from QEMU)
w, h = map(int, parts[1].split()); px = parts[3]
rows = b''.join(px[(y * w + 10) * 3:(y * w + 200) * 3] for y in range(90, 250))
print(hashlib.sha1(rows).hexdigest())
EOF
}
snap() { shot "$1"; region "$1"; }

# Scroll Wheel's status, by name.
FIELDS="version calls clicks dropped nobar lastpart installed pages notches byTimer byCap byFilter ptrKept pressOn"
st() {
	$H gestalt GtSw 56 | tail -n +2 | tr -d '\n' | python3 -I -c '
import sys
names = sys.argv[1].split()
b = bytes(int(x, 16) for x in sys.stdin.read().split())
v = [int.from_bytes(b[i:i+4], "big", signed=True) for i in range(0, len(b), 4)]
print(" ".join("%s=%d" % kv for kv in zip(names, v)))' "$FIELDS"
}
get() { st | tr ' ' '\n' | sed -n "s/^$1=//p"; }
mbstate() { $H peek 0x172 1 "$RUN/b.bin" >/dev/null; od -An -tx1 "$RUN/b.bin" | tr -d ' \n'; }
near() { [ $(( ($1 - $3) * ($1 - $3) + ($2 - $4) * ($2 - $4) )) -le 18 ]; }

# After every step: nothing left behind.
clean() {
	sleep 1
	[ "$(mbstate)" = 80 ] || fail "$1: the button reads down (MBState $(mbstate))"
	[ "$(get pressOn)" = 0 ] || fail "$1: a press of ours is still on"
	[ "$(get byCap)" = 0 ] || fail "$1: the timer's hard cap had to end a press"
	[ "$(get byFilter)" = 0 ] || fail "$1: the event filter had to end a press"
	[ "$(get pages)" = 0 ] || fail "$1: a page click was made"
	here=$(P where)
	to=$(P goto 250 300); near $to 250 300 || fail "$1: the pointer did not follow (at $to)"
	back=$(P goto 330 180); near $back 330 180 || fail "$1: the pointer did not come back (at $back)"
	echo "  clean: button up, no press on, pointer free ($here -> $to -> $back)"
}

P goto 600 50 >/dev/null; P click 2; sleep 3      # the disk
P goto 330 88 >/dev/null; P click 2; sleep 4      # System Folder
P goto 330 180 >/dev/null
[ "$(get version)" = 3 ] || fail "Scroll Wheel 1.1 is not the one loaded: $(st)"
echo "loaded: $(st)"
P wheel 30 0; sleep 4                              # the list's real top
top=$(snap top)

# 1. One notch down: exactly 3 clicks, and the list moves.
c0=$(get clicks)
c0=$(get clicks)
P wheel -1; sleep 2
one=$(snap one)
c1=$(get clicks)
echo "one notch down: $((c1 - c0)) clicks; $(st)"
[ "$one" != "$top" ] || fail "one notch: the list did not move"
[ $((c1 - c0)) = 3 ] || fail "one notch: $((c1 - c0)) clicks, not 3"
clean "one notch"

# 2. One notch up: back exactly where it started.
P wheel 1; sleep 2
[ "$(snap back)" = "$top" ] || fail "one notch up did not undo one notch down"
echo "one notch up: back at the top"
clean "one up"

# 3. A quick turn down, 5 notches 50 ms apart; then a spin up, 15 at once,
#    which must reach the top again (arrow clicks only).
P wheel -5 0.05; sleep 3
[ "$(snap turn)" != "$top" ] || fail "quick turn: the list did not move"
echo "quick turn down: moved; $(st)"
clean "quick turn"
P wheel 15 0; sleep 4
[ "$(snap spin)" = "$top" ] || fail "a spin up did not get back to the top"
echo "fast spin up: back at the top; $(st)"
clean "fast spin"

# 4. Stress: 300 events, wheel and pointer moves mixed, as fast as QEMU takes
#    them, then the same moves mirrored so the pointer ends near home.
python3 -I - "$RUN" <<'EOF'
import random, socket, os, sys, time
run = sys.argv[1]
random.seed(9)
ev = [(random.randint(-6, 6), random.randint(-6, 6), random.choice([-1, 0, 0, 1])) for _ in range(150)]
ev += [(-dx, -dy, dz) for dx, dy, dz in reversed(ev)]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(os.path.join(run, "monitor.sock")); s.settimeout(0.2)
for dx, dy, dz in ev:
    s.sendall(("mouse_move %d %d %d\n" % (dx, dy, dz)).encode())
    time.sleep(0.01)
    try: s.recv(65536)
    except Exception: pass
s.close()
EOF
sleep 3
echo "stress: $(st)"
$H ping >/dev/null || fail "stress: the harness stopped answering"
clean "stress"

# 5. Over the desktop: nothing may scroll or be clicked.
P wheel 30 0; sleep 4         # back to the top first
[ "$(snap top2)" = "$top" ] || fail "could not get back to the top after the stress"
P goto 300 380 >/dev/null
c0=$(get clicks)
P wheel -4 0.05; sleep 2
[ "$(get clicks)" = "$c0" ] || fail "rolling over the desktop made clicks"
[ "$(snap desk)" = "$top" ] || fail "rolling over the desktop moved the list"
echo "over the desktop: nothing happened; $(st)"
P goto 330 180 >/dev/null
clean "desktop"

# 6. A real click still works and leaves the button up.
P goto 300 380 >/dev/null; P click 1; sleep 1
[ "$(mbstate)" = 80 ] || fail "after a real click the button reads down"
$H ping | grep uptime
echo "final: $(st)"
echo "PASS"
