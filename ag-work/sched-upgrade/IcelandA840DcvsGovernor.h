// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 (SM8850P / gen8_2_1) Deadline-Aware + Multi-Window GPU DCVS Governor
//
// Upgrades IcelandGpuPower.cpp's pure busy-percentage reactive DCVS with:
//   1. Frame-deadline frequency demand (since, done, due, period): eliminates the classic
//      "9 ms @ 600 MHz -> locked to 60 fps @ 54% busy" trap at 120/144 Hz refresh rates.
//   2. Unhurried video cadence detector (SlowFrames): keeps 24/30/60 fps video decoding
//      efficient instead of pinning 1200 MHz.
//   3. Sustained-late fallback (LateFrames -> deaf window):
//      - At full clock (1200 MHz, zero headroom), `soonestNs > dueNs` slides `byNs` to the
//        next refresh immediately (no headroom left to chase, so `late_` stays 0).
//      - Below full clock (e.g. 646 MHz where 1200 MHz could theoretically meet `dueNs`, so
//        `byNs == dueNs`), `LateFrames` (8) consecutive misses enter a 1 s deaf fallback so
//        external/CPU-stalled frames do not waste power chasing an unreachable deadline.
//   4. Headless Metal compute mode (BusyAlone = 450 permille): avoids CPU stalling behind
//      a throttled GPU when no display frame has been presented recently.
//   5. Multi-client CeilingSlots (thermal, power profile, battery, user): lowest non-zero
//      slot always wins so no caller can override a thermal or battery limit.
//   6. Exact OPD2513 18-level Adreno 840 OPP table (160..1200 MHz) & LPDDR5X BW table
//      matching UniXNU-iceland/package/adreno840/IcelandHfi.c verbatim.
//
// Audit Fixes Applied (per Codex sched-review/gpu):
//   - Rejects no-deadline (`dueNs == 0`), out-of-order (`sinceNs < lastFrameSince_`), and
//     mid-frame clock-changed samples; deducts overlapping frame execution time cleanly.
//   - Explicit `onWake()` clears all stale pre-sleep window/frame history.
//   - Supports runtime shortened HFI OPP tables (`activeMaxLevel`) and reports below-min
//     non-zero ceilings (< 160 MHz) via `Decision::capUnsatisfiable`.
//   - Disables extra DDR bandwidth uplift whenever thermal sensors are unhealthy/missing
//     or a thermal ceiling slot is active.
//
// Freestanding, zero-float, zero-heap.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace iceland::a840_dcvs {

enum class PerfMode : uint32_t {
    PowerSave   = 0u,
    Balanced    = 1u,
    Performance = 2u,
    Extreme     = 3u,
};

struct GpuOpp {
    uint32_t khz;
    uint16_t vlvl;
    uint16_t bw;
};

// Exact OPD2513 Adreno 840 OPP table from UniXNU-iceland/package/adreno840/IcelandHfi.c.
constexpr unsigned kGpuLevels = 19u; // Index 0 = off, 1..18 = active OPPs (160..1200 MHz)
constexpr GpuOpp kA840Opps[kGpuLevels] = {
    {       0u,     0u,  0u },
    {  160000u,  0x32u,  1u }, // L1
    {  191000u,  0x33u,  2u }, // L2
    {  222000u,  0x34u,  2u }, // L3
    {  282000u,  0x36u,  2u }, // L4
    {  342000u,  0x38u,  2u }, // L5  (standby)
    {  382000u,  0x3cu,  2u }, // L6  (LPM touch floor)
    {  422000u,  0x40u,  3u }, // L7
    {  461000u,  0x4cu,  3u }, // L8
    {  500000u,  0x50u,  3u }, // L9
    {  539000u,  0x60u,  3u }, // L10
    {  578000u,  0x80u,  3u }, // L11 (emergency thermal floor)
    {  646000u,  0x90u,  5u }, // L12 (Balanced UI resume / LPM cap)
    {  726000u,  0xc0u,  5u }, // L13
    {  826000u,  0xe0u,  7u }, // L14 (warm thermal floor)
    {  902000u, 0x100u,  7u }, // L15
    {  967000u, 0x140u,  7u }, // L16 (sustained gaming / Performance UI floor)
    { 1050000u, 0x1a0u,  9u }, // L17
    { 1200000u, 0x1c0u, 11u }, // L18 (peak 1200 MHz, 83.3 GB/s BW11)
};

constexpr unsigned kMinLevel    = 1u;
constexpr unsigned kMaxLevel    = kGpuLevels - 1u;
constexpr unsigned kLpmCapLevel = 12u; // 646 MHz

