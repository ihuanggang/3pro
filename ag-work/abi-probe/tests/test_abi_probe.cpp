// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../AbiProbePolicy.h"

int main() {
    assert(iceland_abi_eval_pagesize(16384ULL) == ICELAND_ABI_PASS);
    assert(iceland_abi_eval_pagesize(4096ULL) == ICELAND_ABI_WARN);
    assert(iceland_abi_eval_pagesize(0ULL) == ICELAND_ABI_FAIL);
    assert(iceland_abi_eval_pagesize(8192ULL) == ICELAND_ABI_FAIL);

    assert(iceland_abi_eval_smp(8u, 8u) == ICELAND_ABI_PASS);
    assert(iceland_abi_eval_smp(8u, 6u) == ICELAND_ABI_WARN);
    assert(iceland_abi_eval_smp(1u, 1u) == ICELAND_ABI_FAIL);
    assert(iceland_abi_eval_smp(8u, 9u) == ICELAND_ABI_FAIL);

    assert(iceland_abi_eval_memsize(8ULL * 1024ULL * 1024ULL * 1024ULL) == ICELAND_ABI_PASS);
    assert(iceland_abi_eval_memsize(5ULL * 1024ULL * 1024ULL * 1024ULL) == ICELAND_ABI_WARN);
    assert(iceland_abi_eval_memsize(2ULL * 1024ULL * 1024ULL * 1024ULL) == ICELAND_ABI_FAIL);

    assert(iceland_abi_eval_timebase(125u, 3u, 100ULL, 200ULL, 300ULL) == ICELAND_ABI_PASS);
    assert(iceland_abi_eval_timebase(0u, 3u, 100ULL, 200ULL, 300ULL) == ICELAND_ABI_FAIL);
    assert(iceland_abi_eval_timebase(125u, 0u, 100ULL, 200ULL, 300ULL) == ICELAND_ABI_FAIL);
    assert(iceland_abi_eval_timebase(125u, 3u, 100ULL, 100ULL, 100ULL) == ICELAND_ABI_FAIL);
    assert(iceland_abi_eval_timebase(125u, 3u, 200ULL, 150ULL, 300ULL) == ICELAND_ABI_FAIL);

    assert(strcmp(iceland_abi_status_str(ICELAND_ABI_PASS), "PASS") == 0);
    assert(strcmp(iceland_abi_status_str(ICELAND_ABI_WARN), "WARN") == 0);
    assert(strcmp(iceland_abi_status_str(ICELAND_ABI_FAIL), "FAIL") == 0);

    printf("PASS OPD2513 ABI Probe Policy (VM16K, 8-core SMP, 12GB RAM, timebase monotonicity)\n");
    return 0;
}
