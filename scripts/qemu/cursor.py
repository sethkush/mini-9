#!/usr/bin/env python3
"""Closed-loop cursor positioning for the QEMU Mac OS 9 guest.

The guest's mouse is a relative ADB device and Mac OS applies a nonlinear
acceleration curve, so absolute VNC coordinates do not land where you ask.
Open-loop stepping was measured at roughly half scale, and varying the step size
and rate changed the error rather than removing it.

So: locate the cursor by differencing the framebuffer against a reference taken
with the cursor parked in a known place, then iterate. Everything here is built
on two primitives -- park the cursor at a known origin (large negative deltas
clamp at the screen edge), and measure where it actually is.
"""
import os, socket, struct, subprocess, sys, time

BASE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(BASE))
# Sockets and screenshots live with the disk images (gitignored); the code does not.
RUNDIR = os.environ.get("OS9LIVES_RUNDIR", os.path.join(ROOT, "images", "qemu"))
MONSOCK = os.path.join(RUNDIR, "monitor.sock")

# ---------------------------------------------------------------- monitor

class Monitor:
    """Persistent QEMU monitor connection; much faster than reconnecting."""
    def __init__(self):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(MONSOCK)
        self.s.settimeout(0.5)
        self._drain()

    def _drain(self):
        try:
            while True:
                if not self.s.recv(65536):
                    break
        except Exception:
            pass

    def cmd(self, c, wait=0.35):
        self.s.sendall((c + "\n").encode())
        time.sleep(wait)
        self._drain()

    def screendump(self, path):
        if os.path.exists(path):
            os.unlink(path)
        self.cmd(f"screendump {path}", wait=0.15)
        # wait for the file to be complete rather than guessing a delay
        for _ in range(80):
            if os.path.exists(path):
                size = os.path.getsize(path)
                time.sleep(0.05)
                if size > 0 and os.path.getsize(path) == size:
                    return path
            time.sleep(0.05)
        raise RuntimeError("screendump did not appear")

# ------------------------------------------------------------------ ppm

def read_ppm(path):
    d = open(path, "rb").read()
    parts, i = [], 2
    while len(parts) < 3:
        while i < len(d) and d[i:i+1].isspace():
            i += 1
        if d[i:i+1] == b"#":
            while d[i:i+1] not in (b"\n", b""):
                i += 1
            continue
        s = i
        while i < len(d) and not d[i:i+1].isspace():
            i += 1
        parts.append(int(d[s:i]))
    i += 1
    w, h, _ = parts
    return w, h, d[i:i + w * h * 3]

# --------------------------------------------------------------- locate

# Rectangles excluded from frame differencing, as (x0, y0, x1, y1).
# Only the clock needs masking, not the whole menu bar -- menu titles must stay
# measurable so the cursor can be positioned onto them.
MASKS = [(360, 0, 640, 21)]   # the menu-bar clock repaints itself
ORIGIN_MASK = 24              # the parked reference cursor lives at (0,0)

def _masked(x, y):
    for (x0, y0, x1, y1) in MASKS:
        if x0 <= x <= x1 and y0 <= y <= y1:
            return True
    return False

def diff_points(ref, cur, w, h):
    """Coordinates of differing pixels, ignoring the self-repainting menu bar."""
    _, _, rdata = ref
    _, _, cdata = cur
    pts = []
    for y in range(h):
        row = y * w * 3
        if rdata[row:row + w * 3] == cdata[row:row + w * 3]:
            continue  # fast path: most rows are identical
        for x in range(w):
            p = row + x * 3
            if rdata[p:p+3] != cdata[p:p+3] and not _masked(x, y):
                pts.append((x, y))
    return pts

def clusters(pts, gap=6):
    """Group points into connected blobs (8-ish connectivity with slack).

    Needed because the screen has other animated things on it -- a blinking text
    caret, a repainting clock -- and a single bounding box over all differences
    would sit somewhere between them and be meaningless.
    """
    remaining = set(pts)
    out = []
    while remaining:
        seed = remaining.pop()
        blob = [seed]
        frontier = [seed]
        while frontier:
            (px, py) = frontier.pop()
            near = [q for q in remaining
                    if abs(q[0] - px) <= gap and abs(q[1] - py) <= gap]
            for q in near:
                remaining.discard(q)
                blob.append(q)
                frontier.append(q)
        xs = [p[0] for p in blob]
        ys = [p[1] for p in blob]
        out.append({
            "n": len(blob),
            "box": (min(xs), min(ys), max(xs), max(ys)),
            "w": max(xs) - min(xs),
            "h": max(ys) - min(ys),
        })
    out.sort(key=lambda c: -c["n"])
    return out

