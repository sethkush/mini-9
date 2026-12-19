#!/usr/bin/env python3
"""Decode Mini Sound Enabler's status record from `harnessctl IP gestalt MmAf 368`.

    harnessctl IP gestalt MmAf 368 | scripts/sound-status.py

Layout: version 4 of MmAfStatus in the extension's src/Status.h
(github.com/VikSn0w/MiniSoundEnabler), PowerPC alignment, big-endian.
"""
import re, struct, sys

text = sys.stdin.read()
sys.stdout.write(text.split("\n")[0] + "\n")
raw = bytes(int(h, 16) for line in text.splitlines()
            if line.startswith("  ") for h in line.split())
if len(raw) < 368:
    sys.exit("no record (%d bytes): is the extension loaded?" % len(raw))

u16 = lambda o: struct.unpack(">H", raw[o:o + 2])[0]
s16 = lambda o: struct.unpack(">h", raw[o:o + 2])[0]
u32 = lambda o: struct.unpack(">I", raw[o:o + 4])[0]
arr = lambda o: [u32(o + 4 * i) for i in range(8)]
cc = lambda v: v.to_bytes(4, "big").decode("mac_roman") if v else "-"


def vol(v):
    return "R %d%% L %d%%" % ((v >> 16) * 100 // 256, (v & 0xFFFF) * 100 // 256)


flags = u16(2)
names = [n for b, n in ((1, "resident"), (2, "amp monitor"), (4, "volume wrapper"),
                        (8, "STEPPED ASIDE")) if flags & b]
print("version %d; %s" % (u16(0), ", ".join(names) or "nothing running"))
print("mac-io 0x%08x; wrapper error %d; copy error %d" % (u32(4), s16(8), s16(96)))
print("amp monitor: %d ticks, %d corrections; headphones %s; %s"
      % (u32(12), u32(16), "in" if raw[20] else "out", "MUTED" if raw[21] else "not muted"))
print("volume: main %s, plain %s; sets: main %d, plain %d, mute %d"
      % (vol(u32(28)), vol(u32(24)), u32(44), u32(40), u32(48)))
n, err = u16(104), s16(106)
print("captured %d component(s) after %d attempt(s), last problem %d%s"
      % (n, u32(108), err, " (scaled in place: buffer too big)" if err == -7 else ""))
for i in range(min(n, 8)):
    t, sub = arr(112)[i], arr(144)[i]
    print("  %s/%s: open at startup %d, opened %d, calls %d, buffers %d, scaled %d, last format %s"
          % (cc(t), cc(sub), arr(176)[i], arr(208)[i], arr(240)[i], arr(272)[i],
             arr(304)[i], cc(arr(336)[i])))
