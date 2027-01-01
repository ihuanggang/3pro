// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan verification for OPD2513 Dual-Slot Boot Failback Guard.
#include "../IcelandBootGuard.h"
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {

struct FakeStore {
    iceland_bg_u8 slots[ICELAND_BG_SLOTS][ICELAND_BG_RECORD_BYTES]{};
    bool failWrite = false;
    bool tearWrite = false;
    unsigned writeCount = 0;
};

int fakeRead(void *vctx, unsigned slot, iceland_bg_u8 out[ICELAND_BG_RECORD_BYTES]) {
    auto *s = static_cast<FakeStore *>(vctx);
    if (slot >= ICELAND_BG_SLOTS) return -1;
    std::memcpy(out, s->slots[slot], ICELAND_BG_RECORD_BYTES);
    return 0;
}

int fakeWrite(void *vctx, unsigned slot, const iceland_bg_u8 in[ICELAND_BG_RECORD_BYTES]) {
    auto *s = static_cast<FakeStore *>(vctx);
    if (slot >= ICELAND_BG_SLOTS) return -1;
    if (s->failWrite) return -1;
    if (s->tearWrite) {
        // Simulate power loss halfway through writing the target slot.
        std::memcpy(s->slots[slot], in, 18);
        std::memset(s->slots[slot] + 18, 0xFF, ICELAND_BG_RECORD_BYTES - 18);
        return -1;
    }
    std::memcpy(s->slots[slot], in, ICELAND_BG_RECORD_BYTES);
    s->writeCount++;
    return 0;
}

void testEmptyAndDeduplication() {
    FakeStore fs;
    iceland_bg_io io{fakeRead, fakeWrite, &fs};
    iceland_bg_state st{};
    iceland_bg_load(&io, &st);
    assert(st.slot == -1);
    assert(st.sequence == 0u);
    assert(iceland_bg_decide(&st.g) == ICELAND_BOOT_MACOS_NATIVE);

    assert(iceland_bg_confirm_macos(&io, ICELAND_BG_GPU_NATIVE) == 0);
    assert(fs.writeCount == 1u);
    // Identical write must be a no-op (wear reduction).
    assert(iceland_bg_confirm_macos(&io, ICELAND_BG_GPU_NATIVE) == 0);
    assert(fs.writeCount == 1u);
}

void testTurnipTwoStrikeFallbackToNativeThenRecovery() {
    FakeStore fs;
    iceland_bg_io io{fakeRead, fakeWrite, &fs};
    assert(iceland_bg_arm_gpu(&io, ICELAND_BG_GPU_TURNIP) == 0);

    // Boot 1 on TurnipMetal -> crashes before confirm.
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_MACOS_TURNIP);
    // Boot 2 on TurnipMetal -> crashes before confirm.
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_MACOS_TURNIP);
    // Boot 3 -> Turnip tripped! Automatically falls back to NativeAdrenoMetal!
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_MACOS_NATIVE_FALLBACK);

    // If NativeAdrenoMetal boots cleanly and confirms, counters reset, while TURNIP_TRIPPED stays set
    // until user explicitly re-arms Turnip (prevents endless boot-loop back into broken Turnip).
    assert(iceland_bg_confirm_macos(&io, ICELAND_BG_GPU_NATIVE) == 0);
    iceland_bg_state st{};
    iceland_bg_load(&io, &st);
    assert(st.g.macos_native == 0u);
    assert(st.g.macos_turnip == 0u);
    assert((st.g.flags & ICELAND_BG_FLAG_TURNIP_TRIPPED) != 0u);
    assert(iceland_bg_decide(&st.g) == ICELAND_BOOT_MACOS_NATIVE_FALLBACK);

    // Re-arming Turnip clears the trip flag.
    assert(iceland_bg_arm_gpu(&io, ICELAND_BG_GPU_TURNIP) == 0);
    iceland_bg_load(&io, &st);
    assert(iceland_bg_decide(&st.g) == ICELAND_BOOT_MACOS_TURNIP);

    // Now suppose NativeAdrenoMetal ALSO fails twice -> automatic fallback to Recovery -> then Android.
    assert(iceland_bg_arm_gpu(&io, ICELAND_BG_GPU_NATIVE) == 0);
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_MACOS_NATIVE);
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_MACOS_NATIVE);
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_FALLBACK_RECOVERY);
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_FALLBACK_RECOVERY);
    assert(iceland_bg_begin_boot(&io) == ICELAND_BOOT_FALLBACK_ANDROID);
}

