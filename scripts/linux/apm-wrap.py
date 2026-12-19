#!/usr/bin/env python3
"""Wrap a bare HFS/HFS+ volume image in an Apple Partition Map so Open
Firmware will boot it from CD/DVD:  apm-wrap.py VOLUME OUT [NAME]
Block 0 is a driver descriptor, blocks 1-2 the map (the map itself and one
Apple_HFS partition), the volume starts at block 64. 512-byte blocks."""
import os, struct, sys

vol, out = sys.argv[1], sys.argv[2]
name = (sys.argv[3] if len(sys.argv) > 3 else 'Mac OS X Install DVD').encode()[:31]
vsize = os.path.getsize(vol)
assert vsize % 512 == 0
vblocks = vsize // 512
start = 64
total = start + vblocks

def entry(n, pstart, pcount, pname, ptype, status):
    e = struct.pack('>2sHIII32s32sIIII', b'PM', 0, n, pstart, pcount,
                    pname, ptype, 0, pcount, status, 0)
    return e.ljust(512, b'\0')

ddm = struct.pack('>2sHI', b'ER', 512, total).ljust(512, b'\0')
m = [entry(2, 1, 63, b'Apple', b'Apple_partition_map', 0x3),
     entry(2, start, vblocks, name, b'Apple_HFS', 0x40000033)]
with open(out, 'wb') as f:
    f.write(ddm + b''.join(m))
    f.write(b'\0' * (start * 512 - f.tell()))
    with open(vol, 'rb') as v:
        while True:
            b = v.read(1 << 22)
            if not b: break
            f.write(b)
print(f'{out}: {total} blocks, volume at block {start}')
