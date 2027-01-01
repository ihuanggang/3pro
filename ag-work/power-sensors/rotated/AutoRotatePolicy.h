/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * OPD2513 (OnePlus Pad 3 Pro / iceland) Automatic Display Rotation Policy
 * Ported from onepluspad-2pro-macos v1.2.0 (Sm8750Rotate AutoRotate.h/.c + commit 87000cd7):
 *   - Event-driven deadline state machine: par_deadline() drops to 0 when par_step() is
 *     blocked by !can_apply (display asleep, session off-console, or observing only),
 *     eliminating 1 ms busy-spin wakeups until IODisplayWrangler power-on or console change.
 *   - Keyboard cover lock (PAR_LOCK_HOLD default, PAR_LOCK_AT_ATTACH, PAR_LOCK_IGNORE) with
 *     1500 ms detach hold so pogo contact bounce never triggers accidental flips.
 *   - Confirmation & exponential backoff (2 s -> 60 s) when WindowServer refuses or fails to
 *     confirm a rotation within verify_ms; manual System Settings rotations are respected until
 *     the tablet turns to a new edge.
 *   - Touch driver rotation sync only after WindowServer confirms the displayed angle.
 *
 * Portable C/C++, integer-only, zero-heap.
 */
#ifndef ICELAND_AUTO_ROTATE_POLICY_H
#define ICELAND_AUTO_ROTATE_POLICY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ICELAND_EDGE_NONE   = -1,
    ICELAND_EDGE_TOP    = 0,
    ICELAND_EDGE_LEFT   = 1,
    ICELAND_EDGE_BOTTOM = 2,
    ICELAND_EDGE_RIGHT  = 3,
};

enum {
    ICELAND_COVER_UNKNOWN  = -1,
    ICELAND_COVER_DETACHED = 0,
    ICELAND_COVER_ATTACHED = 1,
};

enum {
    ICELAND_LOCK_IGNORE    = 0, /* cover does not affect rotation */
    ICELAND_LOCK_AT_ATTACH = 1, /* attaching turns to 0 once; user can rotate afterward */
    ICELAND_LOCK_HOLD      = 2, /* held at 0 for as long as the cover is attached (default) */
};

typedef struct {
    uint16_t degrees[4];    /* TOP, LEFT, BOTTOM, RIGHT -> 0, 90, 180, 270 by default */
    uint32_t settle_ms;     /* 600 ms edge settle dwell */
    uint32_t min_interval_ms; /* 1000 ms minimum between rotations */
} IcelandRotCoreConfig;

typedef struct {
    int      rotation;      /* degrees last asked for, -1 before first */
    int      edge;          /* last observed edge */
    uint64_t edge_since;
    uint64_t changed_ms;
} IcelandRotCore;

typedef struct {
    IcelandRotCoreConfig rot;
    uint32_t detach_hold_ms;        /* 1500 */
    uint32_t verify_ms;             /* 2000 */
    uint32_t retry_first_ms;        /* 2000 */
    uint32_t retry_max_ms;          /* 60000 */
    uint32_t touch_retry_ms;        /* 5000 */
    int      cover_lock;            /* ICELAND_LOCK_HOLD */
    int      unknown_cover_attached;/* 0: absent keyboard counts as detached */
} IcelandParConfig;

typedef struct {
    IcelandParConfig cfg;
    IcelandRotCore   rot;
    int      cover;
    uint64_t hold_until;
    int      force;
    int      edge;
    int      locked;
    int      blocked;               /* v1.2.0 (87000cd7): last par_step wanted apply but !can_apply */
    int      shown;                 /* degrees WindowServer shows, -1 unknown */
    int      asked;                 /* degrees requested and awaiting readback, -1 none */
    uint64_t asked_ms;
    int      manual;
    int      manual_edge;
    uint32_t failures;
    uint32_t backoff_ms;
    uint64_t retry_at;
    int      touch;                 /* degrees touch driver was told, -1 none */
    uint64_t touch_retry_at;
    uint32_t applies;
    uint32_t confirmed;
    uint32_t refused;
    uint32_t unconfirmed;
    uint32_t manual_changes;
} IcelandParAgent;

typedef struct {
    int         apply; /* -1, or degrees to request from WindowServer now */
    int         want;  /* -1, or degrees desired by policy */
    int         touch; /* -1, or degrees to report to touch driver now */
    const char *why;
} IcelandParDecision;

