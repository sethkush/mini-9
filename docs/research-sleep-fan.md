# Research: sleep and fan noise on the Mac mini G4 under OS 9

Written 2026-12-12, from the web and the repo only. Nothing was run on the mini.
Labels: **[S]** has a source (URL or file), **[R]** comes from our own captures
(`docs/10-mini-hardware.md`, `images/minihw/`), **[I]** is my inference and is untested.

## 1. What happens today

- **The MacOS9Lives mini image removes Energy Saver.** The v9 build (March 2020; for the
  1.25, 1.33, 1.42 and 1.5 GHz 2005 minis) says the built-in Energy Saver "will not wake
  this system from sleep". It ships St. Clair Software's **Sleeper** instead, and display
  sleep alone does work [S: https://macintoshgarden.org/apps/mac-mini-g4-macos-92-v9 ,
  https://macintoshgarden.org/apps/mac-os-922-mac-mini-g4 , via search snippets; the site's
  certificate failed when fetched directly].
- **The MacOS9Lives "current state" summary** lists "Deep sleeps (won't wake up after
  entering sleep), so the latest ROM disabled the ability to sleep altogether", partly
  worked around with Sleeper [S: http://macos9lives.com/smforum/index.php?topic=4366.0 ,
  search snippet; the forum refuses automated fetches]. On the mini thread, a modified ROM
  let the display sleep, but the machine and USB would not sleep or come back. Letting it
  sleep "will cause it to lock up" [S: http://macos9lives.com/smforum/index.php?topic=2408.300 ,
  snippet].
