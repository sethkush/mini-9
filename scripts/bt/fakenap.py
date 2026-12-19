# linuxbox as a Bluetooth network access point (PAN NAP) for the mini's
# "Bluetooth" network port: takes the BNEP connection on PSM 15 and bridges its
# Ethernet frames to a TAP device, pan0 (10.15.0.1/24), with a DHCP server on
# pan0 only (dnsmasq, no DNS). Nothing else on linuxbox is touched; pan0 goes
# away when this ends. usage (sudo): fakenap.py [SECS]
import fcntl, os, select, socket, struct, subprocess, sys, time

SECS = float(sys.argv[1]) if len(sys.argv) > 1 else 600
SOL_L2CAP, L2CAP_OPTIONS = 6, 1
TUNSETIFF, IFF_TAP, IFF_NO_PI = 0x400454CA, 0x0002, 0x1000
OPTS = "=HHHBBBxH"          # omtu imtu flush_to mode fcs max_tx txwin

def listen(psm):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    o = list(struct.unpack(OPTS, s.getsockopt(SOL_L2CAP, L2CAP_OPTIONS, struct.calcsize(OPTS))))
    o[0] = o[1] = 1691      # BNEP's MTU, both ways
    s.setsockopt(SOL_L2CAP, L2CAP_OPTIONS, struct.pack(OPTS, *o))
    s.bind(("00:00:00:00:00:00", psm)); s.listen(1)
    return s

def mac(s): return bytes(int(x, 16) for x in s.split(":"))

tap = os.open("/dev/net/tun", os.O_RDWR)
fcntl.ioctl(tap, TUNSETIFF, struct.pack("16sH", b"pan0", IFF_TAP | IFF_NO_PI))
subprocess.run(["ip", "link", "set", "pan0", "up"], check=True)
subprocess.run(["ip", "addr", "add", "10.15.0.1/24", "dev", "pan0"], check=True)
dhcp = subprocess.Popen(["dnsmasq", "--no-daemon", "--conf-file=/dev/null", "--interface=pan0",
                         "--bind-interfaces", "--except-interface=lo", "--port=0", "--log-dhcp",
                         "--dhcp-range=10.15.0.10,10.15.0.50,1h", "--dhcp-leasefile=/tmp/pan.leases"],
                        stdout=sys.stdout, stderr=sys.stdout)
srv = listen(15)
print("waiting for BNEP on PSM 15", flush=True)
end = time.time() + SECS
rx = tx = 0
try:
    while time.time() < end:
        r, _, _ = select.select([srv], [], [], 1)
        if not r: continue
        conn, peer = srv.accept()
        print("BNEP channel from", peer, flush=True)
        me = mac(open("/sys/class/bluetooth/hci0/address").read().strip()) if os.path.exists("/sys/class/bluetooth/hci0/address") else b"\0" * 6
        them = mac(peer[0])
        while time.time() < end:
            r, _, _ = select.select([conn, tap], [], [], 1)
            if conn in r:
                try: p = conn.recv(2000)
                except OSError as e: print("channel closed:", e, flush=True); break
                if not p: print("channel closed", flush=True); break
                t, ext, q = p[0] & 0x7F, p[0] & 0x80, p[1:]
                if t == 1:                          # control
                    c = q[0]
                    if c == 0x01:                   # setup connection request
                        n = q[1]; dst, src = q[2:2 + n], q[2 + n:2 + 2 * n]
                        print("setup: to %s from %s" % (dst.hex(), src.hex()), flush=True)
                        conn.send(bytes([0x01, 0x02, 0x00, 0x00]))
                    elif c in (0x03, 0x05): conn.send(bytes([0x01, c + 1, 0x00, 0x00]))
                    else: print("control", q.hex(), flush=True)
                    continue
                if t == 0: dst, src, pr, pl = q[0:6], q[6:12], q[12:14], q[14:]
                elif t == 2: dst, src, pr, pl = me, them, q[0:2], q[2:]
                elif t == 3: dst, src, pr, pl = me, q[0:6], q[6:8], q[8:]
                elif t == 4: dst, src, pr, pl = q[0:6], them, q[6:8], q[8:]
                else: print("BNEP type", t, flush=True); continue
                while ext and len(pl) >= 2:
                    ext = pl[0] & 0x80; pl = pl[2 + pl[1]:]
                os.write(tap, dst + src + pr + pl); rx += 1
            if tap in r:
                f = os.read(tap, 2000)
                conn.send(b"\x00" + f); tx += 1
        conn.close()
        print("frames: %d from the Mac, %d to it" % (rx, tx), flush=True)
finally:
    print("frames: %d from the Mac, %d to it" % (rx, tx), flush=True)
    dhcp.terminate()
    os.close(tap)
