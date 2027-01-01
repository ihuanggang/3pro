/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C channel/band & signal-quality helpers for OPD2513 WCN7860 Wi-Fi 2.4/5/6 GHz probe. */
#ifndef ICELAND_WIFI_PROBE_POLICY_H
#define ICELAND_WIFI_PROBE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum iceland_wifi_band {
    ICELAND_WIFI_BAND_UNKNOWN = 0,
    ICELAND_WIFI_BAND_2GHZ    = 1,
    ICELAND_WIFI_BAND_5GHZ    = 2,
    ICELAND_WIFI_BAND_6GHZ    = 3,
};

static inline enum iceland_wifi_band iceland_wifi_band_from_cw(int cw_band, int channel) {
    if (cw_band == 1) return ICELAND_WIFI_BAND_2GHZ;
    if (cw_band == 2) return ICELAND_WIFI_BAND_5GHZ;
    if (cw_band == 3) return ICELAND_WIFI_BAND_6GHZ;
    if (channel >= 1 && channel <= 14) return ICELAND_WIFI_BAND_2GHZ;
    if (channel >= 32 && channel <= 177) return ICELAND_WIFI_BAND_5GHZ;
    return ICELAND_WIFI_BAND_UNKNOWN;
}

static inline const char *iceland_wifi_band_name(enum iceland_wifi_band b) {
    switch (b) {
        case ICELAND_WIFI_BAND_2GHZ: return "2.4GHz";
        case ICELAND_WIFI_BAND_5GHZ: return "5GHz";
        case ICELAND_WIFI_BAND_6GHZ: return "6GHz";
        default: return "unknown";
    }
}

static inline const char *iceland_wifi_rssi_tier(int rssi_dbm) {
    if (rssi_dbm == 0 || rssi_dbm < -120 || rssi_dbm > -10) return "invalid";
    if (rssi_dbm >= -55) return "excellent";
    if (rssi_dbm >= -67) return "good";
    if (rssi_dbm >= -78) return "fair";
    return "weak";
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_WIFI_PROBE_POLICY_H */
