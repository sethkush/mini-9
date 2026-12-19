#!/bin/sh
# Screenshot the guest and convert to PNG:  scripts/qemu/shot.sh <name>
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
RUNDIR="${OS9LIVES_RUNDIR:-$ROOT/images/qemu}"
N="${1:-shot}"
python3 "$HERE/mon.py" "screendump $RUNDIR/$N.ppm" >/dev/null 2>&1
python3 "$HERE/ppm2png.py" "$RUNDIR/$N.ppm" "$RUNDIR/$N.png"
