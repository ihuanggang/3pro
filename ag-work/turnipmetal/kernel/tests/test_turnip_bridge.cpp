// SPDX-License-Identifier: MIT
// Exhaustive host ASan+UBSan tests for hardened TurnipMetal ring mux, ticket backpressure, and VM16K WC guard.
#include "../IcelandTurnipRingMux.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

struct MockRing {
    uint32_t hwNext = 0xfffffff8u; // exercise 32-bit wraparound!
    uint32_t hwDone = 0xfffffff7u;
    bool failNext = false;
    uint32_t lastContext = 0xffffffffu;
    uint32_t head = 0, tail = 0;
    uint32_t laneSub[kIcelandTurnipRingCount] = {};
    uint32_t laneDone[kIcelandTurnipRingCount] = {};
    struct Ticket { uint32_t hw; uint32_t seq; uint8_t lane; uint8_t valid; };
    Ticket tickets[kIcelandTurnipTicketCount] = {};
    uint32_t words[kIcelandTurnipMaxSubmitWords] = {};
    size_t lastWords = 0;

    void poll() {
        while (tail != head) {
            Ticket &t = tickets[tail & kIcelandTurnipTicketMask];
            if (!t.valid || !iceland_turnip_seq_reached(hwDone, t.hw)) break;
            if ((int32_t)(t.seq - laneDone[t.lane]) > 0) laneDone[t.lane] = t.seq;
            t.valid = 0;
            tail++;
        }
    }

    int submit(unsigned ring, uint32_t ctx, const IcelandTurnipIb *ibs, unsigned count, uint32_t *seq) {
        if (ring >= kIcelandTurnipRingCount || !seq) return -1;
        poll();
        if (head - tail >= kIcelandTurnipTicketCount) return -2; // kIOReturnNoResources
        size_t w = iceland_turnip_emit_words(ctx, lastContext, ibs, count, words);
        if (w == 0) return -2;
        if (failNext) {
            failNext = false;
            return -3;
        }
        lastWords = w;
        if (count) lastContext = ctx;
        uint32_t fence = hwNext++;
        uint32_t lseq = ++laneSub[ring];
        tickets[head & kIcelandTurnipTicketMask] = {fence, lseq, (uint8_t)ring, 1u};
        head++;
        *seq = lseq;
        return 0;
    }
};

static void testPm4PlanningAndNoTruncation() {
    uint32_t words[kIcelandTurnipMaxSubmitWords];
    // Empty submit -> single NOP
    assert(iceland_turnip_emit_words(1, 1, nullptr, 0, words) == 2);
    assert(words[0] == iceland_pm4_type7(kIcelandTurnipPm4Nop, 1) && words[1] == 0);

    // Context change emits WFI+FLUSH+INV + IB
    IcelandTurnipIb ibs[2] = {
        {0x100000000ULL, 16, 0},
        {0x100001000ULL, 32, kIcelandTurnipIbBeginsFlag},
    };
    size_t w = iceland_turnip_emit_words(7, 5, ibs, 2, words);
    assert(w == 3 + 4 + 3 + 4);
    assert(words[0] == iceland_pm4_type7(kIcelandTurnipPm4WaitForIdle, 0));
    assert(words[3] == iceland_pm4_type7(kIcelandTurnipPm4IndirectBuffer, 3));
    assert(words[4] == 0x00000000u && words[5] == 0x1u && words[6] == 16u);
    assert(words[7] == iceland_pm4_type7(kIcelandTurnipPm4WaitForIdle, 0));
    assert(words[10] == iceland_pm4_type7(kIcelandTurnipPm4IndirectBuffer, 3));

    // Exact boundary: 1024 IBs without context switch or GpuIbBegins fits in 4096 words; 1025 MUST be rejected (not truncated!)
    std::vector<IcelandTurnipIb> big(1025, {0x100000000ULL, 4, 0});
    assert(iceland_turnip_plan_words(1, 1, big.data(), 1024) == 4096);
    assert(iceland_turnip_plan_words(1, 1, big.data(), 1025) == 0);
    assert(iceland_turnip_plan_words(2, 1, big.data(), 1024) == 0); // +3 context switch exceeds 4096 -> must reject!
    assert(iceland_turnip_emit_words(2, 1, big.data(), 1024, words) == 0);
}

