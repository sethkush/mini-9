"""SBC frames in a capture from fakesink.py (stereo, 8 subbands, 16 blocks):
count and bitpools. Frames are 12 + 2 x bitpool bytes."""
import collections, sys
def frames(b):
    i, out = 0, []
    while i + 3 <= len(b) and b[i] == 0x9C:
        bp = b[i + 2]
        out.append(bp)
        i += 12 + 2 * bp
    return out
if __name__ == "__main__":
    f = frames(open(sys.argv[1], "rb").read())
    c = collections.Counter(f)
    print("%d frames; bitpools %s" % (len(f), ", ".join("%d x%d" % (k, c[k]) for k in sorted(c))))
