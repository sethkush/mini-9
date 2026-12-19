# NVRAM on the Mac mini G4

## What was wrong

The mini's NVRAM lives in its boot flash chip, an AMD Am29LV008BB:

- The chip answers autoselect with 01/37, which is why the device tree calls it "amd-0137".
- It is a bottom-boot part. Sector 0 (16 KB) holds the boot code.
- Sectors 1 and 2 (8 KB each) are the two NVRAM banks, at physical 0xFFF04000 and 0xFFF06000.
- Mac OS reaches the banks at logical 0xFF004000. The address 0xFFF04000 shows the ROM image in RAM instead.

Each bank is a Core99 bank:

- It starts with a 0x5A "nvram" header carrying a header checksum, an Adler-32 over bytes 0x14 onwards, and a generation count.
- After the header come the partitions: system, common (the Open Firmware variables), APL,MacOS75 (PRAM) and APL,OSXPanic.
- Open Firmware boots from the valid bank with the higher generation.

Open Firmware gives Mac OS a "Core 99 NVRAM Plugin": the nvram node's `driver,AAPL,MacOS,PowerPC` property, with its container at `driver-ptr`. That plugin erases and programs the banks with Sharp/Intel commands (0x20/0xD0, 0x40). The AMD chip ignores those commands. So nothing Mac OS saved ever reached the chip: not Startup Disk, not PRAM (sound volume included), not `boot-device`. OS 9 also believes the mini is a Cube (PowerMac5,1).

## The fix: Mini NVRAM Fix

`make nvfix` builds `build/Mini-NVRAM-Fix.bin`, a background-only application ('appe') for the Extensions folder. Mac OS launches it at startup. It then:

1. Checks the plugin: its container, its timestamp, and the exact bytes of both flash routines.
2. Points the plugin's erase-bank routine (code +0x540) and write-bank routine (code +0x614) at an AMD version copied into the system heap. That version is Linux's sequence, from `arch/powerpc/platforms/powermac/nvram.c`, and it refuses anything but the two NVRAM banks.
3. Logs what it did to `Preferences:Mini NVRAM Fix Log`.
4. Quits.

The code is in `src/common/nvfix.c`, shared with the harness (`nvram fixcheck`, `nvram fix`). Starting up with Shift held (Extensions Off) skips it.

It was proven on 2026-12-12. With the fix in place, Mac OS wrote a new bank at each shutdown (generations 147 to 153), and the mini booted from each one.

## Harness tools

```
nvram dump [file]        both banks, raw (read only)
nvram id                 the chip's autoselect codes (changes nothing)
nvram check|write BANK   check, then write, an 8 KB bank into the OLDER bank
scripts/nvram-edit.py DUMP OUT [name=value ...] [--xpram ADDR=BYTE ...]
```

`nvram write` never touches the active bank. If a write fails, Open Firmware stays on the old bank.

Setting PRAM byte 8 to 0x18 (speaker volume 0) silences the startup chime.

## Do not

- Do not erase anything outside sectors 1 and 2. Sector 0 is the boot code, and losing it bricks the mini.
- Do not set `use-nvramrc?` or write `nvramrc` without a way back. The keyboard doesn't work at the chime, so Cmd-Opt-P-R is not available to undo a mistake.
