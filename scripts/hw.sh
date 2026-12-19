#!/bin/sh
# Hardware sessions, run from this Mac. Everything goes through the Linux box;
# every harnessctl run is appended, with the time and the command, to
# docs/reports/hw-YYYY-MM-DD.log, so no output ever has to be copied by hand.
#
#   scripts/hw.sh setup             copy harnessctl's source over, build it there,
#                                   check the box, remember the mini's address
#   scripts/hw.sh mini IP           set the mini's address by hand; eth:IFACE
#                                   (e.g. eth:enp4s0f0) talks raw Ethernet,
#                                   which works whatever TCP/IP is bound to
#   scripts/hw.sh push              copy build/*.bin to the box
#   scripts/hw.sh h COMMAND...      harnessctl on the box, against the mini
#                                   (e.g. h cards; h driver build; h start chip)
#   scripts/hw.sh fetch PATH        copy a file from the mini to docs/reports/
#   scripts/hw.sh shot [OUT.png [last]]  the OS 9 screen as a PNG (last: the one ui drag took)
#   scripts/hw.sh serve [stop]      serve the harness as BinHex on the mini's
#                                   network, for a first install without a CD
#   scripts/hw.sh serve-osx [stop]  serve the Mac OS X harness's installer:
#                                   curl -s http://ADDR:8010/install.sh | sudo sh
#
# HW_BOX overrides the box (default user@linuxbox.local).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BOX=${HW_BOX:-user@linuxbox.local}
REMOTE=os9lives
STATE="$ROOT/build/.hw-mini"
LOG="$ROOT/docs/reports/hw-$(date +%Y-%m-%d).log"
mkdir -p "$ROOT/docs/reports" "$ROOT/build"

ssh_box() { ssh -o BatchMode=yes -o ConnectTimeout=5 "$BOX" "$@"; }

# Each argument single-quoted for the remote shell, so SSIDs and Mac paths with
# spaces survive the trip.
quote() {
	q=""
	for a in "$@"; do
		q="$q '$(printf '%s' "$a" | sed "s/'/'\\\\''/g")'"
	done
	printf '%s' "$q"
}

mini() {
	[ -s "$STATE" ] || { echo "the mini's address is not known: scripts/hw.sh setup, or scripts/hw.sh mini IP" >&2; exit 2; }
	cat "$STATE"
}

# Raw Ethernet (eth:IFACE) needs root on the box.
hc() { case "$1" in eth:*) echo "sudo -n build/harnessctl" ;; *) echo build/harnessctl ;; esac; }

logged() {
	{ printf '\n===== %s  %s\n' "$(date '+%H:%M:%S')" "$*"; } >> "$LOG"
	rcf=$(mktemp)
	# The command's own status, not tee's: plain sh has no PIPESTATUS. Output
	# still streams, which matters for `start`.
	{ set +e; "$@" 2>&1; echo $? > "$rcf"; } | tee -a "$LOG"
	rc=$(cat "$rcf"); rm -f "$rcf"
	printf -- '----- exit %s\n' "$rc" >> "$LOG"
	return "$rc"
}

case "${1:-}" in
setup)
	ssh_box true || { echo "cannot ssh to $BOX (sshd off? key not installed?)" >&2; exit 1; }
	ssh_box "mkdir -p $REMOTE/src/harness $REMOTE/src/bcm $REMOTE/src/common $REMOTE/src/ndrv $REMOTE/scripts/linux $REMOTE/build"
	scp -q "$ROOT"/src/harness/harnessctl.c "$ROOT"/src/harness/protocol.h "$ROOT"/src/harness/Makefile "$BOX:$REMOTE/src/harness/"
	scp -q "$ROOT"/src/bcm/sha1.c "$ROOT"/src/bcm/sha1.h "$BOX:$REMOTE/src/bcm/"
	scp -q "$ROOT"/scripts/linux/check-box.sh "$BOX:$REMOTE/scripts/linux/"
	logged ssh_box "make -C $REMOTE/src/harness host"
	set +e
	out=$(ssh_box "sh $REMOTE/scripts/linux/check-box.sh")
	rc=$?
	set -e
	printf '%s\n' "$out" | tee -a "$LOG"
	ip=$(printf '%s\n' "$out" | sed -n 's/^mini: //p')
	# A raw-Ethernet setting is kept: it works whatever TCP/IP is bound to.
	case "$(cat "$STATE" 2>/dev/null)" in
	eth:*) ;;
	*) [ -n "$ip" ] && { echo "$ip" > "$STATE"; echo "remembered the mini at $ip"; } ;;
	esac
	exit $rc
	;;
mini)
	[ -n "${2:-}" ] || { echo "usage: scripts/hw.sh mini IP" >&2; exit 2; }
	echo "$2" > "$STATE"
	;;
