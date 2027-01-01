// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 (OnePlus Pad 3 Pro, 12,140 mAh Dual SC8547D SuperVOOC 67W + USB-PD/PPS)
// Commercial Battery Longevity, 80% Desktop Conservation Mode, JEITA Envelope,
// Weak-Source Stall Guard (6bf26fb2), & PPS/SVOOC Shutdown Watchdog Timing (473cade0).
//
// Freestanding, zero-float, zero-heap.
#pragma once

#include <stdint.h>

namespace iceland::charge {

enum class ChargeMode : uint8_t {
    Off          = 0,
    BypassHold   = 1,
    UsbSafe      = 2,
    PdPps        = 3,
    SvoocSingle  = 4,
    SvoocDual    = 5,
};

enum class TempZone : uint8_t {
    Cold       = 0,
    Cool       = 1,
    LittleCool = 2,
    Normal     = 3,
    Warm       = 4,
    TooWarm    = 5,
    Hot        = 6,
};

struct ConservationConfig {
    bool    enabled      = false;
    uint8_t limitSoc     = 80u;
    uint8_t resumeSoc    = 75u;
    bool    oneShotFull  = false;
};

struct ChargeInput {
    bool    externalConnected = false;
    bool    usbHostOtg        = false;
    bool    systemSleeping    = false;
    bool    svoocReady        = false;
    bool    dualSc8547Ready   = false;
    bool    pdPpsReady        = false;
    bool    sensorsValid      = false;
    int32_t socPct            = -1;
    int32_t vbatMv            = 0;
    int32_t ibatMa            = 0;     // +charging mA, -discharging mA
    int32_t tempDeciC         = -1000;
    int32_t adapterMaxMa      = 3000;
};

struct ChargeDecision {
    ChargeMode mode           = ChargeMode::Off;
    TempZone   zone           = TempZone::Cold;
    uint32_t   targetBusMa    = 0u;
    uint32_t   targetFccUa    = 0u;
    uint16_t   cvLimitMv      = 4480u;
    bool       allowCharging  = false;
    bool       suspendInput   = false;
    bool       allowCp        = false;
    bool       lcfFull        = false;
};

constexpr int32_t  kVbatMinCpMv       = 3200;
constexpr int32_t  kVbatMaxCpMv       = 4480;
constexpr int32_t  kVbatOvpMv         = 4560;
constexpr uint32_t kSingleCpMaxMa     = 4000u;
constexpr uint32_t kDualCpMaxMa       = 6100u;

// Pump suspend / shutdown watchdog deadlines (onepluspad-2pro-macos v1.2.0 473cade0):
// If an I2C pump-off write fails before sleep/shutdown, never re-open the main buck until
// the active pump's hardware watchdog has definitely fenced the pump (5 s in PPS, 1.1 s in SVOOC).
constexpr uint64_t kSvoocWatchdogMs   = 1100u;
constexpr uint64_t kPpsWatchdogMs     = 5000u;
constexpr uint64_t kPumpStopWaitMaxMs = 6000u;
constexpr uint32_t kPumpSleepAckUs    = 16000000u;

constexpr uint64_t pumpSuspendRetryAtMs(uint64_t nowMs, bool ppsSessionActive, uint64_t fencedUntilMs) {
    const uint64_t base = nowMs + (ppsSessionActive ? kPpsWatchdogMs : kSvoocWatchdogMs);
    return fencedUntilMs > base ? fencedUntilMs : base;
}

constexpr TempZone rawTempZone(int32_t deciC) {
    if (deciC < 50)  return TempZone::Cold;
    if (deciC < 120) return TempZone::Cool;
    if (deciC < 210) return TempZone::LittleCool;
    if (deciC < 380) return TempZone::Normal;
    if (deciC < 440) return TempZone::Warm;
    if (deciC < 450) return TempZone::TooWarm;
    return TempZone::Hot;
}

constexpr uint16_t cvLimitForZone(TempZone z) {
    switch (z) {
    case TempZone::Cold:
    case TempZone::Hot:
    case TempZone::TooWarm: return 4130u;
    case TempZone::Warm:    return 4130u;
    case TempZone::Cool:    return 4480u;
    default:                return 4480u;
    }
}

class ChargeGuard {
public:
    static constexpr int32_t  kStallMa       = 50;
    static constexpr uint64_t kStallBaseMs   = 60000u;
    static constexpr uint8_t  kStallMaxShift = 4u; // 60 s -> 120 s -> 240 s -> 480 s -> 960 s (16 min)