def locate(ref, cur, w, h, ignore=(), debug=False):
    """Find the mouse cursor's hotspot, or None if it cannot be identified.

    The arrow cursor is ~16x16 with its hotspot at the top-left of its bounding
    box. Candidates are filtered by plausible size and against caller-supplied
    ignore regions (the parked reference position, a known blinking caret).
    """
    cs = clusters(diff_points(ref, cur, w, h))
    if debug:
        for c in cs:
            print("   cluster", c)
    for c in cs:
        x0, y0, x1, y1 = c["box"]
        if c["n"] < 6:
            continue
        if c["w"] > 32 or c["h"] > 32:
            continue           # too big to be a cursor: screen content changed
        # the parked reference cursor sits at the origin
        if x0 < ORIGIN_MASK and y0 < ORIGIN_MASK:
            continue
        skip = False
        for (ix, iy, ir) in ignore:
            if abs(x0 - ix) <= ir and abs(y0 - iy) <= ir:
                skip = True
                break
        if skip:
            continue
        return (x0, y0)
    return None

# --------------------------------------------------------------- driver

class Guest:
    def __init__(self, vnc):
        self.v = vnc
        self.mon = Monitor()
        self.w, self.h = vnc.w, vnc.h
        self.gain = 0.55          # learned; initial estimate from measurement
        self.vx, self.vy = 0, 0   # our virtual VNC coordinate
        self.tmp = os.path.join(RUNDIR, "_cursor.ppm")

    def shot(self):
        return read_ppm(self.mon.screendump(self.tmp))

    def park(self):
        """Pin the cursor at (0,0). Large negative deltas clamp at the edge."""
        for _ in range(3):
            self.v.pointer(self.w - 1, self.h - 1, 0); time.sleep(0.10)
            self.v.pointer(0, 0, 0); time.sleep(0.10)
        time.sleep(0.3)
        self.vx, self.vy = 0, 0

    def send(self, vx, vy):
        vx = max(0, min(self.w - 1, int(vx)))
        vy = max(0, min(self.h - 1, int(vy)))
        self.v.pointer(vx, vy, 0)
        self.vx, self.vy = vx, vy
        time.sleep(0.12)

    # ------------------------------------------------------- closed loop

    def noise_regions(self, samples=3, wait=0.55):
        """Find things that repaint on their own, with the cursor held still.

        The guest has a blinking insertion caret and a repainting clock; both
        show up in a frame difference and would otherwise be mistaken for the
        cursor. Measuring them beats hardcoding their coordinates.
        """
        shots = []
        for _ in range(samples):
            shots.append(self.shot())
            time.sleep(wait)
        regions = []
        for i in range(1, len(shots)):
            for c in clusters(diff_points(shots[0], shots[i], self.w, self.h)):
                x0, y0, x1, y1 = c["box"]
                regions.append((x0, y0, max(12, max(c["w"], c["h"]) + 6)))
        return regions

    def measure(self, ref, ignore, tries=3):
        for _ in range(tries):
            pos = locate(ref, self.shot(), self.w, self.h, ignore=ignore)
            if pos is not None:
                return pos
            time.sleep(0.25)
        return None

    def goto(self, tx, ty, tol=3, iters=16, verbose=False):
        """Drive the cursor to (tx, ty), measuring and correcting.

        Gain is nonlinear AND resolution-dependent: measured near 1.15 at
        640x480 but about 1.42 at 1024x768, and it varies with step size on top
        of that. So rather than assume a value, estimate it from the motion
        actually observed and damp the correction to avoid ringing.

        Raises if it cannot converge. An earlier version returned its best
        effort, which meant click() silently pressed the button next to the one
        asked for -- a far worse failure than an exception.
        """
        self.park()
        ignore = self.noise_regions()
        ref = self.shot()

        gain = 1.3          # rough starting estimate; corrected after one move
        self.send(tx / gain, ty / gain)
        pos = self.measure(ref, ignore)
        if pos is None:
            raise RuntimeError("cannot locate the cursor after the first move")

        # First observation gives a real gain estimate: we moved from (0,0).
        if self.vx > 4 and self.vy > 4:
            gx, gy = pos[0] / self.vx, pos[1] / self.vy
            gain = max(0.3, min(2.5, (gx + gy) / 2))
            if verbose:
                print(f"   measured gain {gain:.3f}")

        for i in range(iters):
            ex, ey = tx - pos[0], ty - pos[1]
            if verbose:
                print(f"   iter {i}: at {pos} err=({ex},{ey}) virtual=({self.vx},{self.vy}) gain={gain:.2f}")
            if abs(ex) <= tol and abs(ey) <= tol:
                self.cx, self.cy = pos
                return pos

            # Damped correction: overshooting wastes an iteration and, worse,
            # can oscillate forever around the target.
            nvx = self.vx + 0.8 * ex / gain
            nvy = self.vy + 0.8 * ey / gain

            if not (0 <= nvx <= self.w - 1 and 0 <= nvy <= self.h - 1):
                # Cannot express the needed delta from here; re-approach.
                self.park()
                ref = self.shot()
                self.sweep(min(self.w - 1, int(tx / 1.6)),
                           min(self.h - 1, int(ty / 1.6)), step=24)
                newpos = self.measure(ref, ignore)
                if newpos is None:
                    raise RuntimeError("lost the cursor after re-park")
                pos = newpos
                continue

            before = (self.vx, self.vy)
            self.send(nvx, nvy)
            newpos = self.measure(ref, ignore)
            if newpos is None:
                continue

            # Re-estimate gain from this step, when the step was big enough for
            # the ratio to mean anything.
            dv = max(abs(self.vx - before[0]), abs(self.vy - before[1]))
            dg = max(abs(newpos[0] - pos[0]), abs(newpos[1] - pos[1]))
            if dv >= 8 and dg > 0:
                obs = dg / dv
                gain = max(0.3, min(2.5, 0.5 * gain + 0.5 * obs))

            pos = newpos

        raise RuntimeError(f"could not position cursor at ({tx},{ty}); "
                           f"stalled at {pos}")

    def click(self, x, y, dbl=False, settle=0.9, verbose=False):
        pos = self.goto(x, y, verbose=verbose)
        # The ADB mouse is polled at about 60 Hz and a press shorter than a
        # poll interval is simply never seen, so hold the button well past it.
        n = 2 if dbl else 1
        for _ in range(n):
            self.v.pointer(self.vx, self.vy, 1); time.sleep(0.22)
            self.v.pointer(self.vx, self.vy, 0); time.sleep(0.14)
        time.sleep(settle)
        return pos


    def goto_from(self, ref, prev, tx, ty, tol=3, iters=14, ignore=(), verbose=False):
        """Closed-loop positioning WITHOUT parking first.

        park() slams the cursor into a corner, which dismisses any open menu, so
        it cannot be used between opening a menu and choosing an item. Here the
        reference frame is supplied by the caller (captured with the menu already
        open and the cursor at `prev`), and the cursor's previous position is
        added to the ignore list so it is not mistaken for the current one.

        Menu-item highlighting also shows up in the frame difference, but a
        highlight bar is far larger than 32px in one dimension, so locate()'s
        size filter rejects it.
        """
        ign = list(ignore) + [(prev[0], prev[1], 14)]
        gain = 1.4
        pos = self.measure(ref, ign)
        if pos is None:
            pos = prev

        for i in range(iters):
            ex, ey = tx - pos[0], ty - pos[1]
            if verbose:
                print(f"   menu iter {i}: at {pos} err=({ex},{ey})")
            if abs(ex) <= tol and abs(ey) <= tol:
                return pos
            nvx = self.vx + 0.8 * ex / gain
            nvy = self.vy + 0.8 * ey / gain
            if not (0 <= nvx <= self.w - 1 and 0 <= nvy <= self.h - 1):
                return pos
            before = (self.vx, self.vy)
            self.send(nvx, nvy)
            newpos = self.measure(ref, ign)
            if newpos is None:
                continue
            dv = max(abs(self.vx - before[0]), abs(self.vy - before[1]))
            dg = max(abs(newpos[0] - pos[0]), abs(newpos[1] - pos[1]))
            if dv >= 8 and dg > 0:
                gain = max(0.3, min(2.5, 0.5 * gain + 0.5 * (dg / dv)))
            pos = newpos
        raise RuntimeError(f"could not reach menu item ({tx},{ty}); stalled at {pos}")

    def menu_open(self, title_x, title_y=10):
        """Click a menu title, leaving the menu open (Mac OS menus are sticky).
        Returns (reference_frame, cursor_position) for goto_from."""
        pos = self.goto(title_x, title_y)
        self.v.pointer(self.vx, self.vy, 1); time.sleep(0.22)
        self.v.pointer(self.vx, self.vy, 0); time.sleep(0.8)
        return self.shot(), pos

    def menu_pick(self, title_x, item_x, item_y, title_y=10, verbose=False):
        ref, prev = self.menu_open(title_x, title_y)
        self.goto_from(ref, prev, item_x, item_y, verbose=verbose)
        self.v.pointer(self.vx, self.vy, 1); time.sleep(0.22)
        self.v.pointer(self.vx, self.vy, 0); time.sleep(1.0)

    def sweep(self, vx, vy, step=8):
        """Walk the virtual coordinate in steps -- more total travel per unit of
        virtual space than one jump, because acceleration is applied per event."""
        while (self.vx, self.vy) != (vx, vy):
            nx, ny = self.vx, self.vy
            if nx < vx: nx = min(vx, nx + step)
            elif nx > vx: nx = max(vx, nx - step)
            if ny < vy: ny = min(vy, ny + step)
            elif ny > vy: ny = max(vy, ny - step)
            self.v.pointer(nx, ny, 0)
            self.vx, self.vy = nx, ny
            time.sleep(0.012)
        time.sleep(0.25)
