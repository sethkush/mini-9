#!/bin/sh
# Put the AirPort pieces on the mini:
#   - a harness that knows them (first: the old one can't reach Control Strip
#     Modules), which restarts the Mac;
#   - our driver files (OT module "radio");
#   - our WirelessAPI library (Apple's AirPort application; TCP/IP's "AirPort");
#   - our control strip module.
# Apple's "AirPort Driver" and "AirPort Control Strip" go to their (Disabled)
# folders, where ours still read Apple's strings, dialogs and pictures.
# Ends with a restart. Then, at the Mac: TCP/IP > Connect via > AirPort, and
# the AirPort application.
#
#   make all wirelessapi airportstrip harness harnessctl && scripts/hw-airport-install.sh
set -eu
cd "$(dirname "$0")/.."
H="sh scripts/hw.sh h"
sh scripts/hw.sh setup          # harnessctl there: wapi, fetch rsrc, controlstrip
sh scripts/hw.sh push
$H update build/os9lives-harness.bin
$H driver build
$H install build/WirelessAPI.bin
$H disable "AirPort Driver" || true                     # already disabled is fine
$H install build/AirPortStrip.bin controlstrip
$H disable "AirPort Control Strip" controlstrip || true
$H list "System Folder:Extensions" | grep -i -E 'airport|bcm|os9lives' || true
$H list "System Folder:Control Strip Modules" | grep -i airport || true
$H restart
$H wapi
