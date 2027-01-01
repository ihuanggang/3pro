// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../CoverPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>

int main() {
    assert(iceland_cover_name_matches("OnePlus Pad 3 Pro Keyboard"));
    assert(iceland_cover_name_matches("OnePlus Pad 2 Pro Keyboard"));
    assert(iceland_cover_name_matches("OPPO Pad 4 Pro Smart Keyboard"));
    assert(!iceland_cover_name_matches("Magic Keyboard"));
    assert(!iceland_cover_name_matches("OnePlus Pad 3 Pro"));
    assert(!iceland_cover_name_matches(""));
    assert(!iceland_cover_name_matches(nullptr));

    // Hardware VID/PID matching catches renamed Bluetooth covers (e54a3d16).
    assert(iceland_cover_hardware_matches(0x22d9u, 0x3869u));
    assert(!iceland_cover_hardware_matches(0x22d9u, 0x386au));
    assert(!iceland_cover_hardware_matches(0x05acu, 0x3869u));

    // MCU battery frame parsing: state==3 is charging, 2 is full, 0% non-charging == no battery.
    IcelandCoverBattery bat = {-1, false};
    const uint8_t chg87[] = {0x0e, 0x02, 87, 0x3f};
    assert(iceland_cover_parse_battery_frame(chg87, sizeof(chg87), &bat) && bat.percent == 87 && bat.charging);
    const uint8_t full100[] = {0x0e, 0x02, 100, 0x20};
    assert(iceland_cover_parse_battery_frame(full100, sizeof(full100), &bat) && bat.percent == 100 && !bat.charging);
    const uint8_t emptyChg[] = {0x0e, 0x02, 0, 0x30};
    assert(iceland_cover_parse_battery_frame(emptyChg, sizeof(emptyChg), &bat) && bat.percent == 0 && bat.charging);
    for (uint8_t st : {uint8_t(0x00), uint8_t(0x10), uint8_t(0x20)}) {
        const uint8_t noBat[] = {0x0e, 0x02, 0, st};
        assert(iceland_cover_parse_battery_frame(noBat, sizeof(noBat), &bat) && bat.percent == -1 && !bat.charging);
    }
    const uint8_t bad[] = {0x0e, 0x02, 101, 0x30};
    assert(!iceland_cover_parse_battery_frame(bad, sizeof(bad), &bat));

    // Publication policy: suppress 0% when not charging (#1132).
    assert(iceland_cover_should_publish_serial_battery(false, true, 87, true));
    assert(iceland_cover_should_publish_serial_battery(false, true, 0, true));
    assert(!iceland_cover_should_publish_serial_battery(false, true, 0, false));
    assert(iceland_cover_should_publish_serial_battery(false, true, 100, false));
    assert(!iceland_cover_should_publish_serial_battery(true, true, 87, true));
    assert(!iceland_cover_should_publish_serial_battery(false, false, 87, true));
    assert(!iceland_cover_should_publish_serial_battery(false, true, -1, false));
    assert(!iceland_cover_should_publish_serial_battery(false, true, 101, true));

    std::puts("PASS OPD2513 Cover Policy v1.2.0 (VID/PID dedup, state=3 charging, 0% batteryless suppression)");
    return 0;
}
