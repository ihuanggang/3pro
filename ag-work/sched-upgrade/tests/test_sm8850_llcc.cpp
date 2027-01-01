// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <unordered_map>
#include "../IcelandSm8850Llcc.h"

using namespace iceland::llcc;

struct FakeLlcc {
    std::unordered_map<uint64_t, uint32_t> regs;
    uint32_t writes = 0u;
    bool injectVerifyFail = false;
    bool injectTimeout = false;
    bool injectWrscReadFail = false;
    bool injectFinalBank3ReadFail = false;
    bool injectRollbackWriteFail = false;
    uint64_t finalBank3Phys = 0ULL;
    uint32_t bank3ReadCount = 0u;
    RegLayout lay{};

    FakeLlcc() {
        for (uint32_t b = 0; b < kLlccBanks; ++b) {
            regs[kBankBase[b] + lay.commonHwInfoOff] = 0x06010000u; // Canoe LLCC v6.1 @ 0x64000
            regs[kBankBase[b] + lay.commonStatus0Off] = (4u << 28); // 4 banks @ 0x6400c
            for (uint32_t s = 0; s < 32; ++s) {
                regs[kBankBase[b] + uint64_t(s) * lay.actStride + 4ULL] = 2u; // deactivated
            }
        }
        // Suppose SCID 1 (CPUSS) was already activated by bootloader across all 4 banks.
        for (uint32_t b = 0; b < kLlccBanks; ++b) {
            regs[kBankBase[b] + uint64_t(kScidCpuss) * lay.actStride + 4ULL] = 1u;
        }
    }

    static int rd(void *c, uint64_t phys, uint32_t *out) {
        auto *f = static_cast<FakeLlcc *>(c);
        if (f->injectWrscReadFail && phys == kBroadcastOrBase + f->lay.trpWrscEnOff) {
            return -1;
        }
        if (f->injectFinalBank3ReadFail && phys == f->finalBank3Phys) {
            ++f->bank3ReadCount;
            if (f->bank3ReadCount >= 2u) return -1; // fail final post-activation readback on bank 3
        }
        if (phys >= kBroadcastAndBase && phys < kBroadcastAndBase + kLlccBankSize) {
            const uint64_t off = phys - kBroadcastAndBase;
            uint32_t acc = 0xffffffffu;
            for (uint32_t b = 0; b < kLlccBanks; ++b) acc &= f->regs[kBankBase[b] + off];
            *out = acc;
            return 0;
        }
        if (phys >= kBroadcastOrBase && phys < kBroadcastOrBase + kLlccBankSize) {
            const uint64_t off = phys - kBroadcastOrBase;
            if (off == f->lay.trpWrscEnOff || off == f->lay.trpWrscCacheableOff) {
                *out = f->regs[phys];
                return 0;
            }
            uint32_t acc = 0u;
            for (uint32_t b = 0; b < kLlccBanks; ++b) acc |= f->regs[kBankBase[b] + off];
            *out = acc;
            return 0;
        }
        *out = f->regs[phys];
        return 0;
    }

    static int wr(void *c, uint64_t phys, uint32_t val) {
        auto *f = static_cast<FakeLlcc *>(c);
        if (f->injectRollbackWriteFail && f->writes >= 6u) {
            return -1;
        }
        ++f->writes;
        f->regs[phys] = val;
        if (phys >= kBroadcastOrBase && phys < kBroadcastOrBase + kLlccBankSize) {
            const uint64_t off = phys - kBroadcastOrBase;
            for (uint32_t b = 0; b < kLlccBanks; ++b) {
                if (f->injectVerifyFail && b == 3u && off >= f->lay.trpAttrBaseOff && off < f->lay.trpWrscEnOff) {
                    continue;
                }
                f->regs[kBankBase[b] + off] = val;
            }
            if (off < 32ULL * f->lay.actStride && (off % f->lay.actStride) == 0ULL && val == 3u) {
                for (uint32_t b = 0; b < kLlccBanks; ++b) {
                    if (!f->injectTimeout) {
                        f->regs[kBankBase[b] + off + 4ULL] = (1u << 4) | 1u; // complete + active
                    }
                }
            }
        }
        return 0;
    }

    static void barrier(void *) {}
    static void delayUs(void *, unsigned) {}

    Io io() { return {this, rd, wr, barrier, delayUs}; }
};

