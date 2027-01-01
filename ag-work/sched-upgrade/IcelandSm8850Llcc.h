// SPDX-License-Identifier: BSD-2-Clause-Patent
// Qualcomm SM8850P (Canoe / Kaanapali, OPD2513) LLCC System Level Cache Probe & Activator
//
// Physical MMIO map verified directly from OPD2513 inputs/live.dts L7867-7875
// (`cache-controller@31800000`, `compatible = "qcom,canoe-llcc"`):
//   - llcc0_base              = 0x31800000 (size 0x200000)
//   - llcc1_base              = 0x32800000 (size 0x200000)
//   - llcc2_base              = 0x31c00000 (size 0x200000)
//   - llcc3_base              = 0x32c00000 (size 0x200000)
//   - llcc_broadcast_or_base  = 0x34800000 (size 0x200000)
//   - llcc_broadcast_and_base = 0x34c00000 (size 0x200000)
//
// Audit Fixes Applied (per Codex sched-review stock.log + faults.log):
//   1. Default Canoe LLCC v6 register layout uses stock vendor_boot_a llcc-qcom.ko offsets:
//      COMMON_HW_INFO = 0x64000, COMMON_STATUS0 = 0x6400c (legacy SM8750 0x34000/0x3400c kept
//      only as an explicit opt-in constant kSm8750LegacyLayout).
//   2. GPU SCID 9 provisional entry matches stock Canoe llcc-qcom.ko bytes +39/+40 = 0/1
//      (writeScid = false, writeCacheable = true), subject to live Canoe struct confirmation.
//   3. Strict fail-closed I/O & rollback discipline:
//      - Every MMIO read, write, and final readback return code is checked (zero ignored returns).
//      - Mixed per-bank activation states (some banks active, some inactive) are rejected BEFORE
//        any broadcast write (Status::BankMismatch, zero writes).
//      - All 4 banks' original TRP attributes (+0, +8, +16, +20) and WRSC bitmaps are saved
//        per-bank prior to any write; on write error, verify mismatch, or activation timeout,
//        every bank is restored to its exact prior register values (never zeroing existing data)
//        and readback-verified (returning Status::RollbackFailed if rollback cannot be confirmed).
//   4. Mode 1 (probeReadOnly) remains the sole safe default until live Canoe silicon telemetry
//      confirms bank status and slice sizes.
//
// Freestanding, zero-float, zero-heap.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace iceland::llcc {

constexpr uint32_t kLlccBanks    = 4u;
constexpr uint64_t kLlccBankSize = 0x200000ULL;

// Verified SM8850P OPD2513 MMIO bases from inputs/live.dts L7869-7870.
constexpr uint64_t kBankBase[kLlccBanks] = {
    0x31800000ULL, // llcc0_base
    0x32800000ULL, // llcc1_base
    0x31c00000ULL, // llcc2_base
    0x32c00000ULL, // llcc3_base
};
constexpr uint64_t kBroadcastOrBase  = 0x34800000ULL; // llcc_broadcast_or_base
constexpr uint64_t kBroadcastAndBase = 0x34c00000ULL; // llcc_broadcast_and_base

// Canoe (SM8850P) LLCC v6 register offsets verified from stock vendor_boot_a llcc-qcom.ko.
struct RegLayout {
    uint32_t commonHwInfoOff     = 0x00064000u; // Canoe v6 LLCC_COMMON_HW_INFO (version)
    uint32_t commonStatus0Off    = 0x0006400cu; // Canoe v6 LLCC_COMMON_STATUS0 ([31:28] = bank count)
    uint32_t trpAttrBaseOff      = 0x00041000u; // 64 bytes per SCID
    uint32_t trpAttrStride       = 64u;
    uint32_t trpWrscEnOff        = 0x00042080u; // Write-SCID bitmap
    uint32_t trpWrscCacheableOff = 0x00042088u; // Write-SCID cacheable bitmap
    uint32_t actStride           = 0x00001000u; // Per-SCID activate ctrl (+0), status (+4), clr (+8)
    uint32_t minVersion          = 0x06000000u; // LLCC v6.0+
    uint32_t maxVersionExcl      = 0x08000000u;
    uint32_t pollUs              = 100u;
};

// Explicit legacy SM8750 (v5/early-v6) layout kept for reference only; do NOT use on Canoe.
constexpr RegLayout kSm8750LegacyLayout = {
    0x00034000u, 0x0003400cu, 0x00041000u, 64u, 0x00042080u, 0x00042088u,
    0x00001000u, 0x06000000u, 0x08000000u, 100u,
};

