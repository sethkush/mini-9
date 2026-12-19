#!/usr/bin/env python3
"""Decode the USB mouse driver's status record (src/usbmouse/usbmouse.c,
UsbMouseStatus) from the hex lines of `harnessctl IP gestalt GtMs 72`.

    harnessctl IP gestalt GtMs 72 | scripts/usbmouse-status.py
"""
import struct, sys

data = bytearray()
for line in sys.stdin:
    line = line.strip()
    if not line or line.startswith('gestalt'):
        if 'refused' in line or 'not' in line:
            print(line)
        continue
    try:
        data += bytes(int(x, 16) for x in line.split())
    except ValueError:
        print(line)
if len(data) < 64:
    sys.exit("no status record (driver never loaded?) -- got %d bytes" % len(data))
(ver, state, loads, reports, errors, lasterr, errstage, ctrl, wheel, wheelev,
 maxpkt) = struct.unpack('>IIIIIiIIiII', data[:44])
last = data[44:52]
lastlen, cdm, fin = struct.unpack('>III', data[52:64])
refused = struct.unpack('>I', data[64:68])[0] if len(data) >= 68 else 0
notmouse = struct.unpack('>I', data[68:72])[0] if len(data) >= 72 else 0
states = ['idle', 'configure', 'set-protocol', 'find-pipe', 'reading', 'stopped']
print("version %d; state %s; loads %d, finalized %d; cdm %d" %
      (ver, states[state] if state < len(states) else state, loads, fin, struct.unpack('>i', struct.pack('>I', cdm))[0]))
print("reports %d (max packet %d), last %s; errors %d (last %d at %s)" %
      (reports, maxpkt, last[:lastlen].hex(' ') or '-', errors, lasterr,
       states[errstage] if errstage < len(states) else errstage))
print("control-clicks %d; wheel %+d in %d events; second mice refused %d; not a mouse %d" % (ctrl, wheel, wheelev, refused, notmouse))
wakes = struct.unpack('>I', data[72:76])[0] if len(data) >= 76 else 0
renewals = struct.unpack('>I', data[76:80])[0] if len(data) >= 80 and ver >= 3 else 0
print("wakes %d; cursor device renewals %d" % (wakes, renewals))
