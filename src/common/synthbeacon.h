/* os9lives -- building a synthetic beacon frame for emulator testing
 *
 * Like synthframe.h builds ARP requests for the data path test, this builds
 * 802.11 beacon frames for the management path test. A synthetic beacon
 * staged in the management queue exercises:
 *
 *   - Management frame routing in the bottom half
 *   - The management handoff queue
 *   - MgmtFrameHandler dispatch
 *   - BcmMgmtParseBss beacon parsing
 *   - BcmMlmeOnBeacon BSS list accumulation
 *
 * The beacon is a minimal but valid 802.11 beacon frame: MAC header,
 * timestamp, beacon interval, capability, and SSID + DS Parameter Set IEs.
 *
 * No OS dependency.
 */

#ifndef OS9LIVES_SYNTHBEACON_H
#define OS9LIVES_SYNTHBEACON_H

#include <stdint.h>

/* Maximum beacon frame size for the builder. */
#define kSynthBeaconMaxLen 128

/* Build a synthetic beacon frame.
 *
 * `bssid` is the imaginary AP's MAC address (6 bytes).
 * `ssid` / `ssidLen` is the network name.
 * `channel` is the 2.4 GHz channel (1-14).
 *
 * Returns the frame length, or 0 if the buffer is too small. */
uint32_t SynthBuildBeacon(uint8_t *out, uint32_t outCap,
                          const uint8_t *bssid,
                          const uint8_t *ssid, uint8_t ssidLen,
                          uint8_t channel);

#endif /* OS9LIVES_SYNTHBEACON_H */
