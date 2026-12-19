#!/usr/bin/env python3
"""Read hardware state on the Mac mini G4 under Linux, as root: I2C buses
(EDID, the MAX6642 sensor, anything else that answers), and the BCM4306's
registers while b43 runs it: the core window, the backplane registers, and
the PHY and radio registers through their indirect access ports.

    python3 regdump.py [BAR0-ADDRESS]      (default: from sysfs, 0001:00:12.0)
"""
import fcntl, glob, mmap, os, struct, sys, time

I2C_SLAVE_FORCE = 0x0706

def i2c_buses():
    for d in sorted(glob.glob('/sys/class/i2c-dev/i2c-*')):
        n = int(d.rsplit('-', 1)[1])
        try: name = open(d + '/name').read().strip()
        except OSError: name = '?'
        yield n, name

def i2c_read(bus, addr, reg, count):
    """Write the register pointer, then read count bytes (a combined
    transaction is not available on every Mac bus, so two plain ones)."""
    fd = os.open('/dev/i2c-%d' % bus, os.O_RDWR)
    try:
        fcntl.ioctl(fd, I2C_SLAVE_FORCE, addr)
        os.write(fd, bytes([reg]))
        return os.read(fd, count)
    finally:
        os.close(fd)

print('== I2C')
for bus, name in i2c_buses():
    print('bus %d: %s' % (bus, name))
    # Only EDID (0x50, any bus) and the MAX6642 the device tree names (0x48 on
    # 'pmu 1'): a stray pointer write to an unknown chip could change it.
    for addr in (0x50,) + ((0x48,) if name == 'pmu 1' else ()):
        try:
            if addr == 0x50:
                d = i2c_read(bus, addr, 0, 128)
                if d[:8] == b'\x00\xff\xff\xff\xff\xff\xff\x00':
                    ext = d[126]
                    for blk in range(1, ext + 1):
                        d += i2c_read(bus, addr, 128 * blk, 128)
                    print('  0x50 EDID (%d bytes): %s' % (len(d), d.hex()))
                    open('/tmp/edid-bus%d.bin' % bus, 'wb').write(d)
                elif d:
                    print('  0x50 answers: %s' % d[:16].hex())
            else:
                regs = {}
                for reg in list(range(0x00, 0x20)) + [0xfe, 0xff]:
                    regs[reg] = i2c_read(bus, addr, reg, 1)[0]
                print('  0x%02x regs: %s' % (addr, ' '.join('%02x=%02x' % kv for kv in regs.items())))
        except OSError:
            pass

# --- The wifi card ---------------------------------------------------------
dev = '/sys/bus/pci/devices/0001:00:12.0'
base = int(sys.argv[1], 0) if len(sys.argv) > 1 else int(open(dev + '/resource').read().split()[0], 16)
# /dev/mem is closed by STRICT_DEVMEM on this kernel; the device's own
# resource file maps the same BAR.
try:
    fd = os.open(dev + '/resource0', os.O_RDWR | os.O_SYNC)
    m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=0)
except OSError:
    fd = os.open('/dev/mem', os.O_RDWR | os.O_SYNC)
    m = mmap.mmap(fd, 0x2000, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=base)
r16 = lambda o: struct.unpack('<H', m[o:o + 2])[0]
r32 = lambda o: struct.unpack('<I', m[o:o + 4])[0]
def w16(o, v): m[o:o + 2] = struct.pack('<H', v)

# Reads with side effects: the TX status FIFO (0x170-0x177) pops on read; the
# PIO/DMA windows (0x200-0x3ef here) move data; 0x3f0-0x3ff are the indirect
# PHY/radio ports, read below on purpose.
SKIP = [(0x170, 0x180), (0x200, 0x3f0), (0x3f0, 0x400)]
print('== 802.11 core window at 0x%x (32-bit reads, little-endian)' % base)
for o in range(0, 0x1000, 4):
    if any(a <= o < b for a, b in SKIP): continue
    v = r32(o)
    if v not in (0, 0xffffffff): print('  %03x: %08x' % (o, v))
print('== backplane (sb) registers 0xf00-0xfff')
for o in range(0xf00, 0x1000, 4):
    print('  %03x: %08x' % (o, r32(o)))

def phy_read(reg):
    w16(0x3fc, reg); return r16(0x3fe)
def radio_read(reg):
    w16(0x3f6, reg | 0x80); return r16(0x3fa)

for rnd in (1, 2):   # twice: anything that differs was changing under us
    print('== PHY registers, pass %d (B: 0x000-0x0ff, OFDM: 0x400-0x4ff, ext-G: 0x800-0x8ff)' % rnd)
    for lo, hi in ((0x000, 0x100), (0x400, 0x500), (0x800, 0x900)):
        row = []
        for reg in range(lo, hi):
            row.append('%04x' % phy_read(reg))
            if len(row) == 16:
                print('  %03x: %s' % (reg - 15, ' '.join(row))); row = []
    print('== radio 2050 registers, pass %d (0x00-0x7f)' % rnd)
    for lo in range(0, 0x80, 16):
        print('  %02x: %s' % (lo, ' '.join('%04x' % radio_read(r) for r in range(lo, lo + 16))))
    time.sleep(1)
