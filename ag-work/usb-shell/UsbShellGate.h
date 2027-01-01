/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure boot-arg gate helper for OPD2513 emergency USB rescue shell. */
#ifndef ICELAND_USB_SHELL_GATE_H
#define ICELAND_USB_SHELL_GATE_H

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool iceland_usb_shell_enabled_in_bootargs(const char *args) {
    if (!args || !*args) return false;
    static const char *const kKeys[] = { "iceland-usb-shell=", "sm8750-usb-shell=" };
    for (unsigned k = 0; k < sizeof(kKeys) / sizeof(kKeys[0]); ++k) {
        const size_t klen = strlen(kKeys[k]);
        for (const char *p = args; (p = strstr(p, kKeys[k])) != NULL; p += klen) {
            if (p != args && p[-1] != ' ' && p[-1] != '\t') continue;
            char *end = NULL;
            const unsigned long v = strtoul(p + klen, &end, 0);
            if (end != p + klen && v != 0ul) return true;
        }
    }
    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_USB_SHELL_GATE_H */
