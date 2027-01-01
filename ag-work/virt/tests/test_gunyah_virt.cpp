// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for Phase C: SM8850P Gunyah ABI, OPD2513 FDT queues,
// 4 KiB/2 MiB parcel planner, SPI IRQ pool, and guaranteed teardown reclaim.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../IcelandGunyahAbi.h"
#include "../IcelandGunyahVmPolicy.h"

using namespace iceland::gunyah;

static Assembler gAssembler;

static void verifyRoundTrip(size_t bytes) {
    static uint8_t req[kMaxRequest];
    for (size_t i = 0; i < bytes; ++i) req[i] = uint8_t(i * 7u + i / 251u);

    Fragmenter f(kMemLend, 0x1234u, req, bytes);
    bool last = false;
    unsigned frames = 0u;
    while (!last) {
        uint8_t wire[kMessageBytes]{};
        const size_t n = f.next(wire, &last);
        assert(n <= kMessageBytes && wire[0] == kRpcApi);
        assert((wire[1] & 3u) == (frames ? kTypeContinuation : kTypeRequest));
        ++frames;
        const auto ev = gAssembler.feed(wire, n);
        assert(ev == (last ? Assembler::Event::complete : Assembler::Event::none));
    }
    assert(frames == (bytes ? (bytes + kPayloadBytes - 1u) / kPayloadBytes : 1u));
    assert(gAssembler.bytes == bytes && (bytes == 0u || memcmp(gAssembler.payload, req, bytes) == 0));
    assert(gAssembler.type() == kTypeRequest && gAssembler.first.seq == 0x1234u && gAssembler.first.message == kMemLend);
}

static void testGunyahRpcFramingAndOpd2513Queues() {
    const size_t sizes[] = {0u, 1u, kPayloadBytes, kPayloadBytes + 1u, 3u * kPayloadBytes, kMaxRequest};
    for (size_t s : sizes) verifyRoundTrip(s);

    using Event = Assembler::Event;
    uint8_t bad[kMessageBytes] = {kRpcApi, uint8_t(kTypeContinuation | (1u << 2))};
    assert(gAssembler.feed(bad, 8u) == Event::malformed);
    assert(gAssembler.feed(bad, 7u) == Event::malformed);
    assert(gAssembler.feed(bad, kMessageBytes + 1u) == Event::malformed);

    // Interleaved notification drops pending multi-fragment reply and reports droppedReplyTo
    const RpcHeader reply   = {kRpcApi, uint8_t(kTypeReply | (1u << 2)), 7u, kMemLend};
    const RpcHeader exited  = {kRpcApi, kTypeNotification, 0u, kNotifyVmExited};
    auto feedHdr = [&](RpcHeader h) {
        uint8_t buf[20]{};
        memcpy(buf, &h, sizeof h);
        return gAssembler.feed(buf, sizeof buf);
    };
    assert(feedHdr(reply) == Event::none && feedHdr(exited) == Event::complete);
    assert(gAssembler.droppedReplyTo(kMemLend, 7u));
    assert(!gAssembler.droppedReplyTo(kMemLend, 8u));
    assert(!gAssembler.droppedReplyTo(kMemShare, 7u));

    // Byte-for-byte Linux rsc_mgr_rpc.c MEM_LEND / MEM_SHARE / MEM_APPEND wire layout check
    uint8_t out[128]{};
    const MemEntry entry{0x880000000ull, 0x200000ull};
    const uint16_t host = kOpd2513HostVmid;  // 3
    const uint8_t expectLend[] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 45, 0, 7, 0, 1, 0, 0, 0,
        0, 0, 0, 0x80, 8, 0, 0, 0, 0, 0, 0x20, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    assert(encodeMemory(out, 0u, 45u, 7u, nullptr, &entry, 1u, false) == sizeof expectLend);
    assert(memcmp(out, expectLend, sizeof expectLend) == 0);
    assert(encodeMemory(out, kVmRamLabel, 45u, kAclR | kAclW, &host, &entry, 1u, true) == sizeof expectLend + 4u);
    assert(encodeAppend(out, 0x55u, &entry, 1u, true) == 28u && out[0] == 0x55u && out[4] == 1u && out[8] == 1u);

    // Exact OPD2513 live.dts lines 44175-44186 blob:
    //   reg = <0xcc3ad25c 0x760f958c  0xcc3ad25c 0x760f41b5>
    //   interrupts = <0 0x3c0 1  0 0x3c1 1> (SPI 960/961 -> INTID 992/993)
    const uint8_t opd2513Node[40] = {
        0xcc, 0x3a, 0xd2, 0x5c, 0x76, 0x0f, 0x95, 0x8c,
        0xcc, 0x3a, 0xd2, 0x5c, 0x76, 0x0f, 0x41, 0xb5,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xc0, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0xc1, 0x00, 0x00, 0x00, 0x01,
    };
    Queues q{};
    assert(q.decode(opd2513Node, sizeof opd2513Node));
    assert(q.tx == 0xcc3ad25c760f958cull && q.rx == 0xcc3ad25c760f41b5ull);
    assert(q.txIntid == kOpd2513RmTxIntid && q.rxIntid == kOpd2513RmRxIntid);
    assert(!q.decode(opd2513Node, 39u) && !q.decode(nullptr, 40u));
}