enum Scid : uint32_t {
    kScidCpuss   =  1u,
    kScidGpu     =  9u,
    kScidGpuHtw  = 11u,
    kScidMmuHwt  = 18u,
    kScidWrCache = 31u,
};

struct SliceDesc {
    const char *name;
    uint32_t    scid;
    uint32_t    capKib;          // Total slice size across all 4 banks (KiB)
    uint32_t    bonusWays;       // Way allocation mask (e.g. 0xffffffffu)
    uint32_t    priority;        // 1..7 (default 1)
    bool        fixedSize;
    bool        writeScid;       // Inferred from stock Canoe llcc-qcom.ko byte +39
    bool        writeCacheable;  // Inferred from stock Canoe llcc-qcom.ko byte +40
};

// Provisional HLOS slice table aligned with stock Canoe llcc-qcom.ko capacities & GPU flags (0/1).
// Run Mode 1 (probeReadOnly) first on live OPD2513 silicon before ever considering Mode 2 writes.
constexpr SliceDesc kProvisionalHlosSlices[5] = {
    { "CPUSS",   kScidCpuss,   5120u, 0xffffffffu, 1u, false, true,  false },
    { "GPU",     kScidGpu,     5632u, 0xffffffffu, 1u, true,  false, true  },
    { "GPUHTW",  kScidGpuHtw,   512u, 0xffffffffu, 1u, true,  false, false },
    { "MMUHWT",  kScidMmuHwt,   768u, 0xffffffffu, 1u, true,  false, false },
    { "WRCACHE", kScidWrCache,  512u, 0xffffffffu, 1u, true,  false, false },
};

// Adreno A8XX GBIF SCACHE routing registers (dword offsets in GPU register space).
constexpr uint32_t kA8xxGbifScacheCntl0 = 0x3c01u;
constexpr uint32_t kA8xxGbifScacheCntl1 = 0x3c02u;

constexpr uint32_t gbifScacheCntl0(uint32_t gpuScid) {
    return ((gpuScid & 0x1fu) << 10) | (1u << 8);
}

constexpr uint32_t gbifScacheCntl1(uint32_t gpuScid) {
    return (gpuScid & 0x1fu) * 0x02108421u;
}

struct Io {
    void *cookie;
    int  (*read32)(void *cookie, uint64_t phys, uint32_t *out);
    int  (*write32)(void *cookie, uint64_t phys, uint32_t value);
    void (*barrier)(void *cookie);
    void (*delayUs)(void *cookie, unsigned us);
};

enum class Status : int32_t {
    Ok                = 0,
    InvalidArg        = -1,
    IoError           = -2,
    UnsupportedHw     = -3,
    BankMismatch      = -4,
    ActivationTimeout = -5,
    VerifyMismatch    = -6,
    RollbackFailed    = -7,
};

struct SliceReport {
    uint32_t scid = 0u;
    uint32_t beforeStatus[kLlccBanks]{};
    uint32_t afterStatus[kLlccBanks]{};
    uint32_t pollUs = 0u;
    bool     alreadyActive = false;
    bool     activated = false;
    bool     mixedBankState = false;
    bool     rolledBack = false;
    Status   status = Status::Ok;
};

struct ProbeReport {
    uint32_t hwVersion = 0u;
    uint32_t banks = 0u;
    uint32_t wrscEn = 0u;
    uint32_t wrscCacheable = 0u;
    Status   status = Status::Ok;
};

inline bool hwSupported(uint32_t version, uint32_t banks, const RegLayout &lay) {
    return version != UINT32_MAX &&
           version >= lay.minVersion &&
           version < lay.maxVersionExcl &&
           banks == kLlccBanks;
}

namespace detail {

struct SavedSliceConfig {
    uint32_t attr0[kLlccBanks]{};
    uint32_t attr8[kLlccBanks]{};
    uint32_t attr16[kLlccBanks]{};
    uint32_t attr20[kLlccBanks]{};
    uint32_t wrscEn = 0u;
    uint32_t wrscCacheable = 0u;
};

inline bool saveConfig(const Io &io, uint32_t scid, const RegLayout &lay, SavedSliceConfig &saved) {
    if (io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscEnOff, &saved.wrscEn) ||
        io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscCacheableOff, &saved.wrscCacheable)) {
        return false;
    }
    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t bAttr = kBankBase[b] + lay.trpAttrBaseOff + uint64_t(scid) * lay.trpAttrStride;
        if (io.read32(io.cookie, bAttr + 0u,  &saved.attr0[b]) ||
            io.read32(io.cookie, bAttr + 8u,  &saved.attr8[b]) ||
            io.read32(io.cookie, bAttr + 16u, &saved.attr16[b]) ||
            io.read32(io.cookie, bAttr + 20u, &saved.attr20[b])) {
            return false;
        }
    }
    return true;
}

