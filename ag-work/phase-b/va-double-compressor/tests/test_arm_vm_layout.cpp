// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for Phase B1: 39-bit bottom-VA kernel relocation & doubled compressor limit.
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../iceland_arm_vm_layout.h"

static constexpr uint64_t KiB(uint64_t n) { return n << 10; }
static constexpr uint64_t MiB(uint64_t n) { return n << 20; }
static constexpr uint64_t GiB(uint64_t n) { return n << 30; }

static void testLinkAddressInvariants() {
    // 1. Collection header sits 16 KiB below ARM64_LINK_ADDR and must align to an L2 2 MiB block.
    assert((ICELAND_ARM64_LINK_ADDR - KiB(16)) % ICELAND_ARM_TT_L2_SIZE == 0u);
    assert((ICELAND_ARM64_PLKSEG_ADDR - KiB(16)) % ICELAND_ARM_TT_L2_SIZE == 0u);
    // 2. Strictly above VM_MIN_KERNEL_ADDRESS (so packed pointers never alias NULL) and inside first L1 entry.
    assert(ICELAND_ARM64_PLKSEG_ADDR - KiB(16) > ICELAND_VM_MIN_KERNEL_ADDRESS);
    assert(ICELAND_ARM64_LINK_ADDR < ICELAND_VM_MIN_KERNEL_ADDRESS + ICELAND_ARM_TT_L1_SIZE);
    // 3. 48 MiB prelink kext reservation between PLKSEG and XNU link base.
    assert(ICELAND_ARM64_LINK_ADDR - ICELAND_ARM64_PLKSEG_ADDR == MiB(48));
}

static void testBootEndAndOutsideAperture() {
    // Upstream e670c272 exact reference vectors
    assert(iceland_arm_vm_boot_end(0u, MiB(256), 0u) == MiB(16));
    assert(iceland_arm_vm_boot_end(0u, MiB(256) + 1u, 0u) == MiB(24));
    assert(iceland_arm_vm_boot_end(MiB(2), GiB(14), MiB(33)) == MiB(600));

    // Outside aperture: empty stays at LOW_GLOBAL_BASE_ADDRESS
    assert(iceland_arm_vm_outside_start(ICELAND_LOW_GLOBAL_BASE_ADDRESS, 0u, ICELAND_ARM_TT_L1_SIZE) ==
           ICELAND_LOW_GLOBAL_BASE_ADDRESS);

    // Every outside span length aligns down to whole 1 GiB L1 entries with zero sharing
    for (uint64_t len = ICELAND_ARM_TT_L2_SIZE; len <= ICELAND_OUTSIDE_MAX; len += ICELAND_ARM_TT_L2_SIZE * 37u) {
        const uint64_t start = iceland_arm_vm_outside_start(ICELAND_LOW_GLOBAL_BASE_ADDRESS, len, ICELAND_ARM_TT_L1_SIZE);
        assert(start % ICELAND_ARM_TT_L1_SIZE == 0u);
        assert(start + len <= ICELAND_LOW_GLOBAL_BASE_ADDRESS);
        assert(ICELAND_LOW_GLOBAL_BASE_ADDRESS - (start + len) < ICELAND_ARM_TT_L1_SIZE);
    }
}

static void testOpd2513MemorySpanMatrix() {
    // OPD2513 native display framebuffer: 3392 x 2400 x 4 B = 32,563,200 B (rounded to 4 KiB)
    const uint64_t fb = ((3392ULL * 2400ULL * 4ULL) + 4095ULL) & ~4095ULL;
    const uint64_t kcMax = GiB(1);

    // Supported tablet RAM tiers: 8 GB, 12 GB (OPD2513), 16 GB, 24 GB
    const uint64_t spans[] = {GiB(6), GiB(10), GiB(12), GiB(14), GiB(22)};
    for (uint64_t span : spans) {
        uint64_t headroom = 0;
        assert(iceland_arm_vm_layout_fits(
            ICELAND_ARM64_LINK_ADDR, kcMax, span, fb, ICELAND_OUTSIDE_MAX, &headroom));
        assert(headroom >= GiB(30));  // ample margin even at 24 GB RAM
    }

    // OPD2513 12 GB exact headroom check: >= 45 GiB below outside aperture
    uint64_t opdHeadroom = 0;
    assert(iceland_arm_vm_layout_fits(
        ICELAND_ARM64_LINK_ADDR, kcMax, GiB(10), fb, ICELAND_OUTSIDE_MAX, &opdHeadroom));
    assert(opdHeadroom >= GiB(45));

    // Impossible 60 GiB managed span must be rejected before colliding with outside_va
    uint64_t failHeadroom = 123u;
    assert(!iceland_arm_vm_layout_fits(
        ICELAND_ARM64_LINK_ADDR, kcMax, GiB(60), fb, ICELAND_OUTSIDE_MAX, &failHeadroom));
    assert(failHeadroom == 0u);
}

