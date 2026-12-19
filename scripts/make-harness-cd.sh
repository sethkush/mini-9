#!/bin/sh
# Make a small HFS disc image holding the harness application, for getting it
# onto the Mac the first time. Burn it, or copy the app from the mounted image
# to an HFS+ USB stick. An ordinary download or scp loses the resource fork, and
# Mac OS 9 will not launch the application without it.
#
#   scripts/make-harness-cd.sh [build/os9lives-harness.bin] [build/os9lives-harness.iso]
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="${1:-$ROOT/build/os9lives-harness.bin}"
ISO="${2:-$ROOT/build/os9lives-harness.iso}"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir "$T/disc"
python3 - "$ROOT/scripts" "$BIN" "$T/disc/os9lives-harness" <<'PY'
import importlib.util, sys
spec = importlib.util.spec_from_file_location("inst", sys.argv[1] + "/install-to-volume.py")
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
print("packed", m.unpack_macbinary(sys.argv[2], sys.argv[3]))
PY
# hdiutil appends .dmg to whatever name it is given, hence the move.
hdiutil makehybrid -hfs -default-volume-name os9lives -o "$T/out" "$T/disc"
mv -f "$T"/out* "$ISO"
ls -l "$ISO"
