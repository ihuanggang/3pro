// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ported from yzddmr6/onepluspad-2pro-macos v1.2.0 (userland/osk/OskPolicy.h) for OnePlus Pad 3 Pro (OPD2513 / iceland).
// Incorporates all 5 v1.2.0 fixes:
//   1. 2a04516c: ignore virtual/DriverKit keyboards lacking a bus transport (e.g. Karabiner)
//   2. dccd6d54: locked-screen FINGER/ALWAYS handshake so connected keyboards never lock out touch unlock
//   3. 8be2e6ef: tap-in-text-field precision check (caret proximity + Accessibility hit-test)
//   4. fc905af0: non-text popup panel (e.g. saved passwords) beside a field does not steal focus
//   5. 1f36e069: sandbox-readable /System/Library/TextInput installation path
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool iceland_osk_streq(const char *a, const char *b) {
    return a && b && strcmp(a, b) == 0;
}

// USB HID Usage Tables 1.4: Generic Desktop Page (0x01), Keyboard (0x06); Keyboard Page (0x07), "a" (0x04).
#define ICELAND_OSK_HID_PAGE_GENERIC_DESKTOP 0x01u
#define ICELAND_OSK_HID_USAGE_GD_MOUSE 0x02u
#define ICELAND_OSK_HID_USAGE_GD_KEYBOARD 0x06u
#define ICELAND_OSK_HID_PAGE_KEYBOARD 0x07u
#define ICELAND_OSK_HID_PAGE_LED 0x08u
#define ICELAND_OSK_HID_USAGE_A 0x04u

// Whether a report descriptor (HID 1.11, 6.2.2) is that of a keyboard one types on: it has an input for the letter "a".
// Rejects pen shortcut keyboards and multi-key mice (e.g. Logitech M585) that lack keyboard LEDs.
static inline bool iceland_osk_types_letters(const uint8_t *d, size_t length) {
    uint32_t page = 0, first = 0, usage = 0;
    bool letter = false, letters = false, lights = false, mouse = false;
    for (size_t i = 0; i < length;) {
        const uint8_t item = d[i++];
        const size_t size = (item & 3u) == 3u ? 4u : item & 3u;
        if (size > length - i) return false;
        uint32_t value = 0;
        for (size_t k = 0; k < size; ++k) value |= (uint32_t)d[i + k] << 8 * k;
        i += size;
        switch (item & 0xfcu) {
            case 0x04: page = value; continue;
            case 0x08: usage = value; letter |= value == ICELAND_OSK_HID_USAGE_A; continue;
            case 0x18: first = value; continue;
            case 0x28: letter |= first <= ICELAND_OSK_HID_USAGE_A && value >= ICELAND_OSK_HID_USAGE_A; continue;
            case 0x80: letters |= letter && page == ICELAND_OSK_HID_PAGE_KEYBOARD; break;
            case 0x90: lights |= page == ICELAND_OSK_HID_PAGE_LED; break;
            case 0xa0: mouse |= page == ICELAND_OSK_HID_PAGE_GENERIC_DESKTOP && usage == ICELAND_OSK_HID_USAGE_GD_MOUSE; break;
            case 0xb0: case 0xc0: break;
            default: continue;
        }
        letter = false;
        first = usage = 0;
    }
    return letters && (lights || !mouse);
}

// Classify an IOHIDDevice as an external physical keyboard.
// A real keyboard has the transport of its bus, its own or its parent's. A program's is "Virtual" (IOHIDUserDevice)
// or has none (a DriverKit one below IOUserResources, such as Karabiner's).
static inline bool iceland_osk_is_external_keyboard(bool builtIn,
                                                    uint32_t vendorId,
                                                    uint32_t productId,
                                                    const char *transport,
                                                    uint32_t primaryUsagePage,
                                                    uint32_t primaryUsage,
                                                    bool typesLetters,
                                                    bool coverServiceTracked) {
    if (builtIn || !typesLetters) return false;
    if (primaryUsagePage != ICELAND_OSK_HID_PAGE_GENERIC_DESKTOP ||
        primaryUsage != ICELAND_OSK_HID_USAGE_GD_KEYBOARD) {
        return false;
    }
    if (coverServiceTracked && vendorId == 0x22d9u && productId == 0x3869u) return false;
    return transport && *transport && !iceland_osk_streq(transport, "Virtual");
}

