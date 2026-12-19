#!/bin/sh
# One end-to-end quality run: linuxbox listens as headphones, the mini plays
# the test AIFF (harness sdevfile ARGS...), linuxbox's capture is decoded and
# compared with the original. usage: audiorun.sh [sdevfile options: loud | default]
cd "$(dirname "$0")/../.."
ssh linuxbox.local 'cd ~/bt && (sudo -n nohup python3 fakesink.py 150 '"$SINK_ARGS"' > /tmp/sink.log 2>&1 &)'
sleep 1
sh scripts/hw.sh h sdevfile "Macintosh HD:Desktop Folder:BT Audio Test" "$@" 2>&1 | tail -1
sleep 2
ssh linuxbox.local 'sudo -n pkill -TERM -f "python3 [f]akesink"'
sleep 2
ssh linuxbox.local 'grep -E "^(media|span|signalling)" /tmp/sink.log; sbcdec -f /tmp/cap.au /tmp/a2dp.sbc'
scp -q linuxbox.local:/tmp/cap.au /tmp/cap.au
build/venv/bin/python scripts/bt/audiotest.py analyze build/audiotest/bt-test.aiff /tmp/cap.au
