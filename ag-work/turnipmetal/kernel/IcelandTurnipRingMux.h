// SPDX-License-Identifier: MIT
// Pure, host-testable ring multiplexer and VM16K cache-attribute policy for OPD2513 TurnipMetal bridge.
// Fixes Aruona IcelandTurnipBridge.cpp defects:
//   1. Ticket queue overflow (256 slots) -> now polls first and returns kIOReturnNoResources if full.
//   2. Silent IB truncation on kMaxSubmitWords overflow -> now pre-checks total budget and rejects atomically.
//   3. Context desync on failed submit -> lastContext_ updates only after ringSubmit succeeds.
//   4. VM16K sub-page write-combined blast radius -> strict PAGE_SIZE alignment enforcement.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kIcelandTurnipPm4IndirectBuffer   = 0x3fu,
    kIcelandTurnipPm4Nop              = 0x10u,
    kIcelandTurnipPm4WaitForIdle      = 0x26u,
    kIcelandTurnipPm4CacheFlush7      = 0x32u,
    kIcelandTurnipPm4CacheInvalidate7 = 0x33u,
    kIcelandTurnipRingCount           = 4u,
    kIcelandTurnipTicketCount         = 256u,
    kIcelandTurnipTicketMask          = 255u,
    kIcelandTurnipMaxSubmitWords      = 4096u,
    kIcelandTurnipIbBeginsFlag        = 1u,
};

struct IcelandTurnipIb {
    uint64_t iova;
    uint32_t dwords;
    uint32_t flags;
};

struct IcelandTurnipSpan {
    uint64_t physical;
    uint64_t bytes;
};

static inline uint32_t iceland_pm4_type7(uint32_t opcode, uint32_t count) {
    // Standard Adreno Type-7 PM4 header with odd parity on opcode and count.
    const uint32_t op_p = (__builtin_parity(opcode & 0x7fu) ^ 1u) & 1u;
    const uint32_t cnt_p = (__builtin_parity(count & 0x7fffu) ^ 1u) & 1u;
    return (7u << 28) | (op_p << 23) | ((opcode & 0x7fu) << 16) | (cnt_p << 15) | (count & 0x7fffu);
}

static inline bool iceland_turnip_seq_reached(uint32_t hwDone, uint32_t ticket) {
    return (int32_t)(hwDone - ticket) >= 0;
}

// Compute exact PM4 word count needed before writing anything.
// Returns 0 if overflow or exceeds kIcelandTurnipMaxSubmitWords.
static inline size_t iceland_turnip_plan_words(
    uint32_t context,
    uint32_t lastContext,
    const struct IcelandTurnipIb *ibs,
    unsigned count)
{
    if (count == 0u) return 2u; // single NOP(1) + 0
    if (!ibs) return 0u;
    size_t w = 0;
    if (context != lastContext) w += 3u; // WFI + FLUSH + INVALIDATE
    for (unsigned i = 0; i < count; ++i) {
        if (i != 0u && (ibs[i].flags & kIcelandTurnipIbBeginsFlag)) {
            if (w + 3u > kIcelandTurnipMaxSubmitWords) return 0u;
            w += 3u;
        }
        if (w + 4u > kIcelandTurnipMaxSubmitWords) return 0u;
        w += 4u;
    }
    return w;
}

// Emit PM4 command stream into out_words (must be >= kIcelandTurnipMaxSubmitWords).
// Returns word count emitted, or 0 on invalid/oversized batch (never truncates).
static inline size_t iceland_turnip_emit_words(
    uint32_t context,
    uint32_t lastContext,
    const struct IcelandTurnipIb *ibs,
    unsigned count,
    uint32_t *out_words)
{
    const size_t planned = iceland_turnip_plan_words(context, lastContext, ibs, count);
    if (planned == 0u || !out_words) return 0u;

    size_t w = 0;
    if (count == 0u) {
        out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4Nop, 1u);
        out_words[w++] = 0u;
        return w;
    }
    if (context != lastContext) {
        out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4WaitForIdle, 0u);
        out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4CacheFlush7, 0u);
        out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4CacheInvalidate7, 0u);
    }
    for (unsigned i = 0; i < count; ++i) {
        if (i != 0u && (ibs[i].flags & kIcelandTurnipIbBeginsFlag)) {
            out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4WaitForIdle, 0u);
            out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4CacheFlush7, 0u);
            out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4CacheInvalidate7, 0u);
        }
        out_words[w++] = iceland_pm4_type7(kIcelandTurnipPm4IndirectBuffer, 3u);
        out_words[w++] = (uint32_t)ibs[i].iova;
        out_words[w++] = (uint32_t)(ibs[i].iova >> 32);
        out_words[w++] = ibs[i].dwords;
    }
    return w;
}

// Pure VM16K Write-Combined span validator: enforces strict pageSize alignment & valid-address check before mutation.
static inline bool iceland_turnip_validate_wc_spans(
    const struct IcelandTurnipSpan *spans,
    size_t count,
    uint64_t pageSize,
    bool (*is_valid_pa)(uint64_t pa, void *ctx),
    void *ctx)
{
    if (pageSize != 4096u && pageSize != 16384u) return false;
    if (count != 0u && (!spans || !is_valid_pa)) return false;
    for (size_t i = 0; i < count; ++i) {
        if (spans[i].bytes == 0u) continue;
        if ((spans[i].physical & (pageSize - 1u)) != 0u) return false;
        if ((spans[i].bytes & (pageSize - 1u)) != 0u) return false;
        if (spans[i].bytes > UINT64_MAX - spans[i].physical) return false;
        for (uint64_t at = 0; at < spans[i].bytes; at += pageSize) {
            if (!is_valid_pa(spans[i].physical + at, ctx)) return false;
        }
    }
    return true;
}

#ifdef __cplusplus
}
#endif