    void reset() {
        zone_ = TempZone::Normal;
        zoneInit_ = false;
        pendingZone_ = TempZone::Normal;
        pendingSamples_ = 0u;
        conservationHolding_ = false;
        lcfCount_ = 0u;
        resetStall();
    }

    void resetStall() {
        stallTiming_ = false;
        stallSinceMs_ = 0u;
        stallRetries_ = 0u;
        stallRearms_ = 0u;
    }

    // Weak-source safe firmware stall recovery (onepluspad-2pro-macos v1.2.0 6bf26fb2):
    // ADSP charger safety timers stop charging leaving cell current near 0 mA while input carries load.
    // On a weak PC USB port or dock where system load exceeds input, ibatMa < -50 mA (discharging):
    // charging was NEVER stopped, so reset stallTiming_ and NEVER toggle CHG_EN!
    bool evaluateStallRearm(uint64_t nowMs, bool chargingWanted, int32_t ibatMa, bool inFirmwareJeita) {
        if (!chargingWanted || !inFirmwareJeita || ibatMa > kStallMa) {
            stallTiming_ = false;
            stallRetries_ = 0u;
            return false;
        }
        if (ibatMa < -kStallMa) {
            // Source weaker than load: cell supplies the deficit; do not mistake for firmware stop.
            stallTiming_ = false;
            return false;
        }
        if (!stallTiming_) {
            stallTiming_ = true;
            stallSinceMs_ = nowMs;
            return false;
        }
        const uint8_t shift = stallRetries_ > kStallMaxShift ? kStallMaxShift : stallRetries_;
        const uint64_t waitMs = kStallBaseMs << shift;
        if (nowMs < stallSinceMs_ || (nowMs - stallSinceMs_) < waitMs) {
            return false;
        }
        stallTiming_ = false;
        if (stallRetries_ < kStallMaxShift) ++stallRetries_;
        ++stallRearms_;
        return true;
    }

    uint32_t stallRearmCount() const { return stallRearms_; }

    TempZone updateZone(int32_t deciC) {
        const TempZone raw = rawTempZone(deciC);
        if (raw == TempZone::Cold || raw == TempZone::Hot) {
            zone_ = raw;
            zoneInit_ = true;
            pendingSamples_ = 0u;
            return zone_;
        }
        if (!zoneInit_) {
            zone_ = raw;
            zoneInit_ = true;
            return zone_;
        }
        if (raw == zone_) {
            pendingSamples_ = 0u;
            return zone_;
        }
        static constexpr int32_t kLowerBound[7] = { -1000, 50, 120, 210, 380, 440, 450 };
        if (uint8_t(raw) < uint8_t(zone_)) {
            const int32_t exitThresh = kLowerBound[uint8_t(zone_)] - 10;
            if (deciC > exitThresh) return zone_;
        }
        if (raw == pendingZone_) {
            if (++pendingSamples_ >= 2u) {
                zone_ = raw;
                pendingSamples_ = 0u;
            }
        } else {
            pendingZone_ = raw;
            pendingSamples_ = 1u;
        }
        return zone_;
    }

