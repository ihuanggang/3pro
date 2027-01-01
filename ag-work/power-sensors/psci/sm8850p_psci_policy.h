// SPDX-License-Identifier: BSD-2-Clause-Patent
// Verified SM8850P (OPD2513 / OnePlus Pad 3 Pro) PSCI Idle & Deep Sleep Policy.
// Hardware state table sourced directly from OPD2513 inputs/live.dts (lines 323-363) & tmp/psci-topology.json:
//   - 6x M-cluster cores (CPU 0..5, MPIDR 0x000..0x500, /soc/psci/cluster-pd0)
//   - 2x P-cluster cores (CPU 6..7, MPIDR 0x10000..0x10100, /soc/psci/cluster-pd1)
//   - ret         = 0x00000004 (standby/retention, bit 30 = 0; min residency 560 us M / 686 us P)
//   - ret-pll-off = 0x01000054 (cluster retention + PLL off; min residency 9144 us)
//   - apps-pc     = 0x0200c354 (full APSS power collapse; min residency 10150 us)
//   - Legacy SM8550 single-core state 0x40000004 is NOT present on OPD2513 and MUST be rejected.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kSm8850pCpuCount        = 8u,
    kSm8850pMClusterMask    = 0x3fu, // CPUs 0..5
    kSm8850pPClusterMask    = 0xc0u, // CPUs 6..7

    kSm8850pPsciRet         = 0x00000004u,
    kSm8850pPsciRetPllOff   = 0x01000054u,
    kSm8850pPsciAppsPc      = 0x0200c354u,
    kSm8550LegacyCorePd     = 0x40000004u, // Explicitly forbidden on OPD2513
};

enum Sm8850pIdleStage : uint8_t {
    kSm8850pIdleDisabled    = 0, // WFI only
    kSm8850pIdleCoreRet     = 1, // Safe per-core retention (0x04), no context loss
    kSm8850pIdleClusterPll  = 2, // Cluster OSI ret-pll-off (0x01000054) when whole cluster idle
    kSm8850pIdleAppsPcSleep = 3, // System s2idle apps-pc (0x0200c354) on boot core with secondaries off
};

struct Sm8850pPsciStateSpec {
    uint32_t param;
    uint32_t entry_us;
    uint32_t exit_us;
    uint32_t min_residency_us;
    bool requires_context_restore;
    bool requires_cluster_idle;
    bool requires_system_sleep;
};

static inline bool sm8850p_cpu_is_prime(uint32_t cpu) {
    return cpu >= 6u && cpu < kSm8850pCpuCount;
}

static inline uint32_t sm8850p_cluster_mask(uint32_t cpu) {
    if (cpu >= kSm8850pCpuCount) return 0u;
    return sm8850p_cpu_is_prime(cpu) ? kSm8850pPClusterMask : kSm8850pMClusterMask;
}

static inline bool sm8850p_psci_param_allowed(uint32_t param) {
    return param == kSm8850pPsciRet ||
           param == kSm8850pPsciRetPllOff ||
           param == kSm8850pPsciAppsPc;
}

static inline struct Sm8850pPsciStateSpec sm8850p_ret_spec(uint32_t cpu) {
    if (sm8850p_cpu_is_prime(cpu)) {
        return (struct Sm8850pPsciStateSpec){kSm8850pPsciRet, 172u, 130u, 686u, false, false, false};
    }
    return (struct Sm8850pPsciStateSpec){kSm8850pPsciRet, 93u, 129u, 560u, false, false, false};
}

static inline struct Sm8850pPsciStateSpec sm8850p_cluster_spec(void) {
    return (struct Sm8850pPsciStateSpec){kSm8850pPsciRetPllOff, 2150u, 1983u, 9144u, false, true, false};
}

static inline struct Sm8850pPsciStateSpec sm8850p_apps_pc_spec(void) {
    return (struct Sm8850pPsciStateSpec){kSm8850pPsciAppsPc, 2800u, 4400u, 10150u, true, true, true};
}

struct Sm8850pIdleDecision {
    bool use_psci;
    uint32_t param;
    bool needs_poc_clean;
};

struct Sm8850pIdleContext {
    uint32_t cpu;
    uint32_t idle_cpu_mask;       // CPUs currently entering/in idle (including this cpu)
    uint32_t hold_mask;           // Active iceland_idle_holds bits (non-zero forces WFI)
    uint64_t expected_sleep_us;   // Predicted time until next local timer/event
    enum Sm8850pIdleStage max_stage;
    bool no_local_timer;
    bool system_sleep_boot_cpu;   // True only on CPU0 during s2idle after all secondaries are CPU_OFF
    bool power_key_irq_ready;
    bool peripherals_quiesced;    // SuperVOOC CP off, DPU/GPU/Touch/Wi-Fi quiesced, TLMM masked
};

static inline struct Sm8850pIdleDecision sm8850p_select_idle(const struct Sm8850pIdleContext *ctx) {
    struct Sm8850pIdleDecision wfi = {false, 0u, false};
    if (!ctx || ctx->cpu >= kSm8850pCpuCount) return wfi;
    if (ctx->max_stage == kSm8850pIdleDisabled) return wfi;
    if (ctx->hold_mask != 0u) return wfi;

    // System s2idle deep sleep: strictly boot core alone, all invariants satisfied.
    if (ctx->system_sleep_boot_cpu) {
        if (ctx->cpu != 0u || ctx->max_stage < kSm8850pIdleAppsPcSleep) return wfi;
        if (!ctx->power_key_irq_ready || !ctx->peripherals_quiesced) return wfi;
        if (ctx->idle_cpu_mask != 0xffu) return wfi;
        return (struct Sm8850pIdleDecision){true, kSm8850pPsciAppsPc, true};
    }

    // Online CPU idle path: never enter apps-pc while other cores/peripherals are active.
    const struct Sm8850pPsciStateSpec cluster = sm8850p_cluster_spec();
    const uint32_t cmask = sm8850p_cluster_mask(ctx->cpu);
    if (ctx->max_stage >= kSm8850pIdleClusterPll &&
        ctx->no_local_timer &&
        ((ctx->idle_cpu_mask & cmask) == cmask) &&
        ctx->expected_sleep_us >= cluster.min_residency_us) {
        return (struct Sm8850pIdleDecision){true, kSm8850pPsciRetPllOff, false};
    }

    const struct Sm8850pPsciStateSpec ret = sm8850p_ret_spec(ctx->cpu);
    if (ctx->max_stage >= kSm8850pIdleCoreRet &&
        ctx->expected_sleep_us >= ret.min_residency_us) {
        return (struct Sm8850pIdleDecision){true, kSm8850pPsciRet, false};
    }

    return wfi;
}

#ifdef __cplusplus
}
#endif
