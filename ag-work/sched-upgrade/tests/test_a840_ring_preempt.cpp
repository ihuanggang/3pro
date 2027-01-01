// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../IcelandA840RingPreempt.h"

using namespace iceland::a840_preempt;

int main() {
    constexpr uint64_t kMs = 1000000ULL;
    RingScheduler sched{};
    sched.reset(100 * kMs);

    // 1. App ring 1 submits heavy compute while Desktop is idle -> switches to Ring 1
    uint64_t t = 101 * kMs;
    sched.onSubmit(1, 1, t);
    ScheduleDecision d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == 1u);
    assert(sched.isSwitching());
    t += 50000ULL; // 50 us CP switch latency
    sched.onPreemptArrived(t);
    assert(sched.currentRing() == 1u && !sched.isSwitching());
    assert(sched.preemptCount() == 1u && sched.maxPreemptUs() == 50u);

    // 2. WindowServer (Desktop Ring 0) submits a 120 Hz frame while Ring 1 is busy -> IMMEDIATELY preempts!
    t += 3 * kMs;
    sched.onSubmit(kDesktopRing, 1, t);
    d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == kDesktopRing);
    sched.onPreemptArrived(t + 40000ULL);
    assert(sched.currentRing() == kDesktopRing);

    // 3. Anti-starvation: if Desktop stays continuously busy while Ring 1 waits, Desktop holds for
    // PatienceNs (4 ms) and then yields a guaranteed TurnNs (2 ms) slice to Ring 1.
    t += 1 * kMs;
    d = sched.step(t); // Desktop busy, Ring 1 waiting -> sets PatienceNs timer
    assert(d.kind == ActionKind::None && d.nextWakeNs == t + 4 * kMs);
    t += 4 * kMs;
    d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == 1u);
    sched.onPreemptArrived(t + 30000ULL);
    assert(sched.currentRing() == 1u);
    // Inside TurnNs (2 ms), Ring 1 is NOT immediately preempted back by Desktop
    d = sched.step(t + 1 * kMs);
    assert(d.kind == ActionKind::None);
    // After TurnNs expires, Desktop reclaims immediately
    d = sched.step(t + 2 * kMs + 50000ULL);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == kDesktopRing);
    sched.onPreemptArrived(t + 2 * kMs + 80000ULL);

    // 4. Fair virtual-time round-robin between App Ring 1 and App Ring 2 when Desktop finishes
    t += 3 * kMs;
    sched.onRetire(kDesktopRing, 1, t);
    sched.onSubmit(2, 1, t);
    d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == 2u); // Ring 2 has less virtual time
    sched.onPreemptArrived(t + 20000ULL);
    t += 20000ULL;
    // Let Ring 2 run past Ring 1 + AheadNs (2 ms)
    t += 5 * kMs;
    d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == 1u);
    sched.onPreemptArrived(t + 20000ULL);

    // 5. Preemption slow -> NudgeYield at 50% timeout -> SoftPreemptAbort at 100% timeout
    t += 10 * kMs;
    sched.onSubmit(kDesktopRing, 2, t);
    d = sched.step(t);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == kDesktopRing);
    d = sched.step(t + 2500000ULL);
    assert(d.kind == ActionKind::NudgeYield);
    // Only nudges once
    d = sched.step(t + 3000000ULL);
    assert(d.kind == ActionKind::None);
    // At 5 ms timeout -> SoftPreemptAbort blames stalled ring 1
    d = sched.step(t + 5000000ULL);
    assert(d.kind == ActionKind::SoftPreemptAbort && d.guiltyRing == 1u);

    // 6. Active ring stall watchdog -> HardResetGuilty after 1.5 s unchanged progress
    sched.reset(1000 * kMs);
    sched.onSubmit(3, 1, 1000 * kMs);
    d = sched.step(1000 * kMs);
    assert(d.kind == ActionKind::SwitchRing && d.targetRing == 3u);
    sched.onPreemptArrived(1000 * kMs + 30000ULL);
    RingProgress stuck{0x100, 0x20004000, 0, 12, 0};
    sched.updateProgress(3, stuck, 1001 * kMs);
    // Progress moves -> resets watchdog
    RingProgress moved{0x120, 0x20004000, 0, 8, 0};
    sched.updateProgress(3, moved, 2000 * kMs);
    assert(sched.step(2500 * kMs).kind == ActionKind::None);
    // Now stays frozen for 1.5 s -> HardResetGuilty blames Ring 3
    sched.updateProgress(3, moved, 3500 * kMs);
    d = sched.step(3500 * kMs);
    assert(d.kind == ActionKind::HardResetGuilty && d.guiltyRing == 3u);

    printf("PASS Adreno 840 Multi-Ring Preemption & Hang Recovery (desktop priority, fairness, watchdog)\n");
    return 0;
}