static void testMemoryParcelPlannerAndWireLimit() {
    // 12 GB OPD2513 host with 8 GiB wire limit -> recommends 4 GiB guest RAM
    const uint64_t hostRam = 12ull << 30;
    const uint64_t wireLim = 8ull << 30;
    assert(recommendGuestRamBytes(hostRam, wireLim) == (4ull << 30));

    MemoryBudget budget{wireLim >> 12, 0u};
    ParcelPlan plan{};

    // Non-2MiB size rejected
    assert(!plan.populate((1ull << 20), budget, [](uint64_t, uint64_t *) { return true; }));

    // Simulate fragmentation: first 2x 2 MiB succeed (adjacent -> coalesced!), then 2 MiB fails,
    // forcing fallback to 1 MiB -> 512 KiB -> 64 KiB runs.
    uint64_t nextPhys = 0x900000000ull;
    unsigned alloc2M = 0u;
    const bool ok = plan.populate(8ull << 20, budget, [&](uint64_t blk, uint64_t *phys) -> bool {
        if (blk == kVmRamChunkBytes) {
            if (alloc2M < 2u) {
                *phys = nextPhys;
                nextPhys += blk;  // adjacent -> should coalesce!
                ++alloc2M;
                return true;
            }
            return false;  // fragmented!
        }
        nextPhys += 0x100000ull;  // non-adjacent gap
        *phys = nextPhys;
        nextPhys += blk;
        return true;
    });
    assert(ok);
    assert(plan.totalBytes == (8ull << 20));
    assert(plan.runs[0].bytes == (4ull << 20));  // two 2 MiB runs coalesced into one 4 MiB entry!
    assert(plan.runCount == 5u);                 // 1x 4MiB + 4x 1MiB
    assert(plan.rmBatchCount() == 1u);
    assert(budget.wiredNowPages == ((8ull << 20) >> 12));

    // Request exceeding remaining wire limit MUST fail without leaking wiredNowPages!
    const uint64_t wiredBefore = budget.wiredNowPages;
    ParcelPlan tooBig{};
    assert(!tooBig.populate(wireLim, budget, [](uint64_t, uint64_t *) { return true; }));
    assert(budget.wiredNowPages == wiredBefore);

    // >512 discontiguous runs require MEM_APPEND batching
    ParcelPlan bigPlan{};
    for (uint32_t i = 0u; i < 600u; ++i) {
        assert(bigPlan.appendRun(0xa00000000ull + uint64_t(i) * 0x200000ull, 0x100000ull));
    }
    assert(bigPlan.runCount == 600u && bigPlan.rmBatchCount() == 2u);
}

