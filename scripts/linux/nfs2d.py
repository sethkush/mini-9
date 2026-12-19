#!/usr/bin/env python3
"""A read-only NFS version 2 server, over UDP, for netbooting OpenBSD/macppc.

OpenBSD's ofwboot fetches the kernel over NFSv2, which current Linux kernels
no longer serve (CONFIG_NFSD_V2 is off). This answers only what a boot loader
asks: portmapper GETPORT, MOUNT MNT, and NFS NULL/GETATTR/LOOKUP/READ/STATFS,
for the plain files of one directory. Needs root for port 111.

    sudo nfs2d.py BIND-ADDRESS DIRECTORY
"""
import os, socket, select, struct, sys

ADDR, ROOT = sys.argv[1], os.path.abspath(sys.argv[2])
NFS_PORT = 2049
PMAP, MOUNT, NFS = 100000, 100005, 100003
ROOT_FH = b'\0' * 31 + b'\1'

def fh_for(name): return b'F' + name.encode()[:30].ljust(31, b'\0')

def name_of(fh):
    if fh == ROOT_FH: return ''
    return fh[1:].rstrip(b'\0').decode(errors='replace') if fh[:1] == b'F' else None

def fattr(path, is_dir):
    st = os.stat(path)
    t = int(st.st_mtime)
    ftype, mode = (2, 0o40555) if is_dir else (1, 0o100444)
    return struct.pack('>11I6I', ftype, mode, 1, 0, 0, st.st_size, 8192, 0,
                       (st.st_size + 511) // 512, 1, st.st_ino & 0xFFFFFFFF,
                       t, 0, t, 0, t, 0)

def xdr_string(b, o):
    n = struct.unpack_from('>I', b, o)[0]; o += 4
    return b[o:o + n], o + (n + 3) // 4 * 4

def handle(data):
    xid, mtype, rpcv, prog, vers, proc = struct.unpack_from('>6I', data)
    if mtype != 0: return None
    o = 24
    for _ in range(2):                      # credential, verifier
        _, n = struct.unpack_from('>II', data, o); o += 8 + (n + 3) // 4 * 4
    head = struct.pack('>IIIIII', xid, 1, 0, 0, 0, 0)   # reply, accepted, null verf, success
    args = data[o:]
    log = '%s v%d proc %d' % ({PMAP: 'pmap', MOUNT: 'mount', NFS: 'nfs'}.get(prog, prog), vers, proc)
    res = None
    if proc == 0:
        res = b''
    elif prog == PMAP and proc == 3:        # GETPORT(prog, vers, prot, port)
        p = struct.unpack_from('>I', args)[0]
        res = struct.pack('>I', NFS_PORT if p in (MOUNT, NFS) else 0)
    elif prog == MOUNT and proc == 1:       # MNT(dirpath)
        path, _ = xdr_string(args, 0)
        log += ' %r' % path
        res = struct.pack('>I', 0) + ROOT_FH
    elif prog == MOUNT and proc == 3:       # UMNT
        res = b''
    elif prog == NFS:
        fh = args[:32]; name = name_of(fh)
        path = None if name is None else os.path.join(ROOT, name)
        ok = path is not None and os.path.exists(path)
        if proc == 1:                       # GETATTR
            res = struct.pack('>I', 0) + fattr(path, name == '') if ok else struct.pack('>I', 70)
        elif proc == 4:                     # LOOKUP(dir fh, name)
            n, _ = xdr_string(args, 32); n = n.decode(errors='replace')
            log += ' %r' % n
            p = os.path.join(ROOT, n)
            if name == '' and '/' not in n and os.path.isfile(p):
                res = struct.pack('>I', 0) + fh_for(n) + fattr(p, False)
            elif name == '' and n in ('.', ''):
                res = struct.pack('>I', 0) + ROOT_FH + fattr(ROOT, True)
            else:
                res = struct.pack('>I', 2)  # NFSERR_NOENT
                log += ' -> no such file'
        elif proc == 6:                     # READ(fh, offset, count, totalcount)
            off, cnt = struct.unpack_from('>II', args, 32)
            cnt = min(cnt, 8192)
            if ok and name:
                with open(path, 'rb') as f:
                    f.seek(off); d = f.read(cnt)
                res = (struct.pack('>I', 0) + fattr(path, False) + struct.pack('>I', len(d))
                       + d + bytes(-len(d) % 4))
                if off == 0: log += ' %s from 0' % name
                else: log = None
            else:
                res = struct.pack('>I', 70)  # NFSERR_STALE
        elif proc == 17:                    # STATFS
            res = struct.pack('>6I', 0, 8192, 512, 0, 0, 0)
    if res is None:
        res = b''; head = struct.pack('>IIIIII', xid, 1, 0, 0, 0, 3)  # PROC_UNAVAIL
        log += ' unsupported'
    if log: print(log, flush=True)
    return head + res

socks = []
for port in (111, NFS_PORT):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((ADDR, port)); socks.append(s)
print('serving %s on %s (ports 111, %d)' % (ROOT, ADDR, NFS_PORT), flush=True)
while True:
    for s in select.select(socks, [], [])[0]:
        data, peer = s.recvfrom(65536)
        try:
            r = handle(data)
        except Exception as e:
            print('bad request from %s: %s' % (peer[0], e), flush=True); r = None
        if r: s.sendto(r, peer)
