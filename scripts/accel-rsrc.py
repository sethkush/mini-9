#!/usr/bin/env python3
"""Make an accelerated code resource: a routine descriptor followed by a PEF.

    accel-rsrc.py IN.pef OUT.bin [procInfo]

Inside Macintosh: PowerPC System Software, "Accelerated Code Resources": the
resource begins with a RoutineDescriptor (MixedMode.h) holding one
RoutineRecord whose procDescriptor is the offset of a PEF container from the
start of the descriptor, flagged kProcDescriptorIsRelative |
kFragmentNeedsPreparing. 68k code that jumps to the resource hits
_MixedModeMagic (0xAAFE); Mixed Mode has the Code Fragment Manager prepare the
container and calls its main entry point natively. The PEF's main is set at
link time (-Wl,-e,Name).

The layout, big-endian, with mac68k packing (32 bytes in all):
  RoutineDescriptor: goMixedModeTrap u16, version s8, routineDescriptorFlags
    u8, reserved1 u32, reserved2 u8, selectorInfo u8, routineCount u16
    (routines minus one)
  RoutineRecord: procInfo u32, reserved1 s8, ISA s8, routineFlags u16,
    procDescriptor u32, reserved2 u32, selector u32
"""
import struct
import sys

MIXED_MODE_MAGIC = 0xAAFE
ROUTINE_DESCRIPTOR_VERSION = 7
POWERPC_ISA = 1                 # kPowerPCISA | kPowerPCRTA
PROC_DESCRIPTOR_IS_RELATIVE = 0x01
FRAGMENT_NEEDS_PREPARING = 0x02

src, dst = sys.argv[1], sys.argv[2]
proc_info = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0   # pascal void (void)
pef = open(src, 'rb').read()
if pef[:8] != b'Joy!peff':
    sys.exit('%s is not a PEF container' % src)

header = struct.pack('>HbBIBBH', MIXED_MODE_MAGIC, ROUTINE_DESCRIPTOR_VERSION,
                     0, 0, 0, 0, 0)
record = struct.pack('>IbbHIII', proc_info, 0, POWERPC_ISA,
                     PROC_DESCRIPTOR_IS_RELATIVE | FRAGMENT_NEEDS_PREPARING,
                     32, 0, 0)
rd = header + record
assert len(rd) == 32
open(dst, 'wb').write(rd + pef)
