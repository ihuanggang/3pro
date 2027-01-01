// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exhaustive host tests for OPD2513 OSK policy v1.2.0 (2a04516c, dccd6d54, 8be2e6ef, fc905af0).
#include "../OskPolicy.h"
#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <vector>

static void testDeviceClassification() {
    assert(!iceland_osk_is_external_keyboard(false, 0x046d, 0xc52b, "USB", 1u, 2u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 0u, 0u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 7u, true, true));
    assert(!iceland_osk_is_external_keyboard(true, 0x22d9, 0x3869, "Serial", 1u, 6u, true, true));
    assert(!iceland_osk_is_external_keyboard(true, 0x05ac, 0x029c, "Bluetooth", 1u, 6u, true, true));
    // Virtual keyboards (IOHIDUserDevice) and DriverKit remappers with no transport (Karabiner, #1133) never suppress OSK.
    assert(!iceland_osk_is_external_keyboard(false, 0x05ac, 0x024f, "Virtual", 1u, 6u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x16c0, 0x27db, "", 1u, 6u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x16c0, 0x27db, nullptr, 1u, 6u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x22d9, 0x386a, "Bluetooth Low Energy", 1u, 2u, true, true));
    assert(!iceland_osk_is_external_keyboard(false, 0x056a, 0x037a, "USB", 13u, 2u, true, true));

    // Real external USB / BT keyboards suppress OSK.
    assert(iceland_osk_is_external_keyboard(false, 0x05ac, 0x024f, "USB", 1u, 6u, true, true));
    assert(iceland_osk_is_external_keyboard(false, 0x3434, 0x0404, "Bluetooth Low Energy", 1u, 6u, true, false));

    // Cover VID/PID ownership split.
    assert(!iceland_osk_is_external_keyboard(false, 0x22d9, 0x3869, "Bluetooth", 1u, 6u, true, true));
    assert(iceland_osk_is_external_keyboard(false, 0x22d9, 0x3869, "Bluetooth", 1u, 6u, true, false));
    assert(!iceland_osk_is_external_keyboard(false, 0x330a, 0x0001, "Bluetooth Low Energy", 1u, 6u, false, false));
}

static void testLetters() {
    const auto types = [](std::initializer_list<uint8_t> d) { return iceland_osk_types_letters(d.begin(), d.size()); };
    assert(!types({0x05, 1, 0x09, 6, 0xa1, 1, 0x85, 2, 0x95, 5, 0x75, 8, 0x15, 0, 0x25, 0x70, 0x05, 7, 0x19, 0x70, 0x29, 0x70, 0x81, 0, 0xc0}));
    assert(types({0x05, 1, 0x09, 6, 0xa1, 1, 0x05, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1, 0x95, 8, 0x81, 2,
                  0x95, 5, 0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2, 0x95, 6, 0x75, 8, 0x25, 0x65, 0x05, 7, 0x19, 0, 0x29, 0x65, 0x81, 0, 0xc0}));
    assert(!types({0x05, 7, 0x19, 0, 0x2a, 0xff}));
    assert(!types({}));

    std::vector<uint8_t> m585 = {
        5, 1, 9, 6, 0xa1, 1, 0x85, 1, 5, 7, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0, 0x25, 1, 0x75, 1,
        0x95, 8, 0x81, 2, 0x95, 6, 0x75, 8, 0x15, 0, 0x26, 0xa4, 0, 5, 7, 0x19, 0, 0x2a, 0xa4, 0,
        0x81, 0, 0xc0, 5, 1, 9, 2, 0xa1, 1, 0x85, 2, 9, 1, 0xa1, 0, 0x95, 0x10, 0x75, 1, 0x15,
        0, 0x25, 1, 5, 9, 0x19, 1, 0x29, 0x10, 0x81, 2, 5, 1, 0x16, 1, 0xf8, 0x26, 0xff, 7, 0x75,
        0x0c, 0x95, 2, 9, 0x30, 9, 0x31, 0x81, 6, 0x15, 0x81, 0x25, 0x7f, 0x75, 8, 0x95, 1, 9, 0x38, 0x81,
        6, 0x95, 1, 5, 0x0c, 0x0a, 0x38, 2, 0x81, 6, 0xc0, 0xc0};
    assert(!iceland_osk_types_letters(m585.data(), m585.size()));
    for (const uint8_t b : {0x05, 8, 0x19, 1, 0x29, 5, 0x91, 2}) m585.push_back(b);
    assert(iceland_osk_types_letters(m585.data(), m585.size()));
}

