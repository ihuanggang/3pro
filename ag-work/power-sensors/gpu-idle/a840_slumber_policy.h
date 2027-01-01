// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 idle slumber state machine + SM8850P system DDR bandwidth aggregator + UFS AHIT guard.
// Modeled on yzddmr6/onepluspad-2pro-macos (A830Idle.h + Sm8750Bandwidth.h) for OPD2513.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum IcelandBwUser : uint32_t {
    kIcelandBwDisplay  = 0,
    kIcelandBwExternal = 1,
    kIcelandBwStorage  = 2,
    kIcelandBwCpu0     = 3,
    kIcelandBwCpu1     = 4,
    kIcelandBwUsers    = 5,
};

struct IcelandBwVote {
    uint32_t avg_kbps;
    uint32_t peak_kbps;
};

struct IcelandBwSlot {
    struct IcelandBwVote committed;
    struct IcelandBwVote pending;
    uint64_t pending_since_ms;
    bool has_pending;
};

struct IcelandBwAggregator {
    struct IcelandBwSlot slots[kIcelandBwUsers];
    struct IcelandBwVote total;
    uint32_t cpu_up_delay_ms;   // 8 ms sustain before raising CPU DDR vote (matches 2 Pro)
    uint32_t down_delay_ms;     // 64 ms hold before lowering DDR vote (matches 2 Pro)
};

static inline void iceland_bw_init(struct IcelandBwAggregator *agg) {
    *agg = (struct IcelandBwAggregator){};
    agg->cpu_up_delay_ms = 8u;
    agg->down_delay_ms = 64u;
}

static inline void iceland_bw_recompute(struct IcelandBwAggregator *agg) {
    uint64_t sum_avg = 0;
    uint32_t max_peak = 0;
    for (uint32_t i = 0; i < kIcelandBwUsers; ++i) {
        sum_avg += agg->slots[i].committed.avg_kbps;
        if (agg->slots[i].committed.peak_kbps > max_peak) {
            max_peak = agg->slots[i].committed.peak_kbps;
        }
    }
    agg->total.avg_kbps = (sum_avg > UINT32_MAX) ? UINT32_MAX : (uint32_t)sum_avg;
    agg->total.peak_kbps = max_peak;
}

// Returns true if the aggregated DDR vote changed and should be pushed to RPMh BCM.
static inline bool iceland_bw_request(
    struct IcelandBwAggregator *agg,
    uint32_t user,
    uint32_t avg_kbps,
    uint32_t peak_kbps,
    uint64_t now_ms)
{
    if (!agg || user >= kIcelandBwUsers) return false;
    struct IcelandBwSlot *s = &agg->slots[user];
    const bool is_cpu = (user == kIcelandBwCpu0 || user == kIcelandBwCpu1);
    const bool rising = (avg_kbps > s->committed.avg_kbps) || (peak_kbps > s->committed.peak_kbps);
    const bool same = (avg_kbps == s->committed.avg_kbps) && (peak_kbps == s->committed.peak_kbps);

    if (same) {
        s->has_pending = false;
        return false;
    }

    // Display & Storage ramp UP immediately so frames/UFS never stall.
    if (rising && !is_cpu) {
        s->committed = (struct IcelandBwVote){avg_kbps, peak_kbps};
        s->has_pending = false;
        const struct IcelandBwVote prev = agg->total;
        iceland_bw_recompute(agg);
        return (agg->total.avg_kbps != prev.avg_kbps) || (agg->total.peak_kbps != prev.peak_kbps);
    }

    const uint32_t delay = rising ? agg->cpu_up_delay_ms : agg->down_delay_ms;
    if (!s->has_pending || s->pending.avg_kbps != avg_kbps || s->pending.peak_kbps != peak_kbps) {
        s->pending = (struct IcelandBwVote){avg_kbps, peak_kbps};
        s->pending_since_ms = now_ms;
        s->has_pending = true;
        return false;
    }
    if (now_ms >= s->pending_since_ms && (now_ms - s->pending_since_ms) >= delay) {
        s->committed = s->pending;
        s->has_pending = false;
        const struct IcelandBwVote prev = agg->total;
        iceland_bw_recompute(agg);
        return (agg->total.avg_kbps != prev.avg_kbps) || (agg->total.peak_kbps != prev.peak_kbps);
    }
    return false;
}

