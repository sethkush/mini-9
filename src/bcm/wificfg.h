/* os9lives -- wifi configuration persistence
 *
 * Saves and loads SSID + PMK to/from a simple binary file on the boot
 * volume. The file lives alongside the driver extensions in the System
 * Folder so it survives across reboots.
 *
 * Format: 4-byte magic, 1-byte SSID length, 32-byte SSID (zero-padded),
 * 32-byte PMK, 1-byte autoconnect flag, then the WEP fields. For a WEP
 * network the key is the first wepLen (5 or 13) bytes of `pmk`; wepLen 0
 * means a WPA PMK (or nothing, for an open network).
 *
 * No dynamic allocation, no OT dependency.
 */

#ifndef OS9LIVES_WIFICFG_H
#define OS9LIVES_WIFICFG_H

#include <stdint.h>

#define kWifiCfgMagic     0x57464347   /* 'WFCG' */
#define kWifiCfgVersion   1
#define kWifiCfgSsidMax   32
#define kWifiCfgPmkLen    32
#define kWifiCfgFileName  "os9lives-wifi.cfg"

typedef struct WifiCfg {
	uint32_t magic;
	uint8_t  version;
	uint8_t  ssidLen;
	uint8_t  ssid[kWifiCfgSsidMax];
	uint8_t  pmk[kWifiCfgPmkLen];
	uint8_t  autoConnect;
	uint8_t  wepLen;             /* 0: WPA PMK; 5 or 13: a WEP key */
	uint8_t  wepShared;          /* try shared key authentication first */
	uint8_t  reserved;
} WifiCfg;

/* Initialize a config struct with the given SSID and PMK. */
void WifiCfgInit(WifiCfg *cfg, const uint8_t *ssid, uint8_t ssidLen,
                 const uint8_t pmk[kWifiCfgPmkLen], int autoConnect);

/* Validate a loaded config. Returns 1 if the magic and version are correct
 * and the fields are in range. */
int WifiCfgValid(const WifiCfg *cfg);

#endif /* OS9LIVES_WIFICFG_H */
