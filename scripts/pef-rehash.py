#!/usr/bin/env python3
"""Check -- and with --fix rebuild -- a PEF container's export hash table.

The Code Fragment Manager finds an exported symbol by name through this table
(FindSymbol, and every import another fragment resolves). Retro68's MakePEF
can write a table whose chains don't match the names' hashes; the exports then
enumerate fine (CountSymbols/GetIndSymbol) but no name lookup succeeds:
FindSymbol says -2802, and weak imports quietly resolve to NULL.

    pef-rehash.py FILE.pef [--fix]
"""
import struct, sys

def hashword(name):
    h = 0
    for c in name:
        h = ((h << 1) - (h >> 16)) ^ c
        h = ((h + 0x80000000) & 0xFFFFFFFF) - 0x80000000     # SInt32
    return (len(name) << 16) | ((h ^ (h >> 16)) & 0xFFFF)

def slot(word, power):
    return (word ^ (word >> power)) & ((1 << power) - 1)

def main():
    path = sys.argv[1]; fix = '--fix' in sys.argv
    d = bytearray(open(path, 'rb').read())
    n = struct.unpack('>H', d[32:34])[0]
    secs = [struct.unpack('>iIIIIIBBBB', d[40 + 28 * i:68 + 28 * i]) for i in range(n)]
    ld = next(s for s in secs if s[6] == 4)[5]
    (_, _, _, _, _, _, nlib, nimp, nrel, relOff, strOff, hashOff, power, nexp) = \
        struct.unpack('>iIiIiIIIIIIIII', d[ld:ld + 56])
    keys = ld + hashOff + 4 * (1 << power)
    syms = keys + 4 * nexp
    ents = []
    for i in range(nexp):
        cn, val, sec = struct.unpack('>IIh', d[syms + 10 * i:syms + 10 * i + 10])
        ln = struct.unpack('>I', d[keys + 4 * i:keys + 4 * i + 4])[0] >> 16
        o = ld + strOff + (cn & 0xFFFFFF)
        ents.append((bytes(d[o:o + ln]), cn, val, sec))
    bad = 0
    for i in range(1 << power):
        w = struct.unpack('>I', d[ld + hashOff + 4 * i:ld + hashOff + 4 * i + 4])[0]
        cnt, first = w >> 18, w & 0x3FFFF
        for k in range(first, first + cnt):
            key = struct.unpack('>I', d[keys + 4 * k:keys + 4 * k + 4])[0]
            if key != hashword(ents[k][0]) or slot(key, power) != i:
                bad += 1
    print(f'{path}: {nexp} exports, hash power {power}, {bad} misfiled')
    if not fix or not bad:
        return 1 if bad else 0
    order = sorted(range(nexp), key=lambda k: slot(hashword(ents[k][0]), power))
    for i in range(1 << power):
        members = [j for j, k in enumerate(order) if slot(hashword(ents[k][0]), power) == i]
        w = (len(members) << 18) | (members[0] if members else 0)
        d[ld + hashOff + 4 * i:ld + hashOff + 4 * i + 4] = struct.pack('>I', w)
    for j, k in enumerate(order):
        name, cn, val, sec = ents[k]
        d[keys + 4 * j:keys + 4 * j + 4] = struct.pack('>I', hashword(name))
        d[syms + 10 * j:syms + 10 * j + 10] = struct.pack('>IIh', cn, val, sec)
    open(path, 'wb').write(d)
    print('rebuilt')
    return 0

sys.exit(main())
