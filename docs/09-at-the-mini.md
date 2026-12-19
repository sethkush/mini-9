# Checklist: what only you can do

Everything else goes over the cable. This list is what needs hands, in the
order that wastes the least time. About 15 minutes, most of it the OS 9 install.

## The Linux box

Nothing to do. `linuxbox.local` already has sshd, DHCP on the mini's port
(`enp4s0f0`, 192.168.50.x) and `harnessctl`. `scripts/hw.sh setup` re-checks it
and prints exact commands for anything that has gone missing.

## The mini (about 15 minutes, once)

1. Burn the restore CD image with the harness added. It is the community Mac mini OS 9 restore CD with the
   harness already in the system it restores (`scripts/make-mini-cd.sh`).
2. Install the way its Read Me says: boot from the CD (hold C), Drive Setup to
   initialise, Apple Software Restore with "Erase before restoring", then
   Startup Disk to pick the restored disk, and restart.
3. **Sleeper** control panel (this CD's Energy Saver): never sleep.
4. Plug the mini into the Linux box's port and tell me it is at the desktop.

That's all. The restored system is already set to Ethernet and DHCP, and the
harness starts by itself from Startup Items. Leave "Check disk if computer was
shut down improperly" (General Controls) on: it makes each recovery about two
minutes slower, but checks the disk after every hard reset.

Tested in QEMU: the CD boots, ASR accepts the image and reports "successfully
restored", and the restored disk has the harness in Startup Items, intact.
Not tested: booting the restored disk, because QEMU stalls on it before
Mac OS loads, too early for anything in Startup Items to be involved.

If the modified CD gives any trouble, use the original and fetch the harness
instead: Internet Explorer on the mini, `http://192.168.50.1:8009/os9lives-harness.hqx`
(the Linux box serves it on the mini's cable only; `scripts/hw.sh serve`
restarts it). StuffIt Expander unpacks it; double-click it. A copy that
arrives by USB will not launch: it loses its resource fork.

## During sessions

I'll only ask for one thing: **press the power button** when the mini hangs or
crashes and doesn't come back. (Press and hold for five seconds if it is still
on, then press again.) I'll say when. Nothing else should need you. The next
boot is safe, and the saved log tells me where it stopped.

If the mini does not come back after a power cycle, something new is wrong at
boot. Hold Shift while it starts (extensions off), then drag `BCM43xx.ndrv`,
`BCM43xxOT` and `BCM43xxScanner` out of the Extensions folder and restart.
This should not happen: since this version, the driver does nothing at load but
log.
