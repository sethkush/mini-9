#!/bin/sh
# Power-cycle the mini through its smart plug, from linuxbox, to recover a
# hung sleep without anyone at the Mac (needs Energy Saver's "Restart
# automatically after a power failure" on, and General Controls' check-disk
# box off, so the mini boots straight back up).
#
#   plug.sh HOST status|on|off|cycle [SECS]
#
# HOST is the plug's address on the home network. The kind is found by
# asking: a Shelly answers /shelly; anything else is tried as a TP-Link Kasa
# plug through ~/kasa-venv/bin/kasa. cycle waits SECS (default 15) off, the
# time a cord pull needs to clear the mini's USB state.
set -eu
host=${1:?usage: plug.sh HOST status|on|off|cycle [SECS]}
cmd=${2:-status}
secs=${3:-15}

if curl -fsS -m 3 "http://$host/shelly" >/dev/null 2>&1; then
	sw() {  # Gen2+ RPC first, then Gen1
		curl -fsS -m 5 "http://$host/rpc/Switch.Set?id=0&on=$1" 2>/dev/null ||
		curl -fsS -m 5 "http://$host/relay/0?turn=$( [ "$1" = true ] && echo on || echo off)"
		echo
	}
	st() {
		curl -fsS -m 5 "http://$host/rpc/Switch.GetStatus?id=0" 2>/dev/null ||
		curl -fsS -m 5 "http://$host/relay/0"
		echo
	}
	on() { sw true; }
	off() { sw false; }
else
	k="$HOME/kasa-venv/bin/kasa --host $host"
	st() { $k state; }
	on() { $k on; }
	off() { $k off; }
fi

case $cmd in
	status) st ;;
	on) on ;;
	off) off ;;
	cycle) off; echo "off; waiting ${secs}s"; sleep "$secs"; on; echo "on at $(date +%T)" ;;
	*) echo "unknown: $cmd" >&2; exit 2 ;;
esac
