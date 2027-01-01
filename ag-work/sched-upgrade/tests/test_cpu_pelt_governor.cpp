// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <initializer_list>
#include <stdint.h>
#include <stdio.h>
#include "../IcelandCpuPeltGovernor.h"

using namespace iceland::cpu_pelt;

static DomainTable makeGoldTable() {
    DomainTable d{};
    const uint32_t khz[] = {
        556800, 787200, 960000, 1200000, 1536000, 1958400, 2534400, 2880000, 3264000, 3628800
    };
    d.count = sizeof(khz) / sizeof(khz[0]);
    d.rateLimitUs = 500;
    for (unsigned i = 0; i < d.count; ++i) {
        d.levels[i] = {i + 1u, khz[i], 500u};
    }
    return d;
}

static DomainTable makePrimeTable() {
    DomainTable d{};
    const uint32_t khz[] = {
        614400, 864000, 1382400, 2131200, 2726400, 3513600, 3916800, 4185600, 4400000
    };
    d.count = sizeof(khz) / sizeof(khz[0]);
    d.rateLimitUs = 500;
    for (unsigned i = 0; i < d.count; ++i) {
        d.levels[i] = {i + 1u, khz[i], 500u};
    }
    return d;
}

int main() {
    constexpr uint64_t kMs = 24000ULL; // 24 MHz mach_absolute_time
    const DomainTable gold = makeGoldTable();
    const DomainTable prime = makePrimeTable();

    // 1. Decay math: 1 halfLife == ~0.5, 2 halfLives == ~0.25, 30+ halfLives == 0
    const uint64_t h1 = remains(32 * kMs, 32 * kMs);
    assert(h1 >= (kOneFrac / 2 - 2) && h1 <= (kOneFrac / 2 + 2));
    const uint64_t h2 = remains(64 * kMs, 32 * kMs);
    assert(h2 >= (kOneFrac / 4 - 2) && h2 <= (kOneFrac / 4 + 2));
    assert(remains(1000 * kMs, 32 * kMs) == 0);

    // 2. Migrating single heavy thread across M-cores retains demand (no per-core dilution)
    Tracker tr{};
    tr.halfLife = 32 * kMs;
    tr.base = 1000 * kMs;
    ThreadLoad heavy{};
    uint64_t t = tr.base + 10 * kMs;
    const uint64_t goldMask = 0x3fULL; // cpu 0..5
    const uint64_t primeMask = 0xc0ULL; // cpu 6..7

    // Run heavy thread hopping cpu 0 -> 1 -> 2 -> 3 every 4 ms for 80 ms at 1536 MHz
    for (unsigned i = 0; i < 20; ++i) {
        const unsigned cpu = i % 4u;
        tr.contextSwitch(cpu, t, nullptr, &heavy, 1536000u, gold.maxKhz(), true, 0);
        t += 4 * kMs;
        tr.contextSwitch(cpu, t, &heavy, nullptr, 1536000u, gold.maxKhz(), true, 0);
    }
    // Now dispatch it on cpu 4: PELT follows thread and requests near-max frequency immediately
    tr.contextSwitch(4, t, nullptr, &heavy, 1536000u, gold.maxKhz(), true, 0);
    const uint32_t migReq = tr.domainTargetKhz(0, goldMask, t, 1536000u, gold.maxKhz(), 0, 0,
                                               PerfMode::Balanced, false);
    assert(migReq >= 3000000u);

    // 3. UTIL_EST: preemption preserves fiEst; real sleep decays fiEst
    const uint32_t estBefore = heavy.fiEst;
    assert(estBefore > 0);
    tr.contextSwitch(4, t + 1 * kMs, &heavy, nullptr, 3628800u, gold.maxKhz(), true, 0);
    // Runnable the entire 10 ms off-core (onWait == off-core dt) -> preemption, no fiEst decay
    tr.contextSwitch(4, t + 11 * kMs, nullptr, &heavy, 3628800u, gold.maxKhz(), true, 10 * kMs);
    assert(heavy.fiEst >= estBefore);
    const uint32_t estAfterPreempt = heavy.fiEst;
    // Truly slept for 20 ms (onWait == 0) -> fiEst decays gently toward fiUtil
    tr.contextSwitch(4, t + 12 * kMs, &heavy, nullptr, 3628800u, gold.maxKhz(), true, 0);
    tr.contextSwitch(4, t + 32 * kMs, nullptr, &heavy, 3628800u, gold.maxKhz(), true, 0);
    assert(heavy.fiEst <= estAfterPreempt);
    // Long sleep (10 s, onWait == 0) -> fiEst decays exponentially so waking thread does not spike max clock
    tr.contextSwitch(4, t + 33 * kMs, &heavy, nullptr, 3628800u, gold.maxKhz(), true, 0);
    tr.contextSwitch(4, t + 10033 * kMs, nullptr, &heavy, 3628800u, gold.maxKhz(), true, 0);
    assert(heavy.fiEst < kUtilOne / 100u);

    // 4. Multi-thread handoff on one core preserves interactive floor (WindowServer -> Metal -> worker)
    Tracker tr2{};
    tr2.halfLife = 32 * kMs;
    tr2.base = 1000 * kMs;
    ThreadLoad ws{}, metal{}, worker{};
    uint64_t t2 = tr2.base + 5 * kMs;
    tr2.contextSwitch(6, t2, nullptr, &ws, 1382400u, prime.maxKhz(), true, 0);
    t2 += 1 * kMs;
    tr2.contextSwitch(6, t2, &ws, &metal, 1382400u, prime.maxKhz(), true, 0);
    t2 += 1 * kMs;
    tr2.contextSwitch(6, t2, &metal, &worker, 1382400u, prime.maxKhz(), true, 0);
    const uint32_t handoffFloor = tr2.domainInteractiveFloorKhz(1, primeMask, t2);
    assert(handoffFloor == kInteractiveFloorKhz[1]);
    // Going idle releases interactive floor immediately
    tr2.contextSwitch(6, t2 + 1 * kMs, &worker, nullptr, 1382400u, prime.maxKhz(), true, 0);
    assert(tr2.domainInteractiveFloorKhz(1, primeMask, t2 + 1 * kMs) == 0u);

    // 5. LPM cap & thermal ceiling dominance + Extreme mode Prime pin
    tr2.boostInput(t2, 200 * kMs);
    const uint32_t lpmTarget = tr2.domainTargetKhz(1, primeMask, t2 + 10 * kMs, 1382400u, prime.maxKhz(),
                                                   0, 0, PerfMode::Balanced, true);
    assert(lpmTarget <= kLowPowerCapKhz[1]);
    const uint32_t extPrime = tr2.domainTargetKhz(1, primeMask, t2 + 10 * kMs, 1382400u, prime.maxKhz(),
                                                  3513600u, 0, PerfMode::Extreme, false);
    assert(extPrime == 3513600u); // Pinned to thermal cap, never exceeds thermal cap

    // 6. UFS storage busy boost in Balanced, suppressed under LPM
    Tracker tr3{};
    tr3.halfLife = 32 * kMs;
    tr3.base = 1000 * kMs;
    tr3.setStorageBusy(true);
    const uint32_t ufsBal = tr3.domainTargetKhz(0, goldMask, tr3.base + 50 * kMs, 556800u, gold.maxKhz(),
                                                0, 0, PerfMode::Balanced, false);
    assert(ufsBal == kStorageBoostKhz[0]);
    const uint32_t ufsLpm = tr3.domainTargetKhz(0, goldMask, tr3.base + 50 * kMs, 556800u, gold.maxKhz(),
                                                0, 0, PerfMode::PowerSave, false);
    assert(ufsLpm == 0u);

    // 7. DomainController rate-limit & Clamp bypass
    DomainController dc{};
    dc.rateLimitAbs = 1 * kMs;
    dc.curLevelIdx = 2u;
    dc.maxLevelIdx = prime.count - 1u;
    uint32_t lastWritten = 0u;
    auto writer = [&](uint32_t perf) { lastWritten = perf; return true; };

    assert(dc.commit(prime, 7u, 100 * kMs, CommitKind::Demand, writer) == 7);
    assert(lastWritten == prime.levels[7].perfIndex);
    // Within 1 ms rate limit: normal Demand rejected
    assert(dc.commit(prime, 3u, 100 * kMs + kMs / 2, CommitKind::Demand, writer) == -1);
    // Thermal Clamp bypasses rate limit immediately!
    dc.maxLevelIdx = 4u;
    assert(dc.commit(prime, 4u, 100 * kMs + kMs / 2, CommitKind::Clamp, writer) == 4);
    assert(lastWritten == prime.levels[4].perfIndex);

    // 8. Verified OPD2513 live.dts SM8850P DDR (up to 5333 MHz) & LLCC (up to 1350 MHz) curves
    assert(ddrFreqKhzForCpu(0, 787200u) == 547000u);
    assert(ddrFreqKhzForCpu(0, 3552000u) == 3686000u);
    assert(ddrFreqKhzForCpu(1, 4185600u) == 5333000u);
    assert(ddrFreqKhzForCpu(1, 4400000u) == 5333000u);
    assert(ddrChannelKbpsForCpu(1, 4400000u) == 5333000u * 4u);
    assert(llccFreqKhzForCpu(0, 3552000u) == 933000u);
    assert(llccFreqKhzForCpu(1, 4400000u) == 1350000u);

    // 9. Codex sched-review/cpu: ClusterOwner single-owner serialized commit & 6,000-sequence invariant.
    ClusterOwner owner{};
    assert(owner.init(gold, 5u, 1000ULL));
    uint32_t hwPerf = gold.levels[5].perfIndex;
    auto hwWrite = [&](uint32_t p) { hwPerf = p; return true; };

    // Stale 3628.8 MHz demand MUST be discarded after 960 MHz thermal cap AND after cap release.
    DemandRequest oldReq{owner.generation(), 100000ULL, 1ULL, 3628800u};
    assert(owner.setCeiling(101000ULL, 960000u, hwWrite) == CommitStatus::Applied);
    assert(owner.currentKhz() == 960000u && owner.lastCommitAbs() == 101000ULL);
    assert(owner.submitDemand(oldReq, hwWrite) == CommitStatus::Stale);
    oldReq.stampAbs = 101001ULL;
    assert(owner.submitDemand(oldReq, hwWrite) == CommitStatus::Stale);
    assert(owner.setCeiling(101002ULL, 3628800u, hwWrite) == CommitStatus::Unchanged);
    assert(owner.submitDemand(oldReq, hwWrite) == CommitStatus::Stale);
    assert(owner.currentKhz() == 960000u && owner.lastCommitAbs() == 101000ULL);

    // Deferred idle drop schedules alarm, rejects early/duplicate/superseded alarms, lowers on deadline.
    assert(owner.submitDemand({owner.generation(), 102000ULL, 1ULL, 3628800u}, hwWrite) == CommitStatus::Applied);
    assert(owner.submitDemand({owner.generation(), 102500ULL, 2ULL, 0u}, hwWrite) == CommitStatus::Deferred);
    DeferAlarm a = owner.alarm();
    assert(a.deadlineAbs == 103000ULL);
    assert(owner.fireAlarm(a, 102999ULL, 0u, hwWrite) == CommitStatus::Stale);
    assert(owner.fireAlarm(a, 103000ULL, 0u, hwWrite) == CommitStatus::Applied && owner.currentKhz() == 556800u);
    assert(owner.fireAlarm(a, 103010ULL, 0u, hwWrite) == CommitStatus::Stale);

    // Ceiling 2112 MHz floors via fastestAtMost -> 1958.4 MHz (NEVER rounds up to 2534.4 MHz);
    // repeated identical caps preserve pending idle wakeup with a fresh token.
    ClusterOwner capped{};
    assert(capped.init(gold, 0u, 1000ULL));
    assert(capped.submitDemand({capped.generation(), 10000ULL, 1ULL, gold.maxKhz()}, hwWrite) == CommitStatus::Applied);
    assert(capped.submitDemand({capped.generation(), 10100ULL, 2ULL, 0u}, hwWrite) == CommitStatus::Deferred);
    DeferAlarm origA = capped.alarm();
    assert(capped.setCeiling(10200ULL, 2112000u, hwWrite) == CommitStatus::Applied && capped.currentKhz() == 1958400u);
    assert(capped.setCeiling(10300ULL, 2112000u, hwWrite) == CommitStatus::Unchanged);
    assert(capped.fireAlarm(origA, 11000ULL, 0u, hwWrite) == CommitStatus::Stale);
    assert(capped.alarm().deadlineAbs == 11200ULL);
    assert(capped.fireAlarm(capped.alarm(), 11200ULL, 0u, hwWrite) == CommitStatus::Applied && capped.currentKhz() == 556800u);

    // Exhaustive 6,000-sequence serialized cap regression (matching Codex single_owner.cpp).
    unsigned seqCases = 0u;
    for (unsigned initIdx = 0u; initIdx < gold.count; ++initIdx)
    for (unsigned targetIdx = 0u; targetIdx < gold.count; ++targetIdx)
    for (unsigned capIdx = 0u; capIdx < gold.count; ++capIdx)
    for (unsigned gap : {0u, 1u, 500u, 999u, 1000u, 1001u}) {
        ClusterOwner q{};
        assert(q.init(gold, initIdx, 1000ULL));
        const uint64_t t0 = 10000ULL;
        const uint32_t cap = gold.levels[capIdx].khz + 1u;
        const uint32_t req = gold.levels[targetIdx].khz;
        CommitStatus rA = q.submitDemand({q.generation(), t0, 1ULL, req}, hwWrite);
        assert(rA == CommitStatus::Applied || rA == CommitStatus::Unchanged);
        CommitStatus rB = q.submitDemand({q.generation(), t0 + gap, 2ULL, gold.maxKhz()}, hwWrite);
        assert(rB != CommitStatus::Stale && rB != CommitStatus::UnsatisfiableCap);
        const DeferAlarm qa = q.alarm();
        const uint64_t qe = q.generation();
        assert(q.setCeiling(t0 + gap, cap, hwWrite) != CommitStatus::UnsatisfiableCap);
        assert(q.currentKhz() <= cap);
        assert(q.submitDemand({qe, t0 + gap, 3ULL, req}, hwWrite) == CommitStatus::Stale);
        assert(q.fireAlarm(qa, t0 + gap + 1000ULL, gold.maxKhz(), hwWrite) == CommitStatus::Stale);
        assert(q.submitDemand({q.generation(), t0 + gap + 1000ULL, 1ULL, gold.maxKhz()}, hwWrite) != CommitStatus::UnsatisfiableCap);
        assert(q.currentKhz() == gold.levels[capIdx].khz);
        ++seqCases;
    }
    assert(seqCases == 6000u);

    // Below-minimum cap (< 556.8 MHz) reports UnsatisfiableCap explicitly and halts upscales.
    ClusterOwner unsat{};
    assert(unsat.init(gold, 0u, 1000ULL));
    assert(unsat.setCeiling(1000ULL, 100000u, hwWrite) == CommitStatus::UnsatisfiableCap);
    assert(unsat.halted());
    assert(unsat.submitDemand({unsat.generation(), 2000ULL, 1ULL, 3628800u}, hwWrite) == CommitStatus::UnsatisfiableCap);

    printf("PASS SM8850P CPU PELT+UTIL_EST + ClusterOwner (6000 seqs, long-sleep decay, 5333MHz DDR)\n");
    return 0;
}
