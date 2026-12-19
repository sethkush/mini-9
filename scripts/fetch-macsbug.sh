#!/bin/sh
# Fetch Apple's MacsBug 6.6.3 (2000, free, not redistributable: never commit it)
# and pack it for the harness, with the os9lives crash macros:
#
#   build/MacsBug.bin           -> harnessctl IP install build/MacsBug.bin system
#   build/os9lives-macsbug.bin  -> harnessctl IP install build/os9lives-macsbug.bin macsbug
#
# Then restart. Any crash then writes StdLog and restarts by itself; see
# src/macsbug/macros.r. The archive's checksum is pinned below.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR="$ROOT/images/macsbug"
SHA=7706585d01a0eb62eeb333b615fe9d7b5d3ff903dcd4d98db229d261791096cc
PAGE='https://www.macintoshrepository.org/download.php?id=1234'
mkdir -p "$DIR" "$ROOT/build"
cd "$DIR"

have() { [ -f macsbug663.hqx ] && [ "$(shasum -a 256 macsbug663.hqx | cut -d' ' -f1)" = "$SHA" ]; }
if ! have; then
	# The site hands out a one-time token on the page; posting it back gets the
	# file. No account, no captcha.
	tok=$(curl -fsL -A 'Mozilla/5.0' "$PAGE" | sed -n 's/.*name="d" value="\([^"]*\)".*/\1/p' | head -n 1)
	[ -n "$tok" ] || { echo "no download token (the site allows a guest one download per 10 minutes); retry later, or put macsbug663.hqx in $DIR by hand" >&2; exit 1; }
	curl -fsL -A 'Mozilla/5.0' -e "$PAGE" --data-urlencode "d=$tok" --data via_http=1 \
	     -o macsbug663.hqx 'https://www.macintoshrepository.org/download.php?u=0&id=1234&go=1'
	have || { echo "macsbug663.hqx does not match the pinned checksum" >&2; exit 1; }
fi
rm -rf out
unar -q -o out macsbug663.hqx
python3 -I "$ROOT/scripts/macbinary.py" "out/MacsBug_6.6.3/into System folder/MacsBug" "$ROOT/build/MacsBug.bin" MacsBug
"${RETRO68:-$ROOT/toolchain/Retro68-build/toolchain}/bin/Rez" "$ROOT/src/macsbug/macros.r" \
	-o "$ROOT/build/os9lives-macsbug.bin" -t rsrc -c RSED
echo "built build/MacsBug.bin and build/os9lives-macsbug.bin"
