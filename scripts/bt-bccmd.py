#!/usr/bin/env python3
"""Read the mini's CSR Bluetooth module over BCCMD, through the harness.

Needs the module in HCI mode and opened first (after every restart):
    bt-bccmd.py up                 switch to HCI, find it, open it
Then:
    bt-bccmd.py buildid            firmware build
    bt-bccmd.py get KEY [WORDS]    one PS key (hex key)
    bt-bccmd.py dump [STORES]      every PS key present (PSNEXT walk); STORES
                                   1 PSI, 2 PSF, 4 ROM, 8 RAM, 0 all

    bt-bccmd.py keys               pairing state: key slots, USR0..USR5

Writes (refused without --write; BlueZ's bccmd conventions):
    bt-bccmd.py --write set KEY STORES WORD...   SETREQ a PS key
    bt-bccmd.py --write clr KEY STORES           remove a key from STORES
    bt-bccmd.py --write proxy ADDR [STORES]      USR0 = ADDR (the device the
                                   proxy pages), default STORES 8 = RAM
    bt-bccmd.py --write reset                    warm reset: back to boot mode
                                   1 (HID proxy) with the new settings
STORES: 1 PSI (flash, survives power-off; undo with clr KEY 1), 2 PSF
(factory: never), 8 PSRAM (gone at power-off; survives a warm reset). The
factory layer stays as it was; PSI and PSRAM only override it.

A restart of the Mac returns the module to HID proxy mode.
"""
import re, subprocess, sys

ROOT = __file__.rsplit('/scripts/', 1)[0]
WRITE = '--write' in sys.argv
if WRITE: sys.argv.remove('--write')
seq = 1


def hci(params):
    out = subprocess.run([ROOT + '/scripts/hw.sh', 'h', 'bt', 'cmd'] + params,
                         capture_output=True, text=True, cwd=ROOT).stdout
    return [bytes(int(x, 16) for x in l.split()[1:])
            for l in out.splitlines() if l.startswith('event:')]


def bccmd(varid, payload_words, kind=0x0000):
    """GETREQ (kind 0) or SETREQ (kind 2) varid with payload; returns
    (status, payload words) or None."""
    global seq
    if kind != 0 and not WRITE: sys.exit('refusing to write without --write')
    payload_words = payload_words + [0] * (4 - len(payload_words))  # 9 words at least
    words = [kind, 5 + len(payload_words), seq, varid, 0] + payload_words
    seq += 1
    body = bytes([0xC2]) + b''.join(w.to_bytes(2, 'little') for w in words)
    cmd = ['00', 'fc', '%02x' % len(body)] + ['%02x' % b for b in body]
    for ev in hci(cmd):
        if ev[0] == 0xFF and len(ev) >= 13 and ev[2] == 0xC2:
            w = [int.from_bytes(ev[i:i + 2], 'little') for i in range(3, len(ev) - 1, 2)]
            if w[0] == 1 and w[2] == seq - 1:
                return w[4], w[5:]
    return None


def psget(key, n, stores=0):
    r = bccmd(0x7003, [key, n, stores] + [0] * n)
    if r is None or r[0] != 0: return None
    return r[1][3:3 + n]


def pssize(key):
    r = bccmd(0x3006, [key, 0, 0x0000])
    return r[1][1] if r and r[0] == 0 else None


def psnext(key, stores=0):
    r = bccmd(0x3005, [key, stores, 0])     # reply: key, stores, next key
    return r[1][2] if r and r[0] == 0 else None


def addr_words(text):
    """AA:BB:CC:DD:EE:FF -> CSR's 4-word BD_ADDR: LAP high, LAP low, UAP, NAP
    (0x0001 holds 00xx xxxx 0093 000d for 00:0D:93:xx:xx:xx)."""
    b = [int(x, 16) for x in text.split(':')]
    if len(b) != 6: sys.exit('address as AA:BB:CC:DD:EE:FF')
    return [b[3], (b[4] << 8) | b[5], b[2], (b[0] << 8) | b[1]]


