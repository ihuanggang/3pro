// SPDX-License-Identifier: MIT
// Bridge header for TurnipMetal v1.1.0 kernel core on OPD2513 (SM8850P / Adreno 840).
#ifndef ICELAND_TURNIP_BRIDGE_H
#define ICELAND_TURNIP_BRIDGE_H
#include <stdbool.h>
#include <stdint.h>
#include <IOKit/IOReturn.h>

class IOService;
class IOUserClient;
class OSDictionary;
struct NativeAdrenoGpuBuffer;

#ifdef __cplusplus
extern "C" {
#endif

IOReturn iceland_turnip_start(
    IOService *accelerator,
    volatile uint8_t *smmu_va,
    uint64_t smmu_cb0_offset,
    uint32_t chip_id,
    unsigned input_bits,
    unsigned output_bits,
    const struct NativeAdrenoGpuBuffer *kbufs,
    unsigned kbuf_count,
    uint32_t (*gpu_rd32)(uint32_t reg),
    void (*gpu_wr32)(uint32_t reg, uint32_t val),
    uint64_t (*gpu_rd64)(uint32_t reg),
    IOReturn (*ring_submit)(const uint32_t *words, size_t count, uint32_t *seq),
    uint32_t (*ring_completed)(void),
    bool (*is_sleeping)(void),
    bool (*is_awake)(void),
    void (*notify_work)(void),
    void (*log_line)(const char *line));

bool iceland_turnip_active(void);
void iceland_turnip_irq(void);
void iceland_turnip_fault(uint64_t iova);

IOReturn iceland_turnip_new_user_client(
    IOService *provider,
    void *owningTask,
    void *securityID,
    uint32_t type,
    OSDictionary *properties,
    IOUserClient **handler);

#ifdef __cplusplus
}
#endif

#endif // ICELAND_TURNIP_BRIDGE_H