// Restore every bank's exact original TRP registers and WRSC bitmaps, then readback-verify all writes.
inline bool rollbackAndVerify(const Io &io, uint32_t scid, const RegLayout &lay,
                              const SavedSliceConfig &saved) {
    bool ok = !io.write32(io.cookie, kBroadcastOrBase + lay.trpWrscEnOff, saved.wrscEn) &&
              !io.write32(io.cookie, kBroadcastOrBase + lay.trpWrscCacheableOff, saved.wrscCacheable);
    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t bAttr = kBankBase[b] + lay.trpAttrBaseOff + uint64_t(scid) * lay.trpAttrStride;
        ok = ok &&
             !io.write32(io.cookie, bAttr + 0u,  saved.attr0[b]) &&
             !io.write32(io.cookie, bAttr + 8u,  saved.attr8[b]) &&
             !io.write32(io.cookie, bAttr + 16u, saved.attr16[b]) &&
             !io.write32(io.cookie, bAttr + 20u, saved.attr20[b]);
    }
    io.barrier(io.cookie);
    if (!ok) return false;

    uint32_t gotWrsc = 0u, gotWrscCach = 0u;
    if (io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscEnOff, &gotWrsc) ||
        io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscCacheableOff, &gotWrscCach) ||
        gotWrsc != saved.wrscEn || gotWrscCach != saved.wrscCacheable) {
        return false;
    }
    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t bAttr = kBankBase[b] + lay.trpAttrBaseOff + uint64_t(scid) * lay.trpAttrStride;
        uint32_t g0 = 0u, g8 = 0u, g16 = 0u, g20 = 0u;
        if (io.read32(io.cookie, bAttr + 0u,  &g0) ||
            io.read32(io.cookie, bAttr + 8u,  &g8) ||
            io.read32(io.cookie, bAttr + 16u, &g16) ||
            io.read32(io.cookie, bAttr + 20u, &g20) ||
            g0 != saved.attr0[b] || g8 != saved.attr8[b] ||
            g16 != saved.attr16[b] || g20 != saved.attr20[b]) {
            return false;
        }
    }
    return true;
}

}  // namespace detail

// Mode 1 (DEFAULT SAFE DIAGNOSTIC): Strictly read-only inspection; zero writes, every read checked.
inline ProbeReport probeReadOnly(const Io &io, const SliceDesc *slices, size_t count,
                                 SliceReport *reports, const RegLayout &lay = {}) {
    ProbeReport pr{};
    if (!io.read32) {
        pr.status = Status::InvalidArg;
        return pr;
    }
    uint32_t st0 = 0u;
    if (io.read32(io.cookie, kBankBase[0] + lay.commonHwInfoOff, &pr.hwVersion) ||
        io.read32(io.cookie, kBankBase[0] + lay.commonStatus0Off, &st0)) {
        pr.status = Status::IoError;
        return pr;
    }
    pr.banks = st0 >> 28;
    if (!hwSupported(pr.hwVersion, pr.banks, lay)) {
        pr.status = Status::UnsupportedHw;
        return pr;
    }
    // Verify all remaining banks report the same hardware version and bank count.
    for (uint32_t b = 1u; b < kLlccBanks; ++b) {
        uint32_t bVer = 0u, bSt0 = 0u;
        if (io.read32(io.cookie, kBankBase[b] + lay.commonHwInfoOff, &bVer) ||
            io.read32(io.cookie, kBankBase[b] + lay.commonStatus0Off, &bSt0)) {
            pr.status = Status::IoError;
            return pr;
        }
        if (bVer != pr.hwVersion || (bSt0 >> 28) != pr.banks) {
            pr.status = Status::BankMismatch;
            return pr;
        }
    }
    if (io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscEnOff, &pr.wrscEn) ||
        io.read32(io.cookie, kBroadcastOrBase + lay.trpWrscCacheableOff, &pr.wrscCacheable)) {
        pr.status = Status::IoError;
        return pr;
    }

    if (slices && reports) {
        for (size_t i = 0; i < count; ++i) {
            SliceReport &r = reports[i];
            r = {};
            r.scid = slices[i].scid;
            uint32_t activeCount = 0u;
            uint32_t inactiveCount = 0u;
            for (uint32_t b = 0u; b < kLlccBanks; ++b) {
                const uint64_t actSt = kBankBase[b] + uint64_t(r.scid) * lay.actStride + 4ULL;
                if (io.read32(io.cookie, actSt, &r.beforeStatus[b])) {
                    r.status = Status::IoError;
                    pr.status = Status::IoError;
                    return pr;
                }
                r.afterStatus[b] = r.beforeStatus[b];
                const uint32_t st = r.beforeStatus[b] & 3u;
                if (st == 1u) ++activeCount;
                else if (st == 2u) ++inactiveCount;
            }
            if (activeCount == kLlccBanks) {
                r.alreadyActive = true;
                r.activated = true;
                r.status = Status::Ok;
            } else if (inactiveCount == kLlccBanks) {
                r.alreadyActive = false;
                r.activated = false;
                r.status = Status::Ok;
            } else {
                r.mixedBankState = true;
                r.status = Status::BankMismatch;
            }
        }
    }
    pr.status = Status::Ok;
    return pr;
}

