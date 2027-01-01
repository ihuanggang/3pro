// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 ADSP Sensor Policy:
//   1. Unit-safe STK36C01 Ambient Light -> Auto-Brightness curve with hysteresis, manual-override priority, and wake-discard.
//   2. 4-Way Accelerometer Auto-Rotation with tilt dead-zone, dwell time, and pogo-cover landscape lock (aligned with 2 Pro).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------- 1. Unit-Safe Ambient Light & Auto-Brightness ----------
enum IcelandSensorAccuracy : uint8_t {
    kIcelandAccUnreliable = 0,
    kIcelandAccLow        = 1,
    kIcelandAccMedium     = 2,
    kIcelandAccHigh       = 3,
};

struct IcelandAlsSample {
    uint32_t session_epoch;
    uint32_t mlux;       // Strictly milli-lux from ambient_light report (NEVER raw RGB Kelvin CCT!)
    uint8_t accuracy;
    bool valid_unit;     // Must be true (verified from ambient_light SUID, not RGB channel 0)
    uint64_t host_ms;
};

struct IcelandAutoBrightState {
    uint32_t session_epoch;
    uint32_t manual_epoch;
    uint32_t last_manual_epoch_applied;
    uint32_t current_level;    // 0..3542 (OPD2513 KTZ8869 raw brightness scale)
    uint32_t min_auto_level;   // Never drop to 0 (dark screen); default 180 (~5%)
    uint32_t max_auto_level;   // 3542
    uint32_t last_accepted_mlux;
    bool have_sample;
    bool auto_enabled;
    bool display_dark;
    bool dual_ktz_healthy;
    uint64_t last_sample_ms;
};

static inline void iceland_ab_init(struct IcelandAutoBrightState *st) {
    *st = (struct IcelandAutoBrightState){};
    st->current_level = 1600u;
    st->min_auto_level = 180u;
    st->max_auto_level = 3542u;
    st->auto_enabled = true;
    st->dual_ktz_healthy = true;
}

static inline void iceland_ab_on_wake(struct IcelandAutoBrightState *st) {
    st->session_epoch++;
    st->have_sample = false;
    st->display_dark = false;
}

static inline void iceland_ab_manual_set(struct IcelandAutoBrightState *st, uint32_t level) {
    if (level > st->max_auto_level) level = st->max_auto_level;
    st->current_level = level;
    st->manual_epoch++;
    st->last_manual_epoch_applied = st->manual_epoch;
}

// Piecewise log-like lux -> KTZ8869 raw level (180..3542) mapping; monotonic and integer-only (no FP regs in kernel!).
static inline uint32_t iceland_mlux_to_level(uint32_t mlux, uint32_t min_lv, uint32_t max_lv) {
    const uint32_t lux = mlux / 1000u;
    struct Knot { uint32_t lux; uint32_t permille; };
    static const struct Knot kCurve[] = {
        {0u, 55u}, {5u, 110u}, {20u, 200u}, {80u, 330u},
        {250u, 500u}, {600u, 660u}, {1500u, 800u}, {5000u, 930u}, {20000u, 1000u},
    };
    const unsigned n = (unsigned)(sizeof(kCurve) / sizeof(kCurve[0]));
    uint32_t pm = kCurve[n - 1u].permille;
    for (unsigned i = 0; i + 1u < n; ++i) {
        if (lux <= kCurve[i + 1u].lux) {
            const uint32_t span = kCurve[i + 1u].lux - kCurve[i].lux;
            const uint32_t pos = lux - kCurve[i].lux;
            pm = kCurve[i].permille + ((kCurve[i + 1u].permille - kCurve[i].permille) * pos) / span;
            break;
        }
    }
    uint32_t lv = (max_lv * pm) / 1000u;
    if (lv < min_lv) lv = min_lv;
    if (lv > max_lv) lv = max_lv;
    return lv;
}

