"""Concatenate PEF containers into one data fork, each padded to 16 bytes,
and write a Rez include defining their offsets and lengths, named after the
files (panscan.pef -> SCAN_OFF, SCAN_LEN; panmod -> MOD_; pancfg -> CFG_).
usage: catpef.py OUT.data OUT.h A.pef B.pef ..."""
import os, sys
out = open(sys.argv[1], "wb")
defs = []
for f in sys.argv[3:]:
    b = open(f, "rb").read()
    off = out.tell()
    out.write(b + b"\0" * (-len(b) % 16))
    tag = os.path.basename(f).split(".")[0].replace("pan", "").upper()
    defs += ["#define %s_OFF %d" % (tag, off), "#define %s_LEN %d" % (tag, len(b))]
open(sys.argv[2], "w").write("\n".join(defs) + "\n")
