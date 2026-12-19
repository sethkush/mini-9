#!/bin/bash
# send-tree.sh ROOT MAC-PREFIX -- install every .bin under ROOT on the Mac,
# one at a time, recreating the folders under MAC-PREFIX ("Music:Samples").
# Runs on the box next to the Mac (no ssh per file). Folder names go to the
# Mac in Mac Roman; the file names come from inside the MacBinary files.
cd "$(dirname "$0")/../.." || exit 1
root=${1%/}; prefix=$2; ip=${MINI:-$(cat .mini-ip 2>/dev/null || echo 192.168.50.49)}
# MINI=eth:enp4s0f0 HC="sudo -n build/harnessctl" for the raw Ethernet path.
hc=${HC:-build/harnessctl}
ok=0; bad=0; run=0; t0=$(date +%s)
last=/tmp/send-tree-last.txt   # the whole conversation for the file in flight
while IFS= read -r -d '' f; do
	rel=${f#"$root"/}; dir=$(dirname "$rel")
	# HFS names: at most 31 characters and no colon. Each folder name is
	# trimmed, runs of spaces collapsed, and cut to 31 ("        Optimized
	# for        12\" Displays " is 42, and failed with -37).
	if [ "$dir" = . ]; then dest=$prefix; else
		dest="$prefix:$(printf '%s' "$dir" | awk -v RS=/ -v ORS=: '{gsub(/:/,"-"); gsub(/  +/," "); sub(/^ +/,""); sub(/ +$/,""); print substr($0,1,31)}' | sed 's/:$//')"
	fi
	dest=$(printf '%s' "$dest" | iconv -f UTF-8 -t MACINTOSH//TRANSLIT)
	# After a hang this file says which step stopped answering: FILE, the
	# data, FEND (read back) or INST (copy, check, flush).
	{ echo "$(date +%T) +$(( $(date +%s) - t0 ))s #$((ok + bad + 1)) $(stat -c %s "$f") $rel"; } > "$last"
	if $hc "$ip" install "$f" "$dest" >> "$last" 2>&1 &&
	   grep -q 'read back and checked' "$last"; then
		ok=$((ok + 1)); run=0
		if [ $((ok % 50)) -eq 0 ]; then
			echo "after $ok at $(date +%T), +$(( $(date +%s) - t0 ))s:"
			$hc "$ip" ping 2>/dev/null | grep -E '^(uptime|free|heap|files|power)'
		fi
	else
		bad=$((bad + 1)); run=$((run + 1)); echo "FAILED: $rel"
		if [ $run -ge 3 ]; then
			echo "$prefix: three failures in a row; stopping (sent $ok)"; exit 1
		fi
	fi
done < <(find "$root" -name '*.bin' -print0 | sort -z)
echo "$prefix: sent $ok, failed $bad"
