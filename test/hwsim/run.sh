#!/bin/sh
# The station code against real hostapd, and the base station against real
# wpa_supplicant, over mac80211_hwsim radios. On the Linux box (linuxbox), as a
# user with sudo:
#
#   sh test/hwsim/run.sh [CASE...]      all cases by default
#
# Three radios, each in a network namespace of its own, so the box's own WiFi
# -- and the wpa_supplicant -M and dhcpcd watching for new interfaces -- never
# see them, and so traffic between the two clients really crosses the air:
#
#   o9c1  radio A, "ap0": hostapd for the station cases, a client for the AP ones
#   o9t   radio B, "mon0" + "sta0": the code under test (stahost)
#   o9c2  radio C, "cl2": the second client of the base station
#
# The module comes from ~/hwsim (built once):
#   mac80211_hwsim.c/.h from the running kernel's version, a Kbuild with
#   "obj-m += mac80211_hwsim.o", then
#   make -C /lib/modules/$(uname -r)/build M=$PWD modules
set -u
cd "$(dirname "$0")/../.."
STAMAC=02:00:00:00:01:00
SSID=o9test
PASS="correct horse battery"
OUT=/tmp/o9hwsim
mkdir -p $OUT
S="sudo -n"
T="$S ip netns exec o9t"
C1="$S ip netns exec o9c1"
C2="$S ip netns exec o9c2"

cc -std=gnu99 -O1 -g -Wall -o $OUT/stahost test/hwsim/stahost.c \
	src/bcm/station.c src/bcm/mlme.c src/bcm/mgmt.c src/bcm/eapol.c src/bcm/aeskeywrap.c \
	src/bcm/aes.c src/bcm/ccmp.c src/bcm/wpa.c src/bcm/wcrypt.c src/bcm/ether.c src/bcm/sha1.c \
	src/bcm/ratectl.c src/bcm/beaconmon.c src/bcm/nonce.c src/bcm/bssage.c || exit 1

