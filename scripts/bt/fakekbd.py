"""linuxbox as a Bluetooth keyboard calling back (see hiddev.py): the key that
woke it goes out at once, then TEXT is typed as a person types: about 8
keys a second, each held ~90 ms, the next pressed before the last is let go
(rollover) unless shift changes, shift down before its key and up after.

usage (root): fakekbd.py [TEXT] [--profile boot|noid] [--sniff] [--old]
  --sniff   idle 3 s, ask for sniff mode, then type the second half
  --old     the old fake: one key at a time, 30 ms, after a 1.5 s pause"""
import sys, time
from hiddev import HidDevice, log
args = sys.argv[1:]
def flag(n):
    if n in args: args.remove(n); return True
    return False
def opt(n, d):
    if n in args: i = args.index(n); v = args[i + 1]; del args[i:i + 2]; return v
    return d
old, sniff, profile = flag("--old"), flag("--sniff"), opt("--profile", "boot")
TEXT = args[0] if args else "Hello, OS 9! Bluetooth keyboard 123."
U = {c: 4 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz")}
U.update({c: 0x1E + i for i, c in enumerate("1234567890")})
U.update({" ": 0x2C, "-": 0x2D, "=": 0x2E, "[": 0x2F, "]": 0x30, "\\": 0x31, ";": 0x33, "'": 0x34,
          "`": 0x35, ",": 0x36, ".": 0x37, "/": 0x38, "\n": 0x28})
SHIFTED = {"!": "1", "@": "2", "#": "3", "$": "4", "%": "5", "^": "6", "&": "7", "*": "8", "(": "9", ")": "0",
           "_": "-", "+": "=", "{": "[", "}": "]", "|": "\\", ":": ";", '"': "'", "~": "`", "<": ",", ">": ".", "?": "/"}
def code(c):
    if c.isupper(): return True, U[c.lower()]
    if c in SHIFTED: return True, U[SHIFTED[c]]
    return False, U[c]

def events(text, t0):
    """(time, 'down'|'up', key, shift) as a person types."""
    ev, t, prev = [], t0, None
    for c in text:
        sh, k = code(c)
        if prev and (prev[0] != sh or prev[1] == k):   # shift changes or the same key: let go first
            t = max(t, prev[2] + 0.03)
        ev.append((t, "down", k, sh)); up = t + 0.09; ev.append((up, "up", k, sh))
        prev = (sh, k, up); t += 0.12
    return sorted(ev, key=lambda e: (e[0], e[1] == "down"))

kb = HidDevice("keyboard", profile)
if old:
    kb.connect(); time.sleep(1.5)
    for c in TEXT:
        sh, k = code(c)
        kb.keys(2 if sh else 0, [k]); time.sleep(0.03); kb.keys(0, []); time.sleep(0.03)
else:
    held = []
    def play(text):
        start = time.time()
        for t, what, k, sh in events(text, 0):
            d = start + t - time.time()
            if d > 0: time.sleep(d)
            if what == "down": held.append(k)
            elif k in held: held.remove(k)
            shift = sh and (what == "down" or bool(held))       # held keys share the shift state
            kb.keys(2 if shift else 0, held)
    first, rest = TEXT[:1], TEXT[1:]
    kb.connect(wake=lambda: play(first))                # the key that woke it, at once
    if sniff:
        half = len(rest) // 2
        play(rest[:half]); time.sleep(3); kb.sniff(); time.sleep(0.5); play(rest[half:])
    else:
        play(rest)
log("typed %r (%s profile)" % (TEXT, profile))
time.sleep(1)
log("control requests seen:", kb.requests, "LEDs:", kb.leds.hex() if kb.leds else None)
kb.close()
