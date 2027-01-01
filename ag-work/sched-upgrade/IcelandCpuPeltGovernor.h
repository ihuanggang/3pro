// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8850P (OnePlus Pad 3 Pro / OPD2513 / iceland) Event-Driven CPU PELT + UTIL_EST Governor
//
// Upgrades IcelandCpuFreqProbe.cpp from 25-140 ms tick-polling to sub-millisecond XNU
// sched_perfcontrol (context-switch + QUANTUM_EXPIRY) frequency scaling while preserving
// SM8850P's 4-mode perf policy (PowerSave/Balanced/Performance/Extreme) and adding
// live.dts-verified SM8850P DDR (up to 5333 MHz LPDDR5X-10667) & LLCC (up to 1350 MHz)
// bandwidth tables.
//
// Hardware facts verified from inputs/live.dts (OPD2513):
//   - Cluster 0 (dom 0): 6x Oryon M cores (cpu0..5, up to ~3.63 GHz)
//   - Cluster 1 (dom 1): 2x Oryon P cores (cpu6..7, up to ~4.23-4.40 GHz)
//   - qcom,memlat ddr gold  (L13781): 787..3552 MHz -> DDR 547..3686 MHz
//   - qcom,memlat ddr prime (L13788): 614..4186 MHz -> DDR 547..5333 MHz (0x516008 kHz)
//   - qcom,memlat llcc gold/prime (L13815-13823): 44d90..149970 (282..1350 MHz)
//
// Freestanding, IRQ-safe, zero-float, zero-heap. Designed for direct inclusion in kernel
// drivers and host C++20 ASan+UBSan verification.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace iceland::cpu_pelt {

enum class PerfMode : uint32_t {
    PowerSave   = 0u,
    Balanced    = 1u,
    Performance = 2u,
    Extreme     = 3u,
};

constexpr unsigned kFracBits = 30u;
constexpr uint64_t kOneFrac  = uint64_t(1) << kFracBits;
constexpr uint32_t kUtilOne  = 1u << 20;  // 1.0 thread utilisation
constexpr uint32_t kSlotOne  = 1u << 10;  // 1.0 per-core atomic snapshot
constexpr unsigned kMaxCores = 64u;
constexpr unsigned kMaxOpps  = 48u;

// Interactive & input boost floors tuned for Oryon V3 SVS/NOM efficiency knee.
constexpr uint32_t kInteractiveFloorKhz[2] = { 1728000u, 1785600u };
constexpr uint32_t kInputBoostBalKhz[2]    = { 1958400u, 2131200u };
constexpr uint32_t kInputBoostPerfKhz[2]   = { 2880000u, 3168000u };
constexpr uint32_t kInputBoostLpmKhz[2]    = { 1459200u, 1248000u };
constexpr uint32_t kStorageBoostKhz[2]     = { 2534400u, 2726400u };
constexpr uint32_t kLowPowerCapKhz[2]      = { 2112000u, 2131200u };

constexpr uint32_t kInteractiveThreshold = 512u;
constexpr uint32_t kInteractiveMax       = 1024u;
constexpr uint32_t kHandoffBoost         = 384u;
constexpr uint32_t kRapidWakeBoost       = 256u;

// 2^(-k/32), 2^(-k/1024), 2^(-k/32768) in Q30 (k = 0..31) for exact integer exponential decay.
constexpr uint32_t kHalf32[32] = {
    1073741824u, 1050733751u, 1028218693u, 1006186087u, 984625594u, 963527098u, 942880699u, 922676710u,
     902905651u,  883558244u,  864625413u,  846098274u, 827968132u, 810226483u, 792865000u, 775875538u,
     759250125u,  742980960u,  727060411u,  711481005u, 696235434u, 681316545u, 666717336u, 652430958u,
     638450708u,  624770026u,  611382493u,  598281827u, 585461881u, 572916640u, 560640218u, 548626854u,
};
constexpr uint32_t kHalf1024[32] = {
    1073741824u, 1073015252u, 1072289173u, 1071563584u, 1070838486u, 1070113879u, 1069389763u, 1068666136u,
    1067942999u, 1067220351u, 1066498193u, 1065776523u, 1065055341u, 1064334647u, 1063614442u, 1062894723u,
    1062175491u, 1061456746u, 1060738488u, 1060020715u, 1059303428u, 1058586627u, 1057870310u, 1057154479u,
    1056439131u, 1055724268u, 1055009888u, 1054295992u, 1053582579u, 1052869649u, 1052157201u, 1051445235u,
};
constexpr uint32_t kHalf32768[32] = {
    1073741824u, 1073719111u, 1073696399u, 1073673687u, 1073650976u, 1073628265u, 1073605554u, 1073582844u,
    1073560135u, 1073537426u, 1073514718u, 1073492010u, 1073469302u, 1073446595u, 1073423888u, 1073401182u,
    1073378477u, 1073355772u, 1073333067u, 1073310363u, 1073287659u, 1073264956u, 1073242253u, 1073219551u,
    1073196849u, 1073174148u, 1073151447u, 1073128747u, 1073106047u, 1073083348u, 1073060649u, 1073037950u,
};

