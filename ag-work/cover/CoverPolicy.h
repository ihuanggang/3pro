/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure cover-name, hardware VID/PID, charge-state, & battery-publication policy for OPD2513 Smart Keyboard Cover. */
/* Incorporates onepluspad-2pro-macos v1.2.0 commit e54a3d16 (charging state=3, suppress 0% non-charging, VID/PID dedup). */
#ifndef ICELAND_COVER_POLICY_H
#define ICELAND_COVER_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ICELAND_COVER_VENDOR_ID 0x22d9u
#define ICELAND_COVER_PRODUCT_ID_2PRO 0x3869u

typedef struct {
    int percent;    /* -1 if unknown / no battery */
    bool charging;  /* true iff MCU report charge state == 3 */
} IcelandCoverBattery;

static inline bool iceland_cover_name_matches(const char *name) {
    if (!name || !*name) return false;
    const size_t n = strlen(name);
    const char *suffix = "Keyboard";
    const size_t sn = strlen(suffix);
    if (n < sn) return false;
    if (strcmp(name + (n - sn), suffix) != 0) return false;
    return strstr(name, " Pad ") != NULL;
}

/* Match cover hardware IDs so renaming the Bluetooth keyboard does not duplicate the accessory battery widget. */
static inline bool iceland_cover_hardware_matches(uint32_t vendor_id, uint32_t product_id) {
    return vendor_id == ICELAND_COVER_VENDOR_ID && product_id == ICELAND_COVER_PRODUCT_ID_2PRO;
}

/* Parse OnePlus/OPPO magnetic keyboard cover MCU battery frame (0x0e 0x02 <level> <flags>).
 * Bits [5:4] of flags report 3 while actively charging and 2 when full.
 * An attached cover is powered by the tablet, so 0% without charging indicates a batteryless cover (suppressed). */
static inline bool iceland_cover_parse_battery_frame(const uint8_t *d, size_t n, IcelandCoverBattery *out) {
    if (!d || !out || n < 4 || d[0] != 0x0eu || d[1] != 0x02u || d[2] > 100u) return false;
    const bool charging = ((d[3] >> 4) & 3u) == 3u;
    if (d[2] == 0u && !charging) {
        out->percent = -1;
        out->charging = false;
    } else {
        out->percent = (int)d[2];
        out->charging = charging;
    }
    return true;
}

static inline bool iceland_cover_should_publish_serial_battery(
    bool listed_over_bluetooth,
    bool has_percent,
    int percent,
    bool charging)
{
    if (listed_over_bluetooth || !has_percent) return false;
    if (percent < 0 || percent > 100) return false;
    if (percent == 0 && !charging) return false;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_COVER_POLICY_H */