static void testDesktop() {
    for (unsigned bits = 0; bits < 128; ++bits) {
        const bool switchControl = bits & 1, keyboard = bits & 2, unknown = bits & 4,
                   device = bits & 8, seen = bits & 16, waiting = bits & 32;
        const IcelandOskFacts now = {switchControl, keyboard, unknown, false, device, seen, waiting,
                                     bits & 64 ? ICELAND_OSK_SYSTEM : ICELAND_OSK_NOTHING};
        const IcelandOskTarget target = iceland_osk_target(now);
        if (switchControl || (unknown && !keyboard)) assert(target.touch == ICELAND_OSK_AWAY && target.system == ICELAND_OSK_LEAVE);
        else if (keyboard) assert(target.touch == ICELAND_OSK_MANUAL && target.system == ICELAND_OSK_OFF);
        else assert(target.touch == ICELAND_OSK_AUTO && target.system == (device || waiting ? ICELAND_OSK_OFF : ICELAND_OSK_ON));
        assert(iceland_osk_still_asked(now) == ICELAND_OSK_NOTHING);
    }
}

struct Tablet {
    bool shows;
    bool answers;
    bool hidden = false;
    bool locked = true, word = true, session = false;
    IcelandOskFacts facts = {};
    uint64_t mode = 0, answer = 0, time = 0;
    IcelandOskRise ours = {};
    IcelandOskState system = ICELAND_OSK_LEAVE;

    void decide() {
        facts.loginOrLocked = iceland_osk_is_locked(word, session);
        facts.touchSeen = mode && answer == mode;
        facts.asked = iceland_osk_still_asked(facts);
        const IcelandOskMode touch = iceland_osk_target(facts).touch;
        if (!mode || (mode & ICELAND_OSK_MODE_BITS) != touch) {
            mode = (++time * (ICELAND_OSK_MODE_BITS + 1)) | touch;
            facts.touchSeen = false;
            facts.waiting = facts.touchDevice;
        }
        system = iceland_osk_target(facts).system;
    }

    void tell() {
        if (!facts.touchDevice || !answers) return;
        const uint64_t said = iceland_osk_answer(&ours, mode, ours.up && shows);
        if (!said) return;
        answer = said;
        facts.asked = iceland_osk_heard(facts.asked, mode, answer);
    }

    void settle() {
        for (;;) {
            for (unsigned i = 0; i < 3; ++i) {
                decide();
                if (facts.touchDevice && answers) iceland_osk_set_mode(&ours, IcelandOskMode(mode & ICELAND_OSK_MODE_BITS));
                tell();
            }
            decide();
            if (!facts.waiting && !facts.coverUnknown) return;
            facts.waiting = facts.coverUnknown = false;
        }
    }

    void finger() {
        if (facts.touchDevice && answers) {
            hidden = false;
            iceland_osk_touched(&ours, true);
        }
        tell();
        settle();
    }

    bool typing() const {
        return system == ICELAND_OSK_ON || (facts.touchDevice && answers && ours.up && shows);
    }

    void check() const {
        if (locked && !facts.keyboard && !hidden) assert(typing());
        Tablet touched = *this;
        touched.finger();
        if (locked) assert(touched.typing());
    }