inline uint64_t remains(uint64_t dt, uint64_t halfLife) {
    if (!halfLife) return 0;
    uint64_t halvings = dt / halfLife;
    if (halvings >= kFracBits) return 0;
    uint64_t step = ((dt - halvings * halfLife) * 32768ULL + halfLife / 2ULL) / halfLife;
    if (step >= 32768ULL) {
        step = 0;
        ++halvings;
    }
    uint64_t f = kHalf32[step >> 10];
    f = (f * kHalf1024[(step >> 5) & 31u] + kOneFrac / 2ULL) >> kFracBits;
    f = (f * kHalf32768[step & 31u] + kOneFrac / 2ULL) >> kFracBits;
    return f >> halvings;
}

inline uint32_t grow(uint32_t util, uint32_t one, uint64_t f) {
    return one - uint32_t((uint64_t(one - util) * f + kOneFrac / 2ULL) >> kFracBits);
}

inline uint32_t fade(uint32_t util, uint64_t f) {
    return uint32_t((uint64_t(util) * f + kOneFrac / 2ULL) >> kFracBits);
}

inline uint32_t moveToward(uint32_t util, uint32_t target, uint64_t f) {
    const uint64_t num = uint64_t(util) * f + uint64_t(target) * (kOneFrac - f) + kOneFrac / 2ULL;
    return uint32_t(num >> kFracBits);
}

// Per-thread state stored directly in XNU's 64-byte perfcontrol_state slot.
struct ThreadLoad {
    uint64_t stamp;   // Last switch timestamp (0 before first switch)
    uint32_t util;    // Wall-clock PELT (0..kUtilOne)
    uint32_t fiUtil;  // Frequency-invariant PELT (0..kUtilOne @ maxKhz)
    uint32_t fiEst;   // UTIL_EST EWMA of fiUtil (preserved across preemption, decayed on sleep)
    uint32_t pad;
};
static_assert(sizeof(ThreadLoad) <= 64, "ThreadLoad must fit XNU 64-byte perfcontrol_state");

// Per-core atomic tracking slots updated on every context switch.
struct CoreLoad {
    uint64_t slot;           // (stamp - base) << 12 | running << 11 | wall_slot
    uint64_t fiSlot;         // (stamp - base) << 12 | running << 11 | fi_slot
    uint64_t burstSlot;      // (stamp - base) << 12 | eligible << 11 | burst (0..1024)
    uint64_t rqStamp;        // Single-writer (core csw)
    uint64_t lastIdleStamp;  // Single-writer (core csw)
    uint32_t rqUtil;         // Decaying per-CPU runqueue wall util
    uint32_t rqFiUtil;       // Decaying per-CPU runqueue freq-invariant util
    bool     rqRunning;      // True when non-idle thread is on-core
};

struct OppLevel {
    uint32_t perfIndex;  // PDP SCMI fast-channel performance level
    uint32_t khz;
    uint32_t latencyUs;
};

struct DomainTable {
    OppLevel levels[kMaxOpps]{};
    unsigned count = 0u;
    uint32_t rateLimitUs = 0u;

    uint32_t maxKhz() const { return count ? levels[count - 1u].khz : 0u; }

    unsigned slowestAtLeast(uint32_t khz) const {
        if (!count) return 0u;
        for (unsigned i = 0u; i < count; ++i) {
            if (levels[i].khz >= khz) return i;
        }
        return count - 1u;
    }

    unsigned fastestAtMost(uint32_t khz) const {
        if (!count) return 0u;
        unsigned best = 0u;
        for (unsigned i = 0u; i < count; ++i) {
            if (levels[i].khz <= khz) best = i;
            else break;
        }
        return best;
    }

    uint32_t effectiveRateLimitUs(uint32_t fcRateLimitUs = 0u) const {
        if (fcRateLimitUs) return fcRateLimitUs;
        if (rateLimitUs) return rateLimitUs;
        const uint32_t lat = (count && levels[count - 1u].latencyUs) ? levels[count - 1u].latencyUs : 1000u;
        const uint32_t d = lat + (lat >> 1);
        return d ? d : 1000u;
    }
};

