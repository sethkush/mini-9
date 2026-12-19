#!/usr/bin/env python3
"""Second pass on the Mac mini G4, as root: everything about power and sleep,
and the device state collect-hw.sh cannot get with shell tools.

- every Open Firmware platform function (platform-*, platform-do-*), in full,
  with its node, and every sleep/power property;
- the power manager through /dev/pmu (model, can-sleep, ADB) and /proc/pmu;
- UniNorth (memory controller, clocks, power) and KeyLargo/Intrepid
  (feature control registers, GPIOs) registers, where the kernel allows a read
  (STRICT_DEVMEM refuses regions a driver holds; those are reported, not read);
- the Radeon's video BIOS (the PCI ROM);
- the Ethernet PHY's MII registers;
- the FireWire controller's config ROM.

    python3 collect-power.py > power.txt
"""
import fcntl, glob, mmap, os, socket, struct, sys

DT = '/sys/firmware/devicetree/base'

def section(t): print('\n==== %s' % t, flush=True)

def prop_text(path):
    b = open(path, 'rb').read()
    s = b.rstrip(b'\0')
    if s and all(32 <= c < 127 or c == 0 for c in s):
        return repr(s.replace(b'\0', b'|').decode())
    return b.hex(' ')

section('Open Firmware platform functions and power properties')
for root, dirs, files in os.walk(DT):
    for f in sorted(files):
        lf = f.lower()
        if (lf.startswith('platform') or 'sleep' in lf or 'wake' in lf or 'power' in lf
                or 'clock' in lf or lf.startswith('aapl,') or 'pm' == lf[:2]):
            p = os.path.join(root, f)
            print('%s/%s = %s' % (root[len(DT):] or '/', f, prop_text(p)))

section('cpus node (all properties)')
for p in sorted(glob.glob(DT + '/cpus/*/*')):
    if os.path.isfile(p): print('%s = %s' % (p[len(DT):], prop_text(p)))

section('uni-n node (all properties, children too)')
for root, dirs, files in os.walk(DT + '/uni-n@f8000000'):
    for f in sorted(files):
        print('%s/%s = %s' % (root[len(DT):], f, prop_text(os.path.join(root, f))))

section('/dev/pmu')
IOR = lambda t, nr, size: (2 << 29) | (size << 16) | (ord(t) << 8) | nr   # PowerPC encoding
try:
    fd = os.open('/dev/pmu', os.O_RDONLY)
    for name, nr in (('GET_MODEL', 3), ('HAS_ADB', 4), ('CAN_SLEEP', 5), ('GET_BACKLIGHT', 1)):
        try:
            buf = bytearray(4)
            fcntl.ioctl(fd, IOR('B', nr, 4), buf)
            print('PMU_IOC_%s = %d' % (name, struct.unpack('>i', buf)[0]))
        except OSError as e:
            print('PMU_IOC_%s: %s' % (name, e))
    os.close(fd)
except OSError as e:
    print('/dev/pmu:', e)
for f in sorted(glob.glob('/proc/pmu/*')):
    print('-- %s' % f); print(open(f).read())

section('physical register windows')
iomem = open('/proc/iomem').read()
print(iomem)
def dump(name, base, size, width=4):
    try:
        fd = os.open('/dev/mem', os.O_RDONLY | os.O_SYNC)
        m = mmap.mmap(fd, size, mmap.MAP_SHARED, mmap.PROT_READ, offset=base)
    except OSError as e:
        print('%s at 0x%x: not readable (%s)' % (name, base, e)); return
    print('%s at 0x%x, %d bytes (big-endian 32-bit words, zero rows skipped):' % (name, base, size))
    for o in range(0, size, 16):
        row = [struct.unpack('>I', m[o + i:o + i + 4])[0] for i in range(0, 16, 4)]
        if any(row): print('  %05x: %s' % (o, ' '.join('%08x' % v for v in row)))
    m.close(); os.close(fd)
dump('UniNorth', 0xf8000000, 0x1000)
macio = None
for line in open('/proc/bus/pci/devices'):
    parts = line.split()
    if parts[1] == '106b003e': macio = int(parts[3], 16) & ~0xf
if macio:
    dump('mac-io FCRs and GPIOs (KeyLargo/Intrepid)', macio, 0x1000)

section('Radeon video BIOS')
rom = '/sys/bus/pci/devices/0000:00:10.0/rom'
try:
    open(rom, 'w').write('1')
    data = open(rom, 'rb').read()
    open(rom, 'w').write('0')
    open('/tmp/radeon-vbios.bin', 'wb').write(data)
    print('read %d bytes to /tmp/radeon-vbios.bin; signature %s' % (len(data), data[:2].hex()))
    for s in set(x for x in data.split(b'\0') if len(x) > 8 and all(32 <= c < 127 for c in x)):
        if any(k in s for k in (b'ATI', b'RV', b'Radeon', b'BIOS', b'Apple', b'VER', b'Copyright')): print('  ', s.decode()[:100])
except OSError as e:
    print('rom:', e)

section('Ethernet PHY MII registers (eth0)')
SIOCGMIIPHY, SIOCGMIIREG = 0x8947, 0x8948
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
try:
    req = bytearray(struct.pack('16sHHHH', b'eth0', 0, 0, 0, 0) + bytes(8))
    fcntl.ioctl(s, SIOCGMIIPHY, req)
    phy = struct.unpack_from('H', req, 16)[0]
    regs = []
    for r in range(32):
        req = bytearray(struct.pack('16sHHHH', b'eth0', phy, r, 0, 0) + bytes(8))
        fcntl.ioctl(s, SIOCGMIIREG, req)
        regs.append(struct.unpack_from('H', req, 22)[0])
    print('PHY address %d' % phy)
    for i in range(0, 32, 8): print('  %02x: %s' % (i, ' '.join('%04x' % v for v in regs[i:i + 8])))
except OSError as e:
    print('MII:', e)

section('FireWire')
for f in sorted(glob.glob('/sys/bus/firewire/devices/*/*')):
    if os.path.isfile(f) and os.access(f, os.R_OK):
        try: b = open(f, 'rb').read(2048)
        except OSError: continue
        print('%s = %s' % (f, b.hex(' ') if f.endswith('config_rom') else b.decode(errors='replace').strip()[:200]))

section('kernel view of the board')
for f in ('/proc/cpuinfo', '/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies'):
    try: print('-- %s\n%s' % (f, open(f).read()))
    except OSError as e: print(f, e)
print(os.popen('dmesg | head -60').read())
print(os.popen('dmesg | grep -i -E "pmac|pmu|uninorth|keylargo|intrepid|feature|sleep|suspend|cpufreq|therm|fan"').read())
