#!/bin/sh
# The community Mac mini OS 9 restore CD, with the harness already in the system it restores.
#
#   scripts/make-mini-cd.sh ORIGINAL.iso OUT.iso
#
# The CD is an Apple Software Restore disc: it restores
# Configurations:Macintosh HD.img (a Disk Copy NDIF image of an HFS+ volume)
# onto the drive. This unpacks that image (scripts/ndif/ndif.c), puts
# build/os9lives-harness in System Folder:Startup Items, packs it again and puts
# it back on a copy of the CD (hfsutils; the CD itself is plain HFS).
#
# ASR checks the restored volume against a checksum stored in the image, by an
# algorithm that is not documented. So the checksum has to come from ASR
# itself, for every rebuild: even with the same harness, each macOS mount
# changes timestamps on the volume. Restore once in QEMU (the mini CD boots
# there; docs/09); if ASR's failure dialog says "Got XXXXXXXX", rerun with
# CSUM=XXXXXXXX and restore again until it says "successfully restored". The
# default below is the one that passed for the CD built Dec 11 2026; the
# harness updates itself over the cable, so the CD rarely needs rebuilding.
#
# Never commit the output: Apple's and the CD author's work, not ours to distribute.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IN=$1 OUT=$2
CSUM=${CSUM:-816ecdef}
W=$ROOT/images/minicd/work
NDIF=$W/ndif
rm -rf "$W"; mkdir -p "$W/mnt"
cc -O2 -o "$NDIF" "$ROOT/scripts/ndif/ndif.c"

cp "$IN" "$W/cd.iso"
hmount "$W/cd.iso" 1 >/dev/null
hcopy -m ':Configurations:Macintosh HD.img' "$W/hd.bin"
humount
python3 -I - "$W" <<'EOF'
import struct, sys
w = sys.argv[1]
mb = open(w + '/hd.bin', 'rb').read()
dl, rl = struct.unpack('>II', mb[83:91])
open(w + '/hd.data', 'wb').write(mb[128:128 + dl])
ro = 128 + (dl + 127) // 128 * 128
open(w + '/hd.rsrc', 'wb').write(mb[ro:ro + rl])
EOF
"$NDIF" unpack "$W/hd.data" "$W/hd.rsrc" "$W/hd.raw"
cp "$W/hd.raw" "$W/new.raw"

dev=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage -nomount "$W/new.raw" | awk 'NR==1{print $1}')
mount -t hfs -o nobrowse "$dev" "$W/mnt"
python3 -I - "$ROOT" "$W/mnt/System Folder/Startup Items/os9lives-harness" <<'EOF'
import importlib.util, sys
spec = importlib.util.spec_from_file_location('itv', sys.argv[1] + '/scripts/install-to-volume.py')
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
print('installed', m.unpack_macbinary(sys.argv[1] + '/build/os9lives-harness.bin', sys.argv[2]))
EOF
umount "$W/mnt"; hdiutil detach "$dev" >/dev/null

"$NDIF" repack "$W/hd.data" "$W/hd.rsrc" "$W/new.raw" "$W/new.data" "$W/new.bcem"
# Resource fork: the new block map, and ASR's checksum of the restored volume.
python3 -I - "$W" "$CSUM" <<'EOF'
import struct, sys
w, csum = sys.argv[1], bytes.fromhex(sys.argv[2])
r = open(w + '/hd.rsrc', 'rb').read(); nb = open(w + '/new.bcem', 'rb').read()
do, mo, dl, ml = struct.unpack('>IIII', r[:16]); m = bytearray(r[mo:mo + ml])
tl = struct.unpack('>H', m[24:26])[0]; nt = struct.unpack('>H', m[tl:tl + 2])[0] + 1
items = []
for i in range(nt):
    t, c, ro = struct.unpack('>4sHH', m[tl + 2 + 8 * i:tl + 10 + 8 * i])
    for j in range(c + 1):
        eo = tl + ro + 12 * j; off = int.from_bytes(m[eo + 5:eo + 8], 'big')
        ln = struct.unpack('>I', r[do + off:do + off + 4])[0]
        d = r[do + off + 4:do + off + 4 + ln]
        if t == b'bcem': d = nb
        if t == b'cSum':
            assert len(d) == 18 and d[:2] == b'\0\2' and d[10:14] == b'\0\0\0\2', d.hex()
            d = d[:14] + csum
        items.append((eo, d))
data = bytearray()
for eo, d in sorted(items):
    m[eo + 5:eo + 8] = len(data).to_bytes(3, 'big')
    data += struct.pack('>I', len(d)) + d
hdr = struct.pack('>IIII', 256, 256 + len(data), len(data), len(m)); m[:16] = hdr
rsrc = hdr + bytes(240) + bytes(data) + bytes(m)
# MacBinary with the original header (name, type, dates), new lengths and CRC.
h = bytearray(open(w + '/hd.bin', 'rb').read()[:128])
nd = open(w + '/new.data', 'rb').read()
h[83:91] = struct.pack('>II', len(nd), len(rsrc))
c = 0
for b in h[:124]:
    c ^= b << 8
    for _ in range(8): c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
h[124:126] = struct.pack('>H', c)
pad = lambda b: bytes(b) + bytes(-len(b) % 128)
open(w + '/new.bin', 'wb').write(bytes(h) + pad(nd) + pad(rsrc))
EOF

hmount "$W/cd.iso" 1 >/dev/null
hdel ':Configurations:Macintosh HD.img'
hcopy -m "$W/new.bin" ':Configurations:'
humount
mv "$W/cd.iso" "$OUT"
rm -rf "$W"
echo "$OUT: restores with the harness in Startup Items (checksum $CSUM)"
