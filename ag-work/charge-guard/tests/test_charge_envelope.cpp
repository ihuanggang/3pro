// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include "../IcelandChargeEnvelope.h"

using namespace iceland::charge;

int main() {
    ChargeGuard g;
    ConservationConfig cons{};

    // 1. Unplugged / USB Host OTG -> Off
    ChargeInput in{};
    in.externalConnected = false;
    assert(g.evaluate(in, cons).mode == ChargeMode::Off);
    in.externalConnected = true;
    in.usbHostOtg = true;
    assert(g.evaluate(in, cons).mode == ChargeMode::Off);

    // 2. Missing sensors -> fail closed to safe 1A USB (never engages charge pump)
    in.usbHostOtg = false;
    in.svoocReady = true;
    in.dualSc8547Ready = true;
    in.sensorsValid = false;
    ChargeDecision d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::UsbSafe && !d.allowCp && d.targetFccUa == 1000000u);

    // 3. Normal temp (30 C), SOC 40%, dual SC8547D -> full 6.1A (~67W) SuperVOOC
    in.sensorsValid = true;
    in.socPct = 40;
    in.vbatMv = 4050;
    in.ibatMa = 5000;
    in.tempDeciC = 300;
    in.adapterMaxMa = 6500;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::SvoocDual && d.allowCp && d.targetBusMa == 6100u && d.suspendInput);

    // Single SC8547D capped strictly at 4.0A (~44W)
    in.dualSc8547Ready = false;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::SvoocSingle && d.targetBusMa == 4000u);

    // 4. Desktop AC 80% Conservation Mode with 75% resume hysteresis & one-shot 100% override
    in.dualSc8547Ready = true;
    cons.enabled = true;
    cons.limitSoc = 80;
    cons.resumeSoc = 75;
    in.socPct = 80;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::BypassHold && !d.allowCharging && !d.allowCp && g.isConservationHolding());
    in.socPct = 77;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::BypassHold && g.isConservationHolding());
    in.socPct = 75;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::SvoocDual && d.allowCharging && !g.isConservationHolding());
    in.socPct = 82;
    cons.oneShotFull = true;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::SvoocDual && d.allowCharging);
    in.socPct = 100;
    (void)g.evaluate(in, cons);
    assert(!cons.oneShotFull);

    // 5. JEITA thermal boundaries
    cons.enabled = false;
    in.socPct = 50;
    in.tempDeciC = 450;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::Off && !d.allowCharging && d.zone == TempZone::Hot);
    in.tempDeciC = 40;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::Off && !d.allowCharging && d.zone == TempZone::Cold);

    // 6. VBAT OVP >= 4560 mV hard-stops and suspends input
    in.tempDeciC = 280;
    in.vbatMv = 4560;
    d = g.evaluate(in, cons);
    assert(d.mode == ChargeMode::Off && !d.allowCharging && d.suspendInput);

    // 7. Low-Current Full (LCF) termination
    g.reset();
    in.vbatMv = 4470;
    in.socPct = 97;
    in.ibatMa = 450;
    in.svoocReady = false;
    in.pdPpsReady = true;
    for (int i = 0; i < 5; ++i) {
        d = g.evaluate(in, cons);
        assert(!d.lcfFull);
    }
    d = g.evaluate(in, cons);
    assert(d.lcfFull && d.mode == ChargeMode::BypassHold && !d.allowCharging);

    // 8. Weak-source discharge must NEVER trigger stalled-charge rearm (6bf26fb2)
    g.reset();
    for (uint64_t t = 0; t <= 300000; t += 10000) {
        assert(!g.evaluateStallRearm(t, true, -740, true));
    }
    assert(g.stallRearmCount() == 0u);
    // True firmware stall (0 mA for 60 s) rearms once, then backs off to 120 s; intermittent load discharge resets wait.
    assert(!g.evaluateStallRearm(310000, true, 0, true));
    assert(!g.evaluateStallRearm(369000, true, 0, true));
    assert(g.evaluateStallRearm(370000, true, 0, true));
    assert(g.stallRearmCount() == 1u);
    assert(!g.evaluateStallRearm(375000, true, -740, true)); // load spike resets timer
    assert(!g.evaluateStallRearm(380000, true, 0, true));
    assert(!g.evaluateStallRearm(499000, true, 0, true));    // 119 s < 120 s backoff
    assert(g.evaluateStallRearm(500000, true, 0, true));     // 120 s triggers 2nd rearm
    assert(g.stallRearmCount() == 2u);

    // 9. Pump shutdown/suspend watchdog retry timing (473cade0)
    assert(pumpSuspendRetryAtMs(1000, false, 0) == 2100);      // SVOOC 1.1 s
    assert(pumpSuspendRetryAtMs(1000, true, 0) == 6000);       // PPS 5.0 s
    assert(pumpSuspendRetryAtMs(1000, true, 6500) == 6500);    // respects explicit fence deadline
    assert(kPumpSleepAckUs == 16000000u);

    printf("PASS OPD2513 Charge Guard v1.2.0 (80%% bypass, JEITA, weak-source stall guard, 5s PPS watchdog)\n");
    return 0;
}