enum IcelandOskState { ICELAND_OSK_LEAVE, ICELAND_OSK_ON, ICELAND_OSK_OFF };

// What raises IcelandTouchKeyboard:
//   AWAY/MANUAL: icon only (unknown cover / beside physical keyboard)
//   AUTO: icon or finger tap inside a text field
//   FINGER/ALWAYS: locked screen / login window (any finger or immediately up)
enum IcelandOskMode { ICELAND_OSK_AWAY, ICELAND_OSK_MANUAL, ICELAND_OSK_AUTO, ICELAND_OSK_FINGER, ICELAND_OSK_ALWAYS };
enum { ICELAND_OSK_MODE_BITS = 7 };

static inline bool iceland_osk_locked_mode(enum IcelandOskMode mode) {
    return mode >= ICELAND_OSK_FINGER;
}

#define ICELAND_OSK_MODE_FORMAT "user.uid.%u.org.unixnu.iceland.osk.mode"
#define ICELAND_OSK_SEEN_FORMAT "user.uid.%u.org.unixnu.iceland.osk.seen"

enum IcelandOskAsked {
    ICELAND_OSK_NOTHING,
    ICELAND_OSK_DOWN,    // hide key tapped
    ICELAND_OSK_UP,      // finger touched screen
    ICELAND_OSK_SYSTEM,  // screenshot keys requested Accessibility Keyboard on locked screen
};

// loginwindow's word that the screen locks is authoritative immediately; unlock only clears word because fast user
// switching also emits unlock while the session itself remains locked.
static inline bool iceland_osk_is_locked(bool word, bool session) {
    return word || session;
}

typedef struct {
    bool switchControl;
    bool keyboard;       // cover or external keyboard (may be out of reach, only connection is known)
    bool coverUnknown;
    bool loginOrLocked;
    bool touchDevice;
    bool touchSeen;      // IcelandTouchKeyboard answered that it is in the present mode
    bool waiting;
    enum IcelandOskAsked asked;
} IcelandOskFacts;

typedef struct {
    enum IcelandOskMode touch;
    enum IcelandOskState system;
} IcelandOskTarget;

static inline enum IcelandOskAsked iceland_osk_unasked(IcelandOskFacts now) {
    return now.keyboard || now.coverUnknown ? ICELAND_OSK_DOWN : ICELAND_OSK_UP;
}

static inline enum IcelandOskAsked iceland_osk_still_asked(IcelandOskFacts now) {
    return now.loginOrLocked && now.asked != iceland_osk_unasked(now) ? now.asked : ICELAND_OSK_NOTHING;
}

static inline IcelandOskTarget iceland_osk_target(IcelandOskFacts now) {
    IcelandOskTarget target = {ICELAND_OSK_AWAY, ICELAND_OSK_LEAVE};
    if (now.switchControl) return target;
    bool works = now.touchDevice;
    if (now.loginOrLocked) {
        const enum IcelandOskAsked asked = now.asked ? now.asked : iceland_osk_unasked(now);
        if (asked == ICELAND_OSK_SYSTEM) {
            target.system = ICELAND_OSK_ON;
            return target;
        }
        target.touch = asked == ICELAND_OSK_UP ? ICELAND_OSK_ALWAYS : ICELAND_OSK_FINGER;
        works = works && now.touchSeen;
    } else {
        if (now.coverUnknown && !now.keyboard) return target;
        target.touch = now.keyboard ? ICELAND_OSK_MANUAL : ICELAND_OSK_AUTO;
        works = works || now.keyboard;
    }
    target.system = works || now.waiting ? ICELAND_OSK_OFF : ICELAND_OSK_ON;
    return target;
}

typedef struct {
    enum IcelandOskMode mode;
    bool up;
    bool text;        // focus is in a text field
    unsigned finger;  // monotonic touch sequence counter (pen counts too)
    bool watched;     // application response may still be from this finger
    bool entered;     // focus entered this text while watched
} IcelandOskRise;

static inline void iceland_osk_set_mode(IcelandOskRise *k, enum IcelandOskMode mode) {
    if (mode == k->mode) return;
    k->up = mode == ICELAND_OSK_ALWAYS;
    k->mode = mode;
    k->watched = false;
    ++k->finger;
}

static inline void iceland_osk_put(IcelandOskRise *k, bool up) {
    k->up = up;
    k->watched = false;
    ++k->finger;
}