- **The cause, per the most active OS 9 driver author:** "Mac OS 9's processor sleep code
  does not know the 7447, 7457 or 7447A. On those Macs, a sleep crashes (or Energy Saver
  reports missing software) before USB is ever involved; that is why the Mac Mini's OS 9
  installer removes Energy Saver." The same author is "currently working on a sleep fix for
  the G4 Mini specifically" [S: https://github.com/UnexpectedBomb/MacOS9-Sleep-Assistant ,
  README]. On a PowerBook5,3 (7447A), sleep "crashes with Apple's CPU plugin" [S: search
  snippet of http://macos9lives.com/smforum/index.php?topic=4841.0]. The Apple CPU Plugins
  file handles "power management and CPU deep sleep" and predates the 7447/7448 [S:
  http://macos9lives.com/smforum/index.php?topic=3878.0 , snippet].
- **Other unsupported G4s fail the same way** (AlBooks PowerBook6,1 and 5,1 [S: macos9lives
  topics 2739 and 3912, snippets]). The FW800 MDD (7455) sleeps once Sleep Assistant handles
  its NEC USB [S]. I found no working fix for any 7447/7447A machine.
- **Fan:** karl on TinkerDifferent: "the mini's power management under OS 9 still means
  high fan RPMs while idle". Under OS X the fan was "silent when idle". He also lists "the
  lack of a sleep mode" [S: https://tinkerdifferent.com/threads/notes-on-re-pasting-the-mac-mini-g4-cpu.1549/].
  A MacOS9Lives cooling thread says OS 9.2.2 and the boot picker drive the fan high, and
  that it stays high until Sleeper's sleep kicks in [S:
  http://www.macos9lives.com/smforum/index.php?topic=4925.0 , snippet]. A MacRumors post:
  "What we did for the Mini under OS 9 to reduce heat and fan noise was to enable NAP
  mode" [S: https://forums.macrumors.com/threads/fastest-flash-and-using-a-pencil-to-overclock.1973903/page-2 ,
  snippet]. In one 68kmla thread, a mini with an mSATA-to-IDE swap ran its fan loud
  constantly and shut down after about 10 minutes. Reseating the fan fixed it [S:
  https://68kmla.org/bb/goto/post?id=536890 , snippet]. Our mini also has an SSD on an IDE
  adapter, and its fan was loud at some point [R].

## 2. How OS 9 sleeps, and what the mini needs

- **The Power Manager 2.0 model** has a sleep queue and a *device* sleep queue. A driver
  registers with `AddDevicePowerHandler(regEntryID, handler, refCon, type)` and gets
  `kSleepRequest` (which it may refuse), then `kSleepDemand`, then `kSleepWakeup`
  [S: https://developer.apple.com/library/archive/technotes/tn/tn1190.html]. So the video
  ndrv, USB, Ethernet, ATA, and **our AirPort driver** each get a call at sleep and wake.
  Our driver does not register a power handler yet [R: no `AddDevicePowerHandler` in `src/`].
- **Our ROM** (`images/MacOSROM`) contains `NativePowerMgrLib`, `PowerMgrPlugin`, `PMULib`,
  `via-pmu-99` and a `PMgrOp` symbol [R: `strings`]. So the machine-specific sleep code is
  split between the ROM's PowerMgrPlugin, which handles the board (in our case the Cube's
  KeyLargo board), and Apple CPU Plugins, which handles the processor [I, consistent with S
  above]. Sleep Assistant credits Elliot Nunn's ROM tools for making the Power Manager code
  readable [S], so the parts can be extracted and disassembled.
- **The sleep sequence** [S: OS X `images/refs/darwin/AppleMacRISC2PE-187.0.5/MacRISC2CPU.cpp`
  and AppleKeyLargo `turnOffIntrepidIO()`; Linux `via-pmu.c` `powerbook_sleep_Core99`,
  `feature.c` `core99_sleep`/`intrepid_shutdown`/`core99_wake_up`, `sleep.S`]:
  1. Turn CPU nap off (OS X: otherwise the PMU resets the machine too early).
  2. Mask PMU interrupts (`0x70 0`), set the wake events (`0x8f`), send
     `0x7f 'M' 'A' 'T' 'T'`.
  3. Save the VIA, all GPIOs, FCR0-FCR5 and DBDMA. Clear the SCC, I2S and EIDE0 cells and
     clocks in FCR0/FCR1 and the 49/45/18 MHz, timer and VIA clocks in FCR3.
  4. UniNorth: stop the FireWire clock, write HWINIT=sleeping and POWER_MGT=sleep.
  5. Save the BATs and SPRs, put the wake vector at **physical 0x80/0x84** (Open Firmware
     jumps there on Core99), flush and turn off the caches (on the 745x, with the
     cache-inhibited ROM load), then set HID0[SLEEP] and MSR[POW].

  The wake runs the same steps in reverse and ends with PMU `0xdf 2` (system ready).
- **Why Linux won't sleep the mini** [S: `feature.c`, `drivers/video/fbdev/aty/radeon_pm.c` `radeonfb_pm_init`]:
  - PowerMac10,1 and 10,2 are marked `PMAC_MB_MAY_SLEEP`. That becomes `CAN_SLEEP` only
    when the video driver calls `PMAC_FTR_DEVICE_CAN_WAKE`.
  - radeonfb makes that call only for `ATY,JasperParent`, `ATY,SnowyParent` and
    `ATY,ViaParent`, the chips it knows how to bring back after power loss. The mini's GPU
    is `ATY,RockHopper2` [R], so it never qualifies.
  - The `force_sleep` option sets D2 only *after* that call, so it does not unlock sleep
    [I, from the code order in `radeon_pm.c`].

  So Linux lacked a known way to bring the Radeon 9200 back; nothing points at the PMU
  [I].
- **What a fix must cover beyond the Cube's code** [I]: the 7447A (8 BAT pairs, no L3,
  MSSCR0, the L2 prefetch flush); Intrepid (UniNorth 0xd2, FCR5); the RV280 on the
  DVI/CRTC2 path; the NEC USB. The amp GPIOs (0x6F, 0x70) need nothing:
  MiniSoundEnabler re-asserts them every 250 ms [S: `../MiniSoundEnabler/README`]. The
  saved state to put back is in `docs/10-mini-hardware.md` [R].

## 3. Fan

- **Hardware** [R; corroborated by S: https://github.com/747500/macmini-g4-thermal]:
  - There is no fan-controller chip. `/via-pmu/pmu-pwm-fans/fan` is a `micro-pwm-fan`
    (control-id 0, `hwctrl-params-version` 2), driven by PMU PWM.
  - The sensor is a **MAX6642** on the PMU's own I2C bus: `pmu-i2c`, `reg` 0x190, which is
    bus 1 at 8-bit address 0x90 (0x48 in 7-bit).
  - Its registers: 0x00 local temperature, 0x01 remote (CPU die), 0x02 status, 0x05/0x07
    high limits, 0xFE manufacturer ID (0x4D).
  - `/sep` ties sensor and fan together for OS X's platform plugin.
- **No Linux driver controls this fan.** `therm_adt746x`, windfarm and `therm_windtunnel`
  are for other machines [S: `images/refs/linux/drivers/macintosh/`]. Under OS X, the
  macmini-g4-thermal author saw temperatures go up and then come down with a lag under
  load, and read that as the PMU speeding the fan up and later slowing it down [S]. Under
  Linux, with no driver at all, our fan was quiet at 42/38 °C [R]. So the PMU most likely
  runs its own fan loop from the MAX6642 [I]. If so, **loud under OS 9 means hot under OS 9**,
  most plausibly because the CPU never naps at idle: the CPU plugin doesn't know the
  7447A, and Energy Saver is gone [I, consistent with the TinkerDifferent and MacRumors
  posts].
- **The PMU fan-set command is not published.** It lives in OS X's IOPlatformPluginFamily
  and ApplePMU, which are binary only [R]. The macmini-g4-thermal author warns that
  "sending it unknown commands is a good way to reboot or hang the machine" [S].
- **Can OS 9 reach the PMU?** UnexpectedBomb says no: `pmu-i2c` is not memory-mapped,
  "OS 9 provides no way to send raw PMU commands on New-World machines", and `PMgrOp` is
  Old-World only [S: https://github.com/UnexpectedBomb/MacOS9-G4-CPU-Temp/blob/main/TECHNICAL.md].
  But our ROM does contain `PMgrOp` and `PMULib` strings [R], so this is **unverified
  either way**. The harmless test is PMU `0xEA` (get version), which should answer 55.
  Open Firmware can read the sensor (`.temp` on `temp-monitor`) [S: same TECHNICAL.md].
- **Recipe, once raw PMU access works** [S: `images/refs/linux/arch/powerpc/platforms/powermac/low_i2c.c`
  `pmu_i2c_xfer`]:
  1. Send 0x9a with the header `{bus=1, mode=1 (STDSUB), bus2=0, address=0x90,
     sub_addr=0x01, comb_addr=0x91, count=1}`. Retry until the reply is 0 (OK).
  2. Every 15 ms, send `0x9a 0x00` (bus = status). When the reply is 1 (DATAREAD), the
     next byte is the CPU die temperature in °C.

  Setting the fan speed waits on finding the command (fan plan, step 4).

## 4. Plan, lowest risk first

**(a) Fan**

1. **Measure; nothing is written.** Warm-restart from OS 9 at idle into a Linux netboot and
   read the MAX6642 at once (`regdump.py`), then compare with a cold Linux boot. This
   confirms or kills the "OS 9 runs hot" theory. Nobody needs to be present.
2. **Hardware check** (needs someone there): is the fan seated, and blowing out the back?
   [S: 68kmla anecdote].
3. **Harness probe of `PMgrOp` with `0xEA` only.** If the call does not exist, it fails
   cleanly [I]. Then read the MAX6642 through 0x9a, read-only. Low risk. This gives a
   temperature readout under OS 9 (a Control Strip module later).
4. **Find the fan command offline.** Disassemble Tiger's `ApplePMU.kext` and the
   IOPlatformPluginFamily PowerMac10_1 profile. No hardware is touched.
5. **Make the CPU nap at idle, or enable HID0[DPM].** This is the most likely real fix.
   It needs supervisor access to HID0 from OS 9, either from an idle hook or by patching
   the CPU plugin for the 7447A. Medium risk: the worst case is a hang, and a power cut
   recovers that (PMU server mode is on [R]).
6. Only after 4: an OS 9 fan loop that sends the PMU the PWM command. Keep the PMU's own
   behaviour as the fallback, and never send an unidentified command.

**(b) Sleep**

1. **Now:** display sleep only (Sleeper or the Energy Saver display setting) [S]. No risk.
2. **Offline:**
   - Extract the PowerMgrPlugin, NativePowerMgr and Apple CPU Plugins from our ROM and
     System Folder.
   - Find the PVR table and the processor save/restore code, and the KeyLargo save list.
   - Diff against Linux `core99_sleep`/`intrepid_shutdown` and `sleep.S`.
   - Get in touch with UnexpectedBomb, who is working on this exact fix [S], to avoid
     duplicating the work.
3. **Driver readiness, with no sleep yet:** add `AddDevicePowerHandler` to our AirPort
   driver (power the card down on sleep, re-init on wake). Check that the Radeon ndrv,
   NEC USB (as Sleep Assistant does), GMAC and ATA all accept `kSleepRequest`.
4. **Fake sleep on hardware:** the queues run and the devices power down and up, but the
   CPU stays on (as Linux's `__fake_sleep` does). Probably safe; a hang means a power cut.
   This mainly tests whether the **Radeon ndrv brings the screen back**, which is the
   biggest unknown, and the reason Linux never enabled mini sleep.
5. **Real sleep** with the patched CPU plugin and Intrepid board code. **Needs someone
   present:** a key or the power button to wake it. Watch for a black screen, and if it
   won't wake, pull the power. Before this, check whether GMAC wake-on-LAN or a PMU wake
   alarm could wake it from linuxbox [I; Linux keeps the GMAC clock on for WOL]. That would
   make later runs unattended.
6. Keep MacsBug's automatic log on for steps 4 and 5 (docs/08).

Caveat: MacRumors, macos9lives.com and 68kmla refused automated fetches, so claims from
them come from search snippets; check them in a browser.

## 5. Findings, 2026-12-15 (Energy Saver route)

- **Energy Saver 3.0.5** (from the mini's own OS 9 CD, `:System Folder:Control Panels:`)
  installs and runs on the mini: no "missing software" message. Its `cpuD` resource lists
  machine ID 406 (0x196), which is what the mini reports (Gestalt `mach`). Installed with
  system sleep set to Never. Power Manager 2.54 (`pwrv`).
- **The mini's ROM is not `images/MacOSROM`.** The mini boots a newer MacOS9Lives build
  (data fork 2,908,422 bytes, md5 835331aa49c33a6e58fc02ba9348fdc7), fetched to
  `images/minirom/`. Unpack with `tbxi dump` (pip `tbxi`).
- **Its NanoKernel (v2.28) is patched for the 7447A in three places** against the older ROM:
  - processor table entry 8**3 (PVR 0x8003): idle byte 0x03 -> 0x23 (nap at idle) and
    ProcessorFlags 0 -> 0x1f (hasL2CR, hasPLRUL1, hasTAU, hasVMX, hasMSSregs). With
    hasMSSregs set, the cache flush before sleep (kernel 0xab18) takes the 745x path:
    `dssall`, MSSCR0 L1 hardware flush, then L2CR[L2HWF].
  - kernel call table entry 46 (`MPCpuPlugin`, table at 0xacb8, entry at 0xad70) now points
    at code appended at 0x19b68. That code returns -13013 for **CPU plugin selector 12 on
    PVR 0x8003**, and otherwise jumps to the original handler (0xbdfc). This is the
    "the latest ROM disabled sleep altogether" patch.
- **Correction (later the same day): the block is not what stops sleep.** See section 6.
- *(Superseded)* **So sleep goes through the CPU plugin** (registered with `MPRegisterCpuPlugin`; source
  in elliotnunn/powermac-rom `NanoKernel/NKMPCalls.s`). None is registered on the mini:
  the Apple CPU Plugins extension is absent there and on the mini CD. Next: get Apple CPU
  Plugins (a standard 9.2.2 install), disassemble its selector 12 for the 7447A case, then
  either fix the plugin or write one, and remove the ROM's block.
- **The AirPort driver is ready**: device power handler installed (`h stats`), sleep/wake
  tested by `h power sleep|wake`.

## 6. What the 7447A block really guards (2026-12-15)

- The mini *does* have Apple CPU Plugins 4.0.1 (`Extensions:Multiprocessing`), Core99Plugin.
  Its plugin descriptor (data 0x56c) lists 18 selectors, with the TOC starting at data 0x570.
  **Selector 12 (code 0x980) is a power-control dispatcher keyed by r4** (15 sub-commands,
  jump table at TOC+0x258). **Sleep is selector 13 (0x1188)**, which the ROM does not block.
- NativePowerMgrLib (ROM) calls selector 12 only with sub-command 7 (twice) and 4 (once).
  - **Sub 4** (0x60c8) writes ICTC (instruction-cache throttling), which is harmless.
  - **Sub 7** (0x6370) reads the CPU temperature through the Thermal Assist Unit. It writes
    THRM1 and then loops on `mfspr THRM1` until TIV is set, **with no timeout**. The 7447A
    has no TAU, so the loop never ends.
- MacOS9Lives' patch (call 46 -> 0x19b68) returns -13013 for all selector 12 calls on PVR
  0x8003. Removing it (the table entry back to 0xbd44) **hangs startup at a full progress
  bar on the mini.** Tried 2026-12-15, and the mini was left unbootable until the ROM file
  is restored. Recovery needs Option at power-on or disk access.
- Narrow ROM (a local dump, md5 5cc26cdd5ee6bbcd53c8f561a1de5a0d): the stub at
  0x19b68 refuses only selector 12 *sub-command 7* on 0x8003. Its compressed image is 12
  bytes longer, so the Classic BAL libraries in the tail move +0x10 and their two `cfrg`
  offsets in the resource fork (0x36994, 0x369d0) are updated.
- **QEMU cannot test this.** The original, narrow and freezing ROMs all boot to the Finder on
  QEMU's default G4, and the `7457a_v1.0` model can't boot even the original ROM. Test on the
  real mini only, with the user present and a recovery path confirmed.
- Real sleep (Special > Sleep) on the original ROM is still untested.

## 7. A tested fix: the CPU plugin, not the ROM (2026-12-15)

- **Freescale MPC7447ACE Rev. 9, erratum 2:** "The TAU is not implemented on the MPC7447A."
  THRM1-3 exist only on the 7451, 7445 and 7455. L3CR *does* exist on the 7447A (erratum 22
  lists it in the MSS_NRM scan chain) and reads 0. So the plugin's L3 flush and enable loops,
  which are gated on L3CR[L3E] and L3CR[5], are skipped.
- Plugin feature bits in globals+0xb90, for the 7455 path that the mini takes (cput 0x111):
  - 0x1 = L2CR
  - 0x2 = L3CR, HID1, ICTRL, LDSTCR, LDSTDB save/restore
  - 0x4 = TAU (sub-command 7, THRM1-3 save/restore) and ICTC
  - 0x40 = MSSCR0/MSSSR0
- `scripts/patch-cpu-plugin.py` clears 0x4 where the 7455 path sets it (code 0x700c, 0x7028).
  With that, nothing touches THRM, sleep and wake included.
- **Emulator that reproduces the mini:** QEMU 11.1.4 with `scripts/qemu/o9-no-tau.patch`.
  Run it with `O9_NO_TAU=1` and `-cpu 7455_v2.1` (the PVR the mini's boot script fakes).
  - Original mini ROM + stock plugin: **hangs** at startup in the THRM1 loop (NIP in
    `mfspr THRM1 / andis. 0x4000 / beq`). Stock QEMU does not hang, because its THRM sets TIV.
  - Original mini ROM + patched plugin: **boots to the Finder.**
- Packaged for the mini as `build/AppleCPUPlugins-mini.bin` (Apple code, git-ignored).
- Not yet installed on the mini. It should go on only with the user present, and only after
  the original ROM is back. It doesn't need the ROM guard removed, so the ROM stays original.

## 8. Driver wake after a *real* sleep (2026-12-15)

`h power sleep|wake` only stops the crystal. Register contents survive that, so the test
could not show what a real sleep adds if the slot loses power. Fixed in WakeCard ahead of
the first real test:
- the cached BAR0 window is invalidated (the chip resets its window register);
- `SetUpChip()` is redone: fast clock, the PCI bridge's DMA translation, interrupt routing.
  These were set only in the Chip stage, so a powered-off card would have come back unable
  to DMA or interrupt, with no error;
- bring-up gets three tries, 250 ms apart, for a card still powering up.

test/test_bringup.c "a card with no power" shows bring-up on an all-ones card gives up after
11 reads, so the wake can't hang the Mac.

Still open: if all three tries fail, WiFi stays off until a restart. "Turn AirPort On" does
not retry, because the card still counts as started.
