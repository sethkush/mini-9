import socket, sys, time
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
import os
BASE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(BASE))
RUNDIR = os.environ.get("OS9LIVES_RUNDIR", os.path.join(ROOT, "images", "qemu"))
sock.connect(os.path.join(RUNDIR, "monitor.sock"))
time.sleep(0.4)
try: sock.recv(65536)
except Exception: pass
for cmd in sys.argv[1:]:
    sock.sendall((cmd + "\n").encode())
    time.sleep(1.2)
    try:
        data = sock.recv(200000).decode(errors="replace")
        print(data.strip()[:2000])
    except Exception as e:
        print("(no reply)", e)
sock.close()
