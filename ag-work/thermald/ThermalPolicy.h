// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2513 (SM8850P) Thermal Pressure Hysteresis & macOS OSThermalPressureLevel Mapper
// Aligned verbatim with UniXNU-iceland/package/power/IcelandThermalLevel.cpp trips:
//   - Die trips (deci-C):   90.0 C moderate, 105.0 C heavy, 112.0 C trapping (hyst 5/5/4 C)
//   - Shell trips (deci-C): 41.0 C moderate,  45.0 C heavy,  51.0 C trapping (hyst 1/1/1 C)
//
// Audit Fixes Applied (per Codex ag-v6/thermal review):
//   1. Decouples observed hysteresis state (`current_level`) from confirmed notifyd delivery
//      state (`delivered_level`, `delivered_valid`, `needs_reconcile`).
//   2. Caller MUST invoke `notify_set_state` first; if it fails, `notify_post` is NEVER called.
//      Only when BOTH succeed does `iceland_thermal_commit_delivery()` confirm delivery.
//      Partial failure (`set_ok && !post_ok`) forces reconciliation on the next eligible round;
//      failed rounds retry with bounded exponential backoff (1 s -> 30 s).
//   3. Requires per-source freshness & direct-reading provenance (`fresh_direct_mask`):
//      - Missing service or incomplete/stale/fallback telemetry NEVER emits synthetic NOMINAL
//        and NEVER lowers an active thermal pressure level (returns ICELAND_THERM_UNKNOWN).
//      - Fail-safe upward escalation: a verified fresh direct channel crossing into a higher
//        thermal band still triggers immediate publication even if another sensor is unavailable.
#ifndef ICELAND_THERMAL_POLICY_H
#define ICELAND_THERMAL_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ICELAND_THERMAL_NOTIFY_NAME "com.apple.system.thermalpressurelevel"
#define ICELAND_TEMP_INVALID        (-1000)

// Matches <libkern/OSThermalNotification.h> OSThermalPressureLevel values.
enum {
    ICELAND_TPL_NOMINAL  = 0,
    ICELAND_TPL_MODERATE = 1,
    ICELAND_TPL_HEAVY    = 2,
    ICELAND_TPL_TRAPPING = 3,
    ICELAND_TPL_SLEEPING = 4,
};

// Per-channel direct & fresh provenance bits.
enum {
    ICELAND_THERM_SRC_CPU_M = (1u << 0),
    ICELAND_THERM_SRC_CPU_P = (1u << 1),
    ICELAND_THERM_SRC_GPU   = (1u << 2),
    ICELAND_THERM_SRC_BATT  = (1u << 3),
    ICELAND_THERM_SRC_ALL   = 0x0Fu,
};

// Freshness limits aligned with IcelandCpuFreqProbe/IcelandGpuPower (500 ms poll -> 5 s stale)
// and IcelandBatteryProbe (15 s poll -> 20 s kernel expiry).
enum {
    ICELAND_THERM_DIE_MAX_AGE_MS  = 5000u,
    ICELAND_THERM_BATT_MAX_AGE_MS = 20000u,
};

typedef enum {
    ICELAND_THERM_UNKNOWN    = 0, // Incomplete/stale/fallback telemetry: do not emit nominal or downgrade
    ICELAND_THERM_HELD       = 1, // Complete telemetry: delivered level matches observed level
    ICELAND_THERM_PUBLISH    = 2, // Deliver out_level (set_state -> if ok post), then call commit_delivery
    ICELAND_THERM_RETRY_WAIT = 3, // Delivery failed previously; waiting for rate-limited backoff window
} iceland_thermal_status_t;

typedef struct {
    int32_t  cpu_m_deci;        // CpuMTempDeciC (or ICELAND_TEMP_INVALID)
    int32_t  cpu_p_deci;        // CpuPTempDeciC (or ICELAND_TEMP_INVALID)
    int32_t  gpu_deci;          // GpuTempDeciC  (or ICELAND_TEMP_INVALID)
    int32_t  batt_deci;         // Battery Temperature (centi-C / 10, or ICELAND_TEMP_INVALID)
    uint32_t fresh_direct_mask; // Bitmask of ICELAND_THERM_SRC_* confirmed fresh & directly measured
    uint64_t now_ms;            // Monotonic clock ms (0 disables rate-limit backoff for host sims)
} iceland_thermal_sample_t;

