// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 (SM8850P / gen8_2_1) Multi-Ring CP Preemption & Hang Recovery Scheduler
//
// Bridges NativeAdrenoRing::attachSecondary()/setPreempt() into IcelandGpuPower.cpp so
// WindowServer compositing (Ring 0 = Desktop) can hardware-preempt heavy 3D/WebGL/Metal
// compute applications (Rings 1..3) without FIFO blocking or mutual starvation, and
// escalates cleanly if a ring stalls or preemption times out.
//
// Reference scheduling invariants aligned with onepluspad-2pro-macos A830Rings.cpp:
//   - Ring 0 (Desktop / WindowServer): highest priority, bounded by anti-starvation PatienceNs.
//   - Rings 1..3 (Apps / Compute): virtual-time fair scheduling with AheadNs quantum and
//     InterruptNs preemption surcharge.
//   - Hardware CP switch watchdog (PreemptTimeoutNs) + per-ring progress stall detector.
//
// Freestanding, zero-float, zero-heap.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace iceland::a840_preempt {

constexpr unsigned kRingCount   = 4u; // 0 = Desktop (WindowServer), 1..3 = App/Compute
constexpr unsigned kDesktopRing = 0u;

struct SchedulerConfig {
    uint64_t aheadNs          = 2000000ULL; // 2.0 ms fair quantum lead between App rings
    uint64_t turnNs           = 2000000ULL; // 2.0 ms guaranteed App slice after Desktop yields
    uint64_t patienceNs       = 4000000ULL; // 4.0 ms max Desktop hold while an App ring waits
    uint64_t interruptNs      =  200000ULL; // 0.2 ms preemption cost charged to preemptor
    uint64_t preemptTimeoutNs = 5000000ULL; // 5.0 ms max wait for CP_CONTEXT_SWITCH_CNTL clear
    uint64_t stallTimeoutNs   = 1500000000ULL; // 1.5 s unchanged (rptr, ib1, ib2) -> hang
};

enum class ActionKind : uint8_t {
    None             = 0,
    SwitchRing       = 1, // Trigger CP_CONTEXT_SWITCH_CNTL to targetRing
    NudgeYield       = 2, // Preemption slow (>50% timeout): nudge CP_CONTEXT_SWITCH_YIELD
    SoftPreemptAbort = 3, // Preemption timed out: clear keepalive & drain bus
    HardResetGuilty  = 4, // Active ring stalled past stallTimeoutNs -> reset & blame guiltyRing
};

struct ScheduleDecision {
    ActionKind kind       = ActionKind::None;
    unsigned   targetRing = kDesktopRing;
    unsigned   guiltyRing = kDesktopRing;
    uint64_t   nextWakeNs = 0ULL; // 0 = no timer needed
};

struct RingProgress {
    uint32_t rptr = 0u;
    uint32_t ib1Lo = 0u;
    uint32_t ib2Lo = 0u;
    uint32_t ib1Rem = 0u;
    uint32_t ib2Rem = 0u;

    bool operator==(const RingProgress &o) const {
        return rptr == o.rptr && ib1Lo == o.ib1Lo && ib2Lo == o.ib2Lo &&
               ib1Rem == o.ib1Rem && ib2Rem == o.ib2Rem;
    }
    bool operator!=(const RingProgress &o) const { return !(*this == o); }
};

class RingScheduler {
public:
    explicit RingScheduler(const SchedulerConfig &cfg = {}) : cfg_(cfg) { reset(0ULL); }

    void reset(uint64_t nowNs) {
        current_ = kDesktopRing;
        next_ = kDesktopRing;
        switching_ = false;
        nudged_ = false;
        working_ = false;
        askedNs_ = 0ULL;
        chargedNs_ = nowNs;
        waitingSinceNs_ = 0ULL;
        appTurnUntilNs_ = 0ULL;
        leastUsedNs_ = 0ULL;
        preemptCount_ = 0u;
        maxPreemptUs_ = 0u;
        for (unsigned r = 0u; r < kRingCount; ++r) {
            submitted_[r] = 0u;
            completed_[r] = 0u;
            usedNs_[r] = 0ULL;
            lastProg_[r] = {};
            stallSinceNs_[r] = 0ULL;
        }
    }