static inline const char *iceland_edge_name(int edge) {
    switch (edge) {
    case ICELAND_EDGE_TOP:    return "top";
    case ICELAND_EDGE_LEFT:   return "left";
    case ICELAND_EDGE_BOTTOM: return "bottom";
    case ICELAND_EDGE_RIGHT:  return "right";
    default:                  return "none";
    }
}

static inline int iceland_par_valid_degrees(int degrees) {
    return degrees == 0 || degrees == 90 || degrees == 180 || degrees == 270;
}

static inline void iceland_rot_core_defaults(IcelandRotCoreConfig *c) {
    c->degrees[ICELAND_EDGE_TOP]    = 0u;
    c->degrees[ICELAND_EDGE_LEFT]   = 90u;
    c->degrees[ICELAND_EDGE_BOTTOM] = 180u;
    c->degrees[ICELAND_EDGE_RIGHT]  = 270u;
    c->settle_ms       = 600u;
    c->min_interval_ms = 1000u;
}

static inline void iceland_rot_core_init(IcelandRotCore *r) {
    r->rotation   = -1;
    r->edge       = ICELAND_EDGE_NONE;
    r->edge_since = 0u;
    r->changed_ms = 0u;
}

static inline int iceland_rot_core_step(IcelandRotCore *r, const IcelandRotCoreConfig *c,
                                        int edge, int attached, int locked, uint64_t now_ms) {
    if (attached) {
        r->edge = ICELAND_EDGE_NONE;
        if (r->rotation == 0) return -1;
        r->rotation   = 0;
        r->changed_ms = now_ms;
        return 0;
    }
    if (edge < ICELAND_EDGE_TOP || edge > ICELAND_EDGE_RIGHT) {
        r->edge = ICELAND_EDGE_NONE;
        return -1;
    }
    if (edge != r->edge) {
        r->edge       = edge;
        r->edge_since = now_ms;
        return -1;
    }
    if (locked || now_ms < r->edge_since || (now_ms - r->edge_since) < c->settle_ms) return -1;
    const int want = (int)c->degrees[edge];
    if (want == r->rotation) return -1;
    if (r->rotation >= 0 && (now_ms < r->changed_ms || (now_ms - r->changed_ms) < c->min_interval_ms)) return -1;
    r->rotation   = want;
    r->changed_ms = now_ms;
    return want;
}

static inline void iceland_par_defaults(IcelandParConfig *c) {
    iceland_rot_core_defaults(&c->rot);
    c->detach_hold_ms         = 1500u;
    c->verify_ms              = 2000u;
    c->retry_first_ms         = 2000u;
    c->retry_max_ms           = 60000u;
    c->touch_retry_ms         = 5000u;
    c->cover_lock             = ICELAND_LOCK_HOLD;
    c->unknown_cover_attached = 0;
}

static inline int iceland_par_attached_value(const IcelandParAgent *a, int cover) {
    return cover == ICELAND_COVER_ATTACHED ||
           (cover == ICELAND_COVER_UNKNOWN && a->cfg.unknown_cover_attached);
}

static inline void iceland_par_init(IcelandParAgent *a, const IcelandParConfig *c) {
    a->cfg            = *c;
    iceland_rot_core_init(&a->rot);
    a->cover          = ICELAND_COVER_UNKNOWN;
    a->hold_until     = 0u;
    a->force          = (a->cfg.cover_lock != ICELAND_LOCK_IGNORE) &&
                        iceland_par_attached_value(a, ICELAND_COVER_UNKNOWN);
    a->edge           = ICELAND_EDGE_NONE;
    a->locked         = 0;
    a->blocked        = 0;
    a->shown          = -1;
    a->asked          = -1;
    a->asked_ms       = 0u;
    a->manual         = 0;
    a->manual_edge    = ICELAND_EDGE_NONE;
    a->failures       = 0u;
    a->backoff_ms     = 0u;
    a->retry_at       = 0u;
    a->touch          = -1;
    a->touch_retry_at = 0u;
    a->applies        = 0u;
    a->confirmed      = 0u;
    a->refused        = 0u;
    a->unconfirmed    = 0u;
    a->manual_changes = 0u;
}

static inline int iceland_par_edge_of_degrees(const IcelandParConfig *c, int degrees) {
    for (int e = ICELAND_EDGE_TOP; e <= ICELAND_EDGE_RIGHT; ++e) {
        if ((int)c->rot.degrees[e] == degrees) return e;
    }
    return ICELAND_EDGE_NONE;
}

