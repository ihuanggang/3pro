// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase C — SM8850P Gunyah VM Lifecycle, Memory Parcel & IRQ Pool Policy (OPD2513 12 GB)
// Enforces:
//   - Entitlement gate (com.apple.security.hypervisor)
//   - 4 KiB page / 2 MiB chunk alignment & vm.global_user_wire_limit accounting (protects 12 GB host)
//   - Contiguous run coalescing (2 MiB down to 64 KiB) + 512-entry MEM_APPEND batching
//   - GIC SPI IRQ pool starting at OPD2513 free-irq-start (0x3c0 / INTID 992), double-free safe, s2idle masking
//   - Guaranteed VM teardown & conservative page retention when RM reclaim fails / IPC outcome is ambiguous
//   - Adaptive KVM-style vCPU halt polling (200 us cap, only when sched_every_thread_has_a_cpu())
//
// Strictly freestanding, zero heap allocations.
#pragma once

#include "IcelandGunyahAbi.h"

namespace iceland::gunyah {

inline constexpr uint32_t kMaxGuestVcpus     = 8u;
inline constexpr uint32_t kMaxGuestBells     = 32u;
inline constexpr uint32_t kMaxIrqLines       = 32u;
inline constexpr uint32_t kHaltPollDefaultUs = 200u;

// ============================================================================
// 1. Contiguous Memory Parcel Planner + Wire Limit Enforcement
// ============================================================================
struct MemoryBudget {
    uint64_t wireLimitPages = 0u;  // vm.global_user_wire_limit in 4 KiB pages
    uint64_t wiredNowPages  = 0u;

    constexpr bool canWireBytes(uint64_t bytes) const {
        if (bytes == 0u || (bytes & (kVmPageBytes - 1u)) != 0u) return false;
        const uint64_t needPages = bytes >> 12;
        if (needPages > wireLimitPages) return false;
        return wiredNowPages <= wireLimitPages - needPages;
    }

    constexpr bool reserveBytes(uint64_t bytes) {
        if (!canWireBytes(bytes)) return false;
        wiredNowPages += (bytes >> 12);
        return true;
    }

    constexpr void releaseBytes(uint64_t bytes) {
        const uint64_t pages = bytes >> 12;
        wiredNowPages = (pages >= wiredNowPages) ? 0u : (wiredNowPages - pages);
    }
};

struct ParcelPlan {
    static constexpr size_t kMaxRuns = 1024u;

    MemEntry runs[kMaxRuns]{};
    uint32_t runCount   = 0u;
    uint64_t totalBytes = 0u;

    constexpr void reset() {
        runCount   = 0u;
        totalBytes = 0u;
    }

    // Adds a contiguous physical run (must be 4 KiB aligned, >= 64 KiB, power-of-two size),
    // automatically coalescing with the previous run when physically adjacent.
    constexpr bool appendRun(uint64_t physAddr, uint64_t bytes) {
        if (bytes < kVmMinRunBytes || (bytes & (kVmPageBytes - 1u)) != 0u) return false;
        if ((physAddr & (kVmPageBytes - 1u)) != 0u) return false;
        if (physAddr > UINT64_MAX - bytes) return false;
        if (runCount > 0u && runs[runCount - 1u].base + runs[runCount - 1u].bytes == physAddr) {
            runs[runCount - 1u].bytes += bytes;
            totalBytes += bytes;
            return true;
        }
        if (runCount >= kMaxRuns) return false;
        runs[runCount++] = MemEntry{physAddr, bytes};
        totalBytes += bytes;
        return true;
    }

    // Allocates `sizeBytes` (multiple of 2 MiB) by requesting 2 MiB runs first and stepping
    // down by halves to 64 KiB on fragmentation, enforcing wireLimit via `budget`.
    template <typename AllocContigFn>
    constexpr bool populate(uint64_t sizeBytes, MemoryBudget &budget, AllocContigFn &&allocContig) {
        reset();
        if (sizeBytes == 0u || (sizeBytes % kVmRamChunkBytes) != 0u) return false;
        if (!budget.canWireBytes(sizeBytes)) return false;

        uint64_t block = kVmRamChunkBytes;
        uint64_t done  = 0u;
        while (done < sizeBytes) {
            const uint64_t rem = sizeBytes - done;
            if (block > rem) block = rem;
            if (!budget.canWireBytes(rem)) {
                budget.releaseBytes(done);
                reset();
                return false;
            }
            uint64_t phys = 0u;
            if (!allocContig(block, &phys)) {
                if (block > kVmMinRunBytes) {
                    block >>= 1;
                    continue;
                }
                budget.releaseBytes(done);
                reset();
                return false;
            }
            if (!appendRun(phys, block) || !budget.reserveBytes(block)) {
                budget.releaseBytes(done);
                reset();
                return false;
            }
            done += block;
        }
        return true;
    }

