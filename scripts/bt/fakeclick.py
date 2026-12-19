# linuxbox as a mouse: one click where the pointer is.
import socket, time
MINI = __import__("os").environ["MINI_BDADDR"]  # the mini's Bluetooth address
def l2(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(15); s.connect((MINI, psm)); return s
ctl = l2(0x11); intr = l2(0x13); time.sleep(1.5)
intr.send(bytes([0xA1, 2, 0, 0, 0])); time.sleep(1.5)       # first report: the Mac makes the pointer device
intr.send(bytes([0xA1, 2, 1, 0, 0])); time.sleep(0.15)
intr.send(bytes([0xA1, 2, 0, 0, 0])); time.sleep(1)
print("clicked"); intr.close(); ctl.close()