static void testIrqPoolAndLifecycleReclaim() {
    GunyahIrqPool pool{};
    pool.init(kOpd2513RmTxIntid, kOpd2513RmRxIntid);

    // Cannot steal RM TX/RX SPIs (992/993) or invalid INTIDs
    assert(pool.acquireVcpuLine(kOpd2513RmTxIntid) < 0);
    assert(pool.acquireVcpuLine(kOpd2513RmRxIntid) < 0);
    assert(pool.acquireVcpuLine(16u) < 0);
    assert(pool.acquireVcpuLine(1023u) < 0);

    // Unentitled client rejected
    GunyahVmLifecycle denied{};
    assert(!denied.openClient(false));
    assert(!denied.markAllocated(64ull << 20, 4ull << 20));

    // Happy-path VM lifecycle on 12 GB OPD2513: create -> lend/share -> boot -> sleep/wake -> halt-poll -> clean reclaim
    MemoryBudget budget{(8ull << 30) >> 12, 0u};
    const uint64_t ramBytes = 512ull << 20;
    const uint64_t imgBytes = 4ull << 20;
    assert(budget.reserveBytes(ramBytes) && budget.reserveBytes(imgBytes));

    GunyahVmLifecycle vm{};
    assert(vm.openClient(true));
    assert(vm.markAllocated(ramBytes, imgBytes));
    assert(vm.recordMemoryHandoff(false, RmOpResult::Ok, 101u));
    assert(vm.recordMemoryHandoff(true,  RmOpResult::Ok, 102u));
    const uint32_t vcpuIrqs[4] = {994u, 995u, 996u, 997u};
    assert(vm.startRunning(45u, pool, vcpuIrqs, 4u));
    assert(pool.acquireVcpuLine(994u) < 0);  // duplicate collision rejected!

    // CPU affinity & host s2idle sleep/wake masking
    assert(pool.followCpu(vm.vcpuLines[0], 6u));
    assert(pool.lines[vm.vcpuLines[0]].routedCpu == 6u);
    assert(pool.setHostAsleep(true) == 4u);
    assert(!pool.lines[vm.vcpuLines[0]].enabled);
    assert(pool.setHostAsleep(false) == 4u);
    assert(pool.lines[vm.vcpuLines[0]].enabled);

    // Adaptive KVM-style halt-poll check
    assert(shouldHaltPoll(true, 100u, true));
    assert(!shouldHaltPoll(true, 200u, true));   // hit 200 us ceiling
    assert(!shouldHaltPoll(false, 50u, true));   // idle guest blocks immediately
    assert(!shouldHaltPoll(true, 50u, false));   // runnable host thread needs CPU

    bool stopped = false, reset = false, dealloc = false;
    unsigned reclaimed = 0u;
    const bool clean = vm.takeDown(
        pool, budget,
        [&](uint16_t id) { assert(id == 45u); stopped = true; return RmOpResult::Ok; },
        [&](uint16_t id) { assert(id == 45u); reset   = true; return RmOpResult::Ok; },
        [&](uint32_t h)  { assert(h == 101u || h == 102u); ++reclaimed; return RmOpResult::Ok; },
        [&](uint16_t id) { assert(id == 45u); dealloc = true; return RmOpResult::Ok; });
    assert(clean && stopped && reset && dealloc && reclaimed == 2u);
    assert(vm.ramFreed && vm.imageFreed && budget.wiredNowPages == 0u);
    assert(!pool.releaseVcpuLine(0));  // double-free safely rejected

    // Fault-injection: ambiguous IPCError during MEM_SHARE -> MUST retain RAM (NEVER free pages EL2 may still map!)
    assert(budget.reserveBytes(ramBytes) && budget.reserveBytes(imgBytes));
    GunyahVmLifecycle faultVm{};
    assert(faultVm.openClient(true) && faultVm.markAllocated(ramBytes, imgBytes));
    assert(faultVm.recordMemoryHandoff(false, RmOpResult::Ok, 201u));
    assert(!faultVm.recordMemoryHandoff(true, RmOpResult::IpcUnknown, 0u));
    assert(faultVm.ramHanded && faultVm.ramHandle == kNoMemHandle);
    faultVm.vmid   = 46u;
    faultVm.status = kLoad;
    const bool faultClean = faultVm.takeDown(
        pool, budget,
        [](uint16_t) { return RmOpResult::Ok; },
        [](uint16_t) { return RmOpResult::Ok; },
        [](uint32_t h) { return h == 201u ? RmOpResult::Ok : RmOpResult::Refused; },
        [](uint16_t) { return RmOpResult::Ok; });
    assert(!faultClean);
    assert(faultVm.imageFreed && !faultVm.ramFreed);          // Image freed; RAM safely leaked rather than UAF'd by EL2!
    assert(budget.wiredNowPages == (ramBytes >> 12));         // RAM stays accounted in wire budget!
}

int main() {
    testGunyahRpcFramingAndOpd2513Queues();
    testMemoryParcelPlannerAndWireLimit();
    testIrqPoolAndLifecycleReclaim();
    printf("PASS test_gunyah_virt (SM8850P Gunyah 1.0 ABI + OPD2513 0x3c0 queues + 2MiB/64KiB wire budget + safe reclaim)\n");
    return 0;
}