setup() {
	for n in o9t o9c1 o9c2; do $S ip netns add $n 2>/dev/null; done
	if ! lsmod | grep -q '^mac80211_hwsim'; then
		$S modprobe virtio_ring 2>/dev/null; $S modprobe virtio 2>/dev/null
		$S insmod ~/hwsim/mac80211_hwsim.ko radios=3 || exit 1
		sleep 1
	fi
	set --
	for p in /sys/class/ieee80211/*; do
		case "$(readlink -f $p/device/driver 2>/dev/null)" in
		*hwsim*) set -- "$@" "$(basename $p)" ;;
		esac
	done
	[ $# = 3 ] || { echo "expected 3 hwsim radios, found $#"; exit 1; }
	$S iw phy $1 set netns name o9c1
	$S iw phy $2 set netns name o9t
	$S iw phy $3 set netns name o9c2
	for X in "$T" "$C1" "$C2"; do
		for d in $($X sh -c 'ls /sys/class/net'); do
			case $d in lo) ;; *) $X iw dev $d del 2>/dev/null ;; esac
		done
		$X ip link set lo up
	done
	$C1 iw phy $1 interface add ap0 type managed
	$C2 iw phy $3 interface add cl2 type managed
	# mon0 sends and receives for the code under test. sta0 is never used: it
	# is there because hwsim ACKs only for an up interface's own address, and
	# an unACKed association response leaves hostapd thinking we never joined.
	# An up managed interface holds its radio on channel 1, so everything is.
	$T iw phy $2 interface add mon0 type monitor
	$T iw phy $2 interface add sta0 type managed
	$T ip link set sta0 address $STAMAC
	$T ip link set mon0 up
	$T ip link set sta0 up
}

# ------------------------------------------------- the station vs hostapd

# case | hostapd lines (;-separated) | stahost args | expect | for a failure,
# the station log line that says why
cases() {
	cat <<'EOF'
open||-s o9test|ok
wpa2-ccmp|wpa=2;wpa_key_mgmt=WPA-PSK;rsn_pairwise=CCMP;wpa_passphrase=correct horse battery|-p PASS|ok
wpa2-tkip|wpa=2;wpa_key_mgmt=WPA-PSK;rsn_pairwise=TKIP;wpa_passphrase=correct horse battery|-p PASS|ok
mixed|wpa=3;wpa_key_mgmt=WPA-PSK;wpa_pairwise=TKIP;rsn_pairwise=CCMP;wpa_passphrase=correct horse battery|-p PASS|ok
wpa1-tkip|wpa=1;wpa_key_mgmt=WPA-PSK;wpa_pairwise=TKIP;wpa_passphrase=correct horse battery|-p PASS|ok
wpa1-ccmp|wpa=1;wpa_key_mgmt=WPA-PSK;wpa_pairwise=CCMP;wpa_passphrase=correct horse battery|-p PASS|ok
wrong-pass|wpa=2;wpa_key_mgmt=WPA-PSK;rsn_pairwise=CCMP;wpa_passphrase=correct horse battery|-p wrong-password|fail|reason 15
wep40-open|auth_algs=1;wep_default_key=0;wep_key0="abcde"|-w abcde|ok
wep104-open|auth_algs=1;wep_default_key=0;wep_key0=0102030405060708090a0b0c0d|-w 0102030405060708090a0b0c0d|ok
wep-shared|auth_algs=2;wep_default_key=0;wep_key0="abcdefghijklm"|-w abcdefghijklm -S|ok
wep-shared-wrong|auth_algs=2;wep_default_key=0;wep_key0="abcdefghijklm"|-w abcdefghijklz -S|fail|status 15
wep-fallback|auth_algs=1;wep_default_key=0;wep_key0="abcde"|-w abcde -S|ok
wep-open-wrong|auth_algs=1;wep_default_key=0;wep_key0="abcde"|-w abcdz|fail|decryptFailed=[1-9]
EOF
}

verdict() {   # name expect got detail
	if [ "$3" = "$2" ]; then v=PASS; else v=FAIL; fi
	echo "$v  $1 (expected $2): $4"
}

run_case() {
	name=$1 conf=$2 args=$3 expect=$4 why=${5:-}
	cat > $OUT/hostapd-$name.conf <<EOF
interface=ap0
driver=nl80211
ssid=$SSID
hw_mode=g
channel=1
ctrl_interface=$OUT/ctrl
EOF
	echo "$conf" | tr ';' '\n' | grep -v '^$' >> $OUT/hostapd-$name.conf
	$C1 sh -c "hostapd $OUT/hostapd-$name.conf > $OUT/hostapd-$name.log 2>&1 & echo \$! > $OUT/hostapd.pid"
	sleep 2
	if ! $C1 sh -c "kill -0 \$(cat $OUT/hostapd.pid)" 2>/dev/null; then
		echo "SKIP  $name: hostapd would not start ($(tail -n 2 $OUT/hostapd-$name.log | tr '\n' ' '))"
		return
	fi
	$C1 ip addr flush dev ap0
	$C1 ip addr add 10.9.0.1/24 broadcast 10.9.0.255 dev ap0
	$C1 sysctl -q -w net.ipv4.icmp_echo_ignore_broadcasts=0
	$C1 sh -c "ping -b -q -i 0.5 10.9.0.255 > /dev/null 2>&1 & echo \$! > $OUT/ping.pid"
	a=$(echo "$args" | sed "s/PASS/'$PASS'/")
	eval "$T $OUT/stahost -i mon0 -m $STAMAC -s $SSID -t 15 $a" > $OUT/sta-$name.log 2>&1
	rc=$?
	$C1 sh -c "kill \$(cat $OUT/ping.pid) \$(cat $OUT/hostapd.pid)" 2>/dev/null
	sleep 1
	$C1 ip addr flush dev ap0
	got=fail; [ $rc = 0 ] && got=ok
	if [ $got = fail ] && [ -n "$why" ] && ! grep -q "$why" $OUT/sta-$name.log; then
		got="fail-without-'$why'"
	fi
	verdict "$name" "$expect" "$got" "$(grep RESULT $OUT/sta-$name.log)"
}

# ------------------------------------- the base station vs wpa_supplicant

# case | stahost key (none) | client 1 network lines | client 2 network lines | expect
apcases() {
	cat <<'EOF'
ap-open|none|key_mgmt=NONE|key_mgmt=NONE|ok
ap-wep40|abcde|key_mgmt=NONE;wep_key0="abcde";wep_tx_keyidx=0;auth_alg=OPEN|key_mgmt=NONE;wep_key0="abcde";wep_tx_keyidx=0;auth_alg=SHARED|ok
ap-wep104|0102030405060708090a0b0c0d|key_mgmt=NONE;wep_key0=0102030405060708090a0b0c0d;wep_tx_keyidx=0;auth_alg=SHARED|key_mgmt=NONE;wep_key0=0102030405060708090a0b0c0d;wep_tx_keyidx=0|ok
ap-wep-wrong|abcde|key_mgmt=NONE;wep_key0="abcdz";wep_tx_keyidx=0;auth_alg=SHARED|key_mgmt=NONE;wep_key0="abcdz";wep_tx_keyidx=0;auth_alg=OPEN|fail
EOF
}

client() {   # netns-prefix iface conf-lines ip
	X=$1 dev=$2 lines=$3 ip=$4
	{ echo "network={"; echo "  ssid=\"o9ap\""; echo "$lines" | tr ';' '\n' | sed 's/^/  /'; echo "}"; } \
		> $OUT/wpa-$dev.conf
	$X iw dev $dev set power_save off 2>/dev/null
	$X ip addr flush dev $dev
	$X ip addr add $ip/24 dev $dev
	$X wpa_supplicant -B -D nl80211 -i $dev -c $OUT/wpa-$dev.conf -P $OUT/wpa-$dev.pid \
		-f $OUT/wpa-$dev.log
}

run_ap() {
	name=$1 key=$2 n1=$3 n2=$4 expect=$5
	k=""; [ "$key" != none ] && k="-w $key"
	$T sh -c "$OUT/stahost -A -i mon0 -m $STAMAC -s o9ap $k -a 10.9.0.2 -t 30 > $OUT/ap-$name.log 2>&1 & echo \$! > $OUT/stahost.pid"
	sleep 1
	client "$C1" ap0 "$n1" 10.9.0.3
	client "$C2" cl2 "$n2" 10.9.0.4
	i=0
	while [ $i -lt 15 ]; do
		$C1 iw dev ap0 link | grep -q Connected && $C2 iw dev cl2 link | grep -q Connected && break
		sleep 1; i=$((i + 1))
	done
	toap=0; relay=0
	$C1 ping -c 3 -W 2 -i 0.3 10.9.0.2 > $OUT/ap-$name-ping1.log 2>&1 && toap=1
	$C2 ping -c 3 -W 2 -i 0.3 10.9.0.3 > $OUT/ap-$name-ping2.log 2>&1 && relay=1
	for p in $OUT/wpa-ap0.pid $OUT/wpa-cl2.pid; do
		[ -f $p ] && $S kill $(cat $p) 2>/dev/null
	done
	sleep 1
	$T sh -c "kill \$(cat $OUT/stahost.pid)" 2>/dev/null
	sleep 1
	$C1 ip addr flush dev ap0
	got=fail; [ $toap = 1 ] && [ $relay = 1 ] && got=ok
	verdict "$name" "$expect" "$got" "ping AP=$toap client-to-client=$relay; $(grep -c joined $OUT/ap-$name.log) joined"
}

setup
want() {
	[ $# -le 1 ] && return 0
	n=$1; shift
	for c in "$@"; do [ "$c" = "$n" ] && return 0; done
	return 1
}
cases | while IFS='|' read -r name conf args expect why; do
	want "$name" "$@" && run_case "$name" "$conf" "$args" "$expect" "$why"
done
apcases | while IFS='|' read -r name key n1 n2 expect; do
	want "$name" "$@" && run_ap "$name" "$key" "$n1" "$n2" "$expect"
done

# Unload first: deleting a namespace with a radio still in it would hand the
# radio back to the main namespace, to the box's own wpa_supplicant and dhcpcd.
$S rmmod mac80211_hwsim
for n in o9t o9c1 o9c2; do $S ip netns del $n; done
echo "logs in $OUT"
