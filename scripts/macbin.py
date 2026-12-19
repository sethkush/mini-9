#!/usr/bin/env python3
"""Pack a macOS file -- data fork, resource fork, type and creator -- as
MacBinary II, which the harness's `install` unpacks on the Mac.

    macbin.py <file> <out.bin> [--name NAME] [--type TYPE --creator CRTR]

Names longer than 31 characters (the Mac limit) are shortened, keeping the
extension. Type and creator come from the file's Finder info unless given;
failing both, known extensions get the usual ones (.sit, .img, ...).
"""
import os, struct, subprocess, sys, time

KNOWN = {  # extension -> (type, creator)
    '.sit': (b'SIT5', b'SIT!'), '.sea': (b'APPL', b'aust'),
    '.img': (b'rohd', b'ddsk'), '.dmg': (b'rohd', b'ddsk'), '.smi': (b'APPL', b'oneb'),
    '.toast': (b'rohd', b'ddsk'), '.iso': (b'rohd', b'ddsk'),
    '.cdr': (b'rohd', b'ddsk'), '.dsk': (b'rohd', b'ddsk'),
    '.zip': (b'ZIP ', b'SITx'), '.hqx': (b'TEXT', b'SITx'), '.txt': (b'TEXT', b'ttxt'),
    '.pdf': (b'PDF ', b'CARO'), '.wav': (b'WAVE', b'TVOD'),
}
MAC_EPOCH = 2082844800  # 1904 to 1970


def crc16(data):  # CRC-16/XMODEM, as MacBinary II uses
    c = 0
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) if c & 0x8000 else c << 1
            c &= 0xFFFF
    return c


def macname(name):
    b = name.encode('mac_roman', 'replace').replace(b':', b'-')
    if len(b) <= 31:
        return b
    stem, ext = os.path.splitext(b)
    ext = ext[:8]
    return stem[:31 - len(ext)] + ext


def finderinfo(path):
    r = subprocess.run(['xattr', '-px', 'com.apple.FinderInfo', path],
                       capture_output=True, text=True)
    if r.returncode:
        return None
    fi = bytes.fromhex(r.stdout.replace(' ', '').replace('\n', ''))
    return fi if len(fi) >= 16 and fi[:8] != b'\0' * 8 else None


def main(a):
    if len(a) < 2:
        sys.exit(__doc__)
    src, out = a[0], a[1]
    opt = dict(zip(a[2::2], a[3::2]))
    data = open(src, 'rb').read()
    rp = os.path.join(src, '..namedfork', 'rsrc')
    rsrc = open(rp, 'rb').read() if os.path.exists(rp) else b''
    fi = finderinfo(src)
    ext = os.path.splitext(src)[1].lower()
    typ, cre = (fi[0:4], fi[4:8]) if fi else KNOWN.get(ext, (b'BINA', b'????'))
    flags = fi[8:10] if fi else b'\0\0'
    if '--type' in opt: typ = opt['--type'].encode('mac_roman')[:4].ljust(4)
    if '--creator' in opt: cre = opt['--creator'].encode('mac_roman')[:4].ljust(4)
    name = macname(opt.get('--name', os.path.basename(src)))
    if len(data) >= 1 << 31 or len(rsrc) >= 1 << 31:
        sys.exit('too big for MacBinary')
    st = os.stat(src)
    h = bytearray(128)
    h[1] = len(name); h[2:2 + len(name)] = name
    h[65:69] = typ; h[69:73] = cre
    h[73] = flags[0] & ~0x01  # not "on desktop"
    struct.pack_into('>II', h, 83, len(data), len(rsrc))
    struct.pack_into('>II', h, 91, int(st.st_birthtime if hasattr(st, 'st_birthtime')
                                       else st.st_mtime) + MAC_EPOCH,
                     int(st.st_mtime) + MAC_EPOCH)
    h[101] = flags[1]
    h[122] = h[123] = 129
    struct.pack_into('>H', h, 124, crc16(bytes(h[:124])))
    pad = lambda b: b + b'\0' * (-len(b) % 128)
    with open(out, 'wb') as o:
        o.write(bytes(h)); o.write(pad(data)); o.write(pad(rsrc))
    print('%s: %s %s/%s, %d + %d bytes' % (out, name.decode('mac_roman'),
          typ.decode('mac_roman'), cre.decode('mac_roman'), len(data), len(rsrc)))


if __name__ == '__main__':
    main(sys.argv[1:])
