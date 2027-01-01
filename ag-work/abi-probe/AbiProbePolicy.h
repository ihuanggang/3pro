// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure logic and threshold helpers for OPD2513 macOS 27.3 (26C5035r) ABI Probe.
#ifndef ICELAND_ABI_PROBE_POLICY_H
#define ICELAND_ABI_PROBE_POLICY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// OPD2513 (OnePlus Pad 3 Pro, 12 GB RAM, SM8850P 6M+2P, VM16K) expected ABI bounds.
#define ICELAND_ABI_EXPECT_CPUS        8u
#define ICELAND_ABI_EXPECT_VM_PAGE     16384u
#define ICELAND_ABI_MIN_MEM_BYTES      (7ULL * 1024ULL * 1024ULL * 1024ULL) // >= 7 GiB usable on 12 GB unit

typedef enum {
    ICELAND_ABI_PASS = 0,
    ICELAND_ABI_WARN = 1,
    ICELAND_ABI_FAIL = 2,
} iceland_abi_status_t;

static inline iceland_abi_status_t iceland_abi_eval_pagesize(uint64_t user_page_bytes) {
    if (user_page_bytes == ICELAND_ABI_EXPECT_VM_PAGE) return ICELAND_ABI_PASS;
    if (user_page_bytes == 4096ULL) return ICELAND_ABI_WARN; // 4K without iceland-vm16k.patch
    return ICELAND_ABI_FAIL;
}

static inline iceland_abi_status_t iceland_abi_eval_smp(uint32_t ncpu, uint32_t activecpu) {
    if (ncpu == ICELAND_ABI_EXPECT_CPUS && activecpu == ICELAND_ABI_EXPECT_CPUS) return ICELAND_ABI_PASS;
    if (ncpu >= 2u && activecpu >= 2u && activecpu <= ncpu) return ICELAND_ABI_WARN;
    return ICELAND_ABI_FAIL;
}

static inline iceland_abi_status_t iceland_abi_eval_memsize(uint64_t mem_bytes) {
    if (mem_bytes >= ICELAND_ABI_MIN_MEM_BYTES) return ICELAND_ABI_PASS;
    if (mem_bytes >= (4ULL * 1024ULL * 1024ULL * 1024ULL)) return ICELAND_ABI_WARN;
    return ICELAND_ABI_FAIL;
}

static inline iceland_abi_status_t iceland_abi_eval_timebase(uint32_t numer, uint32_t denom,
                                                             uint64_t t0, uint64_t t1, uint64_t t2) {
    if (numer == 0u || denom == 0u) return ICELAND_ABI_FAIL;
    if (t1 < t0 || t2 < t1 || t2 <= t0) return ICELAND_ABI_FAIL;
    return ICELAND_ABI_PASS;
}

static inline const char *iceland_abi_status_str(iceland_abi_status_t st) {
    switch (st) {
    case ICELAND_ABI_PASS: return "PASS";
    case ICELAND_ABI_WARN: return "WARN";
    default:               return "FAIL";
    }
}

#ifdef __cplusplus
}
#endif

#endif // ICELAND_ABI_PROBE_POLICY_H