    ChargeDecision evaluate(const ChargeInput &in, ConservationConfig &cons) {
        ChargeDecision out{};
        if (!in.externalConnected || in.usbHostOtg) {
            conservationHolding_ = false;
            lcfCount_ = 0u;
            cons.oneShotFull = false;
            out.mode = ChargeMode::Off;
            out.allowCharging = false;
            return out;
        }

        if (!in.sensorsValid || in.socPct < 0 || in.socPct > 100 ||
            in.vbatMv <= 2500 || in.tempDeciC <= -400 || in.tempDeciC >= 1200) {
            out.mode = ChargeMode::UsbSafe;
            out.zone = TempZone::Normal;
            out.targetFccUa = 1000000u;
            out.cvLimitMv = 4200u;
            out.allowCharging = true;
            return out;
        }

        if (in.vbatMv >= kVbatOvpMv) {
            out.mode = ChargeMode::Off;
            out.zone = updateZone(in.tempDeciC);
            out.allowCharging = false;
            out.suspendInput = true;
            return out;
        }

        out.zone = updateZone(in.tempDeciC);
        out.cvLimitMv = cvLimitForZone(out.zone);

        if (out.zone == TempZone::Cold || out.zone == TempZone::Hot) {
            lcfCount_ = 0u;
            out.mode = ChargeMode::Off;
            out.allowCharging = false;
            return out;
        }

        if (cons.enabled && !cons.oneShotFull) {
            const uint8_t lim = (cons.limitSoc >= 50u && cons.limitSoc <= 95u) ? cons.limitSoc : 80u;
            const uint8_t res = (cons.resumeSoc < lim) ? cons.resumeSoc : uint8_t(lim - 5u);
            if (in.socPct >= int32_t(lim)) {
                conservationHolding_ = true;
            } else if (in.socPct <= int32_t(res)) {
                conservationHolding_ = false;
            }
            if (conservationHolding_) {
                out.mode = ChargeMode::BypassHold;
                out.allowCharging = false;
                out.suspendInput = false;
                out.allowCp = false;
                return out;
            }
        } else {
            conservationHolding_ = false;
            if (cons.oneShotFull && in.socPct >= 100) {
                cons.oneShotFull = false;
            }
        }

        if (in.vbatMv >= 4460 && in.ibatMa >= 0 && in.ibatMa <= 600 && in.socPct >= 95) {
            if (++lcfCount_ >= 6u) {
                out.lcfFull = true;
                out.mode = ChargeMode::BypassHold;
                out.allowCharging = false;
                return out;
            }
        } else {
            lcfCount_ = 0u;
        }

        uint32_t busMa = 0u;
        uint32_t fccMa = 1000u;
        switch (out.zone) {
        case TempZone::Cool:       busMa = 2000u; fccMa = 2000u; break;
        case TempZone::LittleCool: busMa = (in.socPct <= 55) ? 4500u : 3000u; fccMa = 3500u; break;
        case TempZone::Normal:
            if (in.socPct <= 55)      { busMa = kDualCpMaxMa; fccMa = 5000u; }
            else if (in.socPct <= 75) { busMa = 4500u;        fccMa = 4000u; }
            else if (in.socPct <= 88) { busMa = 3000u;        fccMa = 3000u; }
            else                      { busMa = 1500u;        fccMa = 2000u; }
            break;
        case TempZone::Warm:       busMa = 2000u; fccMa = 2000u; break;
        case TempZone::TooWarm:    busMa = 0u;    fccMa = 1000u; break;
        default:                   busMa = 0u;    fccMa = 0u;    break;
        }

        const bool cpSafe = in.svoocReady && !in.systemSleeping &&
                            (out.zone == TempZone::LittleCool || out.zone == TempZone::Normal) &&
                            in.socPct < 95 &&
                            in.vbatMv >= kVbatMinCpMv && in.vbatMv < kVbatMaxCpMv &&
                            busMa > 0u;

        if (cpSafe) {
            const uint32_t hwCap = in.dualSc8547Ready ? kDualCpMaxMa : kSingleCpMaxMa;
            if (busMa > hwCap) busMa = hwCap;
            if (in.adapterMaxMa > 0 && busMa > uint32_t(in.adapterMaxMa)) busMa = uint32_t(in.adapterMaxMa);
            out.mode = in.dualSc8547Ready ? ChargeMode::SvoocDual : ChargeMode::SvoocSingle;
            out.targetBusMa = busMa;
            out.targetFccUa = busMa * 2000u;
            out.allowCharging = true;
            out.suspendInput = true;
            out.allowCp = true;
            return out;
        }

        if (in.pdPpsReady && fccMa > 1000u) {
            out.mode = ChargeMode::PdPps;
            out.targetFccUa = fccMa * 1000u;
        } else {
            out.mode = ChargeMode::UsbSafe;
            out.targetFccUa = (fccMa < 1500u ? fccMa : 1500u) * 1000u;
        }
        out.allowCharging = (out.targetFccUa > 0u);
        out.suspendInput = false;
        out.allowCp = false;
        return out;
    }

    bool isConservationHolding() const { return conservationHolding_; }

private:
    TempZone zone_ = TempZone::Normal;
    bool     zoneInit_ = false;
    TempZone pendingZone_ = TempZone::Normal;
    uint8_t  pendingSamples_ = 0u;
    bool     conservationHolding_ = false;
    uint8_t  lcfCount_ = 0u;
    bool     stallTiming_ = false;
    uint64_t stallSinceMs_ = 0u;
    uint8_t  stallRetries_ = 0u;
    uint32_t stallRearms_ = 0u;
};

}  // namespace iceland::charge