static inline void iceland_osk_touched(IcelandOskRise *k, bool alone) {
    ++k->finger;
    k->watched = k->mode == ICELAND_OSK_AUTO && alone;
    k->entered = false;
    if (iceland_osk_locked_mode(k->mode)) k->up = true;
}

static inline void iceland_osk_unwatch(IcelandOskRise *k, unsigned finger) {
    if (finger == k->finger) k->watched = false;
}

// A non-text popup client (e.g. saved passwords popover) entering beside an active text client must not steal focus.
static inline bool iceland_osk_takes_focus(bool text, bool another) {
    return text || !another;
}

static inline void iceland_osk_focus(IcelandOskRise *k, bool text) {
    k->text = text;
    k->entered = text && k->watched;
}

static inline void iceland_osk_left(IcelandOskRise *k) {
    if (k->mode == ICELAND_OSK_AUTO && !k->text) k->up = false;
}

static inline uint64_t iceland_osk_answer(const IcelandOskRise *k, uint64_t asked, bool shows) {
    const enum IcelandOskMode mode = (enum IcelandOskMode)(asked & ICELAND_OSK_MODE_BITS);
    if (mode != k->mode || !iceland_osk_locked_mode(mode)) return 0;
    const enum IcelandOskMode is = !k->up ? ICELAND_OSK_FINGER : shows || mode == ICELAND_OSK_FINGER ? ICELAND_OSK_ALWAYS : ICELAND_OSK_AWAY;
    return (asked & ~(uint64_t)ICELAND_OSK_MODE_BITS) | is;
}

static inline enum IcelandOskAsked iceland_osk_heard(enum IcelandOskAsked before, uint64_t mode, uint64_t answer) {
    if (((mode ^ answer) & ~(uint64_t)ICELAND_OSK_MODE_BITS) || mode == answer) return before;
    const enum IcelandOskMode is = (enum IcelandOskMode)(answer & ICELAND_OSK_MODE_BITS);
    return is == ICELAND_OSK_ALWAYS ? ICELAND_OSK_UP : is == ICELAND_OSK_FINGER ? ICELAND_OSK_DOWN : before;
}

typedef struct {
    double x, y, width, height;
} IcelandOskRect;

#define ICELAND_OSK_TAP 10.0
#define ICELAND_OSK_AIM 22.0

typedef struct {
    unsigned finger;
    double x, y;
    bool stays;
    bool lifted;
    bool inside;
    bool selection;
    IcelandOskRect caret;
} IcelandOskLook;

enum IcelandOskPlace { ICELAND_OSK_UNASKED, ICELAND_OSK_IN_TEXT, ICELAND_OSK_BESIDE_TEXT, ICELAND_OSK_UNTOLD };

static inline bool iceland_osk_holds(double width, double height, IcelandOskRect caret) {
    return width > 0 && height > 0 && width >= caret.height && height >= caret.height;
}

static inline bool iceland_osk_looked(IcelandOskRise *k, IcelandOskLook now, enum IcelandOskPlace place) {
    const bool taps = now.stays && (k->entered || (now.lifted && !now.selection));
    if (now.finger != k->finger || k->up || !k->text || !taps || !(k->watched || place)) return true;
    const IcelandOskRect c = now.caret;
    const bool atCaret = c.height > 0 && now.x >= c.x - ICELAND_OSK_TAP && now.x <= c.x + c.width + ICELAND_OSK_TAP &&
                         now.y >= c.y - ICELAND_OSK_TAP && now.y <= c.y + c.height + ICELAND_OSK_TAP;
    if (!place && !atCaret) return false;
    const bool onLine = c.height > 0 && now.y >= c.y - ICELAND_OSK_AIM && (k->entered || now.y <= c.y + c.height + ICELAND_OSK_AIM);
    k->up = !place || place == ICELAND_OSK_IN_TEXT || (place == ICELAND_OSK_UNTOLD && now.inside && onLine);
    return true;
}

static inline bool iceland_osk_switches(enum IcelandOskState *last, enum IcelandOskState wanted, bool enabled, bool running) {
    const bool changed = wanted != *last;
    *last = wanted;
    return wanted == ICELAND_OSK_ON ? !(enabled && running) : wanted == ICELAND_OSK_OFF && (enabled || running) && changed;
}

#ifdef __cplusplus
}
#endif
