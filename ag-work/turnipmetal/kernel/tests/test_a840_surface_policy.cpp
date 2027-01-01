// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan test suite for IcelandA840SurfacePolicy.h (Adreno 840 UBWC 6.0 & Linear scanout).
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../IcelandA840SurfacePolicy.h"

using namespace iceland::gpu;

static void testOpd2513NativePanelUbwc6ExactMatch() {
    A840UbwcCaps caps{};
    SurfaceDesc desc{};
    desc.width = kOpd2513PanelWidth;    // 3392
    desc.height = kOpd2513PanelHeight;  // 2400
    desc.format = SurfaceFormat::BGRX8;
    desc.backingBytes = kOpd2513ScanoutSlotBytes;  // 32 MiB slot

    // 1. Default bring-up gate (allowUbwc6Scanout = false) must select safe Linear scanout.
    const SurfaceLayoutDecision lin = chooseScanoutLayout(caps, desc, false);
    assert(lin.mode == ScanoutMode::Linear);
    assert(lin.rejectReason == RejectReason::None);
    assert(lin.planeCount == 1u);
    assert(lin.planes[0].metaBytes == 0u);
    assert(lin.planes[0].pixelPitch == 13568u);  // 3392 * 4 = 13568 (already 256-aligned)
    assert(lin.totalBytes == kOpd2513UbwcPixelBytes);
    assert(!lin.dpu13.ubwcEnabled);

    // 2. Production UBWC 6.0 fast path must match IcelandDpuDirect.cpp constants bit-for-bit!
    const SurfaceLayoutDecision ubwc = chooseScanoutLayout(caps, desc, true);
    assert(ubwc.mode == ScanoutMode::Ubwc6);
    assert(ubwc.rejectReason == RejectReason::None);
    assert(ubwc.planeCount == 1u);
    assert(ubwc.planes[0].metaOffset == 0u);
    assert(ubwc.planes[0].flagPitch == kOpd2513UbwcFlagPitch);      // 256
    assert(ubwc.planes[0].metaBytes == kOpd2513UbwcMetaBytes);      // 0x26000 (155,648)
    assert(ubwc.planes[0].pixelOffset == kOpd2513UbwcMetaBytes);    // 0x26000
    assert(ubwc.planes[0].pixelPitch == kOpd2513UbwcPixelPitch);    // 13568
    assert(ubwc.planes[0].pixelBytes == kOpd2513UbwcPixelBytes);    // 32,563,200
    assert(ubwc.totalBytes == kOpd2513UbwcTotalBytes);              // 32,718,848
    assert(ubwc.totalPages4K == 7988u);
    assert(ubwc.totalBytes <= kOpd2513ScanoutSlotBytes);
    assert(ubwc.dpu13.ubwcEnabled);
    assert(ubwc.dpu13.formatWord == kDpu13UbwcFmtXb24);
    assert(ubwc.dpu13.unpackPattern == kDpu13UbwcUnpackAb24);
    assert(ubwc.dpu13.ubwcCtrl == kDpu13UbwcCtrlRgb32);
}

static void testPortraitRotatedAndExternalDisplays() {
    A840UbwcCaps caps{};

    // Portrait rotated OPD2513 (2400x3392 BGRA8)
    SurfaceDesc portrait{};
    portrait.width = 2400u;
    portrait.height = 3392u;
    portrait.format = SurfaceFormat::BGRA8;
    const SurfaceLayoutDecision p = chooseScanoutLayout(caps, portrait, true);
    assert(p.mode == ScanoutMode::Ubwc6);
    assert(p.planes[0].flagPitch == 192u);     // align(2400/16=150, 64) = 192
    assert(p.planes[0].pixelPitch == 9728u);   // align(2400*4=9600, 256) = 9728
    assert((p.planes[0].metaBytes & 4095u) == 0u);
    assert(p.planes[0].pixelOffset == p.planes[0].metaBytes);

    // External 4K (3840x2160) 10-bit BGR10A2 ('XR10' / '&BGA')
    assert(formatFromFourCC(0x58523130u) == SurfaceFormat::BGR10A2);
    assert(formatFromFourCC(0x26424741u) == SurfaceFormat::BGR10A2);
    assert(formatFromFourCC(0x6c313072u) == SurfaceFormat::BGR10A2);
    SurfaceDesc ext4k{};
    ext4k.width = 3840u;
    ext4k.height = 2160u;
    ext4k.format = SurfaceFormat::BGR10A2;
    const SurfaceLayoutDecision d4k = chooseScanoutLayout(caps, ext4k, true);
    assert(d4k.mode == ScanoutMode::Ubwc6);
    assert(d4k.planes[0].pixelPitch == 15360u);  // 3840 * 4 = 15360 (256-aligned)
    assert(d4k.planes[0].flagPitch == 256u);     // align(3840/16=240, 64) = 256
    assert(d4k.dpu13.formatWord == kDpu13UbwcFmtXr10);

    // EDR 64-bit half-float ('w40a', 8 Bpp, 8x4 tile)
    assert(formatFromFourCC(0x77343061u) == SurfaceFormat::RGBA16F);
    SurfaceDesc edr{};
    edr.width = 1920u;
    edr.height = 1080u;
    edr.format = SurfaceFormat::RGBA16F;
    const SurfaceLayoutDecision dedr = chooseScanoutLayout(caps, edr, true);
    assert(dedr.mode == ScanoutMode::Ubwc6);
    assert(dedr.planes[0].pixelPitch == 15360u);  // 1920 * 8 = 15360
    assert(dedr.planes[0].flagPitch == 256u);     // align(1920/8=240, 64) = 256
}

