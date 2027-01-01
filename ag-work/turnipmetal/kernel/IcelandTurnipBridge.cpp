// SPDX-License-Identifier: MIT
// Hardened bridge between TurnipMetal v1.1.0 kernel core and OPD2513 Adreno 840 hardware bring-up.
// Derived from Aruona-UniXNU-iceland-opd2513-12g/package/adreno840/IcelandTurnipBridge.cpp with fixes:
//   - Strict ticket queue capacity check (polled before rejecting with kIOReturnNoResources; never overwrites in-flight fences)
//   - Atomic IB word-budget validation (never truncates command streams)
//   - lastContext_ updated only after ringSubmit succeeds
//   - Bracketed midpoint GPU/CPU clock pairing
#ifdef ICELAND_TURNIP_METAL

#include "IcelandTurnipBridge.h"
#include "IcelandTurnipRingMux.h"
#include "IcelandA840HwInit.h"
#include "NativeAdrenoGpuContext.h"
#include "GpuDevice.h"
#include "GpuUserClient.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <string.h>

extern "C" {
void opd2513_log_putc(char c);
}

namespace {

struct BoardOps {
    volatile uint8_t *smmuVa = nullptr;
    uint64_t cb0Off = 0;
    uint32_t (*gpuRd32)(uint32_t) = nullptr;
    void (*gpuWr32)(uint32_t, uint32_t) = nullptr;
    uint64_t (*gpuRd64)(uint32_t) = nullptr;
    IOReturn (*ringSubmit)(const uint32_t *, size_t, uint32_t *) = nullptr;
    uint32_t (*ringCompleted)(void) = nullptr;
    bool (*isSleeping)(void) = nullptr;
    bool (*isAwake)(void) = nullptr;
    void (*notifyWork)(void) = nullptr;
    void (*logLine)(const char *) = nullptr;
};

static void defaultLog(const char *line) {
    if (!line) return;
    while (*line) opd2513_log_putc(*line++);
}

struct IcelandWalkerState {
    volatile uint8_t *smmuVa = nullptr;
    uint64_t cb0Off = 0;
    IOLock *lock = nullptr;

    void waitTlbSync() {
        volatile uint32_t *cb = reinterpret_cast<volatile uint32_t *>(smmuVa + cb0Off);
        cb[0x7f0 / 4] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        for (unsigned i = 0; i < 4000; ++i) {
            if (!(cb[0x7f4 / 4] & 1u)) break;
            IODelay(1);
        }
    }