    // Number of RM messages needed (1 initial MEM_SHARE/LEND + ceil((runs - 512) / 512) MEM_APPENDs).
    constexpr uint32_t rmBatchCount() const {
        if (runCount == 0u) return 0u;
        return (runCount + kMaxMemEntries - 1u) / kMaxMemEntries;
    }
};

// ============================================================================
// 2. OPD2513 Gunyah Virtual IRQ Line Pool (SPI >= 0x3c0 / INTID 992)
// ============================================================================
struct GunyahIrqPool {
    struct Line {
        uint32_t intid       = 0u;
        uint32_t routedCpu   = 0u;
        bool     attached    = false;
        bool     used        = false;
        bool     enabled     = false;
    };

    uint32_t rmTxIntid = kOpd2513RmTxIntid;  // 992
    uint32_t rmRxIntid = kOpd2513RmRxIntid;  // 993
    bool     hostAsleep = false;
    Line     lines[kMaxIrqLines]{};

    constexpr void init(uint32_t txIntid, uint32_t rxIntid) {
        rmTxIntid  = txIntid;
        rmRxIntid  = rxIntid;
        hostAsleep = false;
        for (size_t i = 0; i < kMaxIrqLines; ++i) lines[i] = Line{};
    }

    // Acquires (attaching once if new, or reusing an already-attached idle slot) a vCPU SPI.
    // Rejects RM queue INTIDs, invalid INTIDs, or already-in-use INTIDs.
    constexpr int acquireVcpuLine(uint32_t virqIntid) {
        if (virqIntid < 32u || virqIntid >= 1020u) return -1;
        if (virqIntid == rmTxIntid || virqIntid == rmRxIntid) return -1;
        for (size_t i = 0; i < kMaxIrqLines; ++i) {
            if (lines[i].attached && lines[i].intid == virqIntid) {
                if (lines[i].used) return -1;  // collision: already owned by a live vCPU
                lines[i].used    = true;
                lines[i].enabled = !hostAsleep;
                return int(i);
            }
        }
        for (size_t i = 0; i < kMaxIrqLines; ++i) {
            if (!lines[i].attached) {
                lines[i].intid     = virqIntid;
                lines[i].routedCpu = 0u;
                lines[i].attached  = true;
                lines[i].used      = true;
                lines[i].enabled   = !hostAsleep;
                return int(i);
            }
        }
        return -1;  // pool exhausted
    }

    // Releases a vCPU SPI line; returns false on double-free or invalid slot.
    constexpr bool releaseVcpuLine(int slot) {
        if (slot < 0 || size_t(slot) >= kMaxIrqLines) return false;
        if (!lines[slot].attached || !lines[slot].used) return false;
        lines[slot].used    = false;
        lines[slot].enabled = false;
        return true;
    }

    // Routes a vCPU interrupt to the physical CPU its thread is about to block on.
    constexpr bool followCpu(int slot, uint32_t cpuNumber) {
        if (slot < 0 || size_t(slot) >= kMaxIrqLines || !lines[slot].used) return false;
        lines[slot].routedCpu = cpuNumber;
        lines[slot].enabled   = !hostAsleep;
        return true;
    }

    // Disables all guest vCPU interrupts across host s2idle sleep and restores on wake.
    constexpr uint32_t setHostAsleep(bool asleep) {
        hostAsleep = asleep;
        uint32_t touched = 0u;
        for (size_t i = 0; i < kMaxIrqLines; ++i) {
            if (!lines[i].used) continue;
            lines[i].enabled = !asleep;
            ++touched;
        }
        return touched;
    }
};

// ============================================================================
// 3. VM Lifecycle, Reclaim Safety & Adaptive Halt-Poll Policy
// ============================================================================
enum class RmOpResult : uint8_t {
    Ok = 0,
    Refused,
    IpcUnknown,  // reply dropped/lost: RM may still hold memory!
};

struct GunyahVmLifecycle {
    bool     entitled     = false;
    uint16_t vmid         = 0u;
    VmStatus status       = kNoState;
    uint64_t ramBytes     = 0u;
    uint64_t imageBytes   = 0u;
    uint32_t ramHandle    = kNoMemHandle;
    uint32_t imageHandle  = kNoMemHandle;
    bool     ramHanded    = false;
    bool     imageHanded  = false;
    bool     ramFreed     = false;
    bool     imageFreed   = false;
    int      vcpuLines[kMaxGuestVcpus]{-1, -1, -1, -1, -1, -1, -1, -1};
    uint32_t vcpuCount    = 0u;

    constexpr bool openClient(bool hasHypervisorEntitlement) {
        entitled = hasHypervisorEntitlement;
        return entitled;
    }

    constexpr bool markAllocated(uint64_t ram, uint64_t image) {
        if (!entitled || ram == 0u || image == 0u) return false;
        ramBytes   = ram;
        imageBytes = image;
        ramFreed   = false;
        imageFreed = false;
        return true;
    }

