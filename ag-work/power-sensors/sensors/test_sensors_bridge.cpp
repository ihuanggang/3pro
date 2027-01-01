// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for OPD2513 ALS auto-brightness and 4-way accelerometer auto-rotation.
#include "IcelandSensorsBridge.h"
#include <cassert>
#include <cstdio>

static void testAutoBrightness() {
    IcelandAutoBrightState st;
    iceland_ab_init(&st);
    uint32_t lv = 0;

    // 1. Reject RGB/invalid unit (e.g., 2850 K mistakenly tagged invalid) & unreliable accuracy (0/1).
    IcelandAlsSample badUnit{0, 2850000, kIcelandAccHigh, false, 1000};
    assert(!iceland_ab_ingest(&st, &badUnit, 1050, &lv));
    IcelandAlsSample lowAcc{0, 570000, kIcelandAccLow, true, 1000};
    assert(!iceland_ab_ingest(&st, &lowAcc, 1050, &lv));
    // Stale sample (> 1500 ms) rejected.
    IcelandAlsSample stale{0, 570000, kIcelandAccHigh, true, 1000};
    assert(!iceland_ab_ingest(&st, &stale, 2600, &lv));

    // 2. Real OPD2513 Android baseline (~570 lux) accepted, never drops to 0.
    IcelandAlsSample ok{0, 570000, kIcelandAccHigh, true, 1000};
    assert(iceland_ab_ingest(&st, &ok, 1100, &lv));
    assert(lv > st.min_auto_level && lv < st.max_auto_level);

    // 3. Small fluctuation (<15%) suppressed by hysteresis.
    IcelandAlsSample jitter{0, 590000, kIcelandAccHigh, true, 1500};
    assert(!iceland_ab_ingest(&st, &jitter, 1550, &lv));

    // 4. Manual override respected on moderate change, yields on large shift (>35% + 10 lux).
    iceland_ab_manual_set(&st, 2800);
    IcelandAlsSample modShift{0, 700000, kIcelandAccHigh, true, 2000};
    assert(!iceland_ab_ingest(&st, &modShift, 2050, &lv));
    IcelandAlsSample bigDark{0, 10000, kIcelandAccHigh, true, 3000};
    assert(iceland_ab_ingest(&st, &bigDark, 3050, &lv));
    assert(lv >= st.min_auto_level && lv < 1000);

    // 5. Wake increments session_epoch -> stale pre-sleep epoch sample MUST be rejected.
    iceland_ab_on_wake(&st);
    IcelandAlsSample preSleep{0, 5000000, kIcelandAccHigh, true, 4000};
    assert(!iceland_ab_ingest(&st, &preSleep, 4050, &lv));
    IcelandAlsSample postWake{1, 5000000, kIcelandAccHigh, true, 4100};
    assert(iceland_ab_ingest(&st, &postWake, 4150, &lv));
    assert(lv > 3000);

    // 6. Dual KTZ8869 unhealthy or display dark halts auto-output.
    st.dual_ktz_healthy = false;
    IcelandAlsSample dark2{1, 0, kIcelandAccHigh, true, 5000};
    assert(!iceland_ab_ingest(&st, &dark2, 5050, &lv));
}

static void testAutoRotate() {
    IcelandRotateState st;
    iceland_rotate_init(&st);
    IcelandOrientation o = kIcelandOrientLandscape0;

    // Lying flat -> no rotation.
    assert(!iceland_rotate_ingest(&st, 100, 100, 980, 100, &o));

    // Tilt to Portrait 90: requires 350 ms dwell.
    assert(!iceland_rotate_ingest(&st, 950, 50, 100, 200, &o));
    assert(!iceland_rotate_ingest(&st, 950, 50, 100, 549, &o));
    assert(iceland_rotate_ingest(&st, 950, 50, 100, 550, &o));
    assert(o == kIcelandOrientPortrait90);

    // Diagonal ambiguity -> holds Portrait 90.
    assert(!iceland_rotate_ingest(&st, 700, 680, 100, 1000, &o));
    assert(st.current == kIcelandOrientPortrait90);

    // Attach Pogo keyboard cover -> immediately locks back to Landscape 0!
    st.cover_attached = true;
    assert(iceland_rotate_ingest(&st, 950, 50, 100, 1200, &o));
    assert(o == kIcelandOrientLandscape0);
    // Stays locked to Landscape 0 even when rotated.
    assert(!iceland_rotate_ingest(&st, -950, 50, 100, 2000, &o));

    // Detach cover -> can rotate to Portrait 270 after dwell.
    st.cover_attached = false;
    assert(!iceland_rotate_ingest(&st, -950, 50, 100, 2100, &o));
    assert(iceland_rotate_ingest(&st, -950, 50, 100, 2450, &o));
    assert(o == kIcelandOrientPortrait270);
}

int main() {
    testAutoBrightness();
    testAutoRotate();
    std::puts("PASS OPD2513 sensors bridge (unit-safe ALS auto-brightness + 4-way auto-rotate + cover lock)");
    return 0;
}