    void tlbiAll() {
        volatile uint32_t *cb = reinterpret_cast<volatile uint32_t *>(smmuVa + cb0Off);
        cb[0x618 / 4] = 0;
        __asm__ volatile("dsb sy" ::: "memory");
        waitTlbSync();
    }
};

static IOReturn walkerFlush(void *ctx, uint64_t iova, uint64_t bytes) {
    auto *w = static_cast<IcelandWalkerState *>(ctx);
    if (!w || !w->smmuVa || !w->cb0Off) return kIOReturnNotReady;
    IOLockLock(w->lock);
    volatile uint32_t *cb = reinterpret_cast<volatile uint32_t *>(w->smmuVa + w->cb0Off);
    if (bytes >= (2u << 20)) {
        w->tlbiAll();
    } else {
        const uint64_t start = iova & ~UINT64_C(0xfff);
        const uint64_t end = (iova + bytes + 0xfffu) & ~UINT64_C(0xfff);
        const uint64_t asid = (uint64_t(cb[0x24 / 4]) >> 16) & 0xffffu;
        for (uint64_t addr = start; addr < end; addr += 0x1000u) {
            const uint64_t val = ((addr >> 12) & UINT64_C(0xfffffffffff)) | (asid << 48);
            volatile uint64_t *tlbiva = reinterpret_cast<volatile uint64_t *>(w->smmuVa + w->cb0Off + 0x600);
            *tlbiva = val;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        w->waitTlbSync();
    }
    IOLockUnlock(w->lock);
    return kIOReturnSuccess;
}

static bool walkerStill(void *) { return true; }

static IOReturn walkerSettle(void *ctx) {
    auto *w = static_cast<IcelandWalkerState *>(ctx);
    if (!w || !w->smmuVa || !w->cb0Off) return kIOReturnNotReady;
    IOLockLock(w->lock);
    w->tlbiAll();
    IOLockUnlock(w->lock);
    return kIOReturnSuccess;
}

static void walkerFault(void *ctx) {
    auto *w = static_cast<IcelandWalkerState *>(ctx);
    if (!w || !w->smmuVa || !w->cb0Off) return;
    IOLockLock(w->lock);
    volatile uint32_t *cb = reinterpret_cast<volatile uint32_t *>(w->smmuVa + w->cb0Off);
    cb[0x00 / 4] &= ~1u;
    __asm__ volatile("dsb sy" ::: "memory");
    IOLockUnlock(w->lock);
}

static IOReturn walkerDiscard(void *, uint64_t) {
    return kIOReturnUnsupported;
}

class IcelandTurnipRings final : public GpuRings {
public:
    bool init(const BoardOps *ops) {
        ops_ = ops;
        lock_ = IOLockAlloc();
        return lock_ != nullptr;
    }

    IOReturn submit(unsigned ring, uint32_t context, const GpuIb *ibs, unsigned count, uint32_t *seq) override {
        if (ring >= Count || !seq || !ops_ || !ops_->ringSubmit) return kIOReturnBadArgument;
        if (count && !ibs) return kIOReturnBadArgument;
        if (__atomic_load_n(&stopped_, __ATOMIC_ACQUIRE)) return kIOReturnNotReady;

        IOLockLock(lock_);
        // Reclaim completed tickets first so bursts only hit backpressure when truly saturated.
        pollCompletedLocked();
        const uint32_t head = __atomic_load_n(&ticketHead_, __ATOMIC_RELAXED);
        const uint32_t tail = __atomic_load_n(&ticketTail_, __ATOMIC_ACQUIRE);
        if (head - tail >= kIcelandTurnipTicketCount) {
            IOLockUnlock(lock_);
            return kIOReturnNoResources;
        }

        // Convert GpuIb[] into host-verified planner struct without truncating.
        if (count > kMaxIbsPerSubmit) {
            IOLockUnlock(lock_);
            return kIOReturnNoResources;
        }
        for (unsigned i = 0; i < count; ++i) {
            ibScratch_[i] = {ibs[i].iova, ibs[i].dwords, (ibs[i].flags & GpuIbBegins) ? kIcelandTurnipIbBeginsFlag : 0u};
        }
        const size_t w = iceland_turnip_emit_words(context, lastContext_, ibScratch_, count, words_);
        if (w == 0u) {
            IOLockUnlock(lock_);
            return kIOReturnNoResources;
        }

        uint32_t hwFence = 0;
        const IOReturn rc = ops_->ringSubmit(words_, w, &hwFence);
        if (rc == kIOReturnSuccess) {
            if (count) lastContext_ = context;
            const uint32_t laneSeq = ++laneSubmitted_[ring];
            tickets_[head & kIcelandTurnipTicketMask] = {hwFence, laneSeq, uint8_t(ring), 1u};
            __atomic_store_n(&ticketHead_, head + 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&current_, ring, __ATOMIC_RELAXED);
            *seq = laneSeq;
        }
        IOLockUnlock(lock_);
        return rc;
    }

    uint32_t completed(unsigned ring) const override {
        if (ring >= Count) return 0;
        return __atomic_load_n(&laneDone_[ring], __ATOMIC_ACQUIRE);
    }

    void pollCompleted() {
        if (!lock_) return;
        IOLockLock(lock_);
        pollCompletedLocked();
        IOLockUnlock(lock_);
    }

    void look() override { pollCompleted(); }
    unsigned current() const override { return __atomic_load_n(&current_, __ATOMIC_RELAXED); }
    void enter(unsigned ring, uint64_t used) override {
        if (ring < Count) __atomic_store_n(&used_[ring], used, __ATOMIC_RELAXED);
    }
    uint64_t used(unsigned ring) const override {
        return ring < Count ? __atomic_load_n(&used_[ring], __ATOMIC_RELAXED) : 0;
    }
    void stop() override { __atomic_store_n(&stopped_, true, __ATOMIC_RELEASE); }
    GpuTimes &switches() override { return switches_; }

private:
    static constexpr unsigned kMaxIbsPerSubmit = kIcelandTurnipMaxSubmitWords / 4u;
    struct Ticket {
        uint32_t hwFence;
        uint32_t laneSeq;
        uint8_t lane;
        uint8_t valid;
    };

    void pollCompletedLocked() {
        if (!ops_ || !ops_->ringCompleted) return;
        const uint32_t hwDone = ops_->ringCompleted();
        uint32_t tail = __atomic_load_n(&ticketTail_, __ATOMIC_RELAXED);
        const uint32_t head = __atomic_load_n(&ticketHead_, __ATOMIC_ACQUIRE);
        while (tail != head) {
            Ticket &t = tickets_[tail & kIcelandTurnipTicketMask];
            if (!t.valid) break;
            if (!iceland_turnip_seq_reached(hwDone, t.hwFence)) break;
            const uint32_t prev = __atomic_load_n(&laneDone_[t.lane], __ATOMIC_RELAXED);
            if (int32_t(t.laneSeq - prev) > 0) {
                __atomic_store_n(&laneDone_[t.lane], t.laneSeq, __ATOMIC_RELEASE);
            }
            t.valid = 0u;
            tail++;
        }
        __atomic_store_n(&ticketTail_, tail, __ATOMIC_RELEASE);
    }

    const BoardOps *ops_ = nullptr;
    IOLock *lock_ = nullptr;
    uint32_t words_[kIcelandTurnipMaxSubmitWords] = {};
    IcelandTurnipIb ibScratch_[kMaxIbsPerSubmit] = {};
    Ticket tickets_[kIcelandTurnipTicketCount] = {};
    uint32_t ticketHead_ = 0;
    uint32_t ticketTail_ = 0;
    uint32_t laneSubmitted_[Count] = {};
    uint32_t laneDone_[Count] = {};
    uint64_t used_[Count] = {};
    uint32_t lastContext_ = 0xffffffffu;
    unsigned current_ = Desktop;
    bool stopped_ = false;
    GpuTimes switches_{};
};

struct TurnipState {
    BoardOps ops;
    GpuDevice device;
    GpuSpace space;
    IcelandWalkerState walker;
    IcelandTurnipRings rings;
    GpuRange kbufRanges[GpuBufferCount];
    GpuMemory kbufMem[GpuBufferCount];
    GpuCall *retireCall = nullptr;
    char descBuf[2048];
    bool active = false;
};

static TurnipState gTurnip;

static IOReturn powerAcquire(void *) {
    if (gTurnip.ops.isSleeping && gTurnip.ops.isSleeping()) return kIOReturnBusy;
    if (gTurnip.device.lost()) return kIOReturnNotResponding;
    return kIOReturnSuccess;
}
static void powerRelease(void *) {}
static bool powerAwake(void *) { return gTurnip.ops.isAwake ? gTurnip.ops.isAwake() : true; }
static void powerPlaced(void *) { if (gTurnip.ops.notifyWork) gTurnip.ops.notifyWork(); }
static bool powerPolled(void *) { return false; }
static void powerRingFailed(void *) {
    if (gTurnip.ops.logLine) gTurnip.ops.logLine("[turnip] ring_failed -> marking device lost\n");
    gTurnip.device.lose();
}
static void powerLog(const char *line) {
    if (!line || !gTurnip.ops.logLine) return;
    gTurnip.ops.logLine("[turnip] ");
    gTurnip.ops.logLine(line);
}

static void retireThunk(void *, void *) {
    gTurnip.rings.pollCompleted();
    gTurnip.device.retired();
}

static void pairClock() {
    if (!gTurnip.ops.gpuRd64) return;
    const uint64_t cpu0 = mach_absolute_time();
    const uint64_t gpuTicks = gTurnip.ops.gpuRd64(A840_CP_ALWAYS_ON_COUNTER);
    const uint64_t cpu1 = mach_absolute_time();
    const uint64_t cpuMid = cpu0 + ((cpu1 - cpu0) >> 1);
    gTurnip.device.setClock(gpuTicks, cpuMid);
}

static void tickerThread(void *, wait_result_t) {
    for (unsigned round = 1;; ++round) {
        IOSleep(1000);
        if (!__atomic_load_n(&gTurnip.active, __ATOMIC_ACQUIRE)) return;
        pairClock();
        gTurnip.rings.pollCompleted();
        gTurnip.device.tick();
        if (round % 30 == 0) {
            size_t n = gTurnip.device.describe(gTurnip.descBuf, sizeof(gTurnip.descBuf) - 1);
            if (n >= sizeof(gTurnip.descBuf)) n = sizeof(gTurnip.descBuf) - 1;
            gTurnip.descBuf[n] = '\0';
            char line[256];
            for (char *p = gTurnip.descBuf; *p;) {
                char *nl = strchr(p, '\n');
                if (nl) *nl = '\0';
                snprintf(line, sizeof line, "[turnip] %s\n", p);
                powerLog(line);
                if (!nl) break;
                p = nl + 1;
            }
        }
    }
}

} // namespace

extern "C" IOReturn iceland_turnip_start(
    IOService *accelerator,
    volatile uint8_t *smmu_va,
    uint64_t smmu_cb0_offset,
    uint32_t chip_id,
    unsigned input_bits,
    unsigned output_bits,
    const NativeAdrenoGpuBuffer *kbufs,
    unsigned kbuf_count,
    uint32_t (*gpu_rd32)(uint32_t reg),
    void (*gpu_wr32)(uint32_t reg, uint32_t val),
    uint64_t (*gpu_rd64)(uint32_t reg),
    IOReturn (*ring_submit)(const uint32_t *words, size_t count, uint32_t *seq),
    uint32_t (*ring_completed)(void),
    bool (*is_sleeping)(void),
    bool (*is_awake)(void),
    void (*notify_work)(void),
    void (*log_line)(const char *line))
{
    if (!accelerator || !smmu_va || !smmu_cb0_offset || !kbufs || !kbuf_count)
        return kIOReturnBadArgument;

    gTurnip.ops = {
        smmu_va, smmu_cb0_offset, gpu_rd32, gpu_wr32, gpu_rd64,
        ring_submit, ring_completed, is_sleeping, is_awake, notify_work,
        log_line ? log_line : defaultLog,
    };

    if (!gTurnip.rings.init(&gTurnip.ops)) return kIOReturnNoMemory;
    gTurnip.walker.smmuVa = smmu_va;
    gTurnip.walker.cb0Off = smmu_cb0_offset;
    gTurnip.walker.lock = IOLockAlloc();
    if (!gTurnip.walker.lock) return kIOReturnNoMemory;
    gTurnip.retireCall = GpuCallAllocate(retireThunk, nullptr);
    if (!gTurnip.retireCall) return kIOReturnNoMemory;

    const unsigned inBits = (input_bits >= 36 && input_bits <= 48) ? input_bits : 48u;
    const unsigned outBits = (output_bits >= 36 && output_bits <= 40) ? output_bits : 36u;
    const uint64_t totalBytes = (inBits == 48) ? (UINT64_C(1) << 40) : (UINT64_C(1) << inBits);
    const uint64_t poolStart = UINT64_C(0x100000000);
    const uint64_t poolEnd = totalBytes - UINT64_C(0x10000000);
    GpuSpaceConfig spaceCfg{inBits, outBits, totalBytes, poolStart, poolEnd};
    uint64_t rootPa = 0;
    IOReturn rc = gTurnip.space.prepare(spaceCfg, &rootPa);
    if (rc) {
        char line[128];
        snprintf(line, sizeof line, "GpuSpace::prepare failed: 0x%x (in=%u out=%u)\n", unsigned(rc), inBits, outBits);
        powerLog(line);
        return rc;
    }

    unsigned mappedCount = 0;
    for (unsigned i = 0; i < kbuf_count && i < GpuBufferCount; ++i) {
        if (!kbufs[i].iova || !kbufs[i].physical || !kbufs[i].bytes) continue;
        IOMemoryDescriptor *md = IOMemoryDescriptor::withPhysicalAddress(
            kbufs[i].physical, kbufs[i].bytes, kIODirectionInOut);
        if (!md) return kIOReturnNoMemory;
        rc = gTurnip.kbufMem[i].import(md, 0, size_t(kbufs[i].bytes), outBits);
        md->release();
        if (rc) return rc;
        rc = gTurnip.kbufMem[i].wire();
        if (rc) return rc;
        rc = gTurnip.space.reserveAt(&gTurnip.kbufRanges[i], kbufs[i].iova, kbufs[i].bytes);
        if (rc) return rc;
        const bool isCode = (i == 0 || i == 11);
        const GpuAccess acc{isCode ? (ArmSmmu4KRead | ArmSmmu4KExecute) : (ArmSmmu4KRead | ArmSmmu4KWrite), true};
        rc = gTurnip.space.map(&gTurnip.kbufRanges[i], gTurnip.kbufMem[i], acc);
        if (rc) return rc;
        mappedCount++;
    }

    const uint64_t oldTtbr0 = *reinterpret_cast<volatile uint64_t *>(smmu_va + smmu_cb0_offset + 0x20);
    const uint64_t asidMask = UINT64_C(0xffff) << 48;
    const uint64_t newTtbr0 = (oldTtbr0 & asidMask) | (rootPa & UINT64_C(0x0000fffffffff000));
    *reinterpret_cast<volatile uint64_t *>(smmu_va + smmu_cb0_offset + 0x20) = newTtbr0;
    __asm__ volatile("dsb sy" ::: "memory");
    gTurnip.walker.tlbiAll();

    GpuWalker walker{&gTurnip.walker, rootPa, walkerFlush, walkerStill, walkerSettle, walkerFault, walkerDiscard};
    rc = gTurnip.space.attach(walker);
    if (rc) return rc;

    GpuDeviceConfig cfg{};
    cfg.rings = &gTurnip.rings;
    cfg.space = &gTurnip.space;
    cfg.power = {nullptr, powerAcquire, powerRelease, powerAwake, powerPlaced, powerPolled, powerRingFailed, powerLog};
    cfg.info.chip_id = chip_id;
    cfg.info.flags = GpuInfoCached | GpuInfoRayTracing;
    cfg.info.gmem_base = 0x4000000ull;
    cfg.info.gmem_bytes = 18u << 20;
    cfg.info.uche_trap_base = 0x1fffffffff000ull;
    cfg.info.highest_bank_bit = 16;
    cfg.info.ubwc_swizzle = 6;
    cfg.info.ubwc_version = 6;
    cfg.info.macrotile_mode = 1;
    cfg.info.cores = 6;
    cfg.info.max_bo_bytes = UINT64_C(4) << 30;
    // Conservative 12 GB OPD2513 GPU budget (4 GiB) until full 12 GB RAM top window is reclaimed.
    cfg.info.budget_bytes = UINT64_C(4) << 30;
    cfg.output_bits = outBits;
    cfg.render_reserve = UINT64_C(256) << 20;

    rc = GpuStart(&gTurnip.device, accelerator, cfg);
    if (rc) {
        char line[128];
        snprintf(line, sizeof line, "GpuStart failed: 0x%x\n", unsigned(rc));
        powerLog(line);
        return rc;
    }

    pairClock();
    __atomic_store_n(&gTurnip.active, true, __ATOMIC_RELEASE);

    thread_t thread = THREAD_NULL;
    if (kernel_thread_start(tickerThread, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    }

    char line[192];
    snprintf(line, sizeof line,
             "ACTIVE chip=0x%08x kbufs=%u ttbr0=0x%llx->0x%llx pool=[0x%llx..0x%llx] budget=%lluMiB\n",
             chip_id, mappedCount,
             (unsigned long long)oldTtbr0, (unsigned long long)newTtbr0,
             (unsigned long long)poolStart, (unsigned long long)poolEnd,
             (unsigned long long)(cfg.info.budget_bytes >> 20));
    powerLog(line);
    return kIOReturnSuccess;
}

extern "C" bool iceland_turnip_active(void) {
    return __atomic_load_n(&gTurnip.active, __ATOMIC_ACQUIRE);
}

extern "C" void iceland_turnip_irq(void) {
    if (!__atomic_load_n(&gTurnip.active, __ATOMIC_ACQUIRE)) return;
    gTurnip.rings.pollCompleted();
    gTurnip.device.completed();
    if (gTurnip.retireCall) GpuCallEnter(gTurnip.retireCall);
}

extern "C" void iceland_turnip_fault(uint64_t iova) {
    if (!__atomic_load_n(&gTurnip.active, __ATOMIC_ACQUIRE)) return;
    gTurnip.device.faulted(iova);
}

extern "C" IOReturn iceland_turnip_new_user_client(
    IOService *provider,
    void *owningTask,
    void *securityID,
    uint32_t type,
    OSDictionary *properties,
    IOUserClient **handler)
{
    return GpuNewUserClient(provider, static_cast<task_t>(owningTask), securityID, type, properties, handler);
}

#endif // ICELAND_TURNIP_METAL
