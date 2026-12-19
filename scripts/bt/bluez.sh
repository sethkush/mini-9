#!/bin/sh
# Linux's own Bluetooth stack as the Mac's test partner, instead of the
# fakes: BlueZ (bluetoothd: AVDTP, AVRCP, SDP, pairing) with bluez-alsa
# (A2DP sink: SBC, AAC, aptX; Hands-Free 1.7 and Headset units), as many
# Linux speakers and car stereos run. Run as root on linuxbox.
#   bluez.sh up [NAME]   start dbus (if needed), bluetoothd, bluealsa, the
#                        PIN agent (0000); discoverable as NAME (default
#                        "linuxbox bluez"), headphones class
#   bluez.sh rec SECS [PROFILE FMT]  record what the Mac plays to /tmp/bz.wav
#                        (a2dp, cd; or sco, S16_LE -r 8000 for the headset)
#   bluez.sh down        stop what up started; the fakes work again
# Logs: /tmp/bz-bluetoothd.log, /tmp/bz-bluealsa.log, /tmp/bz-agent.log.
# Needs: dbus bluez-alsa python3-dbus python3-gobject (xbps).
D=$(dirname "$0")
MINI=${MINI_BDADDR:?set MINI_BDADDR to the Mac's address}
case "$1" in
up)
	NAME=${2:-linuxbox bluez}
	if ! dbus-send --system --dest=org.freedesktop.DBus / org.freedesktop.DBus.GetId >/dev/null 2>&1; then
		rm -f /run/dbus/system_bus_socket /run/dbus/pid
		mkdir -p /run/dbus; dbus-daemon --system --fork --print-pid > /tmp/bz-dbus.pid
	fi
	install -d -m0700 /var/lib/bluetooth          # where bluetoothd keeps link keys (else lost at each up)
	cat > /tmp/bz-main.conf <<CONF
[General]
Name = $NAME
Class = 0x240404
DiscoverableTimeout = 0
PairableTimeout = 0
CONF
	/usr/libexec/bluetooth/bluetoothd -n -d -f /tmp/bz-main.conf > /tmp/bz-bluetoothd.log 2>&1 &
	echo $! > /tmp/bz-bluetoothd.pid
	sleep 2
	install -d -m0755 -o _bluez_alsa -g audio /run/bluealsa
	chpst -u _bluez_alsa:audio bluealsa -p a2dp-sink -p hfp-hf -p hsp-hs > /tmp/bz-bluealsa.log 2>&1 &   # as its service runs (D-Bus policy)
	echo $! > /tmp/bz-bluealsa.pid
	python3 "$D/bzagent.py" > /tmp/bz-agent.log 2>&1 &
	echo $! > /tmp/bz-agent.pid
	sleep 2
	bluetoothctl power on >/dev/null; bluetoothctl pairable on >/dev/null; bluetoothctl discoverable on >/dev/null
	btmgmt class 4 4 >/dev/null              # audio, wearable headset (main.conf's Class is not taken)
	bluetoothctl show | grep -E "Name|Alias|Class|Powered|Discoverable|UUID"
	;;
rec)
	rm -f /tmp/bz.wav; chpst -u _bluez_alsa:audio arecord -q -D "bluealsa:DEV=$MINI,PROFILE=${3:-a2dp}" -f ${4:-cd} -d "${2:-10}" /tmp/bz.wav; ls -l /tmp/bz.wav   # its D-Bus policy: group audio
	;;
down)
	bluetoothctl discoverable off >/dev/null 2>&1
	for p in agent bluealsa bluetoothd; do [ -f /tmp/bz-$p.pid ] && kill "$(cat /tmp/bz-$p.pid)" 2>/dev/null; rm -f /tmp/bz-$p.pid; done
	sleep 1
	[ -f /tmp/bz-dbus.pid ] && kill "$(cat /tmp/bz-dbus.pid)" 2>/dev/null && rm -f /run/dbus/system_bus_socket /run/dbus/pid
	rm -f /tmp/bz-dbus.pid
	btmgmt ssp off >/dev/null 2>&1; btmgmt power on >/dev/null 2>&1
	echo down
	;;
*) sed -n 2,14p "$0" ;;
esac
