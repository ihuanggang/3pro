// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../BenchMetrics.h"
#include <cassert>
#include <cmath>
#include <cstdio>

int main() {
    assert(iceland_battery_milli_c(3245) == 32450);
    assert(iceland_battery_milli_c(-500) == -5000);
    assert(iceland_power_mw(4150, -520) == -2158);
    assert(iceland_power_mw(4350, 2000) == 8700);

    double vals[] = {8.3, 8.4, 8.2, 16.9, 8.3, 8.3, 8.4, 8.2, 25.1, 8.3};
    assert(iceland_count_long_frames(vals, 10, 120.0) == 2u); // > 16.667 ms: 16.9 & 25.1
    IcelandDist d{};
    iceland_compute_dist(vals, 10, &d);
    assert(d.n == 10u);
    assert(std::fabs(d.min_v - 8.2) < 1e-6);
    assert(std::fabs(d.max_v - 25.1) < 1e-6);
    assert(d.p50 <= d.p95 && d.p95 <= d.p99 && d.p99 <= d.max_v);

    std::puts("PASS OPD2513 Bench Metrics (battery mC/mW, percentiles, 120Hz jank detector)");
    return 0;
}
