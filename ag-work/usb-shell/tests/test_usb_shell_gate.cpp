// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../UsbShellGate.h"
#include <cassert>
#include <cstdio>

int main() {
    assert(iceland_usb_shell_enabled_in_bootargs("iceland-usb-shell=1"));
    assert(iceland_usb_shell_enabled_in_bootargs("debug=0x144 iceland-usb-shell=1 gpu-metal=1"));
    assert(iceland_usb_shell_enabled_in_bootargs("sm8750-usb-shell=2"));
    assert(!iceland_usb_shell_enabled_in_bootargs("iceland-usb-shell=0"));
    assert(!iceland_usb_shell_enabled_in_bootargs("not-iceland-usb-shell=1"));
    assert(!iceland_usb_shell_enabled_in_bootargs("gpu-metal=1"));
    assert(!iceland_usb_shell_enabled_in_bootargs(""));
    assert(!iceland_usb_shell_enabled_in_bootargs(nullptr));
    std::puts("PASS OPD2513 USB Shell Boot-Arg Gate (exact token match + zero-cost disabled exit)");
    return 0;
}
