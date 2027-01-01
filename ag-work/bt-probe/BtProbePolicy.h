/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C helpers for OPD2513 Bluetooth probe (MAC normalization, CoreAudio BT transport checks). */
#ifndef ICELAND_BT_PROBE_POLICY_H
#define ICELAND_BT_PROBE_POLICY_H

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool iceland_bt_normalize_mac(const char *raw, char out[18]) {
    if (!raw || !out) return false;
    char hex[12];
    unsigned n = 0;
    for (const char *p = raw; *p; ++p) {
        if (*p == ':' || *p == '-' || *p == ' ') continue;
        if (!isxdigit((unsigned char)*p) || n >= 12u) return false;
        hex[n++] = (char)toupper((unsigned char)*p);
    }
    if (n != 12u) return false;
    for (unsigned i = 0; i < 6u; ++i) {
        out[i * 3u]     = hex[i * 2u];
        out[i * 3u + 1] = hex[i * 2u + 1u];
        out[i * 3u + 2] = (i < 5u) ? ':' : '\0';
    }
    return true;
}

static inline bool iceland_bt_is_audio_transport(uint32_t transport) {
    /* 'blue' (kAudioDeviceTransportTypeBluetooth) or 'bltn' is built-in (NOT BT); 'blea' = BluetoothLE. */
    return transport == 0x626c7565u || transport == 0x626c6561u;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_BT_PROBE_POLICY_H */
