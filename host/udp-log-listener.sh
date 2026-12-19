#!/bin/sh
# os9lives -- host side of the debug log channel
#
# Run this on the machine that receives log lines from the Mac (the Void Linux
# box, over the Mini's built-in ethernet -- a subsystem entirely separate from
# the wifi card being brought up, so it stays usable when the driver misbehaves).
#
# Every line is timestamped on arrival and appended to a file as well as shown,
# because the interesting part of an OS 9 crash is usually the last line before
# the machine stopped talking, and scrollback is a bad place to keep it.
#
#   ./udp-log-listener.sh [port] [logfile]

set -eu

PORT="${1:-9009}"
LOGFILE="${2:-os9lives-$(date +%Y%m%d-%H%M%S).log}"

echo "listening on udp/$PORT, appending to $LOGFILE" >&2
echo "(point the OS 9 relay at this host on port $PORT)" >&2

stamp() {
	while IFS= read -r line; do
		printf '%s %s\n' "$(date '+%H:%M:%S.%N' | cut -c1-12)" "$line"
	done
}

if command -v socat >/dev/null 2>&1; then
	# socat is preferred: it keeps listening across datagram sources, whereas
	# some netcat builds exit after the first peer.
	socat -u UDP-RECV:"$PORT" - | stamp | tee -a "$LOGFILE"
elif command -v nc >/dev/null 2>&1; then
	echo "socat not found, falling back to nc (may exit after first sender)" >&2
	nc -u -l -k -p "$PORT" 2>/dev/null | stamp | tee -a "$LOGFILE" || \
		nc -u -l "$PORT" | stamp | tee -a "$LOGFILE"
else
	echo "need socat or nc" >&2
	exit 1
fi
