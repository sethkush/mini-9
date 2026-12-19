#!/usr/bin/env python3
"""Automate the OS 9 ASR restore process via VNC.

Handles Drive Setup initialization and Apple Software Restore by using
the calibrated cursor for big targets and fresh recalibration when
dialogs change the screen.
"""
import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vnc import VNC
from cursor import Guest

def fresh_guest():
    """Create a new Guest with fresh calibration."""
    return Guest(VNC())

def wait_stable(seconds=3):
    """Wait for the screen to settle."""
    time.sleep(seconds)

def screenshot(name="check"):
    """Take and display a screenshot path."""
    import subprocess
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(os.path.dirname(here))
    subprocess.run([sys.executable, os.path.join(here, "mon.py"),
                    f"screendump /tmp/{name}.ppm"], capture_output=True)
    time.sleep(0.5)

print("=== OS 9 Restore Automation ===")
print("Waiting 120s for CD boot...")
time.sleep(120)

# Phase 1: Close Read Me and Drive Setup
print("\n--- Phase 1: Close startup windows ---")
g = fresh_guest()
g.v.cmd('w')  # Close Read Me
time.sleep(2)
g.v.cmd('q')  # Quit Drive Setup
time.sleep(2)
g.v.cmd('q')  # Quit SimpleText if open
time.sleep(3)
print("closed startup windows")

# Phase 2: Open CD and ASR
print("\n--- Phase 2: Open Apple Software Restore ---")
g2 = fresh_guest()  # Recalibrate
g2.click(960, 65, dbl=True)  # CD icon
time.sleep(8)
print("opened CD")

g3 = fresh_guest()  # Recalibrate after window opened
g3.click(200, 175, dbl=True)  # ASR (first item in list)
time.sleep(15)
print("opened ASR")

# Phase 3: Switch Disk and Restore
print("\n--- Phase 3: Restore ---")
g4 = fresh_guest()
g4.click(420, 535)  # Switch Disk
time.sleep(3)
print("switched disk")

g5 = fresh_guest()
g5.click(780, 630)  # Restore button
time.sleep(5)
print("clicked Restore")

# Phase 4: Handle the confirmation dialog
# The cursor is now somewhere near Restore. The dialog appeared.
# Recalibrate fresh with the dialog on screen.
print("\n--- Phase 4: Confirm ---")
g6 = fresh_guest()  # Fresh calibration with dialog visible
g6.click(740, 395)  # OK button
time.sleep(3)
print("clicked OK")

# Check if it worked
screenshot("after_confirm")
print("\n--- Phase 5: Waiting for restore to complete ---")
print("This takes several minutes on emulated PPC...")

# Wait and periodically screenshot to check progress
for i in range(60):
    time.sleep(30)
    screenshot(f"progress_{i}")
    print(f"  {(i+1)*30}s elapsed...")

print("\n=== Done ===")