void testPowerLossTornWriteAndSequenceWrap() {
    FakeStore fs;
    iceland_bg_io io{fakeRead, fakeWrite, &fs};

    // Write valid record at sequence 0xFFFFFFFE into slot 0.
    iceland_boot_guard g{};
    iceland_bg_zero(&g);
    g.requested_gpu = ICELAND_BG_GPU_TURNIP;
    g.macos_turnip = 1u;
    iceland_bg_encode(&g, 0xFFFFFFFEu, fs.slots[0]);

    // Write valid record at sequence 0xFFFFFFFF into slot 1.
    g.macos_turnip = 2u;
    iceland_bg_encode(&g, 0xFFFFFFFFu, fs.slots[1]);

    iceland_bg_state st{};
    iceland_bg_load(&io, &st);
    assert(st.slot == 1 && st.sequence == 0xFFFFFFFFu && st.g.macos_turnip == 2u);

    // Tear write to slot 0 (wrap to sequence 0) -> slot 1 must remain intact and chosen!
    fs.tearWrite = true;
    assert(iceland_bg_confirm_macos(&io, ICELAND_BG_GPU_TURNIP) != 0);
    fs.tearWrite = false;

    iceland_bg_load(&io, &st);
    assert(st.slot == 1 && st.sequence == 0xFFFFFFFFu && st.g.macos_turnip == 2u);

    // Clean write wraps sequence 0xFFFFFFFF -> 0x00000000 in slot 0 and wins via signed delta!
    assert(iceland_bg_confirm_macos(&io, ICELAND_BG_GPU_TURNIP) == 0);
    iceland_bg_load(&io, &st);
    assert(st.slot == 0 && st.sequence == 0u && st.g.macos_turnip == 0u);
    assert(st.g.last_confirmed_gpu == ICELAND_BG_GPU_TURNIP);
}

void testInvalidEnumRejected() {
    iceland_bg_u8 rec[ICELAND_BG_RECORD_BYTES];
    iceland_boot_guard g{};
    iceland_bg_zero(&g);
    g.requested_gpu = 99u; // corrupt enum value
    iceland_bg_encode(&g, 1u, rec);
    iceland_boot_guard out{};
    iceland_bg_u32 seq = 0u;
    assert(iceland_bg_decode(rec, &out, &seq) == 0);
}

void testSingleOsStopsAtRecovery() {
    iceland_boot_guard g{};
    iceland_bg_zero(&g);
    g.flags = ICELAND_BG_FLAG_SINGLE_OS_ONLY;
    g.uefi_launcher = ICELAND_BG_MAX_ATTEMPTS;
    assert(iceland_bg_decide(&g) == ICELAND_BOOT_FALLBACK_RECOVERY);
    g.uefi_launcher = 0u;
    g.recovery_ram = ICELAND_BG_MAX_ATTEMPTS;
    assert(iceland_bg_decide(&g) == ICELAND_BOOT_FALLBACK_RECOVERY);
    g.flags |= ICELAND_BG_FLAG_FORCE_ANDROID;
    g.recovery_ram = 0u;
    assert(iceland_bg_decide(&g) == ICELAND_BOOT_MACOS_NATIVE);
}

} // namespace

int main() {
    testEmptyAndDeduplication();
    testTurnipTwoStrikeFallbackToNativeThenRecovery();
    testPowerLossTornWriteAndSequenceWrap();
    testInvalidEnumRejected();
    testSingleOsStopsAtRecovery();
    std::puts("PASS OPD2513 Boot Guard (dual-slot FUA, torn-write CRC, single-OS recovery stop, Turnip->Native->Recovery failback)");
    return 0;
}
