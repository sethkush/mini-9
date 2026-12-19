#!/bin/sh
# os9lives harness for Mac OS X (Tiger on the mini). On the mini, in Terminal:
#
#   curl -s http://@ADDR@:@PORT@/install.sh | sudo sh
#
# It downloads the source, compiles it with Xcode's compiler, and starts two
# copies from launchd: the harness (root, UDP 9009 and raw Ethernet on en0)
# and its GUI agent (your session, for screenshots and `open`). Both start
# again at every boot and login. Served by `scripts/hw.sh serve-osx`.
#
#   ... | sudo sh -s uninstall      takes it all away again
set -e
BASE=http://@ADDR@:@PORT@
DIR=/usr/local/os9lives
DAEMON=/Library/LaunchDaemons/org.os9lives.harness.plist
AGENT=/Library/LaunchAgents/org.os9lives.harness-gui.plist
USER_NAME=${SUDO_USER:-}

if [ "$(id -u)" != 0 ]; then
	echo "Needs root: curl -s $BASE/install.sh | sudo sh"
	exit 1
fi

stop_all() {
	launchctl unload "$DAEMON" 2>/dev/null || true
	[ -n "$USER_NAME" ] && sudo -u "$USER_NAME" launchctl unload "$AGENT" 2>/dev/null || true
	# The agent the installer started by hand, if launchd did not.
	for p in $(ps axww -o pid,command | awk '/os9lives-harness/ && !/awk/ {print $1}'); do
		kill "$p" 2>/dev/null || true
	done
}

if [ "${1:-}" = uninstall ]; then
	stop_all
	rm -f "$DAEMON" "$AGENT"
	rm -rf "$DIR"
	echo "os9lives harness removed."
	exit 0
fi

if ! [ -x /usr/bin/cc ] && ! [ -x /usr/bin/gcc ]; then
	echo "No C compiler: install Xcode (the Developer Tools) first."
	exit 1
fi

mkdir -p "$DIR/src"
echo "Downloading from $BASE ..."
curl -fs -o "$DIR/src/osxharness.c" "$BASE/osxharness.c"
curl -fs -o "$DIR/src/protocol.h"   "$BASE/protocol.h"

echo "Compiling ..."
cc -std=gnu99 -O2 -o "$DIR/os9lives-harness.new" "$DIR/src/osxharness.c" -framework CoreFoundation
stop_all
mv "$DIR/os9lives-harness.new" "$DIR/os9lives-harness"
chown -R root:wheel "$DIR"
chmod 755 "$DIR/os9lives-harness"

# OnDemand false is Tiger's way of saying KeepAlive.
cat > "$DAEMON" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple Computer//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key><string>org.os9lives.harness</string>
	<key>ProgramArguments</key>
	<array><string>$DIR/os9lives-harness</string><string>-i</string><string>en0</string></array>
	<key>RunAtLoad</key><true/>
	<key>OnDemand</key><false/>
	<key>KeepAlive</key><true/>
	<key>StandardErrorPath</key><string>/var/log/os9lives-harness.log</string>
</dict>
</plist>
EOF
cat > "$AGENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple Computer//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key><string>org.os9lives.harness-gui</string>
	<key>ProgramArguments</key>
	<array><string>$DIR/os9lives-harness</string><string>--agent</string></array>
	<key>RunAtLoad</key><true/>
	<key>OnDemand</key><false/>
	<key>KeepAlive</key><true/>
	<key>StandardErrorPath</key><string>/tmp/os9lives-harness-gui.log</string>
</dict>
</plist>
EOF
chown root:wheel "$DAEMON" "$AGENT"
chmod 644 "$DAEMON" "$AGENT"

launchctl load -w "$DAEMON"
# The agent: launchd loads it at each login; start one now, in this session
# (sudo keeps Terminal's session, which is the one with the window server).
if [ -n "$USER_NAME" ]; then
	sudo -u "$USER_NAME" sh -c "nohup '$DIR/os9lives-harness' --agent >>/tmp/os9lives-harness-gui.log 2>&1 &"
fi

sleep 2
if ps axww | grep -v grep | grep -q 'os9lives-harness -i'; then
	echo
	echo "os9lives harness running. Ethernet address: $(ifconfig en0 | awk '/inet /{print $2}')"
	echo "Log: /var/log/os9lives-harness.log.  Remove: curl -s $BASE/install.sh | sudo sh -s uninstall"
else
	echo "The harness did not start; see /var/log/os9lives-harness.log"
	exit 1
fi
