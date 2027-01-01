// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for OPD2513 BLE PenSession + NT36536 Pen Frame & Event Bridge.
#include "../PenSession.h"
#include "../Nvt36536PenBridge.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

static std::string hexFrames(const IcelandPenFrames &out) {
    std::string s;
    char b[3];
    for (unsigned i = 0; i < out.count; ++i) {
        if (i) s += ' ';
        for (unsigned j = 0; j < out.frame[i].size; ++j) {
            std::snprintf(b, sizeof(b), "%02x", out.frame[i].bytes[j]);
            s += b;
        }
    }
    return s;
}

static void recv(IcelandPenSession &s, std::initializer_list<uint8_t> bytes) {
    iceland_pen_received(&s, bytes.begin(), bytes.size());
}

static void testBleSession() {
    assert(iceland_pen_is_candidate("OnePlus Pencil Pro"));
    assert(iceland_pen_is_candidate("OnePlus Stylo 2"));
    assert(iceland_pen_is_candidate("oppo pencil 2 pro"));
    assert(!iceland_pen_is_candidate("OnePlus Pad 3 Pro Keyboard"));
    assert(!iceland_pen_is_candidate(nullptr));

    assert(iceland_pen_type_for_firmware("4857.01.02.03") == 1);
    assert(iceland_pen_type_for_firmware("4D45.03.00.12") == 3);
    assert(iceland_pen_type_for_firmware("5357.01.00.01") == 4);
    assert(iceland_pen_type_for_firmware("4D45.04.00.01") == 5);
    assert(iceland_pen_type_for_firmware("4d45.05.00.01") == 6);
    assert(iceland_pen_type_for_firmware("4D45.02.00.01") == 2);
    assert(iceland_pen_type_for_firmware("invalid") == 0);

    IcelandPenSession s = {};
    iceland_pen_linked(&s, 0);
    assert(hexFrames(iceland_pen_firmware_read(&s, "4D45.03.00.12")) == "2c90010101 2c390101");
    assert(iceland_pen_scan_type(s.docked, -1, s.type) == 3);
    assert(iceland_pen_in_use(&s, 3));

    recv(s, {0x2c, 0x90, 1, 1, 0});
    assert(!iceland_pen_in_use(&s, 3));
    recv(s, {0x2c, 0x90, 1, 1, 1});
    assert(iceland_pen_in_use(&s, 3));

    assert(hexFrames(iceland_pen_dock(&s, true)) == "2c380101");
    assert(iceland_pen_scan_type(s.docked, 5, s.type) == 0);
    assert(hexFrames(iceland_pen_dock(&s, false)) == "2c90010101 2c390101");

    assert(iceland_pen_unlink(&s) && !iceland_pen_in_use(&s, 3));
    iceland_pen_linked(&s, 0);
    assert(hexFrames(iceland_pen_firmware_read(&s, nullptr)) == "2c90010101 2c390101 2c060105");
    recv(s, {0x2c, 0x06, 1, 5, 0x4d, 0x45, 0x04, 0x00, 0x12});
    assert(s.type == 5 && std::string(s.firmware) == "4D45.04.00.12");
}

static void testNvt36536PenBridge() {
    using namespace iceland::stylus;
    uint8_t payload[kNvtPenReadBytes]{};
    uint8_t *p = payload + kNvtPenOffset;
    p[0] = 0x01;       // format ID 1
    p[1] = 0x20; p[2] = 0x00; // raw X = 8192
    p[3] = 0x40; p[4] = 0x00; // raw Y = 16384
    p[5] = 0x10; p[6] = 0x00; // pressure = 4096
    p[7] = static_cast<uint8_t>(int8_t(-15)); // tiltX = -15
    p[8] = static_cast<uint8_t>(int8_t(20));  // tiltY = +20
    p[9] = 0x00; p[10] = 0x05; // distance = 5
    p[11] = 0x01;      // barrel button pressed
    uint8_t sum = 0;
    for (unsigned i = 0; i < 13u; ++i) sum = uint8_t(sum + p[i]);
    p[13] = uint8_t(-sum);

    PenSample smp{};
    assert(decodePen(payload, sizeof(payload), smp) == PenDecode::Sample);
    assert(smp.point.x == 8192 && smp.point.y == 16384);
    assert(smp.axes.pressure == 4096 && smp.axes.flags == (kTip | kBarrel));
    assert(smp.axes.tiltX == -15 && smp.axes.tiltY == 20);

    // Bad checksum must be ignored.
    p[13] ^= 1u;
    assert(decodePen(payload, sizeof(payload), smp) == PenDecode::Ignore);

    // 0xff signals release.
    p[0] = 0xffu;
    assert(decodePen(payload, sizeof(payload), smp) == PenDecode::Release);

    // 4-way tilt rotation
    const PenSample m0 = mapPen(smp, 0);
    const PenSample m90 = mapPen(smp, 90);
    const PenSample m180 = mapPen(smp, 180);
    const PenSample m270 = mapPen(smp, 270);
    assert(m0.point.x == 16384 && m0.point.y == kYMax - 8192);
    assert(m0.axes.tiltX == 20 && m0.axes.tiltY == 15);
    assert(m90.axes.tiltX == -15 && m90.axes.tiltY == 20);
    assert(m180.axes.tiltX == -20 && m180.axes.tiltY == -15);
    assert(m270.axes.tiltX == 15 && m270.axes.tiltY == -20);

    // PenRange 100 ms lift watchdog
    PenRange rng{};
    rng.frame(1000);
    assert(!rng.expire(1099));
    assert(rng.expire(1100) && rng.lost == 1u);

    // PenTracker: Enter -> Down -> Drag -> Up -> Leave + eraser switch
    PenTracker tr{};
    std::vector<PenEvent::Kind> kinds;
    auto emit = [&](const PenEvent &e) { kinds.push_back(e.kind); };
    PenSample s1 = m0; s1.axes.flags = kTip;
    tr.frame(s1, 100, 350, emit);
    s1.point.x += 500; // wander beyond kTapSlop
    tr.frame(s1, 110, 350, emit);
    s1.axes.flags = 0; s1.axes.pressure = 0;
    tr.frame(s1, 120, 350, emit);
    assert(tr.leave(emit));
    assert(kinds.size() == 5 &&
           kinds[0] == PenEvent::Enter && kinds[1] == PenEvent::Down &&
           kinds[2] == PenEvent::Drag && kinds[3] == PenEvent::Up && kinds[4] == PenEvent::Leave);

    // Integer-only float conversion exactness
    uint32_t bits = unitFloatBits(8192u, 16384u);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    assert(std::fabs(f - 0.5f) < 1e-6f);
    assert(unitFloatBits(0u, 16384u) == 0u);
    assert(unitFloatBits(16384u, 16384u) == 0x3f800000u);

    // NT36536 0x7f pen-scan subcommand polling
    uint16_t lastCmd = 0;
    unsigned polls = 0;
    bool ok = sendScanModeCommand(3u,
        [&](uint16_t cmd) { lastCmd = cmd; },
        [&]() -> uint8_t { return ++polls >= 2u ? 0x00u : 0x7fu; },
        [](unsigned) {});
    assert(ok && lastCmd == 0x137fu && polls == 2u);
}

int main() {
    testBleSession();
    testNvt36536PenBridge();
    std::puts("PASS OPD2513 Stylus (BLE PenSession + NT36536 14B pen frame/tilt/tracker/0x7f subcmd)");
    return 0;
}