static void testTicketBackpressureAndWraparound() {
    MockRing r;
    IcelandTurnipIb ib = {0x100000000ULL, 8, 0};
    uint32_t seq = 0;

    // Fill all 256 tickets across 32-bit hwFence wraparound (0xfffffff8 -> 0x000000f7)
    for (unsigned i = 0; i < kIcelandTurnipTicketCount; ++i) {
        assert(r.submit(i % 4, i, &ib, 1, &seq) == 0);
        assert(seq == (i / 4) + 1);
    }
    // 257th submit MUST hit backpressure (-2) and NOT overwrite ticket 0!
    assert(r.submit(0, 999, &ib, 1, &seq) == -2);
    assert(r.tickets[0].valid == 1 && r.tickets[0].hw == 0xfffffff8u);

    // Complete first 16 fences (crossing 0xffffffff -> 0x00000007)
    r.hwDone = 0x00000007u;
    assert(r.submit(0, 999, &ib, 1, &seq) == 0); // poll reclaims 16 slots, submit succeeds!
    assert(r.laneDone[0] == 4 && r.laneDone[1] == 4 && r.laneDone[2] == 4 && r.laneDone[3] == 4);

    // Failed submit must NOT mutate lastContext
    const uint32_t prevCtx = r.lastContext;
    r.failNext = true;
    assert(r.submit(1, prevCtx + 42, &ib, 1, &seq) == -3);
    assert(r.lastContext == prevCtx);

    // Complete all remaining
    r.hwDone = r.hwNext - 1;
    r.poll();
    assert(r.head == r.tail);
    for (unsigned i = 0; i < kIcelandTurnipTicketCount; ++i) assert(r.tickets[i].valid == 0);
}

struct MockDram {
    uint64_t lo, hi;
};
static bool mockValidPa(uint64_t pa, void *ctx) {
    auto *d = static_cast<MockDram *>(ctx);
    return pa >= d->lo && pa < d->hi;
}

static void testVm16kWcGuard() {
    MockDram dram{0x8c0000000ULL, 0xae0000000ULL};
    // Valid 16 KiB-aligned spans pass under both 4K and 16K
    IcelandTurnipSpan ok[2] = {{0x8c0000000ULL, 0x10000ULL}, {0x8c0040000ULL, 0x4000ULL}};
    assert(iceland_turnip_validate_wc_spans(ok, 2, 16384, mockValidPa, &dram));
    assert(iceland_turnip_validate_wc_spans(ok, 2, 4096, mockValidPa, &dram));

    // 4 KiB-only aligned base or size MUST BE REJECTED under VM16K (prevents adjacent non-GPU page WC corruption!)
    IcelandTurnipSpan badBase = {0x8c0001000ULL, 0x4000ULL};
    assert(!iceland_turnip_validate_wc_spans(&badBase, 1, 16384, mockValidPa, &dram));
    assert(iceland_turnip_validate_wc_spans(&badBase, 1, 4096, mockValidPa, &dram));

    IcelandTurnipSpan badLen = {0x8c0000000ULL, 0x1000ULL};
    assert(!iceland_turnip_validate_wc_spans(&badLen, 1, 16384, mockValidPa, &dram));

    // Out-of-DRAM hole or u64 overflow MUST BE REJECTED
    IcelandTurnipSpan hole[2] = {{0x8c0000000ULL, 0x4000ULL}, {0xae0000000ULL, 0x4000ULL}};
    assert(!iceland_turnip_validate_wc_spans(hole, 2, 16384, mockValidPa, &dram));
    IcelandTurnipSpan ovf = {0xffffffffffffc000ULL, 0x8000ULL};
    assert(!iceland_turnip_validate_wc_spans(&ovf, 1, 16384, mockValidPa, &dram));
    assert(!iceland_turnip_validate_wc_spans(nullptr, 1, 16384, mockValidPa, &dram));
    assert(iceland_turnip_validate_wc_spans(nullptr, 0, 16384, mockValidPa, &dram));
}

int main() {
    testPm4PlanningAndNoTruncation();
    testTicketBackpressureAndWraparound();
    testVm16kWcGuard();
    std::puts("PASS hardened TurnipMetal bridge (PM4 no-truncation, 256-ticket backpressure/wrap, VM16K WC guard)");
    return 0;
}