static inline int iceland_par_cover_now(const IcelandParAgent *a, uint64_t now_ms) {
    if (a->cfg.cover_lock == ICELAND_LOCK_IGNORE) return 0;
    if (iceland_par_attached_value(a, a->cover)) return 1;
    if (a->hold_until && now_ms < a->hold_until) return 2;
    return 0;
}

static inline void iceland_par_cover(IcelandParAgent *a, int cover, uint64_t now_ms) {
    if (cover != ICELAND_COVER_ATTACHED && cover != ICELAND_COVER_DETACHED) cover = ICELAND_COVER_UNKNOWN;
    if (cover == a->cover) return;
    const int was = iceland_par_attached_value(a, a->cover);
    const int is  = iceland_par_attached_value(a, cover);
    a->cover = cover;
    if (is && !was) {
        a->force      = (a->cfg.cover_lock != ICELAND_LOCK_IGNORE);
        a->hold_until = 0u;
    } else if (was && !is) {
        a->force      = 0;
        a->hold_until = now_ms + a->cfg.detach_hold_ms;
    }
    a->rot.edge = ICELAND_EDGE_NONE;
}

static inline void iceland_par_edge(IcelandParAgent *a, int edge, uint64_t now_ms) {
    (void)now_ms;
    if (edge < ICELAND_EDGE_TOP || edge > ICELAND_EDGE_RIGHT) edge = ICELAND_EDGE_NONE;
    if (edge != ICELAND_EDGE_NONE && edge != a->edge) {
        a->failures   = 0u;
        a->backoff_ms = 0u;
        a->retry_at   = 0u;
    }
    a->edge = edge;
    if (a->manual && edge != ICELAND_EDGE_NONE && edge != a->manual_edge) a->manual = 0;
}

static inline void iceland_par_lock(IcelandParAgent *a, int locked) {
    a->locked = (locked != 0);
}

static inline void iceland_par_failed(IcelandParAgent *a, uint64_t now_ms) {
    ++a->failures;
    if (!a->backoff_ms) {
        a->backoff_ms = a->cfg.retry_first_ms;
    } else {
        a->backoff_ms = (a->backoff_ms > a->cfg.retry_max_ms / 2u)
                            ? a->cfg.retry_max_ms
                            : (a->backoff_ms * 2u);
    }
    a->retry_at     = now_ms + a->backoff_ms;
    a->rot.rotation = a->shown;
}

static inline void iceland_par_observed(IcelandParAgent *a, int degrees, uint64_t now_ms) {
    if (!iceland_par_valid_degrees(degrees)) return;
    if (a->asked >= 0) {
        if (degrees != a->asked) return;
        a->asked        = -1;
        a->shown        = degrees;
        a->rot.rotation = degrees;
        a->failures     = 0u;
        a->backoff_ms   = 0u;
        a->retry_at     = 0u;
        a->manual       = 0;
        ++a->confirmed;
        if (degrees == 0 && a->cfg.cover_lock == ICELAND_LOCK_AT_ATTACH) a->force = 0;
        return;
    }
    if (degrees == a->shown) return;
    if (a->shown >= 0) {
        a->manual         = 1;
        a->manual_edge    = a->edge;
        ++a->manual_changes;
        a->rot.changed_ms = now_ms;
        if (a->cfg.cover_lock == ICELAND_LOCK_AT_ATTACH) a->force = 0;
    }
    a->shown        = degrees;
    a->rot.rotation = degrees;
}

static inline void iceland_par_applied(IcelandParAgent *a, int degrees, int ok, uint64_t now_ms) {
    if (ok && iceland_par_valid_degrees(degrees)) {
        a->asked          = degrees;
        a->asked_ms       = now_ms;
        ++a->applies;
        a->rot.rotation   = degrees;
        a->rot.changed_ms = now_ms;
        return;
    }
    ++a->refused;
    iceland_par_failed(a, now_ms);
}

static inline void iceland_par_touch_done(IcelandParAgent *a, int degrees, int ok, uint64_t now_ms) {
    if (ok) a->touch = degrees;
    else a->touch_retry_at = now_ms + a->cfg.touch_retry_ms;
}

