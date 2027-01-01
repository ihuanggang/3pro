// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../WifiProbePolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    assert(iceland_wifi_band_from_cw(1, 6) == ICELAND_WIFI_BAND_2GHZ);
    assert(iceland_wifi_band_from_cw(2, 149) == ICELAND_WIFI_BAND_5GHZ);
    assert(iceland_wifi_band_from_cw(3, 37) == ICELAND_WIFI_BAND_6GHZ);
    assert(iceland_wifi_band_from_cw(0, 11) == ICELAND_WIFI_BAND_2GHZ);
    assert(iceland_wifi_band_from_cw(0, 36) == ICELAND_WIFI_BAND_5GHZ);
    assert(iceland_wifi_band_from_cw(0, 0) == ICELAND_WIFI_BAND_UNKNOWN);
    assert(std::strcmp(iceland_wifi_band_name(ICELAND_WIFI_BAND_5GHZ), "5GHz") == 0);
    assert(std::strcmp(iceland_wifi_rssi_tier(-48), "excellent") == 0);
    assert(std::strcmp(iceland_wifi_rssi_tier(-62), "good") == 0);
    assert(std::strcmp(iceland_wifi_rssi_tier(-75), "fair") == 0);
    assert(std::strcmp(iceland_wifi_rssi_tier(-85), "weak") == 0);
    assert(std::strcmp(iceland_wifi_rssi_tier(0), "invalid") == 0);
    std::puts("PASS OPD2513 Wi-Fi Probe Policy (2.4/5/6 GHz band classification + RSSI tiers)");
    return 0;
}
