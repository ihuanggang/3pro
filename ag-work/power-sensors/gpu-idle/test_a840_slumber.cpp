// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for SM8850P DDR bandwidth voting, Adreno 840 idle slumber, and UFS AHIT register guard.
#include "a840_slumber_policy.h"
#include <cassert>
#include <cstdio>

static void testBandwidthVoting() {
    IcelandBwAggregator agg;
    iceland_bw_init(&agg);

    // Display ramp-up takes effect immediately (0 ms delay).
    assert(iceland_bw_request(&agg, kIcelandBwDisplay, 2000000, 4000000, 100));
    assert(agg.total.avg_kbps == 2000000 && agg.total.peak_kbps == 4000000);

    // Storage ramp-up takes effect immediately and sums avg, maxes peak.
    assert(iceland_bw_request(&agg, kIcelandBwStorage, 1500000, 6000000, 100));
    assert(agg.total.avg_kbps == 3500000 && agg.total.peak_kbps == 6000000);

    // CPU ramp-up must persist 8 ms before committing.
    assert(!iceland_bw_request(&agg, kIcelandBwCpu0, 1000000, 2000000, 100));
    assert(!iceland_bw_tick(&agg, 107));
    assert(iceland_bw_tick(&agg, 108));
    assert(agg.total.avg_kbps == 4500000 && agg.total.peak_kbps == 6000000);

    // Storage ramp-down must wait 64 ms before lowering.
    assert(!iceland_bw_request(&agg, kIcelandBwStorage, 0, 0, 200));
    assert(!iceland_bw_tick(&agg, 263));
    assert(iceland_bw_tick(&agg, 264));
    assert(agg.total.avg_kbps == 3000000 && agg.total.peak_kbps == 4000000);
}

static void testA840Slumber() {
    A840SlumberState st;
    a840_slumber_init(&st, 4000, 1000);

    assert(!a840_slumber_try_enter(&st, 4999));
    assert(a840_slumber_try_enter(&st, 5000));
    assert(st.state == kA840Slumber && st.slumbers == 1);

    // New work wakes GPU immediately.
    assert(a840_slumber_begin_work(&st, 5500));
    assert(st.state == kA840Active && st.wakes == 1 && st.inflight_submissions == 1);
    // Cannot re-enter slumber while work is in flight, even after 10 s.
    assert(!a840_slumber_try_enter(&st, 15500));

    a840_slumber_end_work(&st, 6000);
    // Display commit blocks slumber.
    st.display_commit_active = true;
    assert(!a840_slumber_try_enter(&st, 12000));
    st.display_commit_active = false;

    // GPU fault blocks slumber (preserve state for recovery/dump).
    st.gpu_faulted = true;
    assert(!a840_slumber_try_enter(&st, 12000));
    st.gpu_faulted = false;

    assert(a840_slumber_try_enter(&st, 10000));
    assert(st.state == kA840Slumber && st.slumbers == 2);
}

static void testUfsAhitGuard() {
    assert(iceland_ufs_ahit_register(false, false, 150) == 0u);
    assert(iceland_ufs_ahit_register(true, true, 150) == 0u);   // DMA poisoned -> disabled!
    assert(iceland_ufs_ahit_register(true, false, 0) == 0u);
    assert(iceland_ufs_ahit_register(true, false, 1024) == 0u);
    assert(iceland_ufs_ahit_register(true, false, 150) == ((3u << 10) | 150u));
}

int main() {
    testBandwidthVoting();
    testA840Slumber();
    testUfsAhitGuard();
    std::puts("PASS A840 slumber + SM8850P DDR bandwidth voter + UFS AHIT guard");
    return 0;
}
