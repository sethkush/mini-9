#!/bin/sh
# Collect everything Linux knows about the machine it runs on, for writing
# Mac OS 9 drivers: the Open Firmware device tree, PCI/USB/HID descriptors,
# kernel log, driver state, sound, display, storage, power, thermal, wifi.
# Run as any user; run again as root for SPROM, full PCI config space, I2C,
# NVRAM, and memory maps. Writes a tar to stdout.
#
#   ssh mini sh -s < collect-hw.sh > hw.tar
set +e
O=$(mktemp -d); cd "$O" || exit 1
me=$(id -un)
r() { f=$1; shift; { echo "### $*"; "$@"; echo "### exit $?"; } > "$f.txt" 2>&1; }
cp_r() { [ -e "$1" ] && mkdir -p "$(dirname "./$2")" && cp -rL "$1" "./$2" 2>/dev/null; }

r id id
r uname uname -a
r dmesg dmesg
r lsmod lsmod
r cmdline cat /proc/cmdline
for f in cpuinfo meminfo iomem ioports interrupts devices modules version zoneinfo vmstat buddyinfo; do
	r proc-$f cat /proc/$f
done
r proc-pmu sh -c 'for f in /proc/pmu/*; do echo "== $f"; cat "$f"; done'
r proc-bus-pci sh -c 'cat /proc/bus/pci/devices'
r proc-input cat /proc/bus/input/devices
r proc-asound sh -c 'find /proc/asound -type f | while read f; do echo "== $f"; cat "$f"; done'

# Open Firmware device tree: every property of every node, raw.
tar cf devicetree.tar -C /sys/firmware/devicetree/base . 2>/dev/null
# And as text, which is easier to search.
r devicetree-text sh -c 'cd /sys/firmware/devicetree/base && find . -type f | sort | while read f; do
	printf "%s = " "$f"; if tr -d "\000" < "$f" | grep -q "^[[:print:][:space:]]*$" && [ -s "$f" ]; then tr "\000" "|" < "$f"; echo; else od -An -tx1 -v "$f" | tr -s " \n" " "; echo; fi; done'

# PCI: everything lspci can say, plus raw config space (all 4 KB as root).
r lspci-tree lspci -tvnn
r lspci lspci -vvvnnk
r lspci-config lspci -xxxx
r pci-sysfs sh -c 'for d in /sys/bus/pci/devices/*; do echo "== $d"; for f in vendor device subsystem_vendor subsystem_device class revision irq resource local_cpulist enable driver_override numa_node; do [ -r $d/$f ] && echo "$f: $(cat $d/$f)"; done; readlink $d/driver; done'
mkdir -p pciconfig; for d in /sys/bus/pci/devices/*; do cat "$d/config" > "pciconfig/$(basename $d)" 2>/dev/null; done

# USB and HID: descriptors, report descriptors, which driver bound.
r lsusb lsusb
r lsusb-tree lsusb -tv
r lsusb-v lsusb -v
r usb-sysfs sh -c 'for d in /sys/bus/usb/devices/*; do echo "== $d"; for f in idVendor idProduct manufacturer product speed bMaxPower bNumInterfaces bInterfaceClass bInterfaceSubClass bInterfaceProtocol version; do [ -r $d/$f ] && echo "$f: $(cat $d/$f)"; done; readlink $d/driver; done'
mkdir -p hid; for d in /sys/bus/hid/devices/*; do n=$(basename $d); cat $d/report_descriptor > hid/$n.rdesc 2>/dev/null; cat $d/uevent > hid/$n.uevent 2>/dev/null; done
mkdir -p usbdesc; for d in /sys/bus/usb/devices/*; do [ -r $d/descriptors ] && cat $d/descriptors > usbdesc/$(basename $d).bin; done

# Everything the kernel exposes per device.
r sysfs-uevents sh -c 'find /sys/devices -name uevent | sort | while read f; do echo "== $f"; cat "$f"; done'
r sysfs-drivers sh -c 'for b in /sys/bus/*; do echo "== $b"; ls $b/drivers 2>/dev/null; done'
r sysfs-tree sh -c 'find /sys/devices -maxdepth 6 | sort'

# Wifi: the backplane, the b43 core, SPROM (root), the wireless stack.
r ssb sh -c 'for d in /sys/bus/ssb/devices/*; do echo "== $d"; for f in $d/*; do [ -f $f ] && [ -r $f ] && echo "$(basename $f): $(head -c 400 $f)"; done; done'
r sprom sh -c 'for f in $(find /sys/devices -name ssb_sprom -o -name sprom 2>/dev/null); do echo "== $f"; cat $f; done'
r iw-list iw list
r iw-dev iw dev
r iw-reg iw reg get
r rfkill sh -c 'cat /sys/class/rfkill/*/name /sys/class/rfkill/*/state /sys/class/rfkill/*/type 2>&1'
r net sh -c 'ip -d -s link; ip addr; ip route'
r b43-debugfs sh -c 'find /sys/kernel/debug/b43* -type f 2>/dev/null | while read f; do echo "== $f"; head -c 4000 "$f"; done'

