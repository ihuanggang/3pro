/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Pure refresh-rate policy for OnePlus Pad 3 Pro (OPD2513 / 30..144 Hz DPU13 panel).
 * Shared by iceland-panel-rate LaunchAgent and host ASan+UBSan tests.
 */
#ifndef ICELAND_PANEL_RATE_POLICY_H
#define ICELAND_PANEL_RATE_POLICY_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum iceland_pr_action {
    ICELAND_PR_KEEP              = 0,
    ICELAND_PR_SET_PERMANENT     = 1,
    ICELAND_PR_SET_TEMP          = 2,
    ICELAND_PR_RESTORE_PERMANENT = 3,
};

typedef struct {
    double current_hz;
    double preferred_hz;
    bool   topology_seen;
    bool   pen_in_use;
    bool   low_power_mode;
    bool   adaptive_idle_enabled;
    double idle_seconds;
    double idle_drop_threshold_sec;
    bool   temporarily_overridden;
} IcelandPanelRateFacts;

typedef struct {
    enum iceland_pr_action action;
    double                 target_hz;
    bool                   record_topology;
    bool                   update_preferred;
} IcelandPanelRateDecision;

static inline bool iceland_pr_rate_matches(double a, double b) {
    const double d = a - b;
    return d > -1.0 && d < 1.0;
}

static inline double iceland_pr_clamp_preferred(double hz) {
    if (hz >= 143.0) return 144.0;
    if (hz >= 119.0) return 120.0;
    if (hz >= 89.0)  return 90.0;
    if (hz >= 59.0)  return 60.0;
    return 120.0;
}

static inline IcelandPanelRateDecision iceland_pr_decide(const IcelandPanelRateFacts *f) {
    IcelandPanelRateDecision out = { ICELAND_PR_KEEP, 0.0, false, false };
    /* Leave 30 Hz (kernel idle DFPS), unknown, or non-standard panel rates untouched. */
    if (!f || !(iceland_pr_rate_matches(f->current_hz, 60.0) ||
                iceland_pr_rate_matches(f->current_hz, 90.0) ||
                iceland_pr_rate_matches(f->current_hz, 120.0) ||
                iceland_pr_rate_matches(f->current_hz, 144.0))) return out;

    /* 1. Active stylus cap (when not overridden by Low Power Mode 60 Hz): cap 144 -> 120 Hz without bumping 60/90 Hz up. */
    if (f->pen_in_use && !f->low_power_mode) {
        if (f->current_hz > 121.0) {
            out.action = ICELAND_PR_SET_TEMP;
            out.target_hz = 120.0;
        }
        return out;
    }

    /* 2. macOS Low Power Mode: cap panel to <= 60 Hz temporarily while preserving user's permanent rate. */
    if (f->low_power_mode) {
        if (f->current_hz > 61.0) {
            out.action = ICELAND_PR_SET_TEMP;
            out.target_hz = 60.0;
        }
        return out;
    }

    /* 3. Opt-in HID-idle drop (ProMotion-style static screen savings): drop to 60 Hz after idle threshold. */
    if (f->adaptive_idle_enabled && f->idle_drop_threshold_sec > 0.0 &&
        f->idle_seconds >= f->idle_drop_threshold_sec) {
        if (f->current_hz > 61.0) {
            out.action = ICELAND_PR_SET_TEMP;
            out.target_hz = 60.0;
        }
        return out;
    }

    /* 4. Temporary override (pen/LPM/idle) just ended: restore user's permanent System Settings display config. */
    if (f->temporarily_overridden) {
        out.action = ICELAND_PR_RESTORE_PERMANENT;
        return out;
    }

    /* 5. First time seeing this display UUID combination: initialize to preferred rate (default 120 Hz instead of 144 Hz). */
    if (!f->topology_seen) {
        const double pref = iceland_pr_clamp_preferred(f->preferred_hz);
        out.target_hz = pref;
        out.record_topology = true;
        if (!iceland_pr_rate_matches(f->current_hz, pref)) {
            out.action = ICELAND_PR_SET_PERMANENT;
        }
        return out;
    }

    /* 6. Seen topology in normal mode: respect and track user's own System Settings choice. */
    out.update_preferred = true;
    out.target_hz = iceland_pr_clamp_preferred(f->current_hz);
    return out;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_PANEL_RATE_POLICY_H */
