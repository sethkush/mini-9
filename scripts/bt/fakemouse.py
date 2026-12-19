"""linuxbox as a Bluetooth mouse calling back (see hiddev.py): the movement
that woke it goes out at once (in its own report format, before the host
switches it to boot protocol), then it moves right 100 and back, at a
mouse's report rate (every 8-12 ms, small steps), and clicks if asked.

usage (root): fakemouse.py [click] [--profile boot|logi|noid] [--sniff] [--old]
  --sniff   idle 3 s, ask for sniff mode, then move back
  --old     the old fake: 10-pixel steps every 50 ms after a 1.5 s pause"""
import random, sys, time
from hiddev import HidDevice, log
args = sys.argv[1:]
def flag(n):
    if n in args: args.remove(n); return True
    return False
def opt(n, d):
    if n in args: i = args.index(n); v = args[i + 1]; del args[i:i + 2]; return v
    return d
old, sniff, click, profile = flag("--old"), flag("--sniff"), flag("click"), opt("--profile", "boot")
m = HidDevice("mouse", profile)
def glide(dx, n):
    """dx in n reports, about 10 ms apart, the steps uneven as a hand's."""
    left = dx
    for i in range(n):
        step = round(left / (n - i) * random.uniform(0.6, 1.4)) if i < n - 1 else left
        m.move(0, step, 0); left -= step
        time.sleep(random.uniform(0.008, 0.012))
if old:
    m.connect(); time.sleep(1.5)
    for _ in range(10): m.move(0, 10, 0); time.sleep(0.05)
    for _ in range(10): m.move(0, -10, 0); time.sleep(0.05)
else:
    m.connect(wake=lambda: m.move(0, 4, 0))            # the nudge that woke it
    glide(96, 24)
    if sniff: time.sleep(3); m.sniff(); time.sleep(0.5)
    else: time.sleep(0.5)
    glide(-100, 25)
log("moved right 100 and back (%s profile)" % profile)
time.sleep(0.5)
if click:
    m.move(1, 0, 0); time.sleep(0.12); m.move(0, 0, 0); log("clicked")
time.sleep(1)
log("control requests seen:", m.requests)
m.close()
