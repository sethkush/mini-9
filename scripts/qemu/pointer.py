#!/usr/bin/env python3
"""Drive the guest's pointer through a QEMU USB mouse, with feedback.

    scripts/qemu/pointer.py where             the pointer (h v)
    scripts/qemu/pointer.py goto H V          move there (within 3 px)
    scripts/qemu/pointer.py click [N]         left click (N=2: double)
    scripts/qemu/pointer.py right             right button down, up
    scripts/qemu/pointer.py wheel N [GAP]     N notches (+ up, - down), GAP s apart (0.2)

Uses OS9LIVES_RUNDIR's monitor socket, and the harness at 127.0.0.1 to read
the low-memory global Mouse ($830). Sends events to the first "QEMU HID
Mouse" (the USB one our driver reads)."""
import os, socket, struct, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RUN = os.environ["OS9LIVES_RUNDIR"]

def mon(*cmds):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(os.path.join(RUN, "monitor.sock"))
    s.settimeout(0.5)
    out = b""
    try:
        out += s.recv(65536)
    except Exception:
        pass
    for c in cmds:
        s.sendall((c + "\n").encode())
        time.sleep(0.15)
        try:
            out += s.recv(65536)
        except Exception:
            pass
    s.close()
    return out.decode(errors="replace")

def select_usb_mouse():
    for line in mon("info mice").splitlines():
        line = line.strip().lstrip("*").strip()
        if line.startswith("Mouse #") and "QEMU HID Mouse" in line:
            mon("mouse_set " + line.split("#")[1].split(":")[0])
            return

def where():
    f = os.path.join(RUN, "ptr.bin")
    subprocess.run([os.path.join(ROOT, "build/harnessctl"), "127.0.0.1", "peek", "0x830", "4", f],
                   check=True, capture_output=True)
    v, h = struct.unpack(">hh", open(f, "rb").read())
    return h, v

def goto(th, tv):
    for _ in range(80):
        h, v = where()
        dh, dv = th - h, tv - v
        if abs(dh) <= 3 and abs(dv) <= 3:
            return h, v
        # The guest scales slow moves down and accelerates fast ones:
        # aim a bit long, in steps of at most 30.
        sh = max(-30, min(30, (dh * 3) // 2))
        sv = max(-30, min(30, (dv * 3) // 2))
        mon("mouse_move %d %d" % (sh, sv))
        time.sleep(0.15)
    return where()

def main():
    select_usb_mouse()
    a = sys.argv[1:]
    if not a or a[0] == "where":
        print("%d %d" % where())
    elif a[0] == "goto":
        print("%d %d" % goto(int(a[1]), int(a[2])))
    elif a[0] == "nudge":                       # one raw move, then where
        mon("mouse_move %s %s" % (a[1], a[2])); time.sleep(0.4)
        print("%d %d" % where())
    elif a[0] == "click":
        n = int(a[1]) if len(a) > 1 else 1
        cmds = []
        for _ in range(n):
            cmds += ["mouse_button 1", "mouse_button 0"]
        mon(*cmds)
    elif a[0] == "right":
        mon("mouse_button 2"); time.sleep(1); mon("mouse_button 0")
    elif a[0] == "wheel":
        n = int(a[1])
        gap = float(a[2]) if len(a) > 2 else 0.2
        if gap == 0:    # all in one monitor connection: as fast as QEMU takes them
            mon(*["mouse_move 0 0 %d" % (1 if n > 0 else -1)] * abs(n))
            return
        for _ in range(abs(n)):
            # QEMU's dz goes into the report's wheel byte as is: +1 is up
            mon("mouse_move 0 0 %d" % (1 if n > 0 else -1))
            time.sleep(gap)
    else:
        sys.exit(__doc__)

main()