// Verified OPD2513 SM8850P qcom,memlat DDR and LLCC curves (from inputs/live.dts L13781-13825).
struct MemStep {
    uint32_t cpuKhz;
    uint32_t memKhz;
};

// Gold (Cluster 0, 6x M) DDR steps: up to 3686 MHz; above 3.55 GHz caps at 4224 MHz.
constexpr MemStep kDdrStepsGold[7] = {
    {  787200u,  547000u },  // 0xc0300 -> 0x858b8
    {  960000u, 1353000u },  // 0xea600 -> 0x14a528
    { 1200000u, 1555000u },  // 0x124f80 -> 0x17ba38
    { 1536000u, 2092000u },  // 0x177000 -> 0x1febe0
    { 2534400u, 3187000u },  // 0x26ac00 -> 0x30a138
    { 3552000u, 3686000u },  // 0x363300 -> 0x383e70
    { UINT32_MAX, 4224000u },
};

// Prime (Cluster 1, 2x P) DDR steps: scales to 5333 MHz LPDDR5X-10667 (0x516008 kHz).
constexpr MemStep kDdrStepsPrime[8] = {
    {  614400u,  547000u },  // 0x96000 -> 0x858b8
    {  864000u, 1353000u },  // 0xd2f00 -> 0x14a528
    { 1382400u, 2092000u },  // 0x151800 -> 0x1febe0
    { 2131200u, 3187000u },  // 0x208500 -> 0x30a138
    { 2726400u, 3686000u },  // 0x299a00 -> 0x383e70
    { 3513600u, 4224000u },  // 0x359d00 -> 0x407400
    { 3916800u, 4780000u },  // 0x3bc400 -> 0x48efe0
    { UINT32_MAX, 5333000u }, // 0x3fde00+ -> 0x516008 (LPDDR5X-10667)
};

// LLCC frequency steps (Gold up to 933 MHz, Prime up to 1350 MHz).
constexpr MemStep kLlccStepsGold[6] = {
    {  787200u, 282000u },   // 0x44d90
    {  960000u, 350000u },   // 0x55730
    { 1536000u, 533000u },   // 0x82208
    { 2534400u, 806000u },   // 0xc4c70
    { 3552000u, 933000u },   // 0xe3c88
    { UINT32_MAX, 1066000u },
};

constexpr MemStep kLlccStepsPrime[8] = {
    {  614400u,  282000u },  // 0x44d90
    {  864000u,  350000u },  // 0x55730
    { 1382400u,  533000u },  // 0x82208
    { 2131200u,  806000u },  // 0xc4c70
    { 2726400u,  933000u },  // 0xe3c88
    { 3513600u, 1066000u },  // 0x104410
    { 3916800u, 1211000u },  // 0x127a78
    { UINT32_MAX, 1350000u }, // 0x149970
};

constexpr uint32_t ddrFreqKhzForCpu(unsigned domain, uint32_t cpuKhz) {
    const MemStep *s = (domain == 0u) ? kDdrStepsGold : kDdrStepsPrime;
    while (s->cpuKhz < cpuKhz) ++s;
    return s->memKhz;
}

// Per-channel DDR peak bandwidth in kB/s (qcom,bus-width = 4 bytes from live.dts L13711).
constexpr uint32_t ddrChannelKbpsForCpu(unsigned domain, uint32_t cpuKhz) {
    return ddrFreqKhzForCpu(domain, cpuKhz) * 4u;
}

constexpr uint32_t llccFreqKhzForCpu(unsigned domain, uint32_t cpuKhz) {
    const MemStep *s = (domain == 0u) ? kLlccStepsGold : kLlccStepsPrime;
    while (s->cpuKhz < cpuKhz) ++s;
    return s->memKhz;
}

constexpr uint32_t targetPermilleForMode(PerfMode mode, bool sysLpm) {
    if (mode == PerfMode::PowerSave || (mode == PerfMode::Balanced && sysLpm)) return 850u;
    if (mode == PerfMode::Performance) return 720u;
    if (mode == PerfMode::Extreme) return 650u;
    return 800u; // Balanced: standard Linux schedutil 25% headroom (1000/800 = 1.25x)
}

constexpr uint32_t saturationPermilleForMode(PerfMode mode, bool sysLpm) {
    if (mode == PerfMode::PowerSave || (mode == PerfMode::Balanced && sysLpm)) return 940u;
    if (mode == PerfMode::Performance) return 850u;
    if (mode == PerfMode::Extreme) return 750u;
    return 900u;
}

