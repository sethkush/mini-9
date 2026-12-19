#!/bin/sh
# Put the mini's original "Mac OS ROM" back, with the mini's disk attached to
# this Linux box (USB-IDE adapter). Only the data fork differs between the
# patched and original files, so only the data fork is written.
#
#   sudo sh restore-rom.sh /dev/sdX ORIGINAL-DATA-FORK
#
# It finds the OS 9 volume (the HFS+ partition with "System Folder/Mac OS ROM"),
# keeps a copy of the current file's data fork, writes the original, checks the
# md5, and unmounts.
set -eu
DISK=$1; ORIG=$2
WANT=835331aa49c33a6e58fc02ba9348fdc7
[ "$(md5sum < "$ORIG" | cut -d' ' -f1)" = $WANT ] || { echo "$ORIG is not the original ROM"; exit 1; }
modprobe hfsplus; modprobe hfs || true
M=$(mktemp -d)
for p in "$DISK"*[0-9]; do
	mount -t hfsplus -o rw,force "$p" "$M" 2>/dev/null || mount -t hfs -o rw "$p" "$M" 2>/dev/null || continue
	F="$M/System Folder/Mac OS ROM"
	if [ -f "$F" ]; then
		echo "OS 9 volume: $p"
		cp "$F" "/tmp/MacOSROM-patched-$(date +%s)"
		cat "$ORIG" > "$F"; sync
		got=$(md5sum < "$F" | cut -d' ' -f1)
		umount "$M"; rmdir "$M"
		[ "$got" = $WANT ] && { echo "restored, md5 good"; exit 0; } || { echo "md5 mismatch: $got"; exit 1; }
	fi
	umount "$M"
done
rmdir "$M"; echo "no OS 9 volume with a Mac OS ROM found on $DISK"; exit 1
