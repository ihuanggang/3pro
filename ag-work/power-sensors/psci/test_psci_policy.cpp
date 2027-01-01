// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exhaustive host tests for SM8850P PSCI idle & deep sleep policy.
#include "sm8850p_psci_policy.h"
#include <cassert>
#include <cstdio>

static void testParamWhitelist() {
    assert(sm8850p_psci_param_allowed(kSm8850pPsciRet));
    assert(sm8850p_psci_param_allowed(kSm8850pPsciRetPllOff));
    assert(sm8850p_psci_param_allowed(kSm8850pPsciAppsPc));
    // Must explicitly reject legacy SM8550 single-core power-down parameter 0x40000004!
    assert(!sm8850p_psci_param_allowed(kSm8550LegacyCorePd));
    assert(!sm8850p_psci_param_allowed(0u));
    assert(!sm8850p_psci_param_allowed(0xffffffffu));
}

static void testOnlineIdleSelection() {
    Sm8850pIdleContext ctx{};
    ctx.cpu = 1;
    ctx.idle_cpu_mask = 1u << 1;
    ctx.expected_sleep_us = 1000;
    ctx.max_stage = kSm8850pIdleDisabled;
    assert(!sm8850p_select_idle(&ctx).use_psci);

    // Core retention threshold differs between M (560 us) and P (686 us).
    ctx.max_stage = kSm8850pIdleCoreRet;
    ctx.expected_sleep_us = 559;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.expected_sleep_us = 560;
    auto d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciRet && !d.needs_poc_clean);

    ctx.cpu = 6;
    ctx.idle_cpu_mask = 1u << 6;
    ctx.expected_sleep_us = 685;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.expected_sleep_us = 686;
    d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciRet);

    // Active hold mask forces WFI fallback.
    ctx.hold_mask = 1u;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.hold_mask = 0u;

    // Cluster ret-pll-off requires full cluster idle + no_local_timer + >= 9144 us.
    ctx.max_stage = kSm8850pIdleClusterPll;
    ctx.expected_sleep_us = 10000;
    ctx.no_local_timer = true;
    ctx.idle_cpu_mask = 1u << 6; // CPU 7 still active -> stay at core ret
    d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciRet);

    ctx.idle_cpu_mask = kSm8850pPClusterMask; // CPUs 6 & 7 both idle -> cluster ret-pll-off
    d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciRetPllOff && !d.needs_poc_clean);

    // Even with max_stage == AppsPcSleep, online idle must NEVER select apps-pc.
    ctx.max_stage = kSm8850pIdleAppsPcSleep;
    ctx.idle_cpu_mask = 0xffu;
    ctx.expected_sleep_us = 500000;
    d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciRetPllOff);
}

static void testSystemDeepSleepSafetyGates() {
    Sm8850pIdleContext ctx{};
    ctx.cpu = 0;
    ctx.idle_cpu_mask = 0xffu;
    ctx.max_stage = kSm8850pIdleAppsPcSleep;
    ctx.system_sleep_boot_cpu = true;
    ctx.power_key_irq_ready = true;
    ctx.peripherals_quiesced = true;

    auto d = sm8850p_select_idle(&ctx);
    assert(d.use_psci && d.param == kSm8850pPsciAppsPc && d.needs_poc_clean);

    // Missing power-key IRQ -> refuse deep sleep!
    ctx.power_key_irq_ready = false;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.power_key_irq_ready = true;

    // Missing peripheral quiesce -> refuse deep sleep!
    ctx.peripherals_quiesced = false;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.peripherals_quiesced = true;

    // Secondary core still online -> refuse deep sleep!
    ctx.idle_cpu_mask = 0xfeu;
    assert(!sm8850p_select_idle(&ctx).use_psci);
    ctx.idle_cpu_mask = 0xffu;

    // Wrong CPU (non-boot) -> refuse deep sleep!
    ctx.cpu = 2;
    assert(!sm8850p_select_idle(&ctx).use_psci);
}

int main() {
    testParamWhitelist();
    testOnlineIdleSelection();
    testSystemDeepSleepSafetyGates();
    std::puts("PASS SM8850P PSCI policy (rejects 0x40000004, M/P residency, cluster OSI, s2idle safety gates)");
    return 0;
}
