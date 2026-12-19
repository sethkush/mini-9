#!/usr/bin/env python3
"""Derive a WPA PMK from a passphrase and SSID.

Usage:
    python3 host/wpa-pmk.py "mypassphrase" "MyNetwork"

Outputs the 32-byte PMK as 64 hex characters, ready for the wifictl's
"pmk" command. This is PBKDF2-SHA1 with 4096 iterations, per WPA spec.

The wifictl's "pass" command does this on-device, but this script is
useful for preparing credentials before the guest is running, or for
baking a PMK into a test build.
"""
import hashlib
import sys

def wpa_pmk(passphrase: str, ssid: str) -> bytes:
    if not 8 <= len(passphrase) <= 63:
        raise ValueError("WPA passphrase must be 8-63 characters")
    if not 0 < len(ssid) <= 32:
        raise ValueError("SSID must be 1-32 characters")
    return hashlib.pbkdf2_hmac("sha1", passphrase.encode(), ssid.encode(),
                               4096, dklen=32)

if __name__ == "__main__":
    if len(sys.argv) != 3:
        print(f"usage: {sys.argv[0]} <passphrase> <ssid>", file=sys.stderr)
        sys.exit(1)

    passphrase, ssid = sys.argv[1], sys.argv[2]
    pmk = wpa_pmk(passphrase, ssid)
    print(pmk.hex())