int main() {
    // 0. Verify Canoe v6 register layout defaults (0x64000 / 0x6400c) and stock GPU flags (0 / 1).
    RegLayout defLay{};
    assert(defLay.commonHwInfoOff == 0x64000u && defLay.commonStatus0Off == 0x6400cu);
    assert(kProvisionalHlosSlices[1].scid == kScidGpu &&
           !kProvisionalHlosSlices[1].writeScid &&
           kProvisionalHlosSlices[1].writeCacheable);

    // 1. Mode 1 ProbeOnly: strictly zero writes, detects CPUSS active and GPU inactive.
    FakeLlcc hw{};
    SliceReport reps[5]{};
    ProbeReport pr = probeReadOnly(hw.io(), kProvisionalHlosSlices, 5, reps);
    assert(pr.status == Status::Ok);
    assert(pr.hwVersion == 0x06010000u && pr.banks == 4u);
    assert(hw.writes == 0u);
    assert(reps[0].alreadyActive && reps[0].scid == kScidCpuss);
    assert(!reps[1].alreadyActive && reps[1].scid == kScidGpu);

    // 1b. Codex fault injection: WRSC bitmap read failure in probeReadOnly must NOT report Ok.
    FakeLlcc wrscFailHw{};
    wrscFailHw.injectWrscReadFail = true;
    ProbeReport prFail = probeReadOnly(wrscFailHw.io(), kProvisionalHlosSlices, 5, reps);
    assert(prFail.status == Status::IoError && wrscFailHw.writes == 0u);

    // 2. Mode 2 ActivateVerified: already-active CPUSS performs zero writes.
    SliceReport r0{};
    assert(activateSlice(hw.io(), kProvisionalHlosSlices[0], r0) == Status::Ok);
    assert(r0.alreadyActive && hw.writes == 0u);

    // Activate GPU slice (SCID 9): sets WRSC_CACHEABLE=1 and leaves WRSC_EN=0 per stock Canoe table.
    SliceReport r1{};
    assert(activateSlice(hw.io(), kProvisionalHlosSlices[1], r1) == Status::Ok);
    assert(r1.activated && !r1.alreadyActive);
    assert((hw.regs[kBroadcastOrBase + hw.lay.trpWrscEnOff] & (1u << kScidGpu)) == 0u);
    assert((hw.regs[kBroadcastOrBase + hw.lay.trpWrscCacheableOff] & (1u << kScidGpu)) != 0u);
    for (uint32_t b = 0; b < kLlccBanks; ++b) assert((r1.afterStatus[b] & 3u) == 1u);

    // 3. Codex fault injection: rollback preserves exact pre-existing register value (0x1234), never zeroes!
    FakeLlcc badHw{};
    const uint64_t b0Attr8 = kBankBase[0] + badHw.lay.trpAttrBaseOff + uint64_t(kScidGpu) * badHw.lay.trpAttrStride + 8u;
    const uint64_t b2Attr16 = kBankBase[2] + badHw.lay.trpAttrBaseOff + uint64_t(kScidGpu) * badHw.lay.trpAttrStride + 16u;
    badHw.regs[b0Attr8] = 0x1234u;
    badHw.regs[b2Attr16] = 0x5678u;
    badHw.injectVerifyFail = true;
    SliceReport rBad{};
    assert(activateSlice(badHw.io(), kProvisionalHlosSlices[1], rBad) == Status::VerifyMismatch);
    assert(rBad.rolledBack && !rBad.activated);
    assert(badHw.regs[b0Attr8] == 0x1234u);
    assert(badHw.regs[b2Attr16] == 0x5678u);
    assert((badHw.regs[kBroadcastOrBase + badHw.lay.trpWrscCacheableOff] & (1u << kScidGpu)) == 0u);

    // 3b. Codex fault injection: unverified rollback returns Status::RollbackFailed so caller halts.
    FakeLlcc badRbHw{};
    badRbHw.injectVerifyFail = true;
    badRbHw.injectRollbackWriteFail = true;
    SliceReport rBadRb{};
    assert(activateSlice(badRbHw.io(), kProvisionalHlosSlices[1], rBadRb) == Status::RollbackFailed);
    assert(!rBadRb.rolledBack && !rBadRb.activated);

    // 4. Codex fault injection: activation timeout rolls back programmed attributes (no residual config).
    FakeLlcc slowHw{};
    const uint64_t ghtwAttr8 = kBankBase[1] + slowHw.lay.trpAttrBaseOff + uint64_t(kScidGpuHtw) * slowHw.lay.trpAttrStride + 8u;
    slowHw.regs[ghtwAttr8] = 0xabcd1234u;
    slowHw.injectTimeout = true;
    SliceReport rTo{};
    assert(activateSlice(slowHw.io(), kProvisionalHlosSlices[2], rTo) == Status::ActivationTimeout);
    assert(rTo.rolledBack && !rTo.activated && slowHw.regs[ghtwAttr8] == 0xabcd1234u);

    // 5. Codex fault injection: mixed bank states rejected BEFORE any broadcast write.
    FakeLlcc mixedHw{};
    mixedHw.regs[kBankBase[0] + uint64_t(kScidGpu) * mixedHw.lay.actStride + 4ULL] = 1u; // active
    mixedHw.regs[kBankBase[1] + uint64_t(kScidGpu) * mixedHw.lay.actStride + 4ULL] = 2u; // inactive
    SliceReport rMix{};
    assert(activateSlice(mixedHw.io(), kProvisionalHlosSlices[1], rMix) == Status::BankMismatch);
    assert(rMix.mixedBankState && mixedHw.writes == 0u);

    // 6. Codex fault injection: final 4th-bank afterStatus readback failure must NOT report activated.
    FakeLlcc finalReadFailHw{};
    finalReadFailHw.injectFinalBank3ReadFail = true;
    finalReadFailHw.finalBank3Phys = kBankBase[3] + uint64_t(kScidGpu) * finalReadFailHw.lay.actStride + 4ULL;
    SliceReport rFin{};
    assert(activateSlice(finalReadFailHw.io(), kProvisionalHlosSlices[1], rFin) == Status::IoError);
    assert(!rFin.activated);

    // 7. Unsupported hardware version rejected before any write.
    FakeLlcc oldHw{};
    oldHw.regs[kBankBase[0] + oldHw.lay.commonHwInfoOff] = 0x04010000u;
    SliceReport rOld{};
    assert(activateSlice(oldHw.io(), kProvisionalHlosSlices[1], rOld) == Status::UnsupportedHw);
    assert(oldHw.writes == 0u);

    // 8. GBIF SCACHE routing values match Adreno A8XX encoding.
    assert(gbifScacheCntl0(kScidGpu) == ((9u << 10) | (1u << 8)));
    assert(gbifScacheCntl1(kScidGpu) == (9u * 0x02108421u));

    printf("PASS SM8850P Canoe LLCC v6 (0x64000/0x6400c, GPU 0/1, mixed-bank reject, save-restore rollback)\n");
    return 0;
}