    void step(unsigned what) {
        switch (what) {
            case 0: finger(); break;
            case 1:
                if (!(ours.up && shows && facts.touchDevice && answers && locked)) return;
                hidden = true;
                iceland_osk_put(&ours, false);
                tell();
                break;
            case 2:
                hidden = false;
                facts.asked = facts.asked == ICELAND_OSK_SYSTEM ? ICELAND_OSK_UP : ICELAND_OSK_SYSTEM;
                break;
            case 3:
                hidden = false;
                facts.keyboard = !facts.keyboard;
                break;
            case 4:
                facts.touchDevice = !facts.touchDevice;
                facts.waiting = false;
                if (facts.touchDevice) { mode = 0; ours = {}; }
                break;
            case 5:
                shows = !shows;
                tell();
                break;
            case 6:
                hidden = false;
                locked = word = !locked;
                session = false;
                iceland_osk_focus(&ours, true);
                break;
            case 7:
                word = false;
                session = locked;
                break;
        }
        settle();
        if (what == 6 && !locked && facts.touchDevice && answers) assert(!ours.up);
    }

    void explore(unsigned depth) const {
        check();
        for (unsigned what = 0; depth && what < 8; ++what) {
            Tablet next = *this;
            next.step(what);
            next.explore(depth - 1);
        }
    }
};

static void testLocked() {
    for (unsigned bits = 0; bits < 64; ++bits) {
        Tablet tablet = {bool(bits & 1), bool(bits & 2)};
        tablet.ours.mode = ICELAND_OSK_AUTO;
        tablet.ours.up = tablet.ours.text = (bits & 4) != 0;
        tablet.facts.keyboard = (bits & 8) != 0;
        tablet.facts.coverUnknown = (bits & 16) != 0;
        tablet.facts.touchDevice = (bits & 32) != 0;
        tablet.settle();
        if (tablet.facts.keyboard && tablet.facts.touchDevice && tablet.answers)
            assert(!tablet.ours.up && tablet.system == ICELAND_OSK_OFF);
        tablet.explore(3);
    }
    Tablet tablet = {true, true};
    tablet.facts.touchDevice = true;
    tablet.settle();
    assert(tablet.system == ICELAND_OSK_OFF && tablet.typing());
    tablet.shows = false;
    tablet.finger();
    assert(tablet.system == ICELAND_OSK_ON);
    assert(iceland_osk_heard(ICELAND_OSK_NOTHING, 16 | ICELAND_OSK_FINGER, 8 | ICELAND_OSK_ALWAYS) == ICELAND_OSK_NOTHING);
}

static void testRise() {
    IcelandOskRise k = {};
    iceland_osk_focus(&k, true);
    for (const auto before : {ICELAND_OSK_AWAY, ICELAND_OSK_MANUAL, ICELAND_OSK_FINGER, ICELAND_OSK_ALWAYS}) {
        iceland_osk_set_mode(&k, before);
        iceland_osk_set_mode(&k, ICELAND_OSK_AUTO);
        assert(!k.up);
    }
    iceland_osk_put(&k, true);
    iceland_osk_left(&k);
    assert(k.up);
    iceland_osk_focus(&k, false);
    iceland_osk_left(&k);
    assert(!k.up);
    iceland_osk_set_mode(&k, ICELAND_OSK_MANUAL);
    iceland_osk_put(&k, true);
    iceland_osk_left(&k);
    assert(k.up);
    iceland_osk_set_mode(&k, ICELAND_OSK_AUTO);
    assert(!k.up);
}

static const IcelandOskRect kCaret = {110, 107, 1, 16}, kNone = {};

static IcelandOskLook tapAt(const IcelandOskRise &k, double x, double y) {
    return {k.finger, x, y, true, true, true, false, kCaret};
}

static bool raises(IcelandOskRise k, IcelandOskLook now, IcelandOskPlace place, bool *asked = nullptr) {
    const bool done = iceland_osk_looked(&k, now, ICELAND_OSK_UNASKED);
    assert(done || !k.up);
    if (asked) *asked = !done;
    if (!done) assert(iceland_osk_looked(&k, now, place));
    return k.up;
}