push)
	ls "$ROOT"/build/*.bin >/dev/null
	scp -q "$ROOT"/build/*.bin "$BOX:$REMOTE/build/"
	echo "copied: $(cd "$ROOT/build" && ls *.bin | tr '\n' ' ')" | tee -a "$LOG"
	;;
h)
	shift
	ip=$(mini)
	logged ssh_box "cd $REMOTE && $(hc "$ip") $ip$(quote "$@")"
	;;
shot)
	# The OS 9 screen as a PNG: `ui shot`, fetch, convert (scripts/os9shot.py).
	ip=$(mini)
	out="${2:-/tmp/os9lives-shot.png}"
	# A third argument "last" fetches the shot already taken (by ui drag).
	[ "${3:-}" = last ] || ssh_box "cd $REMOTE && $(hc "$ip") $ip ui shot" | tail -1
	ssh_box "cd $REMOTE && $(hc "$ip") $ip fetch 'System Folder:Preferences:os9lives-shot' /tmp/os9lives-shot.raw" >/dev/null
	scp -q "$BOX:/tmp/os9lives-shot.raw" "$out.raw"
	python3 "$ROOT/scripts/os9shot.py" "$out.raw" "$out" && rm -f "$out.raw"
	;;
fetch)
	[ -n "${2:-}" ] || { echo "usage: scripts/hw.sh fetch PATH" >&2; exit 2; }
	ip=$(mini)
	name=$(printf '%s' "$2" | sed 's/.*://; s/[^A-Za-z0-9._-]/_/g')
	out="$ROOT/docs/reports/$(date +%Y-%m-%d-%H%M%S)-$name"
	logged ssh_box "cd $REMOTE && $(hc "$ip") $ip fetch$(quote "$2") /tmp/os9lives-fetch"
	scp -q "$BOX:/tmp/os9lives-fetch" "$out"
	echo "saved $out"
	;;
serve)
	if [ "${2:-}" = stop ]; then
		ssh_box "[ -f $REMOTE/serve/pid ] && kill \$(cat $REMOTE/serve/pid) 2>/dev/null; rm -f $REMOTE/serve/pid"; echo "stopped"; exit 0
	fi
	python3 -I "$ROOT/scripts/binhex.py" "$ROOT/build/os9lives-harness.bin" "$ROOT/build/os9lives-harness.hqx"
	ssh_box "mkdir -p $REMOTE/serve"
	scp -q "$ROOT/build/os9lives-harness.hqx" "$ROOT/scripts/linux/serve-hqx.py" "$BOX:$REMOTE/serve/"
	# Only on the wired side: the address dnsmasq hands the mini as its router.
	addr=$(ssh_box "ip -4 -o addr show dev enp4s0f0 | awk '{print \$4}' | cut -d/ -f1")
	# By pid file: any pattern for pkill would also match this very command line.
	ssh_box "cd $REMOTE/serve && { [ -f pid ] && kill \$(cat pid) 2>/dev/null; nohup python3 serve-hqx.py $addr 8009 >/dev/null 2>&1 & echo \$! > pid; }"
	sleep 1
	ssh_box "curl -fsI http://$addr:8009/os9lives-harness.hqx | head -n 1"
	echo "on the mini, in Internet Explorer: http://$addr:8009/os9lives-harness.hqx"
	;;
serve-osx)
	if [ "${2:-}" = stop ]; then
		ssh_box "[ -f $REMOTE/serve-osx/pid ] && kill \$(cat $REMOTE/serve-osx/pid) 2>/dev/null; rm -f $REMOTE/serve-osx/pid"; echo "stopped"; exit 0
	fi
	addr=$(ssh_box "ip -4 -o addr show dev enp4s0f0 | awk '{print \$4}' | cut -d/ -f1")
	tmp=$(mktemp -d)
	sed "s/@ADDR@/$addr/g; s/@PORT@/8010/g" "$ROOT/scripts/osx/install.sh" > "$tmp/install.sh"
	cp "$ROOT/src/osxharness/osxharness.c" "$ROOT/src/harness/protocol.h" "$tmp/"
	ssh_box "mkdir -p $REMOTE/serve-osx"
	scp -q "$tmp"/install.sh "$tmp"/osxharness.c "$tmp"/protocol.h "$BOX:$REMOTE/serve-osx/"
	rm -rf "$tmp"
	ssh_box "cd $REMOTE/serve-osx && { [ -f pid ] && kill \$(cat pid) 2>/dev/null; nohup python3 -m http.server --bind $addr 8010 >/dev/null 2>&1 & echo \$! > pid; }"
	sleep 1
	ssh_box "curl -fsI http://$addr:8010/install.sh | head -n 1"
	echo "on the mini, in Terminal:  curl -s http://$addr:8010/install.sh | sudo sh"
	;;
*)
	sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
	;;
esac