inline unsigned levelForKhz(uint32_t khz, unsigned minLvl = kMinLevel, unsigned maxLvl = kMaxLevel) {
    if (minLvl < kMinLevel) minLvl = kMinLevel;
    if (maxLvl > kMaxLevel) maxLvl = kMaxLevel;
    if (minLvl > maxLvl) return maxLvl;
    for (unsigned l = minLvl; l <= maxLvl; ++l) {
        if (kA840Opps[l].khz >= khz) return l;
    }
    return maxLvl;
}

inline unsigned levelAtMostKhz(uint32_t khz, unsigned minLvl = kMinLevel, unsigned maxLvl = kMaxLevel) {
    if (minLvl < kMinLevel) minLvl = kMinLevel;
    if (maxLvl > kMaxLevel) maxLvl = kMaxLevel;
    if (minLvl > maxLvl) return minLvl;
    unsigned best = minLvl;
    for (unsigned l = minLvl; l <= maxLvl; ++l) {
        if (kA840Opps[l].khz <= khz) best = l;
        else break;
    }
    return best;
}

// Multi-client GPU ceiling arbitration (thermal, power profile, battery shell, user).
// Lowest non-zero kHz always wins; clearing one slot preserves all other active limits.
enum CeilingClient : unsigned {
    kCeilingThermal = 0u,
    kCeilingPolicy  = 1u,
    kCeilingBattery = 2u,
    kCeilingUser    = 3u,
    kCeilingClients = 4u,
};

struct CeilingSlots {
    uint32_t khz[kCeilingClients]{};
    uint32_t effectiveKhz = 0u; // 0 = uncapped

    bool set(unsigned client, uint32_t limitKhz, bool *changed = nullptr) {
        if (changed) *changed = false;
        if (client >= kCeilingClients) return false;
        khz[client] = limitKhz;
        uint32_t lowest = 0u;
        for (uint32_t v : khz) {
            if (v && (!lowest || v < lowest)) lowest = v;
        }
        if (changed) *changed = (lowest != effectiveKhz);
        effectiveKhz = lowest;
        return true;
    }

    unsigned holder() const {
        if (!effectiveKhz) return kCeilingClients;
        for (unsigned i = 0u; i < kCeilingClients; ++i) {
            if (khz[i] == effectiveKhz) return i;
        }
        return kCeilingClients;
    }
};

struct Decision {
    uint32_t level;
    uint32_t khz;
    uint32_t bwLevel;
    uint32_t rawDemandKhz;
    bool     deadlineDriven;
    bool     capUnsatisfiable;
};

class A840Governor {
public:
    enum : uint32_t {
        BusyTargetBalanced  = 750u,  // 120/144 Hz sweet spot (25% headroom)
        BusyTargetPerf      = 650u,  // Aggressive Performance/Extreme ramp
        BusyTargetLpm       = 820u,  // PowerSave / LPM conservative ramp
        BusyAlone           = 450u,  // Headless Metal compute: keep GPU <50% of CPU wait
        BusyFull            = 900u,  // Saturated window -> jump 2x
        FrameMarginPermille = 1100u, // +10% safety margin on frame cycle estimate
        Windows             = 6u,
        LateFrames          = 8u,    // Consecutive misses with headroom -> deaf 1s
        SlowFrames          = 8u,    // Unhurried cadence detector (24/30/60 fps video)
        ResumeKhz           = 646000u, // L12: full 3392x2400 desktop frame inside 120 Hz budget
    };
    static constexpr uint64_t kGiveUpNs = 1000000000ULL;
    static constexpr uint64_t kAloneNs  =   70000000ULL; // 70 ms without display frame -> compute mode

    void reset() {
        for (Ask &a : asks_) a = {0u, 0u};
        next_ = 0u;
        resuming_ = false;
        frameAskKhz_ = 0u;
        late_ = 0u;
        lastFrameSince_ = 0ULL;
        lastFrameDone_ = 0ULL;
        lastShownNs_ = 0ULL;
        slow_ = 0u;
        unhurried_ = false;
        deaf_ = false;
        deafUntilNs_ = 0ULL;
    }

    // Clear stale pre-sleep window and frame history when waking from system/panel sleep.
    void onWake() { reset(); }