typedef struct {
    uint8_t  die_crossed[3];
    uint8_t  shell_crossed;
    uint32_t current_level;
    uint32_t delivered_level;
    bool     delivered_valid;
    bool     needs_reconcile;
    bool     telemetry_complete;
    uint32_t invalid_streak;
    uint32_t delivery_failures;
    uint64_t retry_not_before_ms;
} iceland_thermal_state_t;

static inline void iceland_thermal_init(iceland_thermal_state_t *st) {
    st->die_crossed[0]      = 0u;
    st->die_crossed[1]      = 0u;
    st->die_crossed[2]      = 0u;
    st->shell_crossed       = 0u;
    st->current_level       = ICELAND_TPL_NOMINAL;
    st->delivered_level     = ICELAND_TPL_NOMINAL;
    st->delivered_valid     = false;
    st->needs_reconcile     = false;
    st->telemetry_complete  = false;
    st->invalid_streak      = 0u;
    st->delivery_failures   = 0u;
    st->retry_not_before_ms = 0u;
}

static inline bool iceland_temp_sane(int32_t deci) {
    return deci > -400 && deci < 1500;
}

static inline uint32_t iceland_eval_trip_band_valid(int32_t deci, const int32_t trips[3],
                                                    const int32_t hyst[3], uint8_t *crossed_state) {
    uint32_t crossed = 0u;
    for (uint32_t t = 0u; t < 3u; ++t) {
        const int32_t thresh = (*crossed_state > t) ? (trips[t] - hyst[t]) : trips[t];
        if (deci < thresh) break;
        crossed = t + 1u;
    }
    *crossed_state = (uint8_t)crossed;
    return crossed;
}

// Evaluate one telemetry sample without mutating delivered notification state.
static inline iceland_thermal_status_t iceland_thermal_evaluate(
    iceland_thermal_state_t *st,
    const iceland_thermal_sample_t *s,
    uint32_t *out_level)
{
    static const int32_t kDieTrips[3]   = { 900, 1050, 1120 };
    static const int32_t kDieHyst[3]    = {  50,   50,   40 };
    static const int32_t kShellTrips[3] = { 410,  450,  510 };
    static const int32_t kShellHyst[3]  = {  10,   10,   10 };

    const int32_t vals[4] = { s->cpu_m_deci, s->cpu_p_deci, s->gpu_deci, s->batt_deci };
    uint32_t valid_mask = 0u;
    for (unsigned i = 0u; i < 4u; ++i) {
        const uint32_t bit = (1u << i);
        if ((s->fresh_direct_mask & bit) && iceland_temp_sane(vals[i])) {
            valid_mask |= bit;
        }
    }

    if (valid_mask != ICELAND_THERM_SRC_ALL) {
        st->telemetry_complete = false;
        if (st->invalid_streak < UINT32_MAX) ++st->invalid_streak;

        // Fail-safe: evaluate only verified fresh direct channels for upward escalation;
        // NEVER emit synthetic NOMINAL or downgrade pressure on incomplete/stale/fallback data.
        uint32_t live_hot = ICELAND_TPL_NOMINAL;
        for (unsigned i = 0u; i < 3u; ++i) {
            if (valid_mask & (1u << i)) {
                uint32_t c = iceland_eval_trip_band_valid(vals[i], kDieTrips, kDieHyst, &st->die_crossed[i]);
                if (c > live_hot) live_hot = c;
            }
        }
        if (valid_mask & ICELAND_THERM_SRC_BATT) {
            uint32_t c = iceland_eval_trip_band_valid(vals[3], kShellTrips, kShellHyst, &st->shell_crossed);
            if (c > live_hot) live_hot = c;
        }
        if (live_hot > ICELAND_TPL_TRAPPING) live_hot = ICELAND_TPL_TRAPPING;

        if (live_hot > st->current_level) {
            st->current_level = live_hot;
        }
        if (out_level) *out_level = st->current_level;

        // Publish verified upward escalation (live_hot > NOMINAL and above delivered state).
        const bool need_escalate =
            (live_hot > ICELAND_TPL_NOMINAL) &&
            (!st->delivered_valid || st->needs_reconcile || st->current_level > st->delivered_level);
        if (need_escalate) {
            if (s->now_ms && st->retry_not_before_ms && s->now_ms < st->retry_not_before_ms) {
                return ICELAND_THERM_RETRY_WAIT;
            }
            return ICELAND_THERM_PUBLISH;
        }
        return ICELAND_THERM_UNKNOWN;
    }

    // All 4 channels are fresh, direct, and within physical bounds.
    st->telemetry_complete = true;
    st->invalid_streak     = 0u;

    uint32_t lvl = ICELAND_TPL_NOMINAL;
    for (unsigned i = 0u; i < 3u; ++i) {
        uint32_t c = iceland_eval_trip_band_valid(vals[i], kDieTrips, kDieHyst, &st->die_crossed[i]);
        if (c > lvl) lvl = c;
    }
    uint32_t shell = iceland_eval_trip_band_valid(vals[3], kShellTrips, kShellHyst, &st->shell_crossed);
    if (shell > lvl) lvl = shell;
    // Never emit ICELAND_TPL_SLEEPING (4) to avoid ThermalTrap unexpected forced sleep.
    if (lvl > ICELAND_TPL_TRAPPING) lvl = ICELAND_TPL_TRAPPING;

    st->current_level = lvl;
    if (out_level) *out_level = lvl;

    const bool need_deliver = !st->delivered_valid || st->needs_reconcile || (lvl != st->delivered_level);
    if (!need_deliver) return ICELAND_THERM_HELD;

    if (s->now_ms && st->retry_not_before_ms && s->now_ms < st->retry_not_before_ms) {
        return ICELAND_THERM_RETRY_WAIT;
    }
    return ICELAND_THERM_PUBLISH;
}

