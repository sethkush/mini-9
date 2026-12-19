#!/usr/bin/env python3
"""Install the driver and tools onto a mounted Mac OS 9 volume.

This exists because of a lucky property of the host: macOS still mounts HFS+
read/write, and the restored OS 9 volume is HFS+. So the whole
build -> install -> boot -> read-log loop can run from the host with no GUI
interaction in the guest at all, which matters a great deal when the
alternative is driving a 1990s Finder through a mouse with nonlinear
acceleration.

Note that hfsutils is NOT usable for this: it speaks HFS, not HFS+, and on an
HFS+ volume it sees only the wrapper's placeholder file
("Where_have_all_my_files_gone?").

Two kinds of file get installed:

  * The NDRV -- data fork only, but it must have file type 'ndrv' or the Mac OS
    driver loader will never look at it.
  * The applications -- Retro68/Rez emits MacBinary, which packs type, creator
    and both forks into one stream. We unpack that into a real file with a
    resource fork (via the ..namedfork/rsrc path) because a PowerPC application
    is inert without its 'cfrg' resource.

Usage:
    install-to-volume.py /Volumes/MacOS9Lives [--build build]
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys

SETFILE_CANDIDATES = [
    "/Library/Developer/CommandLineTools/usr/bin/SetFile",
    "/usr/bin/SetFile",
]


def find_setfile():
    for p in SETFILE_CANDIDATES:
        if os.path.exists(p):
            return p
    try:
        out = subprocess.run(["xcrun", "--find", "SetFile"],
                             capture_output=True, text=True, check=True)
        return out.stdout.strip()
    except Exception:
        return None


SETFILE = find_setfile()


def set_type_creator(path, ftype, creator):
    """Set the HFS type/creator. Without this the OS sees a meaningless file:
    Mac OS identifies both drivers and applications by type, not by name."""
    if SETFILE is None:
        print("  !! SetFile not found; type/creator NOT set -- the OS will "
              "ignore this file", file=sys.stderr)
        return False
    subprocess.run([SETFILE, "-t", ftype, "-c", creator, path], check=True)
    return True


def unpack_macbinary(src, dest):
    """Write a MacBinary stream out as a real file with both forks.

    MacBinary II header layout (the fields we need):
      1      name length
      2..64  name
      65..68 file type
      69..72 creator
      83..86 data fork length   (big endian)
      87..90 resource fork length
    Forks follow the 128-byte header, each padded to a 128-byte boundary.
    """
    raw = open(src, "rb").read()
    if len(raw) < 128:
        raise SystemExit(f"{src}: too short to be MacBinary")

    name_len = raw[1]
    name = raw[2:2 + name_len].decode("mac_roman", "replace")
    ftype = raw[65:69].decode("mac_roman", "replace")
    creator = raw[69:73].decode("mac_roman", "replace")
    data_len = struct.unpack(">I", raw[83:87])[0]
    rsrc_len = struct.unpack(">I", raw[87:91])[0]

    def pad(n):
        return (n + 127) // 128 * 128

    data_off = 128
    rsrc_off = data_off + pad(data_len)
    data = raw[data_off:data_off + data_len]
    rsrc = raw[rsrc_off:rsrc_off + rsrc_len]

    if len(data) != data_len or len(rsrc) != rsrc_len:
        raise SystemExit(f"{src}: truncated forks "
                         f"(data {len(data)}/{data_len}, rsrc {len(rsrc)}/{rsrc_len})")

    with open(dest, "wb") as f:
        f.write(data)
    if rsrc_len:
        with open(dest + "/..namedfork/rsrc", "wb") as f:
            f.write(rsrc)

    set_type_creator(dest, ftype, creator)
    return name, ftype, creator, data_len, rsrc_len


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("volume", help="mounted OS 9 volume, e.g. /Volumes/MacOS9Lives")
    ap.add_argument("--build", default="build", help="build output directory")
    ap.add_argument("--startup", action="append", default=[],
                    help="install this tool into System Folder/Startup Items so it "
                         "runs at boot (use the AUTORUN build, which shuts down "
                         "when finished)")
    args = ap.parse_args()

    vol = args.volume
    build = args.build

    sysfolder = os.path.join(vol, "System Folder")
    extensions = os.path.join(sysfolder, "Extensions")
    if not os.path.isdir(extensions):
        raise SystemExit(f"{vol}: no System Folder/Extensions -- is this an OS 9 volume?")

    print(f"installing into {vol}")
    if SETFILE:
        print(f"  using SetFile at {SETFILE}")

    # --- the driver -------------------------------------------------------
    ndrv = os.path.join(build, "BCM43xx.ndrv.bin")
    if os.path.exists(ndrv):
        dest = os.path.join(extensions, "BCM43xx.ndrv")
        if os.path.exists(dest):
            os.unlink(dest)
        # MacBinary, because the driver needs BOTH forks: the PEF in the data
        # fork and the 'cfrg' in the resource fork. Without the resource fork
        # the loader silently ignores the file.
        nm, ft, cr, dl, rl = unpack_macbinary(ndrv, dest)
        print(f"  Extensions/BCM43xx.ndrv        data={dl:>7} rsrc={rl:>7}  {ft}/{cr}")
    else:
        print(f"  !! {ndrv} missing -- run make first")

    # --- the Open Transport module ----------------------------------------
    #
    # Separate from the driver, and of type 'shlb', because the Code Fragment
    # Manager does not register the fragments of an 'ndrv' file under their
    # names -- so OT could never find OTModl$bcmwl while it lived in the driver.
    otmod = os.path.join(build, "BCM43xxOT.bin")
    if os.path.exists(otmod):
        dest = os.path.join(extensions, "BCM43xxOT")
        if os.path.exists(dest):
            os.unlink(dest)
        nm, ft, cr, dl, rl = unpack_macbinary(otmod, dest)
        print(f"  Extensions/BCM43xxOT           data={dl:>7} rsrc={rl:>7}  {ft}/{cr}")
    else:
        print(f"  !! {otmod} missing -- run make otmod")

    # --- the Open Transport port scanner ----------------------------------
    #
    # Also an Extensions-folder file with both forks, but a shared library
    # ('shlb') rather than a driver: the Code Fragment Manager registers it at
    # startup and Open Transport loads it because its cfrg declares the
    # interface ID OTKrnl$pScnr. Without it OT never creates a port for the
    # card, and so never loads the driver's OT half at all -- see docs/05.
    scanner = os.path.join(build, "BCM43xxScanner.bin")
    if os.path.exists(scanner):
        dest = os.path.join(extensions, "BCM43xxScanner")
        if os.path.exists(dest):
            os.unlink(dest)
        nm, ft, cr, dl, rl = unpack_macbinary(scanner, dest)
        print(f"  Extensions/BCM43xxScanner      data={dl:>7} rsrc={rl:>7}  {ft}/{cr}")
    else:
        print(f"  !! {scanner} missing -- run make scanner")

    # --- the tools --------------------------------------------------------
    tools_dir = os.path.join(vol, "os9lives")
    os.makedirs(tools_dir, exist_ok=True)

    for name in ("os9lives-probe", "os9lives-relay", "os9lives-wifictl"):
        src = os.path.join(build, name + ".bin")
        if not os.path.exists(src):
            print(f"  !! {src} missing -- run make harness")
            continue
        dest = os.path.join(tools_dir, name)
        if os.path.exists(dest):
            os.unlink(dest)
        nm, ft, cr, dl, rl = unpack_macbinary(src, dest)
        print(f"  os9lives/{name:<22} data={dl:>7} rsrc={rl:>7}  {ft}/{cr}")

    relay_cfg_src = os.path.join(os.path.dirname(__file__), "..", "src", "relay", "relay.cfg")
    if os.path.exists(relay_cfg_src):
        dest = os.path.join(tools_dir, "relay.cfg")
        shutil.copy2(relay_cfg_src, dest)
        print(f"  os9lives/relay.cfg")
    else:
        print(f"  (no relay.cfg -- relay will prompt for listener IP)")

    # --- startup items ----------------------------------------------------
    for name in args.startup:
        src = os.path.join(build, name + ".bin")
        if not os.path.exists(src):
            print(f"  !! {src} missing")
            continue
        startup = os.path.join(sysfolder, "Startup Items")
        os.makedirs(startup, exist_ok=True)
        dest = os.path.join(startup, name)
        if os.path.exists(dest):
            os.unlink(dest)
        nm, ft, cr, dl, rl = unpack_macbinary(src, dest)
        print(f"  Startup Items/{name:<17} data={dl:>7} rsrc={rl:>7}  {ft}/{cr}")

        if name == "os9lives-relay" and os.path.exists(relay_cfg_src):
            cfg_dest = os.path.join(startup, "relay.cfg")
            shutil.copy2(relay_cfg_src, cfg_dest)
            print(f"  Startup Items/relay.cfg")

    print("done -- unmount the volume before booting the VM, or the guest will "
          "be writing to a filesystem the host also has mounted")


if __name__ == "__main__":
    main()
