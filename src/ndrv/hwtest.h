/* os9lives -- hardware smoke test sequence
 *
 * An incremental bring-up harness that validates each layer of the driver
 * independently before the next layer runs. Compiled only when HW_SMOKE_TEST
 * is defined; never in a production build.
 *
 * The sequence is:
 *
 *   Stage 0: PCI -- can we read config space and find our BAR?
 *   Stage 1: MMIO -- can we read/write the chip's registers?
 *   Stage 2: Byte order -- does what we read match what we expect?
 *   Stage 3: Backplane -- can we enumerate cores?
 *   Stage 4: 802.11 core -- is there one, and can we reset it?
 *   Stage 5: SPROM -- can we read the MAC address?
 *   Stage 6: Firmware -- can we upload and verify microcode?
 *   Stage 7: DMA -- can we allocate, post, and reap a descriptor ring?
 *   Stage 8: Interrupts -- does the chip generate one we can catch?
 *   Stage 9: TX/RX loopback -- can we send a frame and get it back?
 *
 * Each stage logs PASS or FAIL and the reason. A FAIL at any stage stops
 * the sequence -- there is no point testing DMA if we can't read registers.
 *
 * The results are written to the driver's log ring, which the relay tool
 * reads over UDP. No other output mechanism is needed or used.
 */

#ifndef OS9LIVES_HWTEST_H
#define OS9LIVES_HWTEST_H

#ifdef HW_SMOKE_TEST

/* Run the full smoke test sequence. Returns the number of stages that passed
 * (0-10). Logs each stage's result to the driver log. */
int HwSmokeTest(void);

#else
#define HwSmokeTest() 0
#endif

#endif /* OS9LIVES_HWTEST_H */
