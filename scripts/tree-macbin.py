#!/usr/bin/env python3
"""tree-macbin.py SRC OUT -- pack every file under SRC (a folder on this Mac,
e.g. a read-only mounted HFS+ CD) as MacBinary under OUT, keeping the tree,
for scripts/linux/send-tree.sh to recreate on the Mac. Skips what the Finder
keeps for itself (dot files, Desktop DB/DF, Icon\\r, TheVolumeSettingsFolder).
Paths come out in NFC so that they convert cleanly to Mac Roman."""
import importlib.util, os, sys, unicodedata
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('macbin', os.path.join(here, 'macbin.py'))
macbin = importlib.util.module_from_spec(spec); spec.loader.exec_module(macbin)
SKIP = {'Desktop DB', 'Desktop DF', 'Icon\r', 'TheVolumeSettingsFolder',
        'Network Trash Folder', 'Trash', 'Temporary Items', 'OpenFolderListDF'}
src, out = sys.argv[1], sys.argv[2]
n = total = 0
for root, dirs, files in os.walk(src):
    dirs[:] = sorted(d for d in dirs if not d.startswith('.') and d not in SKIP)
    for f in sorted(files):
        if f.startswith('.') or f in SKIP:
            continue
        rel = unicodedata.normalize('NFC', os.path.relpath(os.path.join(root, f), src))
        dst = os.path.join(out, rel.replace(':', '-')) + '.bin'
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        import contextlib, io
        with contextlib.redirect_stdout(io.StringIO()):
            macbin.main([os.path.join(root, f), dst,
                         '--name', unicodedata.normalize('NFC', f)])
        n += 1; total += os.path.getsize(dst)
print(n, 'files', total >> 20, 'MB')