    // Records the outcome of MEM_LEND (image) or MEM_SHARE (ram).
    // On Ok OR IpcUnknown, marks `handed = true` so host NEVER frees pages EL2 may still map!
    constexpr bool recordMemoryHandoff(bool isRam, RmOpResult res, uint32_t handle) {
        bool &handed = isRam ? ramHanded : imageHanded;
        uint32_t &h  = isRam ? ramHandle : imageHandle;
        if (res == RmOpResult::Ok) {
            h      = handle;
            handed = true;
            return true;
        }
        if (res == RmOpResult::IpcUnknown) {
            h      = kNoMemHandle;
            handed = true;  // conservative: EL2 may have accepted before reply dropped
            return false;
        }
        return false;
    }

    constexpr bool startRunning(uint16_t assignedVmid, GunyahIrqPool &pool, const uint32_t *vcpuIntids, uint32_t count) {
        if (!entitled || assignedVmid == 0u || !ramHanded || !imageHanded || count == 0u || count > kMaxGuestVcpus) {
            return false;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            const int slot = pool.acquireVcpuLine(vcpuIntids[i]);
            if (slot < 0) {
                for (uint32_t j = 0u; j < i; ++j) {
                    pool.releaseVcpuLine(vcpuLines[j]);
                    vcpuLines[j] = -1;
                }
                return false;
            }
            vcpuLines[i] = slot;
        }
        vmid      = assignedVmid;
        vcpuCount = count;
        status    = kRunning;
        return true;
    }

    // Executes ordered Gunyah teardown:
    //   1. Force-stop if running
    //   2. Release all vCPU SPI lines back to pool
    //   3. Reset VM
    //   4. Reclaim RAM & Image parcels from RM
    //   5. Deallocate VMID
    //   6. Release host memory budget ONLY for parcels confirmed NOT held by RM!
    template <typename StopFn, typename ResetFn, typename ReclaimFn, typename DeallocFn>
    constexpr bool takeDown(
        GunyahIrqPool &pool,
        MemoryBudget &budget,
        StopFn &&rmStop,
        ResetFn &&rmReset,
        ReclaimFn &&rmReclaim,
        DeallocFn &&rmDealloc)
    {
        bool allReturned = true;
        if (vmid != 0u) {
            if (status == kRunning) {
                (void)rmStop(vmid);
                status = kExited;
            }
            for (uint32_t i = 0u; i < vcpuCount; ++i) {
                if (vcpuLines[i] >= 0) {
                    pool.releaseVcpuLine(vcpuLines[i]);
                    vcpuLines[i] = -1;
                }
            }
            vcpuCount = 0u;

            if (status == kExited || status == kVmReady || status == kInitFailed) {
                if (rmReset(vmid) == RmOpResult::Ok) status = kReset;
                else allReturned = false;
            }

            if (ramHanded) {
                if (ramHandle != kNoMemHandle && rmReclaim(ramHandle) == RmOpResult::Ok) {
                    ramHanded = false;
                } else {
                    allReturned = false;
                }
            }
            if (imageHanded) {
                if (imageHandle != kNoMemHandle && rmReclaim(imageHandle) == RmOpResult::Ok) {
                    imageHanded = false;
                } else {
                    allReturned = false;
                }
            }
            if (rmDealloc(vmid) != RmOpResult::Ok) {
                allReturned = false;
            }
            vmid   = 0u;
            status = kNoState;
        }

        // Only free host memory entries that EL2 does NOT retain!
        if (ramBytes > 0u && !ramHanded) {
            budget.releaseBytes(ramBytes);
            ramFreed = true;
        }
        if (imageBytes > 0u && !imageHanded) {
            budget.releaseBytes(imageBytes);
            imageFreed = true;
        }
        return allReturned;
    }
};

// KVM-style adaptive halt poll: spin up to 200 us only if last wait was brief AND no runnable thread wants a CPU.
constexpr bool shouldHaltPoll(bool lastWaitWasBrief, uint64_t elapsedUs, bool everyThreadHasCpu) {
    return lastWaitWasBrief && elapsedUs < kHaltPollDefaultUs && everyThreadHasCpu;
}

// Recommended safe guest RAM cap on 12 GB OPD2513 (leaving >= 4 GiB for macOS host & GPU).
constexpr uint64_t recommendGuestRamBytes(uint64_t hostRamBytes, uint64_t wireLimitBytes) {
    constexpr uint64_t kHostReserve = 4ull << 30;
    if (hostRamBytes <= kHostReserve) return 0u;
    const uint64_t ramCap  = hostRamBytes - kHostReserve;
    const uint64_t wireCap = wireLimitBytes / 2u;
    const uint64_t chosen  = (wireCap != 0u && wireCap < ramCap) ? wireCap : ramCap;
    return chosen & ~(kVmRamChunkBytes - 1u);
}

}  // namespace iceland::gunyah