static inline IcelandParDecision iceland_par_step(IcelandParAgent *a, uint64_t now_ms, int can_apply) {
    IcelandParDecision d = {-1, -1, -1, "nothing to do"};
    a->blocked = 0;
    if (a->shown >= 0 && a->touch != a->shown && now_ms >= a->touch_retry_at) d.touch = a->shown;
    if (a->asked >= 0) {
        if (now_ms >= a->asked_ms && (now_ms - a->asked_ms) < a->cfg.verify_ms) {
            d.why = "waiting for the rotation to show";
            return d;
        }
        a->asked = -1;
        ++a->unconfirmed;
        iceland_par_failed(a, now_ms);
        d.why = "the rotation asked for did not show: backing off";
        return d;
    }
    if (a->shown < 0) {
        d.why = "the rotation shown is not known yet";
        return d;
    }
    const int cover = iceland_par_cover_now(a, now_ms);
    const uint64_t changed = a->rot.changed_ms;
    if (cover == 1) {
        a->rot.edge = ICELAND_EDGE_NONE;
        d.why = "the keyboard cover is attached";
        if (!a->force || a->shown == 0) {
            if (a->shown == 0 && a->cfg.cover_lock == ICELAND_LOCK_AT_ATTACH) a->force = 0;
            return d;
        }
        d.want = 0;
        if (now_ms >= a->rot.changed_ms && (now_ms - a->rot.changed_ms) < a->cfg.rot.min_interval_ms) {
            d.why = "the keyboard cover is attached: 0 after the minimum interval";
            return d;
        }
    } else if (cover == 2) {
        a->rot.edge = ICELAND_EDGE_NONE;
        d.why = "the keyboard cover was just detached";
        return d;
    } else {
        const int r = iceland_rot_core_step(&a->rot, &a->cfg.rot, a->edge, 0,
                                            a->locked || a->manual, now_ms);
        if (r < 0 || r == a->shown) {
            a->rot.rotation = a->shown;
            d.why = a->locked ? "rotation locked"
                  : a->manual ? "a rotation chosen by hand holds until the tablet turns"
                  : a->edge == ICELAND_EDGE_NONE ? "no edge up (flat, or no sensor)"
                  : "nothing to do";
            return d;
        }
        d.want = r;
        d.why  = "the tablet turned";
    }
    if (!can_apply || now_ms < a->retry_at) {
        a->rot.rotation   = a->shown;
        a->rot.changed_ms = changed;
        a->blocked        = !can_apply;
        d.why = !can_apply
                    ? "wanted, but not now (session, display asleep, or observing only)"
                    : "wanted, backing off after a failure";
        return d;
    }
    d.apply = d.want;
    return d;
}

static inline uint64_t iceland_par_deadline(const IcelandParAgent *a, uint64_t now_ms) {
    uint64_t best = 0u;
#define ICELAND_PAR_TAKE(t) do { const uint64_t t_ = (t); if (t_ && (!best || t_ < best)) best = t_; } while (0)
    if (a->shown >= 0 && a->touch != a->shown) {
        ICELAND_PAR_TAKE(a->touch_retry_at > now_ms ? a->touch_retry_at : now_ms);
    }
    if (a->asked >= 0) {
        const uint64_t verify = a->asked_ms + a->cfg.verify_ms;
        ICELAND_PAR_TAKE(now_ms + 250u < verify ? now_ms + 250u : verify);
    } else if (a->shown >= 0) {
        const int cover = iceland_par_cover_now(a, now_ms);
        uint64_t at = 0u;
        if (cover == 1) {
            if (a->force && a->shown != 0) at = a->rot.changed_ms + a->cfg.rot.min_interval_ms;
        } else if (cover == 2) {
            at = a->hold_until;
        } else if (!a->locked && !a->manual && a->edge != ICELAND_EDGE_NONE &&
                   (int)a->cfg.rot.degrees[a->edge] != a->shown) {
            const uint64_t settle = (a->rot.edge == a->edge) ? (a->rot.edge_since + a->cfg.rot.settle_ms) : now_ms;
            const uint64_t interval = (a->rot.rotation >= 0) ? (a->rot.changed_ms + a->cfg.rot.min_interval_ms) : 0u;
            at = settle > interval ? settle : interval;
        }
        if (at && !a->blocked) ICELAND_PAR_TAKE(at > a->retry_at ? at : a->retry_at);
    }
#undef ICELAND_PAR_TAKE
    return (best && best < now_ms) ? now_ms : best;
}

#ifdef __cplusplus
}
#endif

#endif /* ICELAND_AUTO_ROTATE_POLICY_H */
