// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../BtProbePolicy.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main() {
    char out[18] = {};
    assert(iceland_bt_normalize_mac("aa-bb-cc-dd-ee-ff", out) && std::strcmp(out, "AA:BB:CC:DD:EE:FF") == 0);
    assert(iceland_bt_normalize_mac("01:23:45:67:89:ab", out) && std::strcmp(out, "01:23:45:67:89:AB") == 0);
    assert(iceland_bt_normalize_mac("aabbccddeeff", out) && std::strcmp(out, "AA:BB:CC:DD:EE:FF") == 0);
    assert(!iceland_bt_normalize_mac("aa:bb:cc", out));
    assert(!iceland_bt_normalize_mac("zz:bb:cc:dd:ee:ff", out));
    assert(!iceland_bt_normalize_mac(nullptr, out));

    assert(iceland_bt_is_audio_transport(0x626c7565u));  // 'blue'
    assert(iceland_bt_is_audio_transport(0x626c6561u));  // 'blea'
    assert(!iceland_bt_is_audio_transport(0x626c746eu)); // 'bltn' (built-in speakers, NOT BT)

    std::puts("PASS OPD2513 BT Probe Policy (MAC normalization + CoreAudio BT transport filter)");
    return 0;
}
