"""A Bluetooth HID device (keyboard or mouse) as real ones behave, for
fakekbd.py and fakemouse.py.

What real devices do that the old fakes did not:
  - reconnect by themselves on a key press or movement, and send that
    report as soon as the interrupt channel is open: before the host has
    asked for the boot protocol, so in the device's own report format
  - start in report protocol; switch on SET_PROTOCOL and answer every
    control request (HANDSHAKE, or DATA for GET_ requests)
  - take output reports (keyboard LEDs) on the interrupt channel
  - go into sniff mode after a few idle seconds (--sniff), so the next
    report waits for a sniff anchor point

Profiles (report-protocol formats):
  keyboard  boot     report id 1, the boot layout (Apple and most keyboards)
            noid     no report id: modifiers, reserved, 6 keys (one-report keyboards)
  mouse     boot     report id 2: buttons, dx, dy (the boot layout)
            logi     report id 2: buttons, 12-bit dx and dy packed, wheel
            noid     no report id: buttons, dx, dy, wheel
"""
import fcntl, socket, struct, threading, time

MINI = __import__("os").environ["MINI_BDADDR"]  # the mini's Bluetooth address
HANDSHAKE_OK, ERR_INVALID_REPORT_ID, ERR_UNSUPPORTED = 0x00, 0x02, 0x03

def log(*a): print("%7.2f" % (time.time() - T0), *a, flush=True)
T0 = time.time()

def l2(psm, addr=MINI):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(15); s.connect((addr, psm)); s.settimeout(None); return s

class HidDevice:
    def __init__(self, kind, profile="boot", addr=MINI):
        self.kind, self.profile, self.addr = kind, profile, addr
        self.protocol = 1                       # report protocol until the host says boot
        self.leds = None; self.requests = []
        self.ctl = self.intr = None
        self.last = None

    # ---- connection, as on a key press: the report goes as soon as it can
    def connect(self, wake=None):
        self.ctl = l2(0x11, self.addr); self.intr = l2(0x13, self.addr)
        threading.Thread(target=self._control, daemon=True).start()
        threading.Thread(target=self._interrupt, daemon=True).start()
        log("connected (report protocol)")
        if wake: wake()

    def _control(self):
        while True:
            try: p = self.ctl.recv(64)
            except OSError: return
            if not p: return
            t, prm = p[0] >> 4, p[0] & 15
            self.requests.append(p.hex())
            if t == 7:                              # SET_PROTOCOL
                self.protocol = prm & 1; self.ctl.send(bytes([HANDSHAKE_OK]))
                log("host: SET_PROTOCOL %s" % ("boot" if self.protocol == 0 else "report"))
            elif t == 3:                            # GET_PROTOCOL
                self.ctl.send(bytes([0xA0, self.protocol])); log("host: GET_PROTOCOL")
            elif t == 4:                            # GET_REPORT
                rid = p[1] if len(p) > 1 else 0
                ok = (self.kind == "keyboard" and rid in (0, 1)) or (self.kind == "mouse" and rid in (0, 2))
                self.ctl.send(bytes([0xA1 | (prm & 3)]) + (self.last or self.report_bytes_idle()) if ok else bytes([ERR_INVALID_REPORT_ID]))
                log("host: GET_REPORT %s" % p.hex())
            elif t == 5:                            # SET_REPORT
                self.ctl.send(bytes([HANDSHAKE_OK])); log("host: SET_REPORT %s" % p.hex())
            elif t == 1:                            # HID_CONTROL: suspend, exit suspend, virtual cable unplug
                log("host: HID_CONTROL %d" % prm)
                if prm == 5: self.close(); return
            elif t in (8, 9):                       # GET_IDLE, SET_IDLE (deprecated)
                self.ctl.send(bytes([ERR_UNSUPPORTED])); log("host: %s_IDLE (unsupported)" % ("GET" if t == 8 else "SET"))
            elif t == 0xA:
                log("host: DATA on control %s" % p.hex())
            else:
                self.ctl.send(bytes([ERR_UNSUPPORTED])); log("host: unknown %s" % p.hex())

    def _interrupt(self):
        while True:
            try: p = self.intr.recv(64)
            except OSError: return
            if not p: return
            if p[0] == 0xA2: self.leds = p[1:]; log("host: output report %s (LEDs)" % p[1:].hex())
            else: log("host: on interrupt %s" % p.hex())

    def send(self, b): self.last = b; self.intr.send(bytes([0xA1]) + b)

    def report_bytes_idle(self):
        return self.kb(0, []) if self.kind == "keyboard" else self.mouse(0, 0, 0)

    # ---- report formats
    def kb(self, mods, keys):
        k = (list(keys) + [0] * 6)[:6]
        if self.protocol == 0 or self.profile == "boot": return bytes([1, mods, 0] + k)
        return bytes([mods, 0] + k)                 # noid
    def mouse(self, b, dx, dy, wheel=0):
        if self.protocol == 0 or self.profile == "boot": return bytes([2, b, dx & 0xFF, dy & 0xFF])
        if self.profile == "logi":
            x, y = dx & 0xFFF, dy & 0xFFF
            return bytes([2, b, x & 0xFF, (x >> 8) | ((y & 0xF) << 4), y >> 4, wheel & 0xFF])
        return bytes([b, dx & 0xFF, dy & 0xFF, wheel & 0xFF])   # noid

    def keys(self, mods, keys): self.send(self.kb(mods, keys))
    def move(self, b, dx, dy, wheel=0): self.send(self.mouse(b, dx, dy, wheel))

    # ---- sniff, as devices ask for it when idle
    def handle(self):
        """The ACL connection handle to the Mac (HCIGETCONNINFO)."""
        s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI)
        s.bind((0,))
        ba = bytes(int(x, 16) for x in reversed(self.addr.split(":")))
        req = bytearray(ba + bytes([1]) + bytes(16))      # bdaddr, type ACL, hci_conn_info
        fcntl.ioctl(s.fileno(), 0x800448D5, req)          # HCIGETCONNINFO on hci0's socket
        s.close()
        return struct.unpack("<H", req[8:10])[0]          # conn_info is 2-byte aligned: offset 8
    def sniff(self, max_slots=36, min_slots=18):
        """HCI Sniff Mode on the link (intervals in 0.625 ms slots: 11-22 ms, a keyboard's)."""
        h = self.handle()
        s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_RAW, socket.BTPROTO_HCI)
        s.bind((0,))
        s.send(bytes([1]) + struct.pack("<HB", 0x0803, 10) + struct.pack("<HHHHH", h, max_slots, min_slots, 2, 1))
        s.close()
        log("asked for sniff (%.1f-%.1f ms) on handle %d" % (min_slots * 0.625, max_slots * 0.625, h))

    def close(self):
        for s in (self.intr, self.ctl):
            try: s.close()
            except OSError: pass