static void testNv12VideoSurface() {
    A840UbwcCaps caps{};
    assert(formatFromFourCC(0x34323076u) == SurfaceFormat::NV12);
    SurfaceDesc vid{};
    vid.width = 1920u;
    vid.height = 1080u;
    vid.format = SurfaceFormat::NV12;
    const SurfaceLayoutDecision d = chooseScanoutLayout(caps, vid, true);
    assert(d.mode == ScanoutMode::Ubwc6);
    assert(d.planeCount == 2u);
    assert(d.planes[0].metaOffset == 0u);
    assert(d.planes[0].metaBytes > 0u && (d.planes[0].metaBytes & 4095u) == 0u);
    assert(d.planes[1].metaOffset == d.planes[0].totalBytes);
    assert(d.planes[1].metaBytes > 0u && (d.planes[1].metaBytes & 4095u) == 0u);
    assert(d.totalBytes == d.planes[0].totalBytes + d.planes[1].totalBytes);

    // Odd NV12 dimensions must be rejected
    vid.width = 1921u;
    const SurfaceLayoutDecision bad = chooseScanoutLayout(caps, vid, true);
    assert(bad.mode == ScanoutMode::Reject && bad.rejectReason == RejectReason::InvalidDimensions);
}

static void testFallbackAndErrorGuards() {
    A840UbwcCaps caps{};
    SurfaceDesc desc{};
    desc.width = kOpd2513PanelWidth;
    desc.height = kOpd2513PanelHeight;
    desc.format = SurfaceFormat::BGRA8;

    // 1. Backing fits linear (32,563,200 B) but NOT UBWC (32,718,848 B) -> fallback to Linear cleanly!
    desc.backingBytes = kOpd2513UbwcPixelBytes;
    const SurfaceLayoutDecision fitLin = chooseScanoutLayout(caps, desc, true);
    assert(fitLin.mode == ScanoutMode::Linear);
    assert(fitLin.totalBytes == kOpd2513UbwcPixelBytes);

    // 2. Backing too small even for Linear -> Reject with BackingTooSmall
    desc.backingBytes = kOpd2513UbwcPixelBytes - 4096u;
    const SurfaceLayoutDecision tooSmall = chooseScanoutLayout(caps, desc, true);
    assert(tooSmall.mode == ScanoutMode::Reject && tooSmall.rejectReason == RejectReason::BackingTooSmall);

    // 3. Hardware cap mismatch (wrong UBWC version / highest_bank_bit) -> Linear fallback
    A840UbwcCaps badCaps = caps;
    badCaps.ubwcVersion = 5u;
    desc.backingBytes = kOpd2513ScanoutSlotBytes;
    const SurfaceLayoutDecision capFall = chooseScanoutLayout(badCaps, desc, true);
    assert(capFall.mode == ScanoutMode::Linear);

    // 4. Tiny cursor surface (< tile width) -> Linear fallback
    SurfaceDesc cursor{};
    cursor.width = 8u;
    cursor.height = 8u;
    cursor.format = SurfaceFormat::BGRA8;
    const SurfaceLayoutDecision curDec = chooseScanoutLayout(caps, cursor, true);
    assert(curDec.mode == ScanoutMode::Linear);
    assert(curDec.planes[0].pixelPitch == 64u);

    // 5. Misaligned caller pitch in linear mode -> Reject
    desc.backingBytes = 0u;
    desc.linearPitch = 13572u;  // not 64-byte aligned
    const SurfaceLayoutDecision badPitch = chooseScanoutLayout(caps, desc, false);
    assert(badPitch.mode == ScanoutMode::Reject && badPitch.rejectReason == RejectReason::MisalignedPitch);

    // 6. Zero / out-of-range dimensions & unknown format -> Reject
    SurfaceDesc badDim{};
    badDim.width = 0u;
    badDim.height = 2400u;
    badDim.format = SurfaceFormat::BGRA8;
    assert(chooseScanoutLayout(caps, badDim, true).rejectReason == RejectReason::InvalidDimensions);
    badDim.width = 32768u;
    assert(chooseScanoutLayout(caps, badDim, true).rejectReason == RejectReason::InvalidDimensions);
    badDim.width = 100u;
    badDim.format = SurfaceFormat::Unknown;
    assert(chooseScanoutLayout(caps, badDim, true).rejectReason == RejectReason::UnsupportedFormat);

    // 7. Checked overflow helpers
    uint64_t out = 0;
    assert(!alignUpChecked(UINT64_MAX - 10u, 4096u, &out));
    assert(!mulChecked(UINT64_MAX / 2u + 1u, 3u, &out));
    assert(!addChecked(UINT64_MAX - 5u, 10u, &out));
}

int main() {
    testOpd2513NativePanelUbwc6ExactMatch();
    testPortraitRotatedAndExternalDisplays();
    testNv12VideoSurface();
    testFallbackAndErrorGuards();
    printf("PASS test_a840_surface_policy (OPD2513 UBWC 6.0 exact geometry + 10-bit/EDR/NV12 + linear fallback + guards)\n");
    return 0;
}
