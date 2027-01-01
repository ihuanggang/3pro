// SPDX-License-Identifier: BSD-2-Clause-Patent
// BLE GATT protocol & session state machine for OnePlus / OPPO active stylus on OPD2513.
// Ported from onepluspad-2pro-macos userland/stylus/PenSession.h.
#pragma once
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#ifdef __cplusplus
extern "C" {
#endif

#define kIcelandPenService           "18092DBC-2A69-11EC-8D3D-0242AC130003"
#define kIcelandPenCommands          "18093046-2A69-11EC-8D3D-0242AC130003"
#define kIcelandPenDeviceInformation "180A"
#define kIcelandPenFirmwareRevision  "2A26"

typedef struct {
    uint8_t size, bytes[5];
} IcelandPenFrame;

typedef struct {
    unsigned count;
    IcelandPenFrame frame[3];
} IcelandPenFrames;

static const IcelandPenFrame kPenStart       = {5, {0x2c, 0x90, 0x01, 0x01, 0x01}}; // enable 120 Hz screen link
static const IcelandPenFrame kPenLifted      = {4, {0x2c, 0x39, 0x01, 0x01}};
static const IcelandPenFrame kPenDocked      = {4, {0x2c, 0x38, 0x01, 0x01}};
static const IcelandPenFrame kPenAskFirmware = {4, {0x2c, 0x06, 0x01, 0x05}};

typedef struct {
    bool docked, linked;
    bool rests;
    int type;            // NT36536 scan type 1..6 (0 = unknown)
    char firmware[16];
} IcelandPenSession;

static inline bool iceland_pen_is_candidate(const char *name) {
    static const char *const known[] = {
        "OnePlus Pencil", "OnePlus Stylo", "OnePlus Pad Go 2 Stylo", "OPPO Pencil", "realme Pencil"
    };
    for (unsigned i = 0; name && i < sizeof(known) / sizeof(known[0]); ++i)
        if (!strncasecmp(name, known[i], strlen(known[i]))) return true;
    return false;
}

static inline int iceland_pen_type_for_firmware(const char *v) {
    static const struct { const char *prefix; int type; } types[] = {
        {"4857", 1}, {"4D45.03", 3}, {"5357.01", 4}, {"4D45.04", 5}, {"4D45.05", 6}, {"4D45", 2},
    };
    for (unsigned i = 0; i < 4; ++i)
        if (!v || !isxdigit((unsigned char)v[i])) return 0;
    if (v[4] != '.') return 0;
    for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); ++i)
        if (!strncasecmp(v, types[i].prefix, strlen(types[i].prefix))) return types[i].type;
    return 1;
}

static inline void iceland_pen_add(IcelandPenFrames *out, IcelandPenFrame frame) {
    out->frame[out->count++] = frame;
}

static inline IcelandPenFrames iceland_pen_activate(IcelandPenSession *s) {
    IcelandPenFrames out;
    out.count = 0;
    if (!s->linked) return out;
    if (s->docked) {
        iceland_pen_add(&out, kPenDocked);
    } else {
        iceland_pen_add(&out, kPenStart);
        iceland_pen_add(&out, kPenLifted);
    }
    return out;
}

static inline void iceland_pen_linked(IcelandPenSession *s, int remembered) {
    s->linked = true;
    s->rests = false;
    s->type = remembered;
    s->firmware[0] = '\0';
}

static inline bool iceland_pen_unlink(IcelandPenSession *s) {
    const bool was = s->linked;
    s->linked = false;
    return was;
}

static inline void iceland_pen_take_firmware(IcelandPenSession *s, const char *version) {
    const int type = iceland_pen_type_for_firmware(version);
    if (!type) return;
    s->type = type;
    snprintf(s->firmware, sizeof(s->firmware), "%s", version);
}

static inline IcelandPenFrames iceland_pen_firmware_read(IcelandPenSession *s, const char *version) {
    iceland_pen_take_firmware(s, version);
    IcelandPenFrames out = iceland_pen_activate(s);
    if (!s->firmware[0]) iceland_pen_add(&out, kPenAskFirmware);
    return out;
}

static inline IcelandPenFrames iceland_pen_dock(IcelandPenSession *s, bool docked) {
    s->docked = docked;
    s->rests = false;
    return iceland_pen_activate(s);
}

static inline void iceland_pen_received(IcelandPenSession *s, const uint8_t *bytes, size_t size) {
    if (size >= kPenStart.size && !memcmp(bytes, kPenStart.bytes, kPenStart.size - 1))
        s->rests = !bytes[kPenStart.size - 1];
    if (size < 9 || memcmp(bytes, kPenAskFirmware.bytes, 4)) return;
    char version[sizeof(s->firmware)];
    snprintf(version, sizeof(version), "%02X%02X.%02X.%02X.%02X", bytes[4], bytes[5], bytes[6], bytes[7], bytes[8]);
    iceland_pen_take_firmware(s, version);
}

static inline int iceland_pen_scan_type(bool docked, int choice, int type) {
    return docked ? 0 : choice >= 0 ? choice : type;
}

static inline bool iceland_pen_in_use(const IcelandPenSession *s, int scanType) {
    return s->linked && !s->rests && scanType > 0;
}

#ifdef __cplusplus
}
#endif