static inline bool iceland_bw_tick(struct IcelandBwAggregator *agg, uint64_t now_ms) {
    if (!agg) return false;
    bool changed = false;
    for (uint32_t i = 0; i < kIcelandBwUsers; ++i) {
        struct IcelandBwSlot *s = &agg->slots[i];
        if (!s->has_pending) continue;
        const bool is_cpu = (i == kIcelandBwCpu0 || i == kIcelandBwCpu1);
        const bool rising = (s->pending.avg_kbps > s->committed.avg_kbps) || (s->pending.peak_kbps > s->committed.peak_kbps);
        const uint32_t delay = (rising && is_cpu) ? agg->cpu_up_delay_ms : agg->down_delay_ms;
        if (now_ms >= s->pending_since_ms && (now_ms - s->pending_since_ms) >= delay) {
            s->committed = s->pending;
            s->has_pending = false;
            changed = true;
        }
    }
    if (!changed) return false;
    const struct IcelandBwVote prev = agg->total;
    iceland_bw_recompute(agg);
    return (agg->total.avg_kbps != prev.avg_kbps) || (agg->total.peak_kbps != prev.peak_kbps);
}

// ---------- Adreno 840 Idle Slumber State Machine ----------
enum A840PowerState : uint8_t {
    kA840Active  = 0,
    kA840Slumber = 1,
};

struct A840SlumberState {
    enum A840PowerState state;
    uint32_t idle_timeout_ms; // default 4000 ms (conservative, matching 2 Pro README)
    uint32_t inflight_submissions;
    bool display_commit_active;
    bool gpu_faulted;
    uint64_t last_busy_ms;
    uint64_t slumber_entered_ms;
    uint32_t slumbers;
    uint32_t wakes;
};

static inline void a840_slumber_init(struct A840SlumberState *st, uint32_t idle_timeout_ms, uint64_t now_ms) {
    *st = (struct A840SlumberState){};
    st->state = kA840Active;
    st->idle_timeout_ms = idle_timeout_ms ? idle_timeout_ms : 4000u;
    st->last_busy_ms = now_ms;
}

static inline bool a840_slumber_can_enter(const struct A840SlumberState *st, uint64_t now_ms) {
    if (!st || st->state != kA840Active) return false;
    if (st->inflight_submissions != 0u || st->display_commit_active || st->gpu_faulted) return false;
    return now_ms >= st->last_busy_ms && (now_ms - st->last_busy_ms) >= st->idle_timeout_ms;
}

static inline bool a840_slumber_try_enter(struct A840SlumberState *st, uint64_t now_ms) {
    if (!a840_slumber_can_enter(st, now_ms)) return false;
    st->state = kA840Slumber;
    st->slumber_entered_ms = now_ms;
    st->slumbers++;
    return true;
}

// Returns true if GPU had to wake from slumber.
static inline bool a840_slumber_begin_work(struct A840SlumberState *st, uint64_t now_ms) {
    bool woke = false;
    if (st->state == kA840Slumber) {
        st->state = kA840Active;
        st->wakes++;
        woke = true;
    }
    st->inflight_submissions++;
    st->last_busy_ms = now_ms;
    return woke;
}

static inline void a840_slumber_end_work(struct A840SlumberState *st, uint64_t now_ms) {
    if (st->inflight_submissions > 0u) st->inflight_submissions--;
    st->last_busy_ms = now_ms;
}

// UFS Auto-Hibernate Idle Timer (AHIT) policy: 150 ms idle scale = 3 (1 ms units), timer = 150.
static inline uint32_t iceland_ufs_ahit_register(bool ahit_enabled, bool dma_poisoned, uint32_t idle_ms) {
    if (!ahit_enabled || dma_poisoned || idle_ms == 0u || idle_ms > 1023u) return 0u;
    // UFSHCI 4.0 AHIT: bits [12:10] = scale (3 = 1ms), bits [9:0] = value
    return (3u << 10) | (idle_ms & 0x3ffu);
}

#ifdef __cplusplus
}
#endif
