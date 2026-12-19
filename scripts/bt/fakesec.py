import socket, struct, time
MINI = __import__("os").environ["MINI_BDADDR"]  # the mini's Bluetooth address
SOL_BLUETOOTH, BT_SECURITY = 274, 4
def l2(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.setsockopt(SOL_BLUETOOTH, BT_SECURITY, struct.pack("BB", 2, 0))   # medium: authenticated + encrypted
    s.settimeout(20); s.connect((MINI, psm)); return s
ctl = l2(0x11); intr = l2(0x13); print("secure channels open")
time.sleep(1.5)
for _ in range(10): intr.send(bytes([0xA1, 2, 0, 10, 0])); time.sleep(0.05)
for _ in range(10): intr.send(bytes([0xA1, 2, 0, 0xF6, 0])); time.sleep(0.05)
print("sent moves"); time.sleep(1); intr.close(); ctl.close()