    void onSubmit(unsigned ring, uint32_t fence, uint64_t nowNs) {
        if (ring >= kRingCount) return;
        const bool wasIdle = !isBusy(ring);
        submitted_[ring] = fence;
        if (wasIdle && ring != kDesktopRing) {
            // Clamp new/waking app's virtual time to at least (leastUsedNs_ - aheadNs)
            // so a sleeping app cannot accumulate infinite credit and starve peers.
            const uint64_t floor = (leastUsedNs_ > cfg_.aheadNs) ? (leastUsedNs_ - cfg_.aheadNs) : 0ULL;
            if (usedNs_[ring] < floor) usedNs_[ring] = floor;
        }
        if (wasIdle) {
            stallSinceNs_[ring] = nowNs;
            if (!switching_ && ring == current_ && ring != kDesktopRing) {
                chargedNs_ = nowNs;
                working_ = true;
            }
        }
    }

    void onRetire(unsigned ring, uint32_t fence, uint64_t nowNs) {
        if (ring >= kRingCount) return;
        if (int32_t(fence - completed_[ring]) > 0) {
            completed_[ring] = fence;
            stallSinceNs_[ring] = nowNs;
        }
    }

    bool isBusy(unsigned ring) const {
        if (ring >= kRingCount) return false;
        return int32_t(submitted_[ring] - completed_[ring]) > 0;
    }

    unsigned currentRing() const { return current_; }
    bool isSwitching() const { return switching_; }
    uint32_t preemptCount() const { return preemptCount_; }
    uint32_t maxPreemptUs() const { return maxPreemptUs_; }
    uint64_t ringUsedNs(unsigned r) const { return (r < kRingCount) ? usedNs_[r] : 0ULL; }

    // Called when CP_CONTEXT_SWITCH_CNTL reports STOP==0 && BUSY==0.
    void onPreemptArrived(uint64_t nowNs) {
        if (!switching_) return;
        charge(nowNs);
        current_ = next_;
        switching_ = false;
        nudged_ = false;
        working_ = (current_ != kDesktopRing) && isBusy(current_);
        appTurnUntilNs_ = (waitingSinceNs_ != 0ULL && current_ != kDesktopRing)
                              ? (nowNs + cfg_.turnNs)
                              : 0ULL;
        waitingSinceNs_ = 0ULL;
        stallSinceNs_[current_] = nowNs;
        ++preemptCount_;
        if (nowNs >= askedNs_) {
            const uint32_t us = uint32_t((nowNs - askedNs_) / 1000ULL);
            if (us > maxPreemptUs_) maxPreemptUs_ = us;
        }
    }

    // Update live CP progress for hang detection on the active ring.
    void updateProgress(unsigned ring, const RingProgress &prog, uint64_t nowNs) {
        if (ring >= kRingCount) return;
        if (prog != lastProg_[ring] || !isBusy(ring)) {
            lastProg_[ring] = prog;
            stallSinceNs_[ring] = nowNs;
        }
    }

