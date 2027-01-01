// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for OPD2513 30..144 Hz refresh-rate policy.
#include "../PanelRatePolicy.h"
#include <cassert>
#include <cstdio>

int main() {
    // 1. Unseen display topology booting at macOS's 144 Hz default -> permanently set to 120 Hz & record.
    {
        IcelandPanelRateFacts f{144.0, 120.0, false, false, false, false, 0.0, 8.0, false};
        auto d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_SET_PERMANENT);
        assert(iceland_pr_rate_matches(d.target_hz, 120.0));
        assert(d.record_topology);
    }

    // 2. Seen topology where user explicitly chose 144 Hz in System Settings -> KEEP and track 144 Hz!
    {
        IcelandPanelRateFacts f{144.0, 120.0, true, false, false, false, 0.0, 8.0, false};
        auto d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_KEEP);
        assert(d.update_preferred);
        assert(iceland_pr_rate_matches(d.target_hz, 144.0));
    }

    // 3. Stylus in hand at 144 Hz -> temporary drop to 120 Hz; at 60 Hz -> KEEP (do NOT bump up!).
    {
        IcelandPanelRateFacts f144{144.0, 144.0, true, true, false, false, 0.0, 8.0, false};
        auto d144 = iceland_pr_decide(&f144);
        assert(d144.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d144.target_hz, 120.0));

        IcelandPanelRateFacts f60{60.0, 60.0, true, true, false, false, 0.0, 8.0, false};
        auto d60 = iceland_pr_decide(&f60);
        assert(d60.action == ICELAND_PR_KEEP);
    }

    // 4. Stylus leaves after temp override -> restore permanent display configuration.
    {
        IcelandPanelRateFacts f{120.0, 144.0, true, false, false, false, 0.0, 8.0, true};
        auto d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_RESTORE_PERMANENT);
    }

    // 5. Low Power Mode drops 120/144 Hz -> 60 Hz temp; leaving LPM restores permanent config.
    {
        IcelandPanelRateFacts f{120.0, 120.0, true, false, true, false, 0.0, 8.0, false};
        auto d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d.target_hz, 60.0));

        f.low_power_mode = false;
        f.temporarily_overridden = true;
        f.current_hz = 60.0;
        d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_RESTORE_PERMANENT);
    }

    // 6. Adaptive HID idle drops 120 Hz -> 60 Hz after 8 s, restores instantly on activity (idle < 8 s).
    {
        IcelandPanelRateFacts f{120.0, 120.0, true, false, false, true, 9.5, 8.0, false};
        auto d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d.target_hz, 60.0));

        f.current_hz = 60.0;
        f.temporarily_overridden = true;
        f.idle_seconds = 0.05;
        d = iceland_pr_decide(&f);
        assert(d.action == ICELAND_PR_RESTORE_PERMANENT);
    }

    // 7. Codex ag-intake exhaustive 288-combo verification:
    //    - 30 Hz / unknown / invalid rates are ALWAYS left untouched (KEEP, no topology overwrite).
    //    - Pen + LPM simultaneously enforces 60 Hz cap (LPM wins over 120 Hz pen cap).
    {
        const double rates[] = {-1.0, 0.0, 30.0, 48.0, 60.0, 90.0, 120.0, 144.0, 240.0};
        unsigned combos = 0;
        for (double hz : rates) {
            const bool known = (hz == 60.0 || hz == 90.0 || hz == 120.0 || hz == 144.0);
            for (int seen = 0; seen <= 1; ++seen)
                for (int pen = 0; pen <= 1; ++pen)
                    for (int lpm = 0; lpm <= 1; ++lpm)
                        for (int idle = 0; idle <= 1; ++idle)
                            for (int over = 0; over <= 1; ++over) {
                                IcelandPanelRateFacts f{hz, 120.0, seen != 0, pen != 0, lpm != 0,
                                                        idle != 0, idle ? 10.0 : 0.0, 8.0, over != 0};
                                auto d = iceland_pr_decide(&f);
                                ++combos;
                                if (!known) {
                                    assert(d.action == ICELAND_PR_KEEP && !d.record_topology && !d.update_preferred);
                                } else if (lpm) {
                                    if (hz > 61.0) assert(d.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d.target_hz, 60.0));
                                    else assert(d.action == ICELAND_PR_KEEP);
                                } else if (pen) {
                                    if (hz > 121.0) assert(d.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d.target_hz, 120.0));
                                    else assert(d.action == ICELAND_PR_KEEP);
                                } else if (idle) {
                                    if (hz > 61.0) assert(d.action == ICELAND_PR_SET_TEMP && iceland_pr_rate_matches(d.target_hz, 60.0));
                                    else assert(d.action == ICELAND_PR_KEEP);
                                } else if (over) {
                                    assert(d.action == ICELAND_PR_RESTORE_PERMANENT);
                                } else if (!seen) {
                                    assert(d.record_topology);
                                    if (hz == 120.0) assert(d.action == ICELAND_PR_KEEP);
                                    else assert(d.action == ICELAND_PR_SET_PERMANENT && iceland_pr_rate_matches(d.target_hz, 120.0));
                                } else {
                                    assert(d.action == ICELAND_PR_KEEP && d.update_preferred && iceland_pr_rate_matches(d.target_hz, hz));
                                }
                            }
        }
        assert(combos == 288u);
    }

    std::puts("PASS OPD2513 Panel Rate Policy (288-combo matrix: 30Hz passthrough, LPM+pen=60Hz, 144->120 default)");
    return 0;
}
