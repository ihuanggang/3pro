// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for OPD2513 ThermalPolicy (including all Codex ag-v6/thermal audit cases).
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../ThermalPolicy.h"

struct MockNotify {
    bool failSet = false;
    bool failPost = false;
    unsigned sets = 0u;
    unsigned posts = 0u;

    iceland_thermal_status_t deliver(iceland_thermal_state_t &st, const iceland_thermal_sample_t &s,
                                     uint32_t *outLvl) {
        iceland_thermal_status_t rc = iceland_thermal_evaluate(&st, &s, outLvl);
        if (rc == ICELAND_THERM_PUBLISH) {
            ++sets;
            const bool setOk = !failSet;
            bool postOk = false;
            if (setOk) {
                ++posts;
                postOk = !failPost;
            }
            iceland_thermal_commit_delivery(&st, *outLvl, setOk, postOk, s.now_ms);
        }
        return rc;
    }
};

int main() {
    iceland_thermal_state_t st;
    MockNotify mock{};
    uint32_t lvl = 99u;

    // 1. Missing/invalid sensors -> UNKNOWN, never emits synthetic NOMINAL, increments invalid_streak.
    iceland_thermal_init(&st);
    iceland_thermal_sample_t inv = {
        ICELAND_TEMP_INVALID, ICELAND_TEMP_INVALID, ICELAND_TEMP_INVALID, ICELAND_TEMP_INVALID, 0u, 1000ULL
    };
    assert(mock.deliver(st, inv, &lvl) == ICELAND_THERM_UNKNOWN);
    assert(!st.delivered_valid && !st.telemetry_complete && st.invalid_streak == 1u);
    assert(mock.sets == 0u && mock.posts == 0u);

    // 2. Codex repro: synthetic fallback 30 C battery alone MUST NOT publish NOMINAL!
    iceland_thermal_sample_t fallbackOnly = {
        ICELAND_TEMP_INVALID, ICELAND_TEMP_INVALID, ICELAND_TEMP_INVALID, 300, ICELAND_THERM_SRC_BATT, 2000ULL
    };
    assert(mock.deliver(st, fallbackOnly, &lvl) == ICELAND_THERM_UNKNOWN);
    assert(!st.delivered_valid && mock.sets == 0u && mock.posts == 0u);
    // Any incomplete fresh_direct_mask (< 0x0F) on cool temps returns UNKNOWN.
    for (uint32_t mask = 0u; mask < ICELAND_THERM_SRC_ALL; ++mask) {
        iceland_thermal_sample_t partialCool = {420, 450, 400, 310, mask, 2500ULL};
        assert(mock.deliver(st, partialCool, &lvl) == ICELAND_THERM_UNKNOWN);
        assert(mock.sets == 0u);
    }

    // 3. First complete fresh direct cool sample publishes NOMINAL once; duplicate is HELD.
    iceland_thermal_sample_t cool = {420, 450, 400, 310, ICELAND_THERM_SRC_ALL, 3000ULL};
    assert(mock.deliver(st, cool, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_NOMINAL);
    assert(st.delivered_valid && st.delivered_level == ICELAND_TPL_NOMINAL && st.invalid_streak == 0u);
    assert(mock.deliver(st, cool, &lvl) == ICELAND_THERM_HELD && lvl == ICELAND_TPL_NOMINAL);

    // 4. Die hysteresis (90/105/112 C, hyst 5/5/4 C) + Battery shell hysteresis (41/45/51 C, hyst 1/1/1 C).
    iceland_thermal_sample_t modDie = {900, 500, 500, 330, ICELAND_THERM_SRC_ALL, 4000ULL};
    assert(mock.deliver(st, modDie, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_MODERATE);
    iceland_thermal_sample_t hystHold = {860, 500, 500, 330, ICELAND_THERM_SRC_ALL, 5000ULL};
    assert(mock.deliver(st, hystHold, &lvl) == ICELAND_THERM_HELD && lvl == ICELAND_TPL_MODERATE);
    iceland_thermal_sample_t hystClear = {849, 500, 500, 330, ICELAND_THERM_SRC_ALL, 6000ULL};
    assert(mock.deliver(st, hystClear, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_NOMINAL);

    iceland_thermal_sample_t bMod = {400, 400, 400, 410, ICELAND_THERM_SRC_ALL, 7000ULL};
    assert(mock.deliver(st, bMod, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_MODERATE);
    iceland_thermal_sample_t bHeavy = {400, 400, 400, 450, ICELAND_THERM_SRC_ALL, 8000ULL};
    assert(mock.deliver(st, bHeavy, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_HEAVY);
    iceland_thermal_sample_t bTrap = {400, 400, 400, 510, ICELAND_THERM_SRC_ALL, 9000ULL};
    assert(mock.deliver(st, bTrap, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_TRAPPING);
    iceland_thermal_sample_t bTrapHold = {400, 400, 400, 500, ICELAND_THERM_SRC_ALL, 10000ULL};
    assert(mock.deliver(st, bTrapHold, &lvl) == ICELAND_THERM_HELD && lvl == ICELAND_TPL_TRAPPING);
    iceland_thermal_sample_t bDropHeavy = {400, 400, 400, 499, ICELAND_THERM_SRC_ALL, 11000ULL};
    assert(mock.deliver(st, bDropHeavy, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_HEAVY);

    // 5. Never emits SLEEPING (4) even at extreme reading.
    iceland_thermal_sample_t extreme = {1300, 1300, 1300, 600, ICELAND_THERM_SRC_ALL, 12000ULL};
    assert(mock.deliver(st, extreme, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_TRAPPING);
    assert(strcmp(iceland_tpl_name(lvl), "trapping") == 0);

    // 6. Codex repro: set failure, post failure, and both failures ->
    //    - set failure MUST suppress notify_post!
    //    - rate-limited retry retries after backoff and confirms delivery.
    //    - partial failure (set ok, post fail) forces reconciliation even if next level equals old level!
    for (unsigned mode = 1u; mode <= 3u; ++mode) {
        iceland_thermal_init(&st);
        mock = {};
        mock.failSet  = (mode & 1u) != 0u;
        mock.failPost = (mode & 2u) != 0u;

        iceland_thermal_sample_t hot = {1120, 500, 500, 320, ICELAND_THERM_SRC_ALL, 10000ULL};
        assert(mock.deliver(st, hot, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_TRAPPING);
        assert(!st.delivered_valid && st.delivery_failures == 1u);
        assert(mock.sets == 1u);
        // Critical invariant: post is ONLY called if set succeeded!
        assert(mock.posts == (mock.failSet ? 0u : 1u));

        // Within 1000 ms backoff window -> rate-limited RETRY_WAIT (no spam).
        hot.now_ms = 10500ULL;
        assert(mock.deliver(st, hot, &lvl) == ICELAND_THERM_RETRY_WAIT);
        assert(mock.sets == 1u);

        // After 1000 ms backoff expires and notifyd recovers -> retries and delivers cleanly!
        mock.failSet = mock.failPost = false;
        hot.now_ms = 11000ULL;
        assert(mock.deliver(st, hot, &lvl) == ICELAND_THERM_PUBLISH);
        assert(st.delivered_valid && st.delivered_level == ICELAND_TPL_TRAPPING && st.delivery_failures == 0u);
        assert(mock.deliver(st, hot, &lvl) == ICELAND_THERM_HELD);

        // Partial delivery (set ok for NOMINAL, post failed) -> even if next sample jumps back to TRAPPING
        // (matching old delivered_level), needs_reconcile forces re-publish!
        mock.failPost = true;
        iceland_thermal_sample_t coolRe = {420, 450, 400, 310, ICELAND_THERM_SRC_ALL, 12000ULL};
        assert(mock.deliver(st, coolRe, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_NOMINAL);
        assert(st.needs_reconcile && !st.delivered_valid);
        mock.failPost = false;
        hot.now_ms = 13000ULL;
        assert(mock.deliver(st, hot, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_TRAPPING);
        assert(st.delivered_valid && !st.needs_reconcile && st.delivered_level == ICELAND_TPL_TRAPPING);
    }

    // 7. Fail-safe upward escalation on incomplete telemetry: if battery disappears but direct CPU_M
    //    spikes to 112 C, still escalate immediately; never downgrade until all 4 direct channels return!
    iceland_thermal_init(&st);
    mock = {};
    iceland_thermal_sample_t partialHot = {
        1120, 500, 500, ICELAND_TEMP_INVALID,
        ICELAND_THERM_SRC_CPU_M | ICELAND_THERM_SRC_CPU_P | ICELAND_THERM_SRC_GPU,
        20000ULL
    };
    assert(mock.deliver(st, partialHot, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_TRAPPING);
    assert(st.delivered_valid && st.delivered_level == ICELAND_TPL_TRAPPING && !st.telemetry_complete);
    // Cool partial sample (still missing battery) MUST NOT downgrade from TRAPPING to NOMINAL!
    iceland_thermal_sample_t partialCoolAfterHot = {
        420, 450, 400, ICELAND_TEMP_INVALID,
        ICELAND_THERM_SRC_CPU_M | ICELAND_THERM_SRC_CPU_P | ICELAND_THERM_SRC_GPU,
        22000ULL
    };
    assert(mock.deliver(st, partialCoolAfterHot, &lvl) == ICELAND_THERM_UNKNOWN);
    assert(st.current_level == ICELAND_TPL_TRAPPING && st.delivered_level == ICELAND_TPL_TRAPPING);
    // Once all 4 direct fresh channels return cool -> cleanly downgrades to NOMINAL.
    iceland_thermal_sample_t fullCoolAfterHot = {420, 450, 400, 310, ICELAND_THERM_SRC_ALL, 24000ULL};
    assert(mock.deliver(st, fullCoolAfterHot, &lvl) == ICELAND_THERM_PUBLISH && lvl == ICELAND_TPL_NOMINAL);

    printf("PASS OPD2513 Thermal Policy (decoupled delivery, set-before-post, retry, provenance & fail-safe)\n");
    return 0;
}