// Returns true if backlight level should be updated to *out_level.
static inline bool iceland_ab_ingest(
    struct IcelandAutoBrightState *st,
    const struct IcelandAlsSample *s,
    uint64_t now_ms,
    uint32_t *out_level)
{
    if (!st || !s || !out_level) return false;
    if (!st->auto_enabled || st->display_dark || !st->dual_ktz_healthy) return false;
    if (!s->valid_unit || s->session_epoch != st->session_epoch) return false;
    if (s->accuracy < kIcelandAccMedium) return false;
    if (s->mlux > 100000000u) return false; // > 100,000 lux rejected
    if (now_ms < s->host_ms || (now_ms - s->host_ms) > 1500u) return false; // stale sample

    // Hysteresis: require >= 15% relative change (or >= 5 lux absolute) to avoid flicker.
    if (st->have_sample) {
        const uint32_t prev = st->last_accepted_mlux;
        const uint32_t diff = (s->mlux > prev) ? (s->mlux - prev) : (prev - s->mlux);
        const uint32_t thresh = (prev / 7u > 5000u) ? (prev / 7u) : 5000u;
        if (diff < thresh) return false;
    }

    // Manual override respected until ambient light shifts significantly (> 35% + 10 lux).
    if (st->manual_epoch != 0u && st->have_sample) {
        const uint32_t prev = st->last_accepted_mlux;
        const uint32_t diff = (s->mlux > prev) ? (s->mlux - prev) : (prev - s->mlux);
        if (diff < (prev / 3u) + 10000u) return false;
    }

    const uint32_t target = iceland_mlux_to_level(s->mlux, st->min_auto_level, st->max_auto_level);
    st->last_accepted_mlux = s->mlux;
    st->last_sample_ms = now_ms;
    st->have_sample = true;
    if (target == st->current_level) return false;
    st->current_level = target;
    *out_level = target;
    return true;
}

// ---------- 2. 4-Way Accelerometer Auto-Rotation with Cover Lock ----------
enum IcelandOrientation : uint8_t {
    kIcelandOrientLandscape0   = 0, // Normal landscape (0 deg)
    kIcelandOrientPortrait90   = 1, // 90 deg
    kIcelandOrientLandscape180 = 2, // Inverted landscape (180 deg)
    kIcelandOrientPortrait270  = 3, // 270 deg
};

struct IcelandRotateState {
    enum IcelandOrientation current;
    enum IcelandOrientation candidate;
    uint64_t candidate_since_ms;
    uint32_t dwell_ms;          // default 350 ms anti-jitter dwell
    bool rotation_locked;
    bool cover_attached;        // Pogo cover forces normal landscape (matches 2 Pro)
};

static inline void iceland_rotate_init(struct IcelandRotateState *st) {
    *st = (struct IcelandRotateState){};
    st->current = kIcelandOrientLandscape0;
    st->candidate = kIcelandOrientLandscape0;
    st->dwell_ms = 350u;
}

// Inputs ax_mg, ay_mg, az_mg are integer milli-g (1g = 1000 mg).
// Returns true if display orientation changed to *out_orient.
static inline bool iceland_rotate_ingest(
    struct IcelandRotateState *st,
    int32_t ax_mg,
    int32_t ay_mg,
    int32_t az_mg,
    uint64_t now_ms,
    enum IcelandOrientation *out_orient)
{
    if (!st || !out_orient) return false;
    if (st->cover_attached) {
        st->candidate = kIcelandOrientLandscape0;
        if (st->current != kIcelandOrientLandscape0) {
            st->current = kIcelandOrientLandscape0;
            *out_orient = st->current;
            return true;
        }
        return false;
    }
    if (st->rotation_locked) return false;

    const int32_t abs_x = ax_mg < 0 ? -ax_mg : ax_mg;
    const int32_t abs_y = ay_mg < 0 ? -ay_mg : ay_mg;
    const int32_t abs_z = az_mg < 0 ? -az_mg : az_mg;

    // Tablet lying nearly flat (|z| > 0.82g) -> hold current orientation.
    if (abs_z > 820) {
        st->candidate = st->current;
        return false;
    }

    // Require clear axis dominance (>= 550 mg on primary axis and >= 220 mg margin over secondary).
    enum IcelandOrientation want = st->current;
    if (abs_y >= 550 && abs_y > abs_x + 220) {
        want = (ay_mg > 0) ? kIcelandOrientLandscape0 : kIcelandOrientLandscape180;
    } else if (abs_x >= 550 && abs_x > abs_y + 220) {
        want = (ax_mg > 0) ? kIcelandOrientPortrait90 : kIcelandOrientPortrait270;
    } else {
        st->candidate = st->current;
        return false;
    }

    if (want == st->current) {
        st->candidate = want;
        return false;
    }
    if (want != st->candidate) {
        st->candidate = want;
        st->candidate_since_ms = now_ms;
        return false;
    }
    if (now_ms >= st->candidate_since_ms && (now_ms - st->candidate_since_ms) >= st->dwell_ms) {
        st->current = want;
        *out_orient = want;
        return true;
    }
    return false;
}

#ifdef __cplusplus
}
#endif
