#!/usr/bin/env python3
"""Convenience wrapper: python3 act.py click X Y | dclick X Y | shot NAME | key ..."""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vnc import VNC, RETURN, ESC, TAB
from cursor import Guest
import subprocess

g = Guest(VNC())
args = sys.argv[1:]
i = 0
while i < len(args):
    a = args[i]
    if a == "click":
        print("clicked at", g.click(int(args[i+1]), int(args[i+2]))); i += 3
    elif a == "dclick":
        print("dclicked at", g.click(int(args[i+1]), int(args[i+2]), dbl=True)); i += 3
    elif a == "goto":
        print("at", g.goto(int(args[i+1]), int(args[i+2]))); i += 3
    elif a == "shot":
        subprocess.run([os.path.join(os.path.dirname(os.path.abspath(__file__)), "shot.sh"), args[i+1]]); i += 2
    elif a == "type":
        g.v.type(args[i+1]); i += 2
    elif a == "return": g.v.tap(RETURN); i += 1
    elif a == "esc": g.v.tap(ESC); i += 1
    elif a == "cmd": g.v.cmd(args[i+1]); i += 2
    elif a == "sleep": time.sleep(float(args[i+1])); i += 2
    else: raise SystemExit("unknown " + a)
