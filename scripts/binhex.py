#!/usr/bin/env python3
"""MacBinary in, BinHex 4.0 out: the form a classic Mac downloads with Internet
Explorer and StuffIt Expander turns back into a file with its resource fork.
It is how the harness reaches the mini without a CD; see docs/09.

    binhex.py IN.bin OUT.hqx

Python's own binhex module was removed in 3.11, hence this. Run-length coding
is limited to escaping 0x90, which every decoder accepts.
"""
import binascii, struct, sys

ALPHABET = b"!\"#$%&'()*+,-012345689@ABCDEFGHIJKLMNPQRSTUVXYZ[`abcdefhijklmpqr"


def crc(data):
    # CRC-CCITT, initial 0, nothing appended: checked against Apple's own
    # MacsBug 6.6.3 .hqx, whose header CRC this reproduces.
    return binascii.crc_hqx(data, 0)


def rle(data):
    return data.replace(b"\x90", b"\x90\x00")


def sixbit(data):
    out = bytearray()
    for i in range(0, len(data), 3):
        chunk = data[i:i + 3]
        n = len(chunk)
        v = int.from_bytes(chunk + b"\0" * (3 - n), "big")
        chars = [(v >> s) & 63 for s in (18, 12, 6, 0)][: (n * 8 + 5) // 6]
        out += bytes(ALPHABET[c] for c in chars)
    return bytes(out)


def encode(macbinary):
    h = macbinary[:128]
    name = h[2:2 + h[1]]
    ftype, creator = h[65:69], h[69:73]
    flags = (h[73] << 8) | h[101]
    dlen, rlen = struct.unpack(">II", h[83:91])
    data = macbinary[128:128 + dlen]
    roff = 128 + ((dlen + 127) // 128) * 128
    rsrc = macbinary[roff:roff + rlen]

    header = bytes([len(name)]) + name + b"\0" + ftype + creator + \
        struct.pack(">HII", flags & 0xFFFF, dlen, rlen)
    body = header + struct.pack(">H", crc(header))
    body += data + struct.pack(">H", crc(data))
    body += rsrc + struct.pack(">H", crc(rsrc))

    coded = sixbit(rle(body))
    lines = [coded[:63]] + [coded[i:i + 64] for i in range(63, len(coded), 64)]
    text = b":" + b"\r".join(lines) + b":\r"
    return b"(This file must be converted with BinHex 4.0)\r\r" + text


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    mb = open(sys.argv[1], "rb").read()
    open(sys.argv[2], "wb").write(encode(mb))