static IcelandOskRise touchedText(bool comes = false) {
    IcelandOskRise k = {};
    iceland_osk_set_mode(&k, ICELAND_OSK_AUTO);
    iceland_osk_focus(&k, !comes);
    iceland_osk_touched(&k, true);
    if (comes) iceland_osk_focus(&k, true);
    return k;
}

static void testLookAndFinger() {
    for (const auto place : {ICELAND_OSK_IN_TEXT, ICELAND_OSK_BESIDE_TEXT, ICELAND_OSK_UNTOLD})
        for (double x = 15; x < 240; x += 15)
            for (double y = 15; y < 240; y += 15)
                for (unsigned bits = 0; bits < 64; ++bits) {
                    const bool comes = (bits & 32) != 0;
                    const IcelandOskRise k = touchedText(comes);
                    IcelandOskLook now = tapAt(k, x, y);
                    now.stays = (bits & 1) != 0;
                    now.lifted = (bits & 2) != 0;
                    now.inside = (bits & 4) != 0;
                    now.selection = (bits & 8) != 0;
                    if (bits & 16) now.caret = kNone;
                    bool asked = false;
                    const bool up = raises(k, now, place, &asked);
                    const bool taps = now.stays && (comes || (now.lifted && !now.selection));
                    const bool atCaret = !(bits & 16) && x >= 100 && x <= 121 && y >= 97 && y <= 133;
                    const bool onLine = !(bits & 16) && y >= 85 && (y <= 145 || comes);
                    assert(up == (taps && (atCaret || place == ICELAND_OSK_IN_TEXT ||
                                           (place == ICELAND_OSK_UNTOLD && now.inside && onLine))));
                    assert(asked == (taps && !atCaret));
                }
    assert(iceland_osk_holds(300, 30, kCaret) && iceland_osk_holds(300, 30, kNone));
    assert(!iceland_osk_holds(0, 0, kCaret) && !iceland_osk_holds(1, 16, kCaret) && !iceland_osk_holds(300, 1, kCaret));
    assert(!iceland_osk_holds(0, 0, kNone));

    // Saved-password non-text popup beside an active password field does not steal focus (fc905af0).
    assert(iceland_osk_takes_focus(true, true) && iceland_osk_takes_focus(true, false) && iceland_osk_takes_focus(false, false));
    assert(!iceland_osk_takes_focus(false, true));

    // Unwatched focus arrival does not raise OSK.
    IcelandOskRise k = touchedText();
    iceland_osk_focus(&k, false);
    iceland_osk_unwatch(&k, k.finger);
    iceland_osk_focus(&k, true);
    assert(!k.entered && !raises(k, tapAt(k, 300, 115), ICELAND_OSK_UNTOLD) && !raises(k, tapAt(k, 300, 115), ICELAND_OSK_IN_TEXT));
}

static void testSystemKeyboard() {
    for (const auto prev : {ICELAND_OSK_LEAVE, ICELAND_OSK_ON, ICELAND_OSK_OFF})
        for (const auto wanted : {ICELAND_OSK_LEAVE, ICELAND_OSK_ON, ICELAND_OSK_OFF})
            for (const bool enabled : {false, true})
                for (const bool running : {false, true}) {
                    IcelandOskState st = prev;
                    const bool wantSwitch = wanted == ICELAND_OSK_ON
                                                ? !(enabled && running)
                                                : (wanted == ICELAND_OSK_OFF && prev != ICELAND_OSK_OFF && (enabled || running));
                    assert(iceland_osk_switches(&st, wanted, enabled, running) == wantSwitch);
                    assert(st == wanted);
                }
}

int main() {
    testDeviceClassification();
    testLetters();
    testDesktop();
    testLocked();
    testRise();
    testLookAndFinger();
    testSystemKeyboard();
    std::puts("PASS iceland osk policy v1.2.0 (DriverKit filter, locked-screen exhaustive model, tap-in-field grid, password popover guard)");
    return 0;
}