    // Core scheduling & hang-escalation step.
    ScheduleDecision step(uint64_t nowNs) {
        ScheduleDecision out{};
        if (switching_) {
            const uint64_t elapsed = (nowNs >= askedNs_) ? (nowNs - askedNs_) : 0ULL;
            if (elapsed >= cfg_.preemptTimeoutNs) {
                out.kind = ActionKind::SoftPreemptAbort;
                out.guiltyRing = current_;
                out.targetRing = next_;
                return out;
            }
            if (!nudged_ && elapsed >= (cfg_.preemptTimeoutNs / 2ULL)) {
                nudged_ = true;
                out.kind = ActionKind::NudgeYield;
                out.targetRing = next_;
                out.nextWakeNs = askedNs_ + cfg_.preemptTimeoutNs;
                return out;
            }
            out.nextWakeNs = askedNs_ + (nudged_ ? cfg_.preemptTimeoutNs : (cfg_.preemptTimeoutNs / 2ULL));
            return out;
        }

        // Check active ring stall watchdog before making normal switching decisions.
        if (isBusy(current_) && stallSinceNs_[current_] != 0ULL &&
            nowNs >= stallSinceNs_[current_] &&
            (nowNs - stallSinceNs_[current_]) >= cfg_.stallTimeoutNs) {
            out.kind = ActionKind::HardResetGuilty;
            out.guiltyRing = current_;
            out.targetRing = kDesktopRing;
            return out;
        }

        uint64_t againNs = 0ULL;
        const unsigned to = chooseNextRing(nowNs, &againNs);
        if (to != current_) {
            if (working_ && to != kDesktopRing) {
                usedNs_[to] += cfg_.interruptNs;
            }
            next_ = to;
            askedNs_ = nowNs;
            switching_ = true;
            nudged_ = false;
            out.kind = ActionKind::SwitchRing;
            out.targetRing = to;
            out.nextWakeNs = nowNs + (cfg_.preemptTimeoutNs / 2ULL);
            return out;
        }

        out.kind = ActionKind::None;
        out.targetRing = current_;
        out.nextWakeNs = againNs;
        return out;
    }

private:
    void charge(uint64_t nowNs) {
        if (working_ && nowNs > chargedNs_) {
            usedNs_[current_] += (nowNs - chargedNs_);
        }
        chargedNs_ = nowNs;
    }

    unsigned chooseNextRing(uint64_t nowNs, uint64_t *againNs) {
        charge(nowNs);
        const bool desktop = isBusy(kDesktopRing);
        const bool here = isBusy(current_);
        working_ = (current_ != kDesktopRing) && here;

        unsigned other = current_;
        for (unsigned r = 1u; r < kRingCount; ++r) {
            if (r != current_ && isBusy(r) && (other == current_ || usedNs_[r] < usedNs_[other])) {
                other = r;
            }
        }
        if (other != current_ || working_) {
            const uint64_t least = (working_ && (other == current_ || usedNs_[current_] < usedNs_[other]))
                                       ? usedNs_[current_]
                                       : usedNs_[other];
            if (least > leastUsedNs_) leastUsedNs_ = least;
        }

        if (current_ == kDesktopRing) {
            if (!here || other == current_) {
                waitingSinceNs_ = 0ULL;
                return other;
            }
            // Anti-starvation: Desktop stays ahead up to PatienceNs, then grants App ring a TurnNs slice.
            if (!waitingSinceNs_) waitingSinceNs_ = nowNs;
            const uint64_t deadline = waitingSinceNs_ + cfg_.patienceNs;
            *againNs = deadline;
            return (nowNs >= deadline) ? other : current_;
        }

        if (!here) return desktop ? kDesktopRing : other;

        if (desktop) {
            // Yield back to Desktop immediately unless still inside guaranteed anti-starvation app turn.
            if (appTurnUntilNs_ == 0ULL || nowNs >= appTurnUntilNs_) {
                return kDesktopRing;
            }
            *againNs = appTurnUntilNs_;
            return current_;
        }

        if (other == current_) return current_;
        if (usedNs_[current_] >= usedNs_[other] + cfg_.aheadNs) return other;
        *againNs = nowNs + (usedNs_[other] + cfg_.aheadNs - usedNs_[current_]);
        return current_;
    }

    SchedulerConfig cfg_{};
    unsigned        current_ = kDesktopRing;
    unsigned        next_ = kDesktopRing;
    bool            switching_ = false;
    bool            nudged_ = false;
    bool            working_ = false;
    uint64_t        askedNs_ = 0ULL;
    uint64_t        chargedNs_ = 0ULL;
    uint64_t        waitingSinceNs_ = 0ULL;
    uint64_t        appTurnUntilNs_ = 0ULL;
    uint64_t        leastUsedNs_ = 0ULL;
    uint32_t        preemptCount_ = 0u;
    uint32_t        maxPreemptUs_ = 0u;
    uint32_t        submitted_[kRingCount]{};
    uint32_t        completed_[kRingCount]{};
    uint64_t        usedNs_[kRingCount]{};
    RingProgress    lastProg_[kRingCount]{};
    uint64_t        stallSinceNs_[kRingCount]{};
};

}  // namespace iceland::a840_preempt