constexpr uint32_t effectiveCeilingKhz(unsigned domain, uint32_t maxKhz, uint32_t thermalCapKhz,
                                       uint32_t userCapKhz, PerfMode mode, bool sysLpm) {
    uint32_t cap = maxKhz;
    if (thermalCapKhz && thermalCapKhz < cap) cap = thermalCapKhz;
    if (userCapKhz && userCapKhz < cap) cap = userCapKhz;
    const bool lpmActive = (mode == PerfMode::PowerSave) || (mode == PerfMode::Balanced && sysLpm);
    if (lpmActive) {
        const uint32_t lpmCap = kLowPowerCapKhz[domain ? 1u : 0u];
        if (lpmCap < cap) cap = lpmCap;
    }
    return cap;
}

class Tracker {
public:
    uint64_t halfLife = 0;           // 32 ms in mach_absolute_time units
    uint64_t base = 0;               // Epoch timestamp before first csw
    uint64_t inputBoostUntilAbs = 0; // Touch/keyboard/trackpad boost deadline
    uint64_t gpuBoostUntilAbs = 0;   // Heavy GPU activity CPU helper deadline
    bool     storageBusy = false;    // UFS 4.1 in-flight command boost
    CoreLoad cores[kMaxCores]{};

    void boostInput(uint64_t now, uint64_t durationAbs) {
        if (!durationAbs) return;
        const uint64_t until = now + durationAbs;
        uint64_t prev = __atomic_load_n(&inputBoostUntilAbs, __ATOMIC_RELAXED);
        while (until > prev &&
               !__atomic_compare_exchange_n(&inputBoostUntilAbs, &prev, until, true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }

    void boostGpu(uint64_t now, uint64_t durationAbs) {
        if (!durationAbs) return;
        const uint64_t until = now + durationAbs;
        uint64_t prev = __atomic_load_n(&gpuBoostUntilAbs, __ATOMIC_RELAXED);
        while (until > prev &&
               !__atomic_compare_exchange_n(&gpuBoostUntilAbs, &prev, until, true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }

    void setStorageBusy(bool busy) {
        __atomic_store_n(&storageBusy, busy, __ATOMIC_RELEASE);
    }

    // Called from XNU sched_perfcontrol csw callback (interrupts disabled).
    // IMPORTANT (per Codex sched-review/cpu):
    //   - XNU passes non-null perfcontrol_state for idle threads too; callers MUST check thread
    //     class and pass nullptr for idle threads.
    //   - `onWait` must be the full runnable wait duration (oncore), NOT same-priority csw wait.
    void contextSwitch(unsigned cpu, uint64_t now, ThreadLoad *off, ThreadLoad *on,
                       uint32_t curKhz, uint32_t maxKhz, bool floorEligible, uint64_t onWait) {
        if (cpu >= kMaxCores) return;
        CoreLoad &core = cores[cpu];
        const uint32_t scale =
            (maxKhz && curKhz) ? (curKhz >= maxKhz ? kUtilOne : uint32_t(uint64_t(kUtilOne) * curKhz / maxKhz))
                               : kUtilOne;

        // Per-CPU decaying runqueue busy utilization preserves demand across rapid multi-thread handoffs.
        if (core.rqStamp && now > core.rqStamp) {
            const uint64_t rf = remains(now - core.rqStamp, halfLife);
            if (off != nullptr || core.rqRunning) {
                core.rqUtil = grow(core.rqUtil, kUtilOne, rf);
                core.rqFiUtil = moveToward(core.rqFiUtil, scale, rf);
            } else {
                core.rqUtil = fade(core.rqUtil, rf);
                core.rqFiUtil = fade(core.rqFiUtil, rf);
            }
        }
        core.rqStamp = now;
        core.rqRunning = (on != nullptr);
        const uint32_t rqWallSlot = core.rqUtil >> 10;
        const uint32_t rqFiSlot = core.rqFiUtil >> 10;

        uint32_t leftWall = 0u, leftFi = 0u;
        if (off) {
            if (off->stamp && now > off->stamp) {
                const uint64_t f = remains(now - off->stamp, halfLife);
                off->util = grow(off->util, kUtilOne, f);
                off->fiUtil = moveToward(off->fiUtil, scale, f);
            }
            off->stamp = now;
            if (off->fiUtil > off->fiEst) off->fiEst = off->fiUtil;
            leftWall = off->util >> 10;
            leftFi = off->fiUtil >> 10;
        }

        const uint64_t since = (now > base) ? (now - base) : 0ULL;
        const uint64_t prevBurstSlot = __atomic_load_n(&core.burstSlot, __ATOMIC_RELAXED);
        const uint64_t bStamp = base + (prevBurstSlot >> 12);
        uint32_t burst = uint32_t(prevBurstSlot & 2047u);
        if (!off && on && halfLife && core.lastIdleStamp && now >= core.lastIdleStamp &&
            (now - core.lastIdleStamp) >= (halfLife >> 4)) {
            // Clear stale burst score after >= 2 ms idle so periodic background timers never hold floor.
            burst = 0u;
        } else if (halfLife && now > bStamp) {
            burst = fade(burst, remains(now - bStamp, halfLife >> 2));
        }
        if (on && floorEligible) {
            if (off) {
                burst += kHandoffBoost;
            } else if (halfLife && core.lastIdleStamp && now >= core.lastIdleStamp &&
                       (now - core.lastIdleStamp) < (halfLife >> 5)) {
                burst += kRapidWakeBoost;
            }
        }
        if (burst > kInteractiveMax) burst = kInteractiveMax;
        const uint64_t burstActive = (on && floorEligible) ? (1ULL << 11) : 0ULL;
        __atomic_store_n(&core.burstSlot, (since << 12) | burstActive | burst, __ATOMIC_RELAXED);

        const uint32_t idleWall = (rqWallSlot > leftWall) ? rqWallSlot : leftWall;
        const uint32_t idleFi = (rqFiSlot > leftFi) ? rqFiSlot : leftFi;
        uint64_t slot = (since << 12) | idleWall;
        uint64_t fiSlot = (since << 12) | idleFi;
        if (on) {
            core.lastIdleStamp = 0;
            if (!on->stamp) {
                on->util = kUtilOne / 2u;
                on->fiUtil = kUtilOne / 2u;
            } else if (now > on->stamp) {
                const uint64_t offDt = now - on->stamp;
                const uint64_t f = remains(offDt, halfLife);
                on->util = fade(on->util, f);
                on->fiUtil = fade(on->fiUtil, f);
                // Only decay UTIL_EST when the thread actually slept (off-core time > runnable wait).
                // Short sleeps decay gently (25% step toward fiUtil); long sleeps (>= 4*halfLife, e.g.
                // 128 ms..10 s) decay exponentially with an 8*halfLife (256 ms) half-life so a waking
                // background thread never inherits stale full-clock demand after a multi-second sleep.
                if (offDt > onWait && on->fiEst > on->fiUtil) {
                    const uint64_t sleepDt = offDt - onWait;
                    if (halfLife && sleepDt >= (halfLife << 2)) {
                        const uint64_t sf = remains(sleepDt, halfLife << 3);
                        on->fiEst = fade(on->fiEst, sf);
                        if (on->fiEst < on->fiUtil) on->fiEst = on->fiUtil;
                    } else {
                        const uint32_t diff = on->fiEst - on->fiUtil;
                        if (diff >= kUtilOne / 100u) on->fiEst -= diff >> 2;
                    }
                }
            }
            on->stamp = now;
            const uint32_t activeFi = (on->fiEst > on->fiUtil) ? on->fiEst : on->fiUtil;
            const uint32_t inWallSlot = on->util >> 10;
            const uint32_t inFiSlot = activeFi >> 10;
            const uint32_t effWall = (idleWall > inWallSlot) ? idleWall : inWallSlot;
            const uint32_t effFi = (idleFi > inFiSlot) ? idleFi : inFiSlot;
            slot = (since << 12) | (1ULL << 11) | effWall;
            fiSlot = (since << 12) | (1ULL << 11) | effFi;
        } else {
            core.lastIdleStamp = now;
        }
        __atomic_store_n(&core.slot, slot, __ATOMIC_RELAXED);
        __atomic_store_n(&core.fiSlot, fiSlot, __ATOMIC_RELAXED);
    }

    uint32_t liveCoreKhz(unsigned cpu, uint64_t now, uint32_t curKhz, uint32_t maxKhz,
                         PerfMode mode, bool sysLpm) const {
        if (cpu >= kMaxCores || !maxKhz) return 0u;
        const uint32_t targetPm = targetPermilleForMode(mode, sysLpm);
        const uint32_t satPm = saturationPermilleForMode(mode, sysLpm);
        const CoreLoad &core = cores[cpu];
        const uint64_t slot = __atomic_load_n(&core.slot, __ATOMIC_RELAXED);
        const uint64_t fiSlot = __atomic_load_n(&core.fiSlot, __ATOMIC_RELAXED);

        const uint64_t wStamp = base + (slot >> 12);
        const uint32_t wUtil0 = uint32_t(slot & 2047u);
        const uint64_t wf = (now > wStamp) ? remains(now - wStamp, halfLife) : kOneFrac;
        const uint32_t wall = (slot >> 11 & 1ULL) ? grow(wUtil0, kSlotOne, wf) : fade(wUtil0, wf);
        if (wall * 1000u >= satPm * kSlotOne) return maxKhz;

        const uint32_t effCur = curKhz ? curKhz : maxKhz;
        const uint32_t wallKhz = uint32_t(uint64_t(effCur) * wall * 1000ULL / (uint64_t(targetPm) * kSlotOne));

        const uint64_t fStamp = base + (fiSlot >> 12);
        const uint32_t fUtil0 = uint32_t(fiSlot & 2047u);
        const uint64_t ff = (now > fStamp) ? remains(now - fStamp, halfLife) : kOneFrac;
        uint32_t fi = 0u;
        if (fiSlot >> 11 & 1ULL) {
            const uint32_t scaleSlot =
                curKhz ? (curKhz >= maxKhz ? kSlotOne : uint32_t(uint64_t(kSlotOne) * curKhz / maxKhz)) : kSlotOne;
            const uint32_t moved = moveToward(fUtil0, scaleSlot, ff);
            fi = (moved > fUtil0) ? moved : fUtil0;
        } else {
            fi = fade(fUtil0, ff);
        }
        const uint32_t fiKhz = uint32_t(uint64_t(maxKhz) * fi * 1000ULL / (uint64_t(targetPm) * kSlotOne));
        const uint32_t req = (wallKhz > fiKhz) ? wallKhz : fiKhz;
        return (req > maxKhz) ? maxKhz : req;
    }

    uint32_t domainInteractiveFloorKhz(unsigned domain, uint64_t coreMask, uint64_t now) const {
        if (!halfLife) return 0u;
        for (uint64_t m = coreMask; m; m &= m - 1ULL) {
            const unsigned cpu = unsigned(__builtin_ctzll(m));
            if (cpu >= kMaxCores) continue;
            const uint64_t slot = __atomic_load_n(&cores[cpu].slot, __ATOMIC_RELAXED);
            if (!(slot >> 11 & 1ULL)) continue;
            const uint64_t bSlot = __atomic_load_n(&cores[cpu].burstSlot, __ATOMIC_RELAXED);
            if (!(bSlot >> 11 & 1ULL)) continue;
            uint32_t burst = uint32_t(bSlot & 2047u);
            if (!burst) continue;
            const uint64_t bStamp = base + (bSlot >> 12);
            if (now > bStamp) burst = fade(burst, remains(now - bStamp, halfLife >> 2));
            if (burst >= kInteractiveThreshold) return kInteractiveFloorKhz[domain ? 1u : 0u];
        }
        return 0u;
    }

    uint32_t domainBoostFloorKhz(unsigned domain, uint64_t now, PerfMode mode, bool sysLpm) const {
        const unsigned d = domain ? 1u : 0u;
        const bool lpmActive = (mode == PerfMode::PowerSave) || (mode == PerfMode::Balanced && sysLpm);
        uint32_t floor = 0u;
        if (__atomic_load_n(&storageBusy, __ATOMIC_ACQUIRE) && !lpmActive) {
            floor = kStorageBoostKhz[d];
        }
        const uint64_t inUntil = __atomic_load_n(&inputBoostUntilAbs, __ATOMIC_ACQUIRE);
        if (inUntil && now < inUntil) {
            const uint32_t inKhz = lpmActive ? kInputBoostLpmKhz[d]
                                 : (mode >= PerfMode::Performance ? kInputBoostPerfKhz[d] : kInputBoostBalKhz[d]);
            if (inKhz > floor) floor = inKhz;
        }
        const uint64_t gpuUntil = __atomic_load_n(&gpuBoostUntilAbs, __ATOMIC_ACQUIRE);
        if (gpuUntil && now < gpuUntil && !lpmActive) {
            const uint32_t gKhz = (mode >= PerfMode::Performance) ? kInputBoostPerfKhz[d] : kInputBoostBalKhz[d];
            if (gKhz > floor) floor = gKhz;
        }
        return floor;
    }

    uint32_t domainTargetKhz(unsigned domain, uint64_t coreMask, uint64_t now,
                             uint32_t curKhz, uint32_t maxKhz,
                             uint32_t thermalCapKhz, uint32_t userCapKhz,
                             PerfMode mode, bool sysLpm) const {
        const uint32_t cap = effectiveCeilingKhz(domain, maxKhz, thermalCapKhz, userCapKhz, mode, sysLpm);
        // Extreme mode pins 2x Prime cluster (domain 1) to effective thermal ceiling for zero dispatch latency.
        if (mode == PerfMode::Extreme && domain == 1u) return cap;

        uint32_t peak = 0u;
        for (uint64_t m = coreMask; m; m &= m - 1ULL) {
            const unsigned cpu = unsigned(__builtin_ctzll(m));
            const uint32_t req = liveCoreKhz(cpu, now, curKhz, maxKhz, mode, sysLpm);
            if (req > peak) peak = req;
        }
        const uint32_t burstFloor = domainInteractiveFloorKhz(domain, coreMask, now);
        const uint32_t boostFloor = domainBoostFloorKhz(domain, now, mode, sysLpm);
        uint32_t demand = peak;
        if (burstFloor > demand) demand = burstFloor;
        if (boostFloor > demand) demand = boostFloor;
        return (cap && demand > cap) ? cap : demand;
    }
};

enum class CommitKind : uint8_t {
    Demand   = 0,  // Normal csw update (rise or fall, subject to rateLimitAbs)
    RiseOnly = 1,  // QUANTUM_EXPIRY / boost (never lowers clock)
    Clamp    = 2,  // New thermal/LPM ceiling (bypasses rateLimitAbs immediately)
};

struct DomainController {
    uint64_t rateLimitAbs = 0;
    uint64_t lastUpdateAbs = 0;
    uint32_t curLevelIdx = 0;
    uint32_t maxLevelIdx = 0;

    bool rateLimitReady(uint64_t now) const {
        const uint64_t prev = __atomic_load_n(&lastUpdateAbs, __ATOMIC_ACQUIRE);
        return !prev || (now >= prev && (now - prev) >= rateLimitAbs);
    }

    unsigned clampIdx(unsigned target) const {
        const uint32_t cap = __atomic_load_n(&maxLevelIdx, __ATOMIC_ACQUIRE);
        return (target > cap) ? cap : target;
    }

    template <typename WriteFn>
    int commit(const DomainTable &dom, unsigned targetIdx, uint64_t now, CommitKind kind, WriteFn &&writePerf) {
        if (!dom.count) return -1;
        if (targetIdx >= dom.count) targetIdx = dom.count - 1u;
        targetIdx = clampIdx(targetIdx);
        const unsigned cur = __atomic_load_n(&curLevelIdx, __ATOMIC_RELAXED);
        if (kind == CommitKind::RiseOnly && targetIdx <= cur) return -1;
        if (kind == CommitKind::Demand && targetIdx == cur) return -1;
        if (kind == CommitKind::Clamp && targetIdx >= cur) return -1;
        if (kind != CommitKind::Clamp && !rateLimitReady(now)) return -1;
        if (!writePerf(dom.levels[targetIdx].perfIndex)) return -1;
        __atomic_store_n(&lastUpdateAbs, now, __ATOMIC_RELEASE);
        __atomic_store_n(&curLevelIdx, uint32_t(targetIdx), __ATOMIC_RELEASE);
        return int(targetIdx);
    }
};

// Audit Fix (Codex sched-review/cpu): Cluster-level single-owner serialized commit controller.
// Guarantees:
//   1. Thermal/LPM ceiling updates bump `generation`, discarding any stale/queued demand so an
//      earlier 3628.8 MHz decision can NEVER overwrite a newer 960 MHz thermal cap or regress time.
//   2. Ceiling uses `fastestAtMost` (floor, never rounding up above thermal limit); demand uses
//      `slowestAtLeast` (ceil), then clamps by `maxLevelIdx`.
//   3. A ceiling strictly below `dom.levels[0].khz` (or 0) returns `UnsatisfiableCap` and halts
//      upscales explicitly rather than silently exceeding the limit.
//   4. Rate-limited demand (especially last-core-going-idle) returns `Deferred` with an Alarm
//      token; firing the alarm recomputes fresh demand at deadline and rejects early/stale tokens.
enum class CommitStatus : uint8_t {
    Applied          = 0,
    Unchanged        = 1,
    Deferred         = 2,
    Stale            = 3,
    UnsatisfiableCap = 4,
    IoFailed         = 5,
};

struct DemandRequest {
    uint64_t generation;
    uint64_t stampAbs;
    uint64_t serial;
    uint32_t khz;
};

struct DeferAlarm {
    uint64_t generation;
    uint64_t serial;
    uint64_t deadlineAbs;
};

class ClusterOwner {
public:
    bool init(const DomainTable &table, unsigned initialIdx, uint64_t rateLimitAbs) {
        if (!table.count || table.count > kMaxOpps || initialIdx >= table.count) return false;
        for (unsigned i = 1u; i < table.count; ++i) {
            if (table.levels[i - 1u].khz >= table.levels[i].khz) return false;
        }
        dom_ = table;
        dc_ = {};
        dc_.maxLevelIdx = table.count - 1u;
        dc_.curLevelIdx = initialIdx;
        dc_.rateLimitAbs = rateLimitAbs;
        nowAbs_ = 0ULL;
        generation_ = 1ULL;
        serial_ = 0ULL;
        dueAbs_ = 0ULL;
        halted_ = false;
        return true;
    }

    uint64_t generation() const { return generation_; }
    uint64_t lastCommitAbs() const { return dc_.lastUpdateAbs; }
    uint32_t currentKhz() const { return dom_.count ? dom_.levels[dc_.curLevelIdx].khz : 0u; }
    uint32_t capKhz() const { return dom_.count ? dom_.levels[dc_.maxLevelIdx].khz : 0u; }
    bool     halted() const { return halted_; }
    DeferAlarm alarm() const { return {generation_, serial_, dueAbs_}; }

    template <typename WriteFn>
    CommitStatus setCeiling(uint64_t nowAbs, uint32_t limitKhz, WriteFn &&writePerf) {
        if (halted_) return CommitStatus::UnsatisfiableCap;
        if (!nowAbs || nowAbs < nowAbs_) return CommitStatus::Stale;
        nowAbs_ = nowAbs;
        const uint64_t pending = dueAbs_;
        ++generation_;
        dueAbs_ = 0ULL;
        serial_ = 0ULL;
        if (!limitKhz || limitKhz < dom_.levels[0].khz) {
            halted_ = true;
            return CommitStatus::UnsatisfiableCap;
        }
        dc_.maxLevelIdx = dom_.fastestAtMost(limitKhz);
        CommitStatus st = CommitStatus::Unchanged;
        if (dc_.curLevelIdx > dc_.maxLevelIdx) {
            const int rc = dc_.commit(dom_, dc_.maxLevelIdx, nowAbs_, CommitKind::Clamp, writePerf);
            if (rc < 0) {
                halted_ = true;
                return CommitStatus::IoFailed;
            }
            st = CommitStatus::Applied;
        }
        // Preserve pending deferred idle/drop re-evaluation with a fresh token without losing deadline.
        if (pending && !halted_) {
            dueAbs_ = (st == CommitStatus::Applied) ? (nowAbs_ + dc_.rateLimitAbs) : pending;
            if (dueAbs_ < nowAbs_) dueAbs_ = nowAbs_;
        }
        return st;
    }

    template <typename WriteFn>
    CommitStatus submitDemand(const DemandRequest &req, WriteFn &&writePerf) {
        if (halted_) return CommitStatus::UnsatisfiableCap;
        if (!req.stampAbs || req.stampAbs < nowAbs_ ||
            req.generation != generation_ || req.serial <= serial_) {
            return CommitStatus::Stale;
        }
        nowAbs_ = req.stampAbs;
        serial_ = req.serial;
        dueAbs_ = 0ULL;
        const unsigned idx = dc_.clampIdx(dom_.slowestAtLeast(req.khz));
        if (idx == dc_.curLevelIdx) return CommitStatus::Unchanged;
        if (!dc_.rateLimitReady(nowAbs_)) {
            dueAbs_ = dc_.lastUpdateAbs + dc_.rateLimitAbs;
            return CommitStatus::Deferred;
        }
        const int rc = dc_.commit(dom_, idx, nowAbs_, CommitKind::Demand, writePerf);
        if (rc < 0) {
            halted_ = true;
            return CommitStatus::IoFailed;
        }
        return CommitStatus::Applied;
    }

    // Timer callback must supply a freshly recomputed demand kHz, never replaying an old value.
    template <typename WriteFn>
    CommitStatus fireAlarm(const DeferAlarm &a, uint64_t nowAbs, uint32_t freshKhz, WriteFn &&writePerf) {
        if (halted_) return CommitStatus::UnsatisfiableCap;
        if (!dueAbs_ || a.generation != generation_ || a.serial != serial_ ||
            a.deadlineAbs != dueAbs_ || nowAbs < dueAbs_) {
            return CommitStatus::Stale;
        }
        return submitDemand({generation_, nowAbs, serial_ + 1ULL, freshKhz}, writePerf);
    }

private:
    DomainTable      dom_{};
    DomainController dc_{};
    uint64_t         nowAbs_ = 0ULL;
    uint64_t         generation_ = 1ULL;
    uint64_t         serial_ = 0ULL;
    uint64_t         dueAbs_ = 0ULL;
    bool             halted_ = false;
};

}  // namespace iceland::cpu_pelt
