// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../IcelandA840DcvsGovernor.h"

using namespace iceland::a840_dcvs;

int main() {
    constexpr uint64_t kMs = 1000000ULL;
    constexpr uint64_t kPeriod120 = 8333333ULL; // 120 Hz refresh (8.33 ms)
    constexpr uint64_t kPeriod144 = 6944444ULL; // 144 Hz refresh (6.94 ms)

    // 1. Solve the classic 9 ms @ 600 MHz -> locked 60 fps @ 54% busy trap!
    A840Governor gov{};
    CeilingSlots caps{};
    uint64_t t = 100 * kMs;
    gov.noteFrame(578000u, 1200000u, t, t + 9 * kMs, t + kPeriod120, kPeriod120);
    gov.onWindow(t + 16 * kMs, 578000u, 540u, PerfMode::Balanced, false);
    Decision d = gov.evaluate(caps, PerfMode::Balanced, false, false, 20u);
    assert(d.deadlineDriven && !d.capUnsatisfiable);
    assert(d.khz >= 646000u && d.level >= 12u);

    // Low average load (30% busy @ 578 MHz) with short 4.17 ms remaining budget -> jumps to >= 726 MHz.
    gov.reset();
    gov.noteFrame(578000u, 1200000u, t, t + 5 * kMs, t + 4170000ULL, kPeriod120);
    gov.onWindow(t + 16 * kMs, 578000u, 300u, PerfMode::Balanced, false);
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 15u);
    assert(d.deadlineDriven && d.khz >= 826000u);

    // Same trap at 144 Hz: 7.5 ms frame at 646 MHz misses 6.94 ms VSync -> ramps >= 726 MHz.
    gov.reset();
    gov.noteFrame(646000u, 1200000u, t, t + 7500000ULL, t + kPeriod144, kPeriod144);
    gov.onWindow(t + 14 * kMs, 646000u, 535u, PerfMode::Balanced, false);
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 20u);
    assert(d.deadlineDriven && d.khz >= 726000u);

    // 2. Unhurried 30 fps video playback on 120 Hz panel (every 4th refresh = 33.3 ms apart).
    gov.reset();
    t = 1000 * kMs;
    for (unsigned i = 0; i < 14; ++i) {
        gov.noteFrame(342000u, 1200000u, t, t + 3500000ULL, t + 2500000ULL, kPeriod120);
        gov.onWindow(t + 16 * kMs, 342000u, 110u, PerfMode::Balanced, false);
        t += 33333333ULL;
    }
    assert(gov.slowCounter() > A840Governor::SlowFrames);
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 10u);
    assert(d.khz <= 342000u);

    // 3. Headless Metal compute (no display frames for > 70 ms): BusyAlone = 450 permille.
    gov.reset();
    t = 5000 * kMs;
    gov.onWindow(t, 500000u, 500u, PerfMode::Balanced, false);
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 40u);
    assert(!d.deadlineDriven && d.khz >= 578000u);

    // 4a. Codex sched-review/gpu: Keep BOTH late-frame cases!
    // Case A — Full clock (1200 MHz, zero headroom): 8.5 ms frame already cannot meet 8.33 ms due,
    // so byNs slides to next refresh automatically (no headroom to chase, !isDeaf()).
    gov.reset();
    t = 10000 * kMs;
    for (unsigned i = 0; i < A840Governor::LateFrames; ++i) {
        gov.noteFrame(1200000u, 1200000u, t, t + 8500000ULL, t + kPeriod120, kPeriod120);
        t += 16 * kMs;
    }
    gov.onWindow(t, 1200000u, 530u, PerfMode::Balanced, false);
    assert(!gov.isDeaf());

    // Case B — Sub-max clock (646 MHz, theoretical headroom): 8.5 ms frame misses 8.33 ms due
    // even though 1200 MHz could finish in ~4.58 ms (by == due) -> after 8 misses enters deaf fallback.
    gov.reset();
    t = 10000 * kMs;
    for (unsigned i = 0; i < A840Governor::LateFrames; ++i) {
        gov.noteFrame(646000u, 1200000u, t, t + 8500000ULL, t + kPeriod120, kPeriod120);
        t += 16 * kMs;
    }
    gov.onWindow(t, 646000u, 530u, PerfMode::Balanced, false);
    assert(gov.isDeaf());

    // 5. Codex sched-review/gpu: Out-of-order, overlapping, no-deadline, and mid-frame clock-change filters.
    gov.reset();
    t = 15000 * kMs;
    gov.noteFrame(578000u, 1200000u, t, t + 4 * kMs, t + kPeriod120, kPeriod120);
    const uint32_t slowBefore = gov.slowCounter();
    // Out-of-order timestamp (1 ms earlier) MUST NOT underflow or increment slowCounter.
    gov.noteFrame(578000u, 1200000u, t - 1 * kMs, t + 3 * kMs, t + kPeriod120, kPeriod120);
    assert(gov.slowCounter() == slowBefore);
    // No-deadline sample (dueNs == 0) ignored.
    gov.noteFrame(578000u, 1200000u, t + 5 * kMs, t + 9 * kMs, 0ULL, kPeriod120);
    // Overlapping frame [t+2ms, t+6ms] deducts [t+2ms..t+4ms] overlap -> only 2 ms new work!
    gov.noteFrame(578000u, 1200000u, t + 2 * kMs, t + 6 * kMs, t + 2 * kMs + kPeriod120, kPeriod120);
    // Mid-frame clock change sample ignored for demand math.
    gov.noteFrame(1200000u, 1200000u, t + 7 * kMs, t + 15 * kMs, t + 7 * kMs + kPeriod120, kPeriod120, true);
    gov.onWindow(t + 16 * kMs, 578000u, 200u, PerfMode::Balanced, false);
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 10u);
    assert(d.khz < 578000u); // mid-frame 1200 MHz clock-change spike was properly rejected

    // 6. Codex sched-review/gpu: onWake() clears stale 1200 MHz history immediately.
    gov.reset();
    gov.onWindow(19000 * kMs, 1200000u, 950u, PerfMode::Balanced, false);
    assert(gov.evaluate(caps, PerfMode::Balanced, false, false, 10u).khz == 1200000u);
    gov.onWake();
    assert(gov.evaluate(caps, PerfMode::Balanced, false, false, 10u).khz == 160000u);

    // 7. Resume burst after idle jumps to at least ResumeKhz (646 MHz / L12).
    gov.reset();
    gov.onWindow(20000 * kMs, 160000u, 100u, PerfMode::Balanced, false);
    gov.onIdle();
    d = gov.evaluate(caps, PerfMode::Balanced, false, false, 10u);
    assert(d.khz >= A840Governor::ResumeKhz);

    // 8. Multi-client CeilingSlots arbitration + thermal-capped/unhealthy bandwidth gate + shortened OPP table.
    CeilingSlots cs{};
    bool changed = false;
    assert(cs.set(kCeilingThermal, 967000u, &changed) && changed);
    assert(cs.effectiveKhz == 967000u && cs.holder() == kCeilingThermal);
    assert(cs.set(kCeilingBattery, 826000u, &changed) && changed);
    assert(cs.effectiveKhz == 826000u && cs.holder() == kCeilingBattery);
    assert(cs.set(kCeilingUser, 1050000u, &changed) && !changed);
    assert(cs.effectiveKhz == 826000u);
    assert(cs.set(kCeilingBattery, 0u, &changed) && changed);
    assert(cs.effectiveKhz == 967000u && cs.holder() == kCeilingThermal);
    assert(!cs.set(kCeilingClients, 500000u, &changed));

    // When thermally capped at 578 MHz (L11, natural BW=3), high CPU util 65% MUST NOT uplift to BW11!
    CeilingSlots hotCap{};
    hotCap.set(kCeilingThermal, 578000u);
    d = gov.evaluate(hotCap, PerfMode::Balanced, false, true, 65u, kMaxLevel, true);
    assert(d.khz == 578000u && d.bwLevel == 3u && !d.capUnsatisfiable);

    // Missing/unhealthy thermal sensor also blocks BW11 uplift even when uncapped!
    CeilingSlots uncapped{};
    d = gov.evaluate(uncapped, PerfMode::Extreme, false, true, 80u, kMaxLevel, false);
    assert(d.bwLevel == kA840Opps[d.level].bw);

    // Healthy uncapped Extreme mode unlocks BW11.
    d = gov.evaluate(uncapped, PerfMode::Extreme, false, true, 50u, kMaxLevel, true);
    assert(d.khz == 1200000u && d.bwLevel == 11u);

    // Shortened runtime HFI table (e.g. max level 14 = 826 MHz) is respected.
    d = gov.evaluate(uncapped, PerfMode::Extreme, false, true, 50u, 14u, true);
    assert(d.level == 14u && d.khz == 826000u && !d.capUnsatisfiable);

    // Below-minimum non-zero ceiling (< 160 MHz) explicitly sets capUnsatisfiable.
    CeilingSlots impossibleCap{};
    impossibleCap.set(kCeilingThermal, 100000u);
    d = gov.evaluate(impossibleCap, PerfMode::Balanced, false, false, 10u);
    assert(d.capUnsatisfiable && d.level == kMinLevel);

    // LPM enforces 646 MHz ceiling even when uncapped.
    d = gov.evaluate(uncapped, PerfMode::Balanced, true, true, 80u);
    assert(d.khz <= 646000u);

    printf("PASS Adreno 840 DCVS Governor (120/144Hz, both late cases, frame filter, wake reset, thermal BW gate)\n");
    return 0;
}
