#!/usr/bin/env python3
"""Make Apple CPU Plugins 4.0.1 safe on the Mac mini G4's MPC7447A.

    patch-cpu-plugin.py <resource-fork-in> <resource-fork-out>

The mini reports a 7455 (MacOS9Lives fakes cpu-version 0x80010201), so the
Core99Plugin ('cpup' 4) sets feature bit 0x4 for it. That bit turns on the
Thermal Assist Unit code: a temperature read (selector 12, sub-command 7)
that polls THRM1 for TIV with no timeout, and THRM1-3/ICTC save and restore.
The MPC7447A has no TAU (Freescale MPC7447ACE, erratum 2: "The TAU is not
implemented on the MPC7447A"), so the read spins forever. MacOS9Lives' ROM
refuses selector 12 on PVR 0x8003 to avoid it.

This clears bit 0x4 where the plugin sets it for a 7455 (code 0x700c and
0x7028: ori 0xcff/0x1cff -> 0xcfb/0x1cfb). Thermal reads then return 0 and
nothing touches THRM. Only for the mini: a real 7455 loses its thermometer.
Tested in QEMU with THRM made 7447A-like (scripts/qemu/o9-no-tau.patch):
the stock plugin hangs at startup in the THRM loop, and the patched one boots.
"""
import struct, sys

src, dst = sys.argv[1], sys.argv[2]
r = bytearray(open(src, 'rb').read())

# Find the 'cpup' 4 resource (Core99Plugin PEF) in the resource fork.
do, mo = struct.unpack('>II', r[:8])
m = r[mo:]
tl, nt = struct.unpack('>H', m[24:26])[0], struct.unpack('>H', m[28:30])[0] + 1
pef = None
for i in range(nt):
    t, c, o = struct.unpack('>4sHH', m[tl + 2 + i * 8: tl + 10 + i * 8])
    if t != b'cpup':
        continue
    for j in range(c + 1):
        e = m[tl + o + j * 12: tl + o + j * 12 + 12]
        if struct.unpack('>h', e[:2])[0] == 4:
            pef = do + (struct.unpack('>I', e[4:8])[0] & 0xffffff) + 4
if pef is None or r[pef:pef + 8] != b'Joy!peff':
    sys.exit("no Core99Plugin ('cpup' 4) found")
code = pef + struct.unpack('>I', r[pef + 40 + 20: pef + 40 + 24])[0]

for addr, old, new in ((0x700c, '61030cff', '61030cfb'), (0x7028, '61051cff', '61051cfb')):
    at = code + addr
    if r[at:at + 4].hex() == new:
        print('already patched at %#x' % addr)
        continue
    if r[at:at + 4].hex() != old:
        sys.exit('unexpected code at %#x: %s (not Apple CPU Plugins 4.0.1?)' % (addr, r[at:at + 4].hex()))
    r[at:at + 4] = bytes.fromhex(new)
    print('patched %#x: %s -> %s' % (addr, old, new))
open(dst, 'wb').write(r)
