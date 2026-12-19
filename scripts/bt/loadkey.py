# Load one BR/EDR link key into the Linux Bluetooth stack (mgmt Load Link Keys),
# for hci0, without bluetoothd. usage: loadkey.py AA:BB:CC:DD:EE:FF KEYHEX32
import ctypes, socket, struct, sys, os
AF_BLUETOOTH, BTPROTO_HCI, HCI_CHANNEL_CONTROL = 31, 1, 3
libc = ctypes.CDLL(None, use_errno=True)
fd = libc.socket(AF_BLUETOOTH, socket.SOCK_RAW | socket.SOCK_CLOEXEC, BTPROTO_HCI)
addr = struct.pack("<HHH", AF_BLUETOOTH, 0xFFFF, HCI_CHANNEL_CONTROL)   # hci_dev none
if libc.bind(fd, addr, len(addr)) < 0: sys.exit("bind: %s" % os.strerror(ctypes.get_errno()))
bd = bytes(int(x, 16) for x in reversed(sys.argv[1].split(":")))
key = bytes.fromhex(sys.argv[2])
params = struct.pack("<BH", 0, 1) + bd + bytes([0, 0x00]) + key + bytes([4])  # BR/EDR, combination, PIN length 4
pkt = struct.pack("<HHH", 0x0012, 0, len(params)) + params
os.write(fd, pkt)
r = os.read(fd, 64)
ev, idx, ln = struct.unpack("<HHH", r[:6])
op, status = struct.unpack("<HB", r[6:9])
print("mgmt event %04x opcode %04x status %d" % (ev, op, status))