# Display: connectors, modes, EDID of the attached screen, framebuffer.
r drm sh -c 'for c in /sys/class/drm/*; do echo "== $c"; for f in status enabled modes dpms; do [ -r $c/$f ] && echo "$f: $(cat $c/$f | tr "\n" " ")"; done; done'
mkdir -p edid; for c in /sys/class/drm/*; do [ -s $c/edid ] && cat $c/edid > edid/$(basename $c).bin; done
r fb sh -c 'for f in /sys/class/graphics/fb*/*; do [ -f $f ] && [ -r $f ] && echo "$f: $(head -c 300 $f | tr "\n" " ")"; done; cat /proc/fb'

# Sound: ALSA cards, controls, codec, the AOA layout.
r sound-sysfs sh -c 'find /sys/class/sound -maxdepth 1; for f in /sys/class/sound/*/device/*; do [ -f $f ] && [ -r $f ] && echo "$f: $(head -c 200 $f | tr "\n" " ")"; done'
command -v amixer >/dev/null && r amixer amixer contents
command -v aplay >/dev/null && r aplay-l aplay -l

# Storage, FireWire, power, thermal, clocks.
r block sh -c 'for d in /sys/block/*; do echo "== $d"; cat $d/size $d/device/model $d/device/vendor $d/device/rev 2>/dev/null; done; cat /proc/partitions'
command -v hdparm >/dev/null && r hdparm sh -c 'for d in /dev/sd? /dev/hd?; do [ -e $d ] && hdparm -I $d; done'
r firewire sh -c 'for d in /sys/bus/firewire/devices/*; do echo "== $d"; for f in $d/*; do [ -f $f ] && [ -r $f ] && echo "$(basename $f): $(head -c 200 $f | tr "\n" " ")"; done; done'
r hwmon sh -c 'for h in /sys/class/hwmon/*; do echo "== $h $(cat $h/name 2>/dev/null)"; for f in $h/*; do [ -f $f ] && [ -r $f ] && echo "$(basename $f): $(cat $f 2>/dev/null)"; done; done'
r thermal sh -c 'find /sys/devices -path "*therm*" -o -path "*fan*" -o -path "*adt746*" -o -path "*windfarm*" 2>/dev/null | head -200'
r i2c sh -c 'for b in /sys/bus/i2c/devices/*; do echo "== $b $(cat $b/name 2>/dev/null)"; cat $b/modalias 2>/dev/null; readlink $b/driver; ls $b; done'
command -v i2cdetect >/dev/null && r i2cdetect sh -c 'for b in $(i2cdetect -l | cut -f1); do echo "== $b"; i2cdetect -y -r ${b#i2c-}; done'
r cpufreq sh -c 'for f in /sys/devices/system/cpu/cpu0/cpufreq/*; do [ -r $f ] && echo "$(basename $f): $(cat $f)"; done'
r clocksource sh -c 'cat /sys/devices/system/clocksource/*/available_clocksource /sys/devices/system/clocksource/*/current_clocksource'
r rtc sh -c 'for f in /sys/class/rtc/rtc0/*; do [ -f $f ] && [ -r $f ] && echo "$(basename $f): $(cat $f)"; done'
r powermac-sysfs sh -c 'find /sys -iname "*pmu*" -o -iname "*macio*" -o -iname "*smu*" -o -iname "*via*" 2>/dev/null | head -100'
r macio sh -c 'for d in /sys/bus/macio/devices/*; do echo "== $d"; for f in $d/*; do [ -f $f ] && [ -r $f ] && echo "$(basename $f): $(head -c 300 $f | tr "\000\n" "| ")"; done; readlink $d/driver; done'

# Open Firmware NVRAM: boot settings, and Mac OS's own partitions (root).
command -v nvram >/dev/null && r nvram-print nvram --print-config && r nvram-partitions nvram --partitions
[ -r /dev/nvram ] && cat /dev/nvram > nvram.bin

# Root only: physical memory map of PCI resources, kernel symbols for MMIO.
[ "$me" = root ] && r iomem-root cat /proc/iomem

tar cf - .
cd /; rm -rf "$O"