def words_addr(w):
    return '%02X:%02X:%02X:%02X:%02X:%02X' % (w[3] >> 8, w[3] & 255, w[2], w[0],
                                               w[1] >> 8, w[1] & 255)


def psset(key, stores, value):
    r = bccmd(0x7003, [key, len(value), stores] + list(value), kind=0x0002)
    return r and r[0]


def fmt(ws):
    return ' '.join('%04x' % w for w in ws)


def h(*args):
    return subprocess.run([ROOT + '/scripts/hw.sh', 'h'] + list(args),
                          capture_output=True, text=True, cwd=ROOT).stdout


def up():
    import time
    entry = 'Devices:device-tree:pci:usb:hub:interface'
    if '00008204' not in h('registry', entry):
        print(h('bt', 'hci').strip().splitlines()[-1])
        for _ in range(10):
            time.sleep(3)
            if '00008204' in h('registry', entry): break
    m = re.search(r'^deviceRef\s+4\s+([0-9a-f]{8})', h('registry', entry), re.M)
    if not m: sys.exit('no 05ac:8204 in the registry')
    print(h('bt', 'open', m.group(1)).strip())


def main():
    a = sys.argv[1:]
    if not a: print(__doc__); return
    if a[0] == 'up': up(); return
    if a[0] == 'buildid':
        r = bccmd(0x2819, [0, 0, 0, 0])
        print('build id', r and r[1][0], r)
    elif a[0] == 'get':
        key = int(a[1], 16)
        n = int(a[2]) if len(a) > 2 else (pssize(key) or 0)
        print('%04x [%s] %s' % (key, n, fmt(psget(key, n) or [])))
    elif a[0] == 'keys':
        bits = psget(0x00C9, 1)
        print('link-key slots in use (0x00c9):', bits and '%04x' % bits[0])
        for k in range(0x00CA, 0x00DA):
            v = psget(k, 12)
            if v: print('  slot %2d (%04x): %s, key present' % (k - 0xCA, k, words_addr(v)))
        for k in range(0x028A, 0x0290):
            n = pssize(k)
            if n:
                v = psget(k, n)
                print('  USR%d (%04x) [%d]: %s%s' % (k - 0x28A, k, n, fmt(v),
                      '  = ' + words_addr(v) if n == 4 else ''))
    elif a[0] == 'set':
        key, stores = int(a[1], 16), int(a[2], 0)
        if stores & 2: sys.exit('never the factory store')
        print('status', psset(key, stores, [int(x, 16) for x in a[3:]]))
    elif a[0] == 'clr':
        key, stores = int(a[1], 16), int(a[2], 0)
        if stores & 2: sys.exit('never the factory store')
        r = bccmd(0x500C, [key, stores], kind=0x0002)    # PS_CLR_STORES
        print('status', r and r[0])
    elif a[0] == 'proxy':
        stores = int(a[2], 0) if len(a) > 2 else 8
        if stores & 2: sys.exit('never the factory store')
        print('USR0 <- %s in stores %d: status %s' % (a[1], stores, psset(0x028A, stores, addr_words(a[1]))))
    elif a[0] == 'reset':
        bccmd(0x4002, [], kind=0x0002)                   # WARM_RESET: no reply
        print('warm reset sent; the module re-enumerates in its boot mode')
    elif a[0] == 'dump':
        # stores: 0 every store; 1 implementation (PSI), 2 factory (PSF),
        # 4 ROM defaults, 8 RAM
        stores = int(a[1], 0) if len(a) > 1 else 0
        key, seen = 0, 0
        while seen < 600:
            nk = psnext(key, stores)
            if not nk or nk <= key: break
            key = nk
            n = pssize(key)
            v = psget(key, n, stores) if n else []
            print('%04x [%s] %s' % (key, n, fmt(v or [])), flush=True)
            seen += 1
        print('%d keys' % seen)


main()
