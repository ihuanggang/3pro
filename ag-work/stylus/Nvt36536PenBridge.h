// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding kernel-ready NT36536 active stylus packet decoder, axis mapper,
// tablet event tracker, and 0x7f pen-scan subcommand helper for OPD2513 (OnePlus Pad 3 Pro).
// Verified against OPD2513 live.dts (nt36536@0, 24000x33920, other-pencil-pressure = <0x03 0x1000>)
// and onepluspad-2pro-macos/drivers/board/erhai/touch/{PenFrame.h, PenEvents.h}.
#ifndef ICELAND_NVT36536_PEN_BRIDGE_H
#define ICELAND_NVT36536_PEN_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

namespace iceland::stylus {

constexpr int32_t kPanelW      = 33920; // Landscape X (matches TB_PANEL_Y_MAX)
constexpr int32_t kPanelH      = 24000; // Landscape Y (matches TB_PANEL_X_MAX)
constexpr int32_t kXMax        = kPanelW - 1;
constexpr int32_t kYMax        = kPanelH - 1;
constexpr int32_t kPressureMax = 16384; // Primary Pencil Pro max; secondary stylus 4096 scales cleanly
constexpr int32_t kTiltMax     = 60;
constexpr int32_t kTapSlop     = 157;   // ~1.27 mm double-click tolerance on 274 mm panel
constexpr uint32_t kPenGoneMs  = 100u;
constexpr size_t kNvtPenReadBytes = 120u;
constexpr size_t kNvtPenOffset    = 65u;
constexpr uint32_t kNvtHostCmdOff = 0x50u; // event_buf + 0x50 (0x130950)

constexpr uint8_t kTip    = 1u << 0;
constexpr uint8_t kBarrel = 1u << 1;
constexpr uint8_t kEraser = 1u << 2;

template<class T>
constexpr T clampVal(T x, T lo, T hi) { return x < lo ? lo : (x > hi ? hi : x); }

struct PenAxes {
    uint8_t flags = 0;
    int32_t pressure = 0;
    int32_t tiltX = 0;
    int32_t tiltY = 0;
};

struct PanelPoint { int32_t x = 0, y = 0; };

struct PenSample {
    PanelPoint point;
    PenAxes axes;
};

inline PenSample mapPen(PenSample sample, uint32_t rotationDegrees) {
    PenAxes &a = sample.axes;
    sample.point = {
        clampVal(sample.point.y, int32_t{0}, kXMax),
        kYMax - clampVal(sample.point.x, int32_t{0}, kYMax)
    };
    const int32_t tx = clampVal(a.tiltY, -kTiltMax, kTiltMax);
    const int32_t ty = clampVal(-a.tiltX, -kTiltMax, kTiltMax);
    switch (rotationDegrees) {
        case 90:  a.tiltX = -ty; a.tiltY =  tx; break;
        case 180: a.tiltX = -tx; a.tiltY = -ty; break;
        case 270: a.tiltX =  ty; a.tiltY = -tx; break;
        default:  a.tiltX =  tx; a.tiltY =  ty; break;
    }
    return sample;
}

inline bool checksum14(const uint8_t *p) {
    uint8_t sum = 0;
    for (unsigned i = 0; i < 14u; ++i) sum = uint8_t(sum + p[i]);
    return sum == 0u;
}

enum class PenDecode : uint8_t { Ignore, Sample, Release };

// Decodes the 14-byte NT36536 pen block starting at payload[65] in a 120-byte SPI event read.
// pressureLimit: 16384 for OnePlus Pencil Pro (default) or 4096 for secondary pencil (live.dts 0x1000).
inline PenDecode decodePen(const uint8_t *payload, size_t length, PenSample &sample,
                           int32_t pressureLimit = kPressureMax)
{
    if (!payload || length != kNvtPenReadBytes) return PenDecode::Ignore;
    const uint8_t *p = payload + kNvtPenOffset;
    if (p[0] == 0xffu) return PenDecode::Release;
    if (p[0] != 0x01u || !checksum14(p)) return PenDecode::Ignore;
    auto be16 = [](const uint8_t *v) -> int32_t { return int32_t(v[0]) * 256 + int32_t(v[1]); };
    const int32_t limit = pressureLimit > 0 ? pressureLimit : kPressureMax;
    const int32_t pressure = clampVal(be16(p + 5), int32_t{0}, limit);
    const int32_t distance = be16(p + 9);
    if (!pressure && !distance) return PenDecode::Release;
    sample.point = { be16(p + 1), be16(p + 3) };
    sample.axes = {
        uint8_t((pressure ? kTip : 0u) | ((p[11] & 1u) ? kBarrel : 0u) | ((p[11] & 2u) ? kEraser : 0u)),
        pressure,
        int8_t(p[7]),
        int8_t(p[8]),
    };
    return PenDecode::Sample;
}

struct PenRange {
    bool near = false;
    uint64_t lastMs = 0;
    uint32_t longestGapMs = 0, lost = 0;

