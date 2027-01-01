// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for OPD2513 event-driven AutoRotatePolicy (v1.2.0 87000cd7).
#include "../AutoRotatePolicy.h"
#include <cassert>
#include <cstdio>

static void initAtZero(IcelandParAgent &a, const IcelandParConfig &c) {
    iceland_par_init(&a, &c);
    iceland_par_observed(&a, 0, 0);
    iceland_par_touch_done(&a, 0, 1, 0);
}

static void completeTurn(IcelandParAgent &a, int edge, uint64_t t, int wantDeg) {
    iceland_par_edge(&a, edge, t);
    assert(iceland_par_step(&a, t, 1).apply == -1);
    IcelandParDecision d = iceland_par_step(&a, t + a.cfg.rot.settle_ms, 1);
    assert(d.apply == wantDeg);
    iceland_par_applied(&a, wantDeg, 1, t + a.cfg.rot.settle_ms);
    iceland_par_observed(&a, wantDeg, t + a.cfg.rot.settle_ms + 50);
    d = iceland_par_step(&a, t + a.cfg.rot.settle_ms + 50, 1);
    assert(d.touch == wantDeg);
    iceland_par_touch_done(&a, wantDeg, 1, t + a.cfg.rot.settle_ms + 50);
}

int main() {
    IcelandParConfig c;
    iceland_par_defaults(&c);
    IcelandParAgent a;

    // 1. Basic settle + apply + confirm + touch sync + rotation lock.
    initAtZero(a, c);
    completeTurn(a, ICELAND_EDGE_LEFT, 1000, 90);
    assert(a.shown == 90 && a.touch == 90 && a.confirmed == 1);

    iceland_par_lock(&a, 1);
    iceland_par_edge(&a, ICELAND_EDGE_BOTTOM, 3000);
    assert(iceland_par_step(&a, 3000, 1).apply == -1);
    assert(iceland_par_step(&a, 4000, 1).apply == -1);
    assert(iceland_par_deadline(&a, 4000) == 0);
    iceland_par_lock(&a, 0);
    assert(iceland_par_step(&a, 4000, 1).apply == 180);

    // 2. Commit 87000cd7: blocked by !can_apply drops deadline to 0 (no 1 ms busy-spin).
    initAtZero(a, c);
    iceland_par_edge(&a, ICELAND_EDGE_BOTTOM, 1000);
    assert(iceland_par_step(&a, 1000, 0).apply == -1 && iceland_par_deadline(&a, 1000) == 1600);
    assert(iceland_par_step(&a, 1599, 0).apply == -1 && iceland_par_deadline(&a, 1600) == 1600);
    IcelandParDecision d = iceland_par_step(&a, 1600, 0);
    assert(d.apply == -1 && d.want == 180 && a.blocked == 1);
    assert(iceland_par_deadline(&a, 1600) == 0 && iceland_par_deadline(&a, 1700) == 0);
    // Wake/console return clears blocked and applies immediately.
    d = iceland_par_step(&a, 2600, 1);
    assert(d.apply == 180 && a.blocked == 0);

    // 3. Cover attached while asleep: deadline drops to 0 when blocked, applies 0 deg on wake.
    initAtZero(a, c);
    completeTurn(a, ICELAND_EDGE_LEFT, 1000, 90);
    iceland_par_cover(&a, ICELAND_COVER_ATTACHED, 3000);
    d = iceland_par_step(&a, 3000, 0);
    assert(d.apply == -1 && d.want == 0 && iceland_par_deadline(&a, 3000) == 0);
    assert(iceland_par_step(&a, 4000, 1).apply == 0);

    // 4. settle_ms == 0 under can_apply == 0 reaches d.want on second pass without busy-spin.
    IcelandParConfig zeroSettle = c;
    zeroSettle.rot.settle_ms = 0;
    initAtZero(a, zeroSettle);
    iceland_par_edge(&a, ICELAND_EDGE_BOTTOM, 2000);
    assert(iceland_par_step(&a, 2000, 0).apply == -1 && iceland_par_deadline(&a, 2000) == 2000);
    d = iceland_par_step(&a, 2000, 0);
    assert(d.apply == -1 && d.want == 180 && iceland_par_deadline(&a, 2000) == 0);

    // 5. Detach hold (1500 ms) prevents flip during pogo bounce; settles cleanly afterward.
    initAtZero(a, c);
    iceland_par_cover(&a, ICELAND_COVER_ATTACHED, 1000);
    iceland_par_cover(&a, ICELAND_COVER_DETACHED, 2000);
    iceland_par_edge(&a, ICELAND_EDGE_RIGHT, 2100);
    assert(iceland_par_step(&a, 3499, 1).apply == -1);
    assert(iceland_par_deadline(&a, 3499) == 3500);
    assert(iceland_par_step(&a, 3500, 1).apply == -1);
    assert(iceland_par_step(&a, 4100, 1).apply == 270);

    // 6. Manual System Settings rotation holds until tablet turns to a different edge.
    initAtZero(a, c);
    iceland_par_edge(&a, ICELAND_EDGE_TOP, 1000);
    iceland_par_observed(&a, 90, 2000);
    assert(a.manual == 1 && a.manual_changes == 1);
    assert(iceland_par_step(&a, 5000, 1).apply == -1);
    iceland_par_edge(&a, ICELAND_EDGE_BOTTOM, 6000);
    assert(a.manual == 0);
    assert(iceland_par_step(&a, 6000, 1).apply == -1);
    assert(iceland_par_step(&a, 6600, 1).apply == 180);

    // 7. Refused apply backs off (2000 ms), then retries; touch refusal retries after 5000 ms.
    initAtZero(a, c);
    iceland_par_edge(&a, ICELAND_EDGE_LEFT, 1000);
    assert(iceland_par_step(&a, 1000, 1).apply == -1);
    assert(iceland_par_step(&a, 1600, 1).apply == 90);
    iceland_par_applied(&a, 90, 0, 1600);
    assert(a.refused == 1 && a.retry_at == 3600);
    assert(iceland_par_step(&a, 3599, 1).apply == -1 && iceland_par_deadline(&a, 3599) == 3600);
    assert(iceland_par_step(&a, 3600, 1).apply == 90);

    std::puts("PASS OPD2513 Event-Driven Auto-Rotate Policy v1.2.0 (87000cd7 blocked-deadline, cover, backoff)");
    return 0;
}
