#!/usr/bin/env python3
"""Pack b43 firmware files into an os9lives firmware container.

The driver needs microcode before the 802.11 core will do anything. Linux b43
ships that as several files -- ucode5.fw, pcm5.fw, b0g0initvals5.fw and
friends -- each carrying an 8-byte b43 header. This packs the ones we need into
the single container src/bcm/firmware.h describes, and optionally emits it as a
C array to compile into the driver.

Why one container: see the header comment in src/bcm/firmware.h. The short
version is that the microcode upload cannot be undone, so every byte has to be
validated before the first chip write, and that is only possible if they arrive
together.

Where the input comes from
--------------------------
OpenFWWF is the GPL option and the one this project targets, because it supports
the BCM4318 and is the only firmware anyone may redistribute:

    http://netweb.ing.unibs.it/~openfwwf/
    git clone https://github.com/fullstory/openfwwf

Building it needs b43-asm from the b43-tools repository. The build produces
ucode5.fw, pcm5.fw and the initvals files.

Extracting from Apple's or Broadcom's driver with b43-fwcutter also works and is
what most people do on Linux, but those files are NOT redistributable -- so
nothing produced that way should ever be committed to this repository. The
container is generated at build time from files the user supplies, which is why
this is a script and not a checked-in blob.

Usage
-----
    ./scripts/make-firmware.py --ucode ucode5.fw --pcm pcm5.fw \\
        --initvals b0g0initvals5.fw --rev 410 -o build/firmware.bin

    ./scripts/make-firmware.py ... --c-array src/ndrv/fwblob.c
"""

import argparse
import struct
import sys

MAGIC = 0x42434D46  # 'BCMF'
VERSION = 1
HEADER_SIZE = 16
SECTION_SIZE = 12

SECTION_UCODE = 1
SECTION_PCM = 2
SECTION_INITVALS = 3
SECTION_BS_INITVALS = 4

# b43's own file header: type, ver, pad[2], size (big-endian).
B43_HEADER_SIZE = 8
B43_TYPES = {b"u": "ucode", b"i": "initvals", b"p": "pcm"}


def count_initvals(data, path):
    """Walk the records: a 16-bit head whose top bit selects a 32-bit value."""
    pos = records = 0
    while pos < len(data):
        if pos + 2 > len(data):
            sys.exit(f"{path}: truncated")
        pos += 6 if data[pos] & 0x80 else 4
        records += 1
    if pos != len(data):
        sys.exit(f"{path}: truncated")
    return records


def strip_b43_header(data, path):
    """Remove the 8-byte b43 header if present, and sanity-check it.

    Returns the payload. A file WITHOUT the header is accepted -- OpenFWWF's
    build can be made to emit raw binaries -- but a file with a header whose
    declared size disagrees with the file length is refused rather than
    guessed at, because the two readings differ by exactly 8 bytes and both
    produce a plausible-looking microcode image.
    """
    if len(data) < B43_HEADER_SIZE:
        return data

    kind = data[0:1]
    if kind not in B43_TYPES:
        # No recognisable header: treat the whole file as payload.
        return data

    declared = struct.unpack(">I", data[4:8])[0]
    payload = data[B43_HEADER_SIZE:]

    # For initial values the header counts records, not bytes.
    if kind == b"i":
        records = count_initvals(payload, path)
        if declared != records:
            sys.exit(f"{path}: b43 header says {declared} records but the file "
                     f"holds {records}")
        print(f"  {path}: b43 initvals header, {records} records")
        return payload

    if declared != len(payload):
        sys.exit(
            f"{path}: b43 header says {declared} bytes of payload but the file "
            f"has {len(payload)} after the 8-byte header. Refusing to guess -- "
            f"the two readings differ by exactly the header size and both look "
            f"like valid firmware."
        )

    print(f"  {path}: b43 {B43_TYPES[kind]} header, {declared} bytes payload")
    return payload


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ucode", required=True, help="PSM microcode (ucode5.fw)")
    ap.add_argument("--pcm", help="PCM microcode (pcm5.fw)")
    ap.add_argument("--initvals", help="per-chip initial values")
    ap.add_argument("--bs-initvals", help="band-switch initial values")
    ap.add_argument("--rev", type=int, default=0,
                    help="microcode revision the container CLAIMS; the chip's "
                         "own report is authoritative and a mismatch is logged")
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--c-array",
                    help="also emit a C file defining the blob, to compile into "
                         "the driver")
    args = ap.parse_args()

    sections = []

    def add(kind, path, word_aligned):
        if not path:
            return
        with open(path, "rb") as f:
            data = strip_b43_header(f.read(), path)
        if not data:
            sys.exit(f"{path}: empty after stripping the header")
        # The driver refuses a word-streamed section that is not a whole number
        # of words, so refuse it here too rather than shipping a blob that
        # cannot load. Failing at build time beats failing on the target, where
        # the only diagnostic is a log line after a reboot.
        if word_aligned and len(data) % 4 != 0:
            sys.exit(f"{path}: {len(data)} bytes is not a multiple of 4, and "
                     f"this section is streamed to the chip as 32-bit words")
        sections.append((kind, data))

    add(SECTION_UCODE, args.ucode, True)
    add(SECTION_PCM, args.pcm, True)
    add(SECTION_INITVALS, args.initvals, False)
    add(SECTION_BS_INITVALS, args.bs_initvals, False)

    header_total = HEADER_SIZE + len(sections) * SECTION_SIZE

    out = bytearray()
    out += struct.pack(">IHHHH", MAGIC, VERSION, 0, args.rev, len(sections))
    out += struct.pack(">I", 0)  # reserved
    assert len(out) == HEADER_SIZE

    offset = header_total
    for kind, data in sections:
        out += struct.pack(">HHII", kind, 0, len(data), offset)
        offset += len(data)
    assert len(out) == header_total

    for _, data in sections:
        out += data

    with open(args.output, "wb") as f:
        f.write(out)

    names = {SECTION_UCODE: "microcode", SECTION_PCM: "PCM",
             SECTION_INITVALS: "initvals", SECTION_BS_INITVALS: "bs-initvals"}
    print(f"wrote {args.output}: {len(out)} bytes, {len(sections)} sections, "
          f"claiming microcode rev {args.rev}")
    for kind, data in sections:
        print(f"  {names[kind]}: {len(data)} bytes")

    if args.c_array:
        with open(args.c_array, "w") as f:
            f.write(
                "/* os9lives -- firmware blob, GENERATED by "
                "scripts/make-firmware.py. Do not edit.\n"
                " *\n"
                " * Compiled into the driver rather than read from a file: see\n"
                " * src/bcm/firmware.h for why one validated-up-front blob beats\n"
                " * file I/O during driver start. This file is generated from\n"
                " * firmware the user supplies and should not be committed if\n"
                " * that firmware is not redistributable.\n"
                " */\n\n"
                "#include <stdint.h>\n\n"
                f"const uint32_t kBcmFwBlobLen = {len(out)}UL;\n\n"
                "const uint8_t kBcmFwBlob[] = {\n"
            )
            for i in range(0, len(out), 12):
                row = ", ".join(f"0x{b:02X}" for b in out[i:i + 12])
                f.write(f"\t{row},\n")
            f.write("};\n")
        print(f"wrote {args.c_array}")


if __name__ == "__main__":
    main()
