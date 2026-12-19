#!/bin/sh
# Send one HCI command through the host (control block raw at 88, rawSeq at
# 84); its answer goes to the log. usage: hcicmd.sh OPCODE PARAMHEX
#   e.g. hcicmd.sh 0804 2e00   (exit sniff on handle 0x02e)
cd "$(dirname "$0")/../.."
op=$1; p=$2
len=$(printf %02x $(( ${#p} / 2 )))
sh scripts/hw.sh h gpoke btCt 88 "$(echo $op | cut -c3-4)$(echo $op | cut -c1-2)$len$p" >/dev/null
s=$(sh scripts/bt/btstate.sh | awk '/^rawSeq/{print $2}')
sh scripts/hw.sh h gpoke btCt 84 "$(printf %08x $(( ${s:-0} + 1 )))" >/dev/null
sleep 1
sh scripts/bt/btlog.sh 5 | grep -a -A3 "raw command" | tail -4
