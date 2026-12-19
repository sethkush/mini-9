"""Usage: scripts/ati-power-emu.py PATH/rh.code   (needs: pip install unicorn capstone)

rh.code is the code section of the mini's ROM ATY,RockHopper2 ndrv (Apple's;
not in this repo). Exits non-zero if the patch changes anything but the one
case it is for.

Run ATI's real power code (ROM ATY,RockHopper2 ndrv, rh.code) in unicorn,
original and patched, through sleep/wake/display sequences.

Only two routines run for real: the SetPowerState dispatcher (0x618..0x79c)
and the power routine (0xc6fc..0xca90). Every call out of them is stubbed and
recorded; my_count's get (0xa1cc) and set (0xa150) are modelled.
"""
import struct, sys, itertools
from unicorn import Uc, UC_ARCH_PPC, UC_MODE_PPC32, UC_MODE_BIG_ENDIAN, UC_HOOK_CODE
from unicorn.ppc_const import *
from capstone import Cs, CS_ARCH_PPC, CS_MODE_32, CS_MODE_BIG_ENDIAN

CODE = open(sys.argv[1], 'rb').read()
BASE, G, REQ, STACK, STOP = 0x100000, 0x400000, 0x300000, 0x380000, 0x2FF000

# The patch, read from sleepfix.c so the test checks what ships: (offset, ROM word, new word).
import os, re
_sf = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'ndrv', 'sleepfix.c')).read()
_tbl = _sf[_sf.index('kAtiTest[] = {'):]
_tbl = _tbl[:_tbl.index('};')]
PATCH = [tuple(int(x, 16) for x in m) for m in re.findall(r'\{ 0x([0-9a-f]+), 0x([0-9a-f]+), 0x([0-9a-f]+) \}', _tbl)]
assert len(PATCH) == 11, PATCH

def code(patched):
    b = bytearray(CODE)
    for off, was, now in PATCH:
        assert struct.unpack('>I', b[off:off+4])[0] == was, hex(off)
        if patched: b[off:off+4] = struct.pack('>I', now)
    return bytes(b)

REAL = [(0x618, 0x79c), (0xc6fc, 0xca90)]
NAMES = {0xc670: 'msg', 0xb42c: 'panel-off', 0xb450: 'panel', 0x3fc0: 'notify',
         0x99d4: 'init1', 0x9860: 'init2', 0x93e0: 'init3', 0x8f64: 'init4',
         0x9420: 'init5', 0x7578: 'init6', 0x8ffc: 'init7',
         0x7388: 'sleep1', 0x9978: 'sleep2', 0x73fc: 'sleep-last', 0x8e2c: 'sleep-power'}

class Run:
    def __init__(self, patched, st=3, flags=0x1000, count=1, maxc=1):
        self.uc = uc = Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)
        uc.mem_map(BASE, 0x20000)
        uc.mem_write(BASE, code(patched))
        uc.mem_map(STOP, 0x1000)
        uc.mem_map(REQ, 0x1000)
        uc.mem_map(STACK - 0x10000, 0x20000)
        uc.mem_map(G, 0x20000)
        self.count, self.log = count, []
        self.w(G + 4, flags); self.w(G + 0x160, st); uc.mem_write(G + 0xc5, bytes([maxc]))
        uc.hook_add(UC_HOOK_CODE, self.hook)

    def w(self, a, v): self.uc.mem_write(a, struct.pack('>I', v & 0xffffffff))
    def r(self, a): return struct.unpack('>I', self.uc.mem_read(a, 4))[0]

    def hook(self, uc, addr, size, _):
        off = addr - BASE
        if addr == STOP or any(a <= off < b for a, b in REAL): return
        r3, r4, r5 = (uc.reg_read(x) for x in (UC_PPC_REG_3, UC_PPC_REG_4, UC_PPC_REG_5))
        if off == 0xa1cc: self.w(r5, self.count)               # get my_count
        elif off == 0xa150: self.count = self.r(r5); self.log.append(('count', self.count))
        else: self.log.append((NAMES.get(off, hex(off)), r4) if off in (0xc670, 0xb450) else NAMES.get(off, hex(off)))
        uc.reg_write(UC_PPC_REG_3, 0)
        uc.reg_write(UC_PPC_REG_PC, uc.reg_read(UC_PPC_REG_LR))

    def call(self, fn, state):
        uc = self.uc
        self.w(REQ, state); self.w(REQ + 4, 0); self.w(REQ + 8, 0)
        uc.reg_write(UC_PPC_REG_1, STACK); uc.reg_write(UC_PPC_REG_2, G)
        uc.reg_write(UC_PPC_REG_3, REQ); uc.reg_write(UC_PPC_REG_4, G)
        uc.reg_write(UC_PPC_REG_LR, STOP)
        self.log = []
        uc.emu_start(BASE + fn, STOP, count=100000)
        res = uc.reg_read(UC_PPC_REG_3)
        return dict(ret=res - (1 << 32) if res & 0x80000000 else res, log=self.log,
                    st=self.r(G + 0x160), flags=self.r(G + 4), count=self.count)

def seq(patched, states, **kw):
    r = Run(patched, **kw)
    return [(hex(s), r.call(0x618, s)) for s in states]

def show(title, states, **kw):
    print('==', title, [hex(s) for s in states], kw)
    for p in (False, True):
        print(' ', 'PATCHED ' if p else 'ORIGINAL')
        for s, o in seq(p, states, **kw):
            print('    %-5s ret %-4d state %d flags %05x count %d  %s' % (s, o['ret'], o['st'], o['flags'], o['count'], o['log']))

if __name__ == '__main__':
    md = Cs(CS_ARCH_PPC, CS_MODE_32 | CS_MODE_BIG_ENDIAN)
    print('patched block:')
    for i in md.disasm(code(True)[0xc71c:0xc754], 0xc71c): print('   %x: %s %s' % (i.address, i.mnemonic, i.op_str))

    show('plain sleep/wake', [0x80, 0x81])
    show('panel off (kAVPowerOff), sleep, wake  <- the bug', [0, 0x80, 0x81])
    show('dim (state 1, Energy Saver), sleep, wake', [1, 0x80, 0x81])
    show('panel off then on, no sleep', [0, 3])
    show('two sleeps in a row, wake', [0x80, 0x80, 0x81])
    show('repeat: off, sleep, wake x3', [0, 0x80, 0x81] * 3)
    show('off, sleep, wake, then panel on', [0, 0x80, 0x81, 3])

    # Exhaustive: the power routine alone, every (state, chip-awake flag, request).
    print('== power routine (0xc6fc) alone, all combinations: where do original and patched differ?')
    diffs = 0
    for st, fl, req, cnt in itertools.product(range(4), (0x1000, 0, 0x1010, 0x10), range(4), (0, 1, 2)):
        a = Run(False, st=st, flags=fl, count=cnt).call(0xc6fc, req)
        b = Run(True, st=st, flags=fl, count=cnt).call(0xc6fc, req)
        if a != b:
            diffs += 1
            expect = (st == 0 and req == 0 and fl & 0x1000)
            print('   %s state %d flags %05x req %d count %d' % ('expected' if expect else 'UNEXPECTED', st, fl, req, cnt))
            print('      orig   ', a); print('      patched', b)
            if not expect: sys.exit('FAIL: unexpected difference')
    print('   %d differences, all in the one intended case (state 0, request 0, chip awake)' % diffs)