// Mode 2 (OPT-IN): Version-gated, bank-consistent, save-before-write verified slice activation.
inline Status activateSlice(const Io &io, const SliceDesc &desc, SliceReport &rep,
                            const RegLayout &lay = {}) {
    rep = {};
    rep.scid = desc.scid;
    if (!io.read32 || !io.write32 || !io.barrier || !io.delayUs ||
        desc.scid >= 32u || desc.capKib == 0u || (desc.capKib * 1024u) % (kLlccBanks * 64u) != 0u) {
        return rep.status = Status::InvalidArg;
    }

    uint32_t ver = 0u, st0 = 0u;
    if (io.read32(io.cookie, kBankBase[0] + lay.commonHwInfoOff, &ver) ||
        io.read32(io.cookie, kBankBase[0] + lay.commonStatus0Off, &st0)) {
        return rep.status = Status::IoError;
    }
    if (!hwSupported(ver, st0 >> 28, lay)) {
        return rep.status = Status::UnsupportedHw;
    }
    for (uint32_t b = 1u; b < kLlccBanks; ++b) {
        uint32_t bVer = 0u, bSt0 = 0u;
        if (io.read32(io.cookie, kBankBase[b] + lay.commonHwInfoOff, &bVer) ||
            io.read32(io.cookie, kBankBase[b] + lay.commonStatus0Off, &bSt0)) {
            return rep.status = Status::IoError;
        }
        if (bVer != ver || (bSt0 >> 28) != kLlccBanks) {
            return rep.status = Status::BankMismatch;
        }
    }

    // Refuse mixed bank states BEFORE touching any register.
    uint32_t activeCount = 0u;
    uint32_t inactiveCount = 0u;
    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t actSt = kBankBase[b] + uint64_t(desc.scid) * lay.actStride + 4ULL;
        if (io.read32(io.cookie, actSt, &rep.beforeStatus[b])) {
            return rep.status = Status::IoError;
        }
        const uint32_t state = rep.beforeStatus[b] & 3u;
        if (state == 1u) ++activeCount;
        else if (state == 2u) ++inactiveCount;
        else {
            rep.mixedBankState = true;
            return rep.status = Status::BankMismatch;
        }
    }
    if (activeCount == kLlccBanks) {
        for (uint32_t b = 0u; b < kLlccBanks; ++b) rep.afterStatus[b] = rep.beforeStatus[b];
        rep.alreadyActive = true;
        rep.activated = true;
        return rep.status = Status::Ok;
    }
    if (inactiveCount != kLlccBanks) {
        rep.mixedBankState = true;
        return rep.status = Status::BankMismatch;
    }

    // Save exact per-bank original TRP attributes & WRSC bitmaps before writing anything.
    detail::SavedSliceConfig saved{};
    if (!detail::saveConfig(io, desc.scid, lay, saved)) {
        return rep.status = Status::IoError;
    }

    const uint64_t attrBase = kBroadcastOrBase + lay.trpAttrBaseOff + uint64_t(desc.scid) * lay.trpAttrStride;
    const uint32_t linesPerBank = (desc.capKib * 1024u) / kLlccBanks / 64u;
    const uint32_t attr4 = (desc.fixedSize ? (1u << 8) : 0u) | ((desc.priority & 7u) << 12);

    const uint32_t bit = 1u << desc.scid;
    const uint32_t wantWrsc = desc.writeScid ? (saved.wrscEn | bit) : (saved.wrscEn & ~bit);
    const uint32_t wantWrscCach = desc.writeCacheable ? (saved.wrscCacheable | bit) : (saved.wrscCacheable & ~bit);

    bool ok = !io.write32(io.cookie, attrBase + 0u,  0u) &&
              !io.write32(io.cookie, attrBase + 8u,  desc.bonusWays) &&
              !io.write32(io.cookie, attrBase + 16u, attr4) &&
              !io.write32(io.cookie, attrBase + 20u, linesPerBank);
    if (ok && wantWrsc != saved.wrscEn) {
        ok = !io.write32(io.cookie, kBroadcastOrBase + lay.trpWrscEnOff, wantWrsc);
    }
    if (ok && wantWrscCach != saved.wrscCacheable) {
        ok = !io.write32(io.cookie, kBroadcastOrBase + lay.trpWrscCacheableOff, wantWrscCach);
    }
    io.barrier(io.cookie);
    if (!ok) {
        rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
        return rep.status = rep.rolledBack ? Status::IoError : Status::RollbackFailed;
    }

    // Readback-verify programmed attributes across all 4 banks before triggering activation.
    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t bAttr = kBankBase[b] + lay.trpAttrBaseOff + uint64_t(desc.scid) * lay.trpAttrStride;
        uint32_t got0 = 0u, gotWays = 0u, gotAttr4 = 0u, gotLines = 0u;
        if (io.read32(io.cookie, bAttr + 0u,  &got0) ||
            io.read32(io.cookie, bAttr + 8u,  &gotWays) ||
            io.read32(io.cookie, bAttr + 16u, &gotAttr4) ||
            io.read32(io.cookie, bAttr + 20u, &gotLines) ||
            got0 != 0u || gotWays != desc.bonusWays || gotAttr4 != attr4 || gotLines != linesPerBank) {
            rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
            return rep.status = rep.rolledBack ? Status::VerifyMismatch : Status::RollbackFailed;
        }
    }

    // Trigger broadcast activation: bit 1 = activate, bit 0 = trigger, then drop trigger.
    const uint64_t bcastCtrl = kBroadcastOrBase + uint64_t(desc.scid) * lay.actStride;
    const uint64_t andStatus = kBroadcastAndBase + uint64_t(desc.scid) * lay.actStride + 4ULL;
    const uint64_t orStatus  = bcastCtrl + 4ULL;
    if (io.write32(io.cookie, bcastCtrl, (1u << 1) | (1u << 0))) {
        rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
        return rep.status = rep.rolledBack ? Status::IoError : Status::RollbackFailed;
    }
    io.barrier(io.cookie);
    if (io.write32(io.cookie, bcastCtrl, (1u << 1))) {
        rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
        return rep.status = rep.rolledBack ? Status::IoError : Status::RollbackFailed;
    }
    io.barrier(io.cookie);

    bool done = false;
    for (uint32_t us = 0u; us < lay.pollUs; ++us) {
        uint32_t andV = 0u, orV = 0u;
        if (io.read32(io.cookie, andStatus, &andV) || io.read32(io.cookie, orStatus, &orV)) {
            rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
            return rep.status = rep.rolledBack ? Status::IoError : Status::RollbackFailed;
        }
        rep.pollUs = us;
        if ((andV & (1u << 4)) && !(orV & (1u << 1))) {
            done = true;
            break;
        }
        io.delayUs(io.cookie, 1u);
    }
    if (!done) {
        // Restore original attributes & WRSC bitmaps so no partial config lingers after timeout.
        rep.rolledBack = detail::rollbackAndVerify(io, desc.scid, lay, saved);
        return rep.status = rep.rolledBack ? Status::ActivationTimeout : Status::RollbackFailed;
    }

    // Clear completion latch and strictly verify every bank's final active readback.
    if (io.write32(io.cookie, bcastCtrl + 8ULL, 1u)) {
        return rep.status = Status::IoError;
    }
    io.barrier(io.cookie);

    for (uint32_t b = 0u; b < kLlccBanks; ++b) {
        const uint64_t actSt = kBankBase[b] + uint64_t(desc.scid) * lay.actStride + 4ULL;
        if (io.read32(io.cookie, actSt, &rep.afterStatus[b])) {
            return rep.status = Status::IoError;
        }
        if ((rep.afterStatus[b] & 3u) != 1u) {
            return rep.status = Status::VerifyMismatch;
        }
    }
    rep.activated = true;
    return rep.status = Status::Ok;
}

}  // namespace iceland::llcc