static void testDoubledCompressorCapacity() {
    // Real XNU 12377 non-compressor kernel_map claims (from e670c272 boot logs)
    const uint64_t nonCompressorClaims =
        GiB(12) +        // zones (XNU_VM_GUEST)
        0x5936000ULL +   // zone_meta
        0x60000000ULL +  // gIOKitPageableFixed
        GiB(1) +         // kmem_io
        0x8000000ULL +   // mb
        0x4000000ULL +   // ipc_kernel_map
        0x800000ULL +    // ipc_kernel_copy_map
        0x4182000ULL +   // bsd_pageable
        0x7b8000ULL;     // bufferhdr

    const uint64_t fullHeap = ICELAND_VREGION1_START -
                              (ICELAND_LOW_GLOBAL_BASE_ADDRESS + ICELAND_ARM_TT_L2_SIZE + MiB(2));
    assert(fullHeap > GiB(47));

    // 1. BEFORE (legacy mid-window link at 0xfffffff007004000): 12 GB OPD2513 lost ~12 GiB (10 GiB span + 1 GiB slide + 1 GiB KC)
    //    and 16 GB lost ~15 GiB out of the 48 GiB heap.
    const uint64_t legacyAvail12G = (fullHeap - GiB(12)) - nonCompressorClaims;
    const uint64_t legacyAvail16G = (fullHeap - GiB(15)) - nonCompressorClaims;
    const uint32_t wanted64G = static_cast<uint32_t>(GiB(64) / KiB(68));

    const uint32_t legacySegs12G = iceland_vm_compressor_kva_cap_segments(
        legacyAvail12G, wanted64G, KiB(68), 8u, KiB(64), KiB(4));
    const uint32_t legacySegs16G = iceland_vm_compressor_kva_cap_segments(
        legacyAvail16G, wanted64G, KiB(68), 8u, KiB(64), KiB(4));
    assert(legacySegs16G < 145000u);
    assert(legacySegs12G < 170000u);

    // 2. AFTER (bottom-VA link at 0xffffffe007004000): full 48 GiB heap preserved regardless of RAM size!
    const uint64_t bottomAvail = fullHeap - nonCompressorClaims;
    const uint32_t bottomSegs = iceland_vm_compressor_kva_cap_segments(
        bottomAvail, wanted64G, KiB(68), 8u, KiB(64), KiB(4));
    assert(bottomSegs >= 255000u);
    assert(bottomSegs <= ICELAND_C_SLOT_S_CSEG_LIMIT);
    // Compressed capacity jump: >= 1.5x on 12 GB and >= 1.8x on 16 GB!
    assert(bottomSegs > legacySegs12G + 85000u);
    assert(bottomSegs > legacySegs16G + 115000u);

    // 3. Non-guest (24 GiB zone map) still yields healthy non-zero segments with zero underflow
    const uint64_t nonGuestClaims = nonCompressorClaims + GiB(12);
    const uint32_t nonGuestSegs = iceland_vm_compressor_kva_cap_segments(
        fullHeap - nonGuestClaims, wanted64G, KiB(68), 8u, KiB(64), KiB(4));
    assert(nonGuestSegs >= 160000u);

    // 4. Underflow & zero-arg guards
    assert(iceland_vm_compressor_kva_cap_segments(KiB(32), wanted64G, KiB(68), 8u, KiB(64), KiB(4)) == 0u);
    assert(iceland_vm_compressor_kva_cap_segments(bottomAvail, 0u, KiB(68), 8u, KiB(64), KiB(4)) == 0u);
    assert(iceland_vm_compressor_kva_cap_segments(bottomAvail, wanted64G, 0u, 8u, KiB(64), KiB(4)) == 0u);

    printf("PASS test_arm_vm_layout (legacy12G=%u segs -> bottomVA=%u segs = %.2f GiB compressed)\n",
           legacySegs12G, bottomSegs, static_cast<double>(bottomSegs) * 64.0 / 1048576.0);
}

int main() {
    testLinkAddressInvariants();
    testBootEndAndOutsideAperture();
    testOpd2513MemorySpanMatrix();
    testDoubledCompressorCapacity();
    return 0;
}
