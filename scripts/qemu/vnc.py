#!/usr/bin/env python3
"""Minimal RFB (VNC) client for driving the QEMU guest.

QEMU's monitor only offers *relative* mouse motion, which makes reliable GUI
automation nearly impossible. VNC pointer events are absolute, so we use those.
"""
import socket, struct, sys, time

HOST, PORT = "127.0.0.1", 5901

class VNC:
    def __init__(self):
        self.s = socket.create_connection((HOST, PORT), timeout=10)
        ver = self.s.recv(12)                      # server version
        self.s.sendall(b"RFB 003.008\n")
        n = self.s.recv(1)[0]                      # security types
        types = self.s.recv(n)
        self.s.sendall(bytes([1]))                 # None
        res = struct.unpack(">I", self.s.recv(4))[0]
        if res != 0:
            raise SystemExit("vnc auth failed")
        self.s.sendall(bytes([1]))                 # shared
        hdr = self.s.recv(24)
        self.w, self.h = struct.unpack(">HH", hdr[:4])
        nlen = struct.unpack(">I", hdr[20:24])[0]
        if nlen: self.s.recv(nlen)
        self.buttons = 0

    def pointer(self, x, y, mask=0):
        self.s.sendall(struct.pack(">BBHH", 5, mask, int(x), int(y)))

    def move(self, x, y):
        self.pointer(x, y, 0); time.sleep(0.15)

    def click(self, x, y, delay=0.5):
        self.pointer(x, y, 0); time.sleep(0.2)
        self.pointer(x, y, 1); time.sleep(0.12)
        self.pointer(x, y, 0); time.sleep(delay)

    def dclick(self, x, y, delay=1.2):
        self.pointer(x, y, 0); time.sleep(0.2)
        for _ in range(2):
            self.pointer(x, y, 1); time.sleep(0.06)
            self.pointer(x, y, 0); time.sleep(0.06)
        time.sleep(delay)

    def key(self, keysym, down):
        self.s.sendall(struct.pack(">BBHI", 4, 1 if down else 0, 0, keysym))

    def tap(self, keysym, delay=0.15):
        self.key(keysym, True); time.sleep(0.05)
        self.key(keysym, False); time.sleep(delay)

    def cmd(self, ch, delay=1.2):
        """Send a Command-key chord, e.g. cmd('o') to open the selection."""
        self.key(CMD, True); time.sleep(0.1)
        self.key(ord(ch), True); time.sleep(0.1)
        self.key(ord(ch), False); time.sleep(0.1)
        self.key(CMD, False); time.sleep(delay)

    def type(self, text, delay=0.08):
        for ch in text:
            ks = ord(ch)
            shift = ch.isupper() or ch in '!@#$%^&*()_+{}|:"<>?~'
            if shift: self.key(0xffe1, True)
            self.key(ks, True); time.sleep(0.04)
            self.key(ks, False)
            if shift: self.key(0xffe1, False)
            time.sleep(delay)

    # --- absolute positioning -------------------------------------------
    #
    # The guest mouse is relative ADB and Mac OS applies acceleration, so a
    # single large VNC jump lands well short of the requested point. Instead:
    # pin the cursor into the top-left corner (a big negative delta clamps
    # there), then walk to the target one pixel at a time, where acceleration
    # is negligible and the mapping is 1:1.

    def home(self):
        self.pointer(self.w - 1, self.h - 1, 0); time.sleep(0.12)
        self.pointer(0, 0, 0); time.sleep(0.12)
        self.pointer(self.w - 1, self.h - 1, 0); time.sleep(0.12)
        self.pointer(0, 0, 0); time.sleep(0.25)
        self.cx, self.cy = 0, 0

    def goto(self, x, y, step=1):
        self.home()
        cx = cy = 0
        while cx != x or cy != y:
            if cx < x: cx = min(x, cx + step)
            elif cx > x: cx = max(x, cx - step)
            if cy < y: cy = min(y, cy + step)
            elif cy > y: cy = max(y, cy - step)
            self.pointer(cx, cy, 0)
            time.sleep(0.02)
        time.sleep(0.35)
        self.cx, self.cy = x, y

    def aclick(self, x, y, delay=0.7):
        self.goto(x, y)
        self.pointer(x, y, 1); time.sleep(0.14)
        self.pointer(x, y, 0); time.sleep(delay)

    def adclick(self, x, y, delay=1.5):
        self.goto(x, y)
        for _ in range(2):
            self.pointer(x, y, 1); time.sleep(0.07)
            self.pointer(x, y, 0); time.sleep(0.07)
        time.sleep(delay)

RETURN, ENTER, ESC, TAB = 0xff0d, 0xff8d, 0xff1b, 0xff09
# Determined empirically: QEMU maps VNC Super_L to the Mac Command key.
# Meta_L, Alt_L and Control_L were each tested and do not work.
CMD = 0xffeb

if __name__ == "__main__":
    v = VNC()
    print(f"connected: {v.w}x{v.h}")
    args = sys.argv[1:]
    i = 0
    while i < len(args):
        a = args[i]
        if a == "click":   v.click(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "dclick": v.dclick(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "move":  v.move(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "goto":  v.goto(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "aclick": v.aclick(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "adclick": v.adclick(int(args[i+1]), int(args[i+2])); i += 3
        elif a == "type":  v.type(args[i+1]); i += 2
        elif a == "return": v.tap(RETURN); i += 1
        elif a == "enter": v.tap(ENTER); i += 1
        elif a == "esc":   v.tap(ESC); i += 1
        elif a == "tab":   v.tap(TAB); i += 1
        elif a == "sleep": time.sleep(float(args[i+1])); i += 2
        elif a == "key":   v.tap(int(args[i+1], 0)); i += 2
        else: raise SystemExit(f"unknown action {a}")
    time.sleep(0.5)