    // Record a completed display frame or video encode frame timestamp (ns).
    void noteShown(uint64_t doneNs) {
        uint64_t cur = __atomic_load_n(&lastShownNs_, __ATOMIC_RELAXED);
        while (doneNs > cur &&
               !__atomic_compare_exchange_n(&lastShownNs_, &cur, doneNs, true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }

    // Feed a serialized display frame timing sample:
    //   khz          - GPU frequency during frame (0 or clockChanged=true if clock changed mid-frame)
    //   topKhz       - current ceiling kHz (e.g. 1200000)
    //   sinceNs      - GPU frame start timestamp (must be non-decreasing across calls)
    //   doneNs       - GPU frame completion timestamp
    //   dueNs        - target VSync presentation deadline (0 = no deadline -> ignored)
    //   periodNs     - active panel refresh period (e.g. 8,333,333 ns @ 120 Hz, 6,944,444 ns @ 144 Hz)
    //   clockChanged - true if a DCVS frequency change occurred while this frame ran
    void noteFrame(uint32_t khz, uint32_t topKhz,
                   uint64_t sinceNs, uint64_t doneNs, uint64_t dueNs, uint64_t periodNs,
                   bool clockChanged = false) {
        if (!dueNs || doneNs <= sinceNs || !periodNs || !topKhz) return;
        // Filter out-of-order frames so backward timestamps never underflow or corrupt cadence.
        if (lastFrameSince_ != 0ULL && sinceNs < lastFrameSince_) return;

        const bool apart = (lastFrameSince_ != 0ULL) && ((sinceNs - lastFrameSince_) >= (periodNs * 3ULL / 2ULL));
        lastFrameSince_ = sinceNs;

        // Deduct overlapping execution time from an earlier frame that already ran on GPU.
        uint64_t effSince = sinceNs;
        if (lastFrameDone_ != 0ULL && effSince < lastFrameDone_) {
            effSince = lastFrameDone_;
        }
        if (doneNs > lastFrameDone_) lastFrameDone_ = doneNs;

        if (!apart) {
            slow_ = (slow_ < 2u) ? 0u : (slow_ - 2u);
        } else if (slow_ < 2u * SlowFrames) {
            ++slow_;
        }
        noteShown(doneNs);

        // Invalid frequency sample (clock changed mid-frame) or fully overlapped frame: skip demand math.
        if (clockChanged || !khz || doneNs <= effSince) return;

        // Unhurried video playback (e.g. 30 fps on 120 Hz panel): allow full refresh period.
        if (apart && slow_ > SlowFrames && dueNs < effSince + periodNs &&
            __atomic_load_n(&unhurried_, __ATOMIC_ACQUIRE)) {
            dueNs = effSince + periodNs;
        }

        // Cycles spent = khz * (done - effSince) (proportional to kHz * ns).
        const uint64_t workCycles = uint64_t(khz) * (doneNs - effSince);
        const uint64_t soonestNs = effSince + workCycles / topKhz + 1ULL;
        uint64_t byNs = __atomic_load_n(&deaf_, __ATOMIC_ACQUIRE) ? (dueNs + periodNs) : dueNs;
        if (byNs < soonestNs) {
            byNs += ((soonestNs - byNs + periodNs - 1ULL) / periodNs) * periodNs;
        }

        const uint32_t late = __atomic_load_n(&late_, __ATOMIC_ACQUIRE);
        const uint32_t nextLate = (doneNs <= dueNs) ? 0u : ((late || byNs == dueNs) ? (late + 1u) : 0u);
        __atomic_store_n(&late_, nextLate, __ATOMIC_RELEASE);

        const uint64_t budgetNs = (byNs > effSince) ? (byNs - effSince) : 1ULL;
        uint64_t ask = (workCycles / budgetNs) * FrameMarginPermille / 1000ULL;
        if (ask > topKhz) ask = topKhz;

        uint32_t prev = __atomic_load_n(&frameAskKhz_, __ATOMIC_RELAXED);
        while (uint32_t(ask) > prev &&
               !__atomic_compare_exchange_n(&frameAskKhz_, &prev, uint32_t(ask), true,
                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }

    // Close one DCVS sampling window at `nowNs` with measured `curKhz` and `busyPermille` (0..1000).
    void onWindow(uint64_t nowNs, uint32_t curKhz, uint32_t busyPermille,
                  PerfMode mode = PerfMode::Balanced, bool sysLpm = false) {
        resuming_ = false;
        const uint32_t frameAsk = __atomic_exchange_n(&frameAskKhz_, 0u, __ATOMIC_ACQ_REL);
        if (__atomic_load_n(&late_, __ATOMIC_ACQUIRE) >= LateFrames) {
            deafUntilNs_ = nowNs + kGiveUpNs;
            __atomic_store_n(&late_, 0u, __ATOMIC_RELEASE);
            for (Ask &a : asks_) a.frame = 0u;
        }
        __atomic_store_n(&deaf_, nowNs < deafUntilNs_, __ATOMIC_RELEASE);
        __atomic_store_n(&unhurried_, busyPermille < 500u, __ATOMIC_RELEASE);

        const uint64_t shown = __atomic_load_n(&lastShownNs_, __ATOMIC_ACQUIRE);
        const bool headlessCompute = (shown == 0ULL) || (nowNs > shown + kAloneNs);
        uint32_t target = BusyTargetBalanced;
        if (headlessCompute) {
            target = BusyAlone;
        } else if (mode == PerfMode::PowerSave || (mode == PerfMode::Balanced && sysLpm)) {
            target = BusyTargetLpm;
        } else if (mode >= PerfMode::Performance) {
            target = BusyTargetPerf;
        }

        const uint32_t workAsk = (busyPermille >= BusyFull)
            ? (curKhz * 2u)
            : uint32_t(uint64_t(curKhz) * busyPermille / target);
        asks_[next_++ % Windows] = {workAsk, frameAsk};
    }

    // Mark GPU entered idle so next submission wakes with 2x previous ask (floor ResumeKhz).
    void onIdle() { resuming_ = true; }

    Decision evaluate(const CeilingSlots &ceilings, PerfMode mode, bool sysLpm,
                      bool uiTouchActive, uint32_t cpuMaxUtilPct,
                      unsigned activeMaxLevel = kMaxLevel,
                      bool thermalHealthy = true) const {
        uint32_t peakWork = 0u, peakFrame = 0u;
        for (const Ask &a : asks_) {
            if (a.work > peakWork) peakWork = a.work;
            if (a.frame > peakFrame) peakFrame = a.frame;
        }
        uint32_t demand = (peakWork > peakFrame) ? peakWork : peakFrame;
        const bool deadlineDriven = (peakFrame > peakWork) && !resuming_;
        if (resuming_) {
            const uint32_t boosted = demand * 2u;
            demand = (boosted > ResumeKhz) ? boosted : ResumeKhz;
        }

        unsigned topLvl = (activeMaxLevel >= kMinLevel && activeMaxLevel <= kMaxLevel)
                              ? activeMaxLevel
                              : kMaxLevel;
        const bool lpmOn = (mode == PerfMode::PowerSave) || (mode == PerfMode::Balanced && sysLpm);
        bool capUnsatisfiable = false;
        if (ceilings.effectiveKhz) {
            if (ceilings.effectiveKhz < kA840Opps[kMinLevel].khz) {
                capUnsatisfiable = true;
                topLvl = kMinLevel;
            } else {
                const unsigned cLvl = levelAtMostKhz(ceilings.effectiveKhz, kMinLevel, topLvl);
                if (cLvl < topLvl) topLvl = cLvl;
            }
        }
        if (lpmOn && kLpmCapLevel < topLvl) topLvl = kLpmCapLevel;

        unsigned floorLvl = kMinLevel;
        if (mode == PerfMode::Extreme && (demand > kA840Opps[kMinLevel].khz || uiTouchActive)) {
            floorLvl = topLvl;
        } else if (uiTouchActive) {
            floorLvl = (mode == PerfMode::Performance) ? 16u : (lpmOn ? 6u : 12u);
        }
        if (floorLvl > topLvl) floorLvl = topLvl;

        const unsigned wantLvl = levelForKhz(demand, floorLvl, topLvl);
        // Never add extra DDR bandwidth uplift when thermal sensors are missing/unhealthy or thermally capped.
        const bool thermalCapped = !thermalHealthy || (ceilings.khz[kCeilingThermal] != 0u);
        uint32_t bw = kA840Opps[wantLvl].bw;
        if (bw < 2u) bw = 2u;
        if (!lpmOn && !thermalCapped) {
            if (cpuMaxUtilPct >= 65u || mode == PerfMode::Extreme || wantLvl >= 16u) {
                if (bw < 11u) bw = 11u;
            } else if (uiTouchActive || wantLvl >= 12u) {
                const uint32_t uiBw = (mode >= PerfMode::Performance) ? 9u : 5u;
                if (bw < uiBw) bw = uiBw;
            }
        }

        return {wantLvl, kA840Opps[wantLvl].khz, bw, demand, deadlineDriven, capUnsatisfiable};
    }

    bool isDeaf() const { return __atomic_load_n(&deaf_, __ATOMIC_ACQUIRE); }
    uint32_t slowCounter() const { return slow_; }

private:
    struct Ask { uint32_t work, frame; };
    Ask      asks_[Windows]{};
    uint32_t next_ = 0u;
    bool     resuming_ = false;
    uint32_t frameAskKhz_ = 0u;
    uint32_t late_ = 0u;
    uint64_t lastFrameSince_ = 0ULL;
    uint64_t lastFrameDone_ = 0ULL;
    uint64_t lastShownNs_ = 0ULL;
    uint32_t slow_ = 0u;
    bool     unhurried_ = false;
    bool     deaf_ = false;
    uint64_t deafUntilNs_ = 0ULL;
};

}  // namespace iceland::a840_dcvs