    void frame(uint64_t nowMs) {
        if (near && nowMs > lastMs && uint32_t(nowMs - lastMs) > longestGapMs)
            longestGapMs = uint32_t(nowMs - lastMs);
        near = true;
        lastMs = nowMs;
    }

    bool expire(uint64_t nowMs) {
        if (!near || nowMs < lastMs || nowMs - lastMs < kPenGoneMs) return false;
        near = false;
        ++lost;
        return true;
    }

    uint32_t waitMs(uint64_t nowMs, uint32_t idleMs) const {
        if (!near) return idleMs;
        const uint64_t past = nowMs >= lastMs ? (nowMs - lastMs) : 0u;
        const uint64_t left = past < kPenGoneMs ? (kPenGoneMs - past) : 1u;
        return left < idleMs ? uint32_t(left) : idleMs;
    }
};

struct PenEvent {
    enum Kind : uint8_t { Enter, Leave, Move, Down, Drag, Up } kind;
    bool eraser, right;
    uint16_t press;
    int32_t clicks;
    PenSample sample;
};

class PenTracker {
    PenSample last_{};
    PanelPoint tap_{};
    uint64_t tapMs_ = 0;
    int32_t clicks_ = 0;
    uint16_t press_ = 0;
    bool near_ = false, down_ = false, eraser_ = false, right_ = false;

    PenEvent makeEvt(PenEvent::Kind kind) const { return {kind, eraser_, right_, press_, clicks_, last_}; }
    bool beside() const {
        const int32_t dx = last_.point.x - tap_.x, dy = last_.point.y - tap_.y;
        return dx <= kTapSlop && dx >= -kTapSlop && dy <= kTapSlop && dy >= -kTapSlop;
    }

public:
    template<class Emit>
    void frame(const PenSample &sample, uint64_t nowMs, uint32_t clickMs, Emit emit) {
        const bool tip = (sample.axes.flags & kTip) != 0;
        const bool barrel = (sample.axes.flags & kBarrel) != 0;
        const bool rubber = (sample.axes.flags & kEraser) != 0;
        if (rubber != eraser_) {
            leave(emit);
            clicks_ = 0;
        }
        last_ = sample;
        if (!near_) {
            near_ = true;
            eraser_ = rubber;
            emit(makeEvt(PenEvent::Enter));
        }
        if (down_) {
            down_ = tip;
            if (!beside()) clicks_ = 0;
            emit(makeEvt(tip ? PenEvent::Drag : PenEvent::Up));
        } else if (tip) {
            clicks_ = (clicks_ && barrel == right_ && nowMs >= tapMs_ && (nowMs - tapMs_) < clickMs && beside())
                          ? (clicks_ + 1) : 1;
            down_ = true;
            right_ = barrel;
            press_ = uint16_t((press_ % 32767u) + 1u);
            tap_ = last_.point;
            tapMs_ = nowMs;
            emit(makeEvt(PenEvent::Down));
        } else {
            emit(makeEvt(PenEvent::Move));
        }
    }

    template<class Emit>
    bool leave(Emit emit) {
        if (!near_) return false;
        last_.axes.flags = 0;
        last_.axes.pressure = 0;
        if (down_) emit(makeEvt(PenEvent::Up));
        emit(makeEvt(PenEvent::Leave));
        near_ = down_ = false;
        return true;
    }
};

// Integer-only IEEE-754 float32 bits for value/max in [0, 1] (safe inside kernel without FPU/NEON).
constexpr uint32_t unitFloatBits(uint32_t value, uint32_t maxVal) {
    if (!value || !maxVal) return 0u;
    if (value >= maxVal) return 0x3f800000u;
    unsigned shift = 23u;
    while (shift < 55u && (((uint64_t(value) << shift) / maxVal) >> 23) == 0u) ++shift;
    return ((150u - shift) << 23) | (uint32_t((uint64_t(value) << shift) / maxVal) & 0x7fffffu);
}

// NT36536 extended 0x7f pen-scan subcommand table (write 2 bytes {0x7f, sub} to event_buf + 0x50).
constexpr uint8_t penScanSubcmd(uint8_t penType) {
    switch (penType) {
        case 0: return 0x11u; // off
        case 1: return 0x10u; // 4857 / default
        case 2: return 0x12u; // 4D45
        case 3: return 0x13u; // 4D45.03 / OnePlus Pencil Pro
        case 4: return 0x15u; // 5357.01
        case 5: return 0x18u; // 4D45.04
        case 6: return 0x19u; // 4D45.05
        default: return 0u;
    }
}

template<class Write16, class Read8, class SleepMs>
bool sendScanModeCommand(uint8_t penType, Write16 write16, Read8 read8, SleepMs sleepMs) {
    const uint8_t sub = penScanSubcmd(penType);
    if (!sub) return false;
    uint8_t state = 0u;
    for (unsigned i = 0; i < 5u; ++i) {
        if (state != 0x7fu) write16(uint16_t(0x7fu) | (uint16_t(sub) << 8));
        sleepMs(20u);
        state = read8();
        if (state == 0u) return true;
    }
    return false;
}

} // namespace iceland::stylus

#endif // ICELAND_NVT36536_PEN_BRIDGE_H
