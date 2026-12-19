#!/usr/bin/env python3
"""hfs-extract.py IMAGE OUTDIR :Folder: [...] -- copy folders out of a raw HFS
volume (a .toast partition, a resource-less .smi or .img) as MacBinary files,
keeping the tree, for `harnessctl install` to recreate on the Mac. Needs
hfsutils. HFS only: HFS+ volumes show just a wrapper.

Why not a Disk Copy image: Disk Copy refuses a bare volume, and refused the
NDIF images we built ("checksum invalid"); single files need no image at all.
"""
# Extract folders from an HFS volume (hfsutils) as MacBinary files, keeping the
# tree. Names stay as Mac Roman bytes when talking to hfsutils.
import subprocess, sys, os
img, out = sys.argv[1], sys.argv[2]
roots = [r.encode('mac_roman') for r in sys.argv[3:]]
subprocess.run(['hmount', img], check=True, capture_output=True)
n = 0; total = 0; bad = []
def walk(mac):
    global n, total
    r = subprocess.run([b'hls', b'-a', b'-1', b'-F', mac], capture_output=True)
    if r.returncode: bad.append((mac, r.stderr)); return
    for name in r.stdout.split(b'\n'):
        if not name: continue
        isdir = name.endswith(b':')
        if isdir or name.endswith(b'*'): name = name[:-1]
        if name.startswith(b'.') or name in (b'Icon\r', b'Desktop DB', b'Desktop DF'): continue
        sub = mac + name + (b':' if isdir else b'')
        if isdir: walk(sub); continue
        parts = sub.strip(b':').split(b':')
        local = os.path.join(out, *[p.decode('mac_roman').replace('/', '_') for p in parts]) + '.bin'
        os.makedirs(os.path.dirname(local), exist_ok=True)
        c = subprocess.run([b'hcopy', b'-m', sub, local.encode()], capture_output=True)
        if c.returncode: bad.append((sub, c.stderr)); continue
        n += 1; total += os.path.getsize(local)
for r in roots: walk(r)
subprocess.run(['humount'])
print(n, 'files', total // 1048576, 'MB')
for b in bad: print('FAILED', b)
