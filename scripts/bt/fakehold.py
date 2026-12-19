import socket, time
MINI = __import__("os").environ["MINI_BDADDR"]  # the mini's Bluetooth address
def l2(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(15); s.connect((MINI, psm)); return s
ctl = l2(0x11); intr = l2(0x13); time.sleep(1.5)
def rep(b, dx, dy): intr.send(bytes([0xA1, 0x02, b, dx & 0xFF, dy & 0xFF]))
for _ in range(40): rep(0, -100, -100); time.sleep(0.02)   # to the top-left corner
for _ in range(3): rep(0, 6, 3); time.sleep(0.05)           # onto "File"
time.sleep(0.5)
rep(1, 0, 0); print("button down", flush=True)
time.sleep(int(__import__('sys').argv[1]) if len(__import__('sys').argv) > 1 else 8)
rep(0, 0, 0); print("button up", flush=True)
time.sleep(1); intr.close(); ctl.close()
