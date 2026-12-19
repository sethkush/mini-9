/* os9lives -- wifi configuration persistence; see wificfg.h */

#include <string.h>

#include "wificfg.h"

void WifiCfgInit(WifiCfg *cfg, const uint8_t *ssid, uint8_t ssidLen,
                 const uint8_t pmk[kWifiCfgPmkLen], int autoConnect) {
	if (cfg == NULL) return;

	memset(cfg, 0, sizeof(*cfg));
	cfg->magic = kWifiCfgMagic;
	cfg->version = kWifiCfgVersion;

	if (ssid != NULL && ssidLen > 0) {
		if (ssidLen > kWifiCfgSsidMax) ssidLen = kWifiCfgSsidMax;
		cfg->ssidLen = ssidLen;
		memcpy(cfg->ssid, ssid, ssidLen);
	}

	if (pmk != NULL)
		memcpy(cfg->pmk, pmk, kWifiCfgPmkLen);

	cfg->autoConnect = autoConnect ? 1 : 0;
}

int WifiCfgValid(const WifiCfg *cfg) {
	if (cfg == NULL) return 0;
	if (cfg->magic != kWifiCfgMagic) return 0;
	if (cfg->version != kWifiCfgVersion) return 0;
	if (cfg->ssidLen > kWifiCfgSsidMax) return 0;
	if (cfg->wepLen != 0 && cfg->wepLen != 5 && cfg->wepLen != 13) return 0;
	return 1;
}
