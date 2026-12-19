#!/bin/sh
# Run on the Linux box at the far end of the mini's Ethernet cable. Says, in one
# go, everything that is missing for a hardware session, and what to type for
# each. Changes nothing. Prints the mini's address if it has a DHCP lease.
#
#   sh check-box.sh            (scripts/hw.sh setup runs it for you)
#
# Written for Void Linux (runit); the checks themselves are generic.

bad=0
ok()  { printf 'ok    %s\n' "$*"; }
fix() { printf 'FIX   %s\n' "$1"; shift; for l in "$@"; do printf '        %s\n' "$l"; done; bad=$((bad + 1)); }
note() { printf 'note  %s\n' "$*"; }
have() { command -v "$1" >/dev/null 2>&1; }

# --- ssh, so that nobody has to sit at this box -------------------------------
if [ -d /var/service/sshd ] || pgrep -x sshd >/dev/null 2>&1; then
	ok "sshd is running"
else
	fix "sshd is not running" "sudo ln -s /etc/sv/sshd /var/service/"
fi

# --- a compiler, for harnessctl -----------------------------------------------
if have cc && have make; then ok "cc and make are installed"
else fix "no C compiler or make" "sudo xbps-install -S gcc make"; fi

# --- the wired interface the mini is on ---------------------------------------
wired=""
for d in /sys/class/net/*; do
	n=${d##*/}
	[ "$n" = lo ] && continue
	[ -d "$d/wireless" ] && continue          # the wifi side
	[ -e "$d/device" ] || continue            # skip bridges, tunnels, veth
	wired="$wired $n"
done
wired=${wired# }
if [ -z "$wired" ]; then
	fix "no wired Ethernet interface found" "is the USB/PCI Ethernet adapter plugged in?"
else
	for n in $wired; do
		carrier=$(cat "/sys/class/net/$n/carrier" 2>/dev/null || echo 0)
		addr=$(ip -4 -o addr show dev "$n" 2>/dev/null | awk '{print $4}' | head -n 1)
		if [ "$carrier" = 1 ]; then ok "$n has a link"
		else fix "$n has no link" "is the cable in, and the mini switched on?"; fi
		if [ -n "$addr" ]; then ok "$n has address $addr"
		else fix "$n has no IPv4 address" \
			"the mini needs this box to be its DHCP server on $n, e.g.:" \
			"sudo ip addr add 192.168.2.1/24 dev $n && sudo ip link set $n up"; fi
	done
fi

# --- a DHCP server, so the mini gets an address --------------------------------
if pgrep -x dnsmasq >/dev/null 2>&1; then ok "dnsmasq is running"
elif pgrep -x dhcpd >/dev/null 2>&1 || pgrep -x kea-dhcp4 >/dev/null 2>&1; then ok "a DHCP server is running"
else
	fix "no DHCP server is running" \
	    "sudo xbps-install -S dnsmasq" \
	    "printf 'interface=IFACE\\nbind-interfaces\\ndhcp-range=192.168.2.50,192.168.2.99,12h\\n' | sudo tee /etc/dnsmasq.conf" \
	    "sudo ln -s /etc/sv/dnsmasq /var/service/"
fi

# --- the mini's address, from the leases, so nobody has to read the screen ----
# Any dnsmasq instance's lease file (this box runs one per interface), keeping
# only leases on the wired interface's subnet, newest first.
mini=""
prefix=""
for n in $wired; do
	a=$(ip -4 -o addr show dev "$n" 2>/dev/null | awk '{print $4}' | head -n 1)
	[ -n "$a" ] && { prefix=${a%/*}; prefix=${prefix%.*}.; break; }
done
leases=$(cat /var/lib/misc/dnsmasq*.leases /var/lib/dnsmasq/*.leases /var/db/dnsmasq*.leases 2>/dev/null)
if [ -n "$prefix" ] && [ -n "$leases" ]; then
	mini=$(printf '%s\n' "$leases" | awk -v p="$prefix" 'index($3, p) == 1' |
	       sort -n | tail -n 1 | awk '{print $3}')
fi
if [ -n "$mini" ]; then ok "newest DHCP lease on the wired side: $mini"
else note "no DHCP lease on the wired side yet; the mini will show its address in the harness window"; fi

# --- a firewall would eat the harness's UDP ------------------------------------
if have nft && sudo -n nft list ruleset 2>/dev/null | grep -q 'policy drop'; then
	note "nftables has a drop policy; UDP replies from the mini on port 9009 must be allowed"
elif have iptables && sudo -n iptables -S INPUT 2>/dev/null | grep -q -- '-P INPUT DROP'; then
	note "iptables drops input by default; UDP replies from the mini on port 9009 must be allowed"
else
	ok "no firewall dropping input"
fi

# --- harnessctl itself -----------------------------------------------------------
here=$(cd "$(dirname "$0")/../.." && pwd)
if [ -x "$here/build/harnessctl" ]; then
	ok "harnessctl is built"
	if [ -n "$mini" ]; then
		if "$here/build/harnessctl" "$mini" ping >/dev/null 2>&1; then ok "the harness answers at $mini"
		else note "the harness does not answer at $mini (not started yet?)"; fi
	fi
else
	note "harnessctl is not built yet: make -C $here/src/harness host"
fi

echo
if [ $bad -eq 0 ]; then echo "ready"; else echo "$bad to fix"; fi
[ -n "$mini" ] && echo "mini: $mini"
exit $bad
