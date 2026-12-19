#!/usr/bin/env python3
"""Make the next NVRAM bank for the mini from a dump (harnessctl nvram dump).

  nvram-edit.py DUMP OUT [name=value ...] [--xpram ADDR=BYTE ...]

Starts from the active bank (the valid one with the higher generation), sets
Open Firmware variables in the "common" partition and bytes of Mac OS's
parameter RAM (the APL,MacOS75 partition), bumps the generation and fixes the
checksums. OUT is one 8 KB bank for `harnessctl nvram check|write`.
"""
import struct, sys

BANK = 0x2000

def adler(b):
    low, high = 1, 0
    for c in b[0x14:BANK]:
        low = (low + c) % 65521
        high = (high + low) % 65521
    return (high << 16) | low

def hsum(h):
    s = h[0] + sum(h[2:16])
    while s > 0xFF:
        s = (s & 0xFF) + (s >> 8)
    return s

def valid(b):
    return (b[0] == 0x5A and b[4:10] == b'nvram\0' and b[1] == hsum(b[:16])
            and struct.unpack('>I', b[16:20])[0] == adler(b))

def partitions(b):
    off = 0
    while off < BANK:
        n = struct.unpack('>H', b[off + 2:off + 4])[0] * 16
        if n == 0:
            break
        yield off, n, b[off + 4:off + 16].rstrip(b'\0').decode('latin1')
        off += n

def main(a):
    if len(a) < 2:
        sys.exit(__doc__)
    d = open(a[0], 'rb').read()
    banks = [bytearray(d[i * BANK:(i + 1) * BANK]) for i in (0, 1)]
    good = [(struct.unpack('>I', b[20:24])[0], i) for i, b in enumerate(banks) if valid(b)]
    if not good:
        sys.exit('no valid bank in the dump')
    gen, i = max(good)
    b = banks[i]
    parts = {name: (off, n) for off, n, name in partitions(b)}
    sets, xp, rest = {}, {}, a[2:]
    while rest:
        x = rest.pop(0)
        if x == '--xpram':
            k, v = rest.pop(0).split('=')
            xp[int(k, 0)] = int(v, 0)
        else:
            k, v = x.split('=', 1)
            sets[k] = v
    if sets:
        off, n = parts['common']
        body = bytes(b[off + 16:off + n])
        items = [x for x in body.split(b'\0') if x]
        names = [x.split(b'=', 1)[0] for x in items]
        for k, v in sets.items():
            e = k.encode('latin1') + b'=' + v.encode('latin1')
            if k.encode('latin1') in names:
                items[names.index(k.encode('latin1'))] = e
            else:
                items.append(e)
            print(f'{k} = {v}')
        new = b'\0'.join(items) + b'\0'
        if len(new) > n - 16:
            sys.exit('the common partition is full')
        b[off + 16:off + n] = new + bytes(n - 16 - len(new))
    if xp:
        off, n = parts['APL,MacOS75']
        for k, v in xp.items():
            print(f'PRAM byte {k:#x}: {b[off + 16 + k]:#04x} -> {v:#04x}')
            b[off + 16 + k] = v
    b[20:24] = struct.pack('>I', gen + 1)
    b[1] = hsum(b[:16])
    b[16:20] = struct.pack('>I', adler(b))
    assert valid(b)
    open(a[1], 'wb').write(b)
    print(f'from bank {i} (generation {gen}) to generation {gen + 1}: {a[1]}')

if __name__ == '__main__':
    main(sys.argv[1:])
