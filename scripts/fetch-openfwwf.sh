#!/bin/sh
# Get OpenFWWF, the free (GPLv2) firmware for the BCM4318, and pack it for the
# driver. Afterwards: make clean && make fwdriver
#
# Fedora's prebuilt package, so no assembler is needed. The checksum below is of
# a file whose signature by the Fedora 43 key
# (C6E7F081CF80E13146676E88829B606631645531) was checked on 2026-12-11.
#
# Anyone given a driver with this inside must also be offered the firmware's
# source and licence: https://src.fedoraproject.org/rpms/b43-openfwwf
set -eu
cd "$(dirname "$0")/.."
RPM=b43-openfwwf-5.2-46.fc43.noarch.rpm
URL=https://dl.fedoraproject.org/pub/fedora/linux/releases/43/Everything/x86_64/os/Packages/b/$RPM
SHA=a98fd434700b056ff823905d4dd79ecc32780f9ac2efbc1670b7484fb2a1128d
DIR=images/openfwwf          # not build/, which `make clean` empties

mkdir -p "$DIR" build
[ -f "$DIR/$RPM" ] || curl -fL -o "$DIR/$RPM" "$URL"
echo "$SHA  $DIR/$RPM" | shasum -a 256 -c - || {
	echo "wrong checksum, not using it" >&2; exit 1; }
tar -xf "$DIR/$RPM" -C "$DIR"          # bsdtar, as on macOS, reads RPMs
F="$DIR/lib/firmware/b43-open"
python3 scripts/make-firmware.py --ucode "$F/ucode5.fw" \
	--initvals "$F/b0g0initvals5.fw" --bs-initvals "$F/b0g0bsinitvals5.fw" \
	--rev 410 -o build/firmware.bin --c-array src/ndrv/fwblob.c