// Record outcome of notify_set_state + notify_post delivery.
// Caller MUST NOT invoke notify_post when notify_set_state fails (post_ok must be false if !set_ok).
static inline void iceland_thermal_commit_delivery(
    iceland_thermal_state_t *st,
    uint32_t attempted_level,
    bool set_ok,
    bool post_ok,
    uint64_t now_ms)
{
    if (set_ok && post_ok) {
        st->delivered_level     = attempted_level;
        st->delivered_valid     = true;
        st->needs_reconcile     = false;
        st->delivery_failures   = 0u;
        st->retry_not_before_ms = 0u;
        return;
    }
    // Partial failure (set succeeded, post failed): notifyd state may have moved without broadcast,
    // so force reconciliation even if the next observed level equals the old delivered_level.
    if (set_ok && !post_ok) {
        st->delivered_valid = false;
        st->needs_reconcile = true;
    }
    if (st->delivery_failures < UINT32_MAX) ++st->delivery_failures;
    if (now_ms) {
        const uint32_t shift = (st->delivery_failures > 5u) ? 5u : (st->delivery_failures - 1u);
        uint64_t backoff = 1000ULL << shift;
        if (backoff > 30000ULL) backoff = 30000ULL;
        st->retry_not_before_ms = now_ms + backoff;
    } else {
        st->retry_not_before_ms = 0u;
    }
}

static inline const char *iceland_tpl_name(uint32_t lvl) {
    switch (lvl) {
    case ICELAND_TPL_NOMINAL:  return "nominal";
    case ICELAND_TPL_MODERATE: return "moderate";
    case ICELAND_TPL_HEAVY:    return "heavy";
    case ICELAND_TPL_TRAPPING: return "trapping";
    default:                   return "unknown";
    }
}

static inline const char *iceland_therm_status_name(iceland_thermal_status_t st) {
    switch (st) {
    case ICELAND_THERM_UNKNOWN:    return "unknown";
    case ICELAND_THERM_HELD:       return "held";
    case ICELAND_THERM_PUBLISH:    return "publish";
    case ICELAND_THERM_RETRY_WAIT: return "retry_wait";
    default:                       return "unknown";
    }
}

#ifdef __cplusplus
}
#endif

#endif // ICELAND_THERMAL_POLICY_H
