// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adreno 840 (SM8850P / gen8_2_1, chip_id 0x44050a31) & DPU13 UBWC 6.0 / Linear Scanout Policy
// Unifies OPD2513 DPU13 direct-scanout UBWC 6.0 constants (UniXNU-iceland/package/IcelandDpuDirect.cpp)
// with TurnipMetal 1.2.0 surface layout rules (SurfacePixels.h + Freedreno Gen8 fdl6_layout).
//
// Strictly freestanding, zero heap allocations, overflow-checked 64-bit arithmetic.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace iceland::gpu {

// OPD2513 DPU13 verified hardware geometry for 3392x2400 BGRA8/BGRX8 (IcelandDpuDirect.cpp L93-101)
inline constexpr uint32_t kOpd2513PanelWidth        = 3392u;
inline constexpr uint32_t kOpd2513PanelHeight       = 2400u;
inline constexpr uint32_t kOpd2513UbwcPixelPitch    = 13568u;
inline constexpr uint32_t kOpd2513UbwcFlagPitch     = 256u;
inline constexpr uint64_t kOpd2513UbwcMetaBytes     = 0x26000ull;   // 155,648 B
inline constexpr uint64_t kOpd2513UbwcPixelBytes    = 32563200ull;  // 13568 * 2400
inline constexpr uint64_t kOpd2513UbwcTotalBytes    = 32718848ull;  // 7,988 4-KiB pages (<= 32 MiB slot)
inline constexpr uint64_t kOpd2513ScanoutSlotBytes  = 32ull << 20;

// DPU13 SSPP UBWC 6.0 register words (from IcelandDpuDirect.cpp)
inline constexpr uint32_t kDpu13UbwcFmtXb24         = 0x800237ffu;
inline constexpr uint32_t kDpu13UbwcFmtAb24         = 0x800237ffu;
inline constexpr uint32_t kDpu13UbwcFmtXr10         = 0x80023fffu;  // 10-bit RGB10A2 UBWC fetch
inline constexpr uint32_t kDpu13UbwcUnpackAb24      = 0x03010002u;
inline constexpr uint32_t kDpu13UbwcCtrlRgb32       = 0xc0000000u;

// Adreno 840 (SM8850P / gen8_2_1) UBWC 6.0 hardware descriptor
struct A840UbwcCaps {
    uint32_t chipId         = 0x44050a31u;
    uint8_t  ubwcVersion    = 6u;
    uint8_t  ubwcSwizzle    = 6u;
    uint8_t  highestBankBit = 16u;
    uint8_t  macrotileMode  = 1u;
    uint32_t maxWidth       = 16384u;
    uint32_t maxHeight      = 16384u;
    bool     dpuSupportsUbwc6 = true;
};

enum class SurfaceFormat : uint8_t {
    Unknown = 0,
    BGRA8,      // 32-bit BGRA8888 ('BGRA')
    BGRX8,      // 32-bit BGRX8888 ('BGRX' / XB24)
    RGBA8,      // 32-bit RGBA8888 ('RGBA')
    BGR10A2,    // 32-bit 10-bit SDR/HDR ('R10A' / 'XR10' / '&BGA' / 'l10r')
    RGBA16F,    // 64-bit half-float EDR ('w40a' / RGhA)
    NV12,       // 8-bit 4:2:0 semi-planar ('420v' / '420f')
};

enum class ScanoutMode : uint8_t {
    Reject = 0,
    Linear = 1,
    Ubwc6  = 2,
};

enum class RejectReason : uint8_t {
    None = 0,
    InvalidDimensions,
    UnsupportedFormat,
    ArithmeticOverflow,
    BackingTooSmall,
    MisalignedPitch,
    IncompatibleUbwcCaps,
};

struct SurfaceDesc {
    uint32_t      width         = 0;
    uint32_t      height        = 0;
    SurfaceFormat format        = SurfaceFormat::Unknown;
    uint32_t      linearPitch   = 0;      // 0 = compute minimum aligned pitch
    uint64_t      backingBytes  = 0;      // 0 = unbounded / query-only
    bool          forScanout    = true;
    bool          clientAllowsUbwc = true;
};

struct PlaneLayout {
    uint64_t metaOffset   = 0;
    uint64_t metaBytes    = 0;
    uint32_t flagPitch    = 0;
    uint64_t pixelOffset  = 0;
    uint64_t pixelBytes   = 0;
    uint32_t pixelPitch   = 0;
    uint64_t totalBytes   = 0;
};

struct Dpu13SsppConfig {
    uint32_t formatWord    = 0;
    uint32_t unpackPattern = 0;
    uint32_t ubwcCtrl      = 0;
    bool     ubwcEnabled   = false;
};

struct SurfaceLayoutDecision {
    ScanoutMode      mode         = ScanoutMode::Reject;
    RejectReason     rejectReason = RejectReason::None;
    uint8_t          planeCount   = 0;
    PlaneLayout      planes[2]{};
    uint64_t         totalBytes   = 0;
    uint64_t         totalPages4K = 0;
    Dpu13SsppConfig  dpu13{};
};

constexpr bool alignUpChecked(uint64_t value, uint64_t align, uint64_t *out) {
    if (!out || align == 0u || (align & (align - 1u)) != 0u) return false;
    const uint64_t mask = align - 1u;
    if (value > UINT64_MAX - mask) return false;
    *out = (value + mask) & ~mask;
    return true;
}

constexpr bool mulChecked(uint64_t a, uint64_t b, uint64_t *out) {
    if (!out) return false;
    if (a != 0u && b > UINT64_MAX / a) return false;
    *out = a * b;
    return true;
}

constexpr bool addChecked(uint64_t a, uint64_t b, uint64_t *out) {
    if (!out) return false;
    if (a > UINT64_MAX - b) return false;
    *out = a + b;
    return true;
}

constexpr SurfaceFormat formatFromFourCC(uint32_t fourcc) {
    switch (fourcc) {
        case 0x42475241u: /* 'BGRA' */ return SurfaceFormat::BGRA8;
        case 0x42475258u: /* 'BGRX' */ return SurfaceFormat::BGRX8;
        case 0x52474241u: /* 'RGBA' */ return SurfaceFormat::RGBA8;
        case 0x52313041u: /* 'R10A' */
        case 0x58523130u: /* 'XR10' */
        case 0x26424741u: /* '&BGA' */
        case 0x6c313072u: /* 'l10r' */ return SurfaceFormat::BGR10A2;
        case 0x77343061u: /* 'w40a' */
        case 0x52476841u: /* 'RGhA' */ return SurfaceFormat::RGBA16F;
        case 0x34323076u: /* '420v' */
        case 0x34323066u: /* '420f' */ return SurfaceFormat::NV12;
        default:                       return SurfaceFormat::Unknown;
    }
}

constexpr bool computeUbwc6Plane(
    uint32_t width,
    uint32_t height,
    uint32_t bpp,
    uint32_t tileW,
    uint32_t tileH,
    uint32_t pitchAlign,
    uint32_t heightAlign,
    uint64_t baseOffset,
    PlaneLayout *out)
{
    if (!out || width == 0u || height == 0u || bpp == 0u || tileW == 0u || tileH == 0u) return false;

    // 1. Flag (metadata) grid: one byte per (tileW x tileH) block, row aligned to 64 B,
    //    block-rows aligned to 16, total metadata size aligned to 4096 B.
    uint64_t alignedWForTiles = 0;
    uint64_t alignedHForTiles = 0;
    uint64_t flagPitch = 0;
    uint64_t flagRows = 0;
    uint64_t rawMeta = 0;
    uint64_t metaBytes = 0;
    if (!alignUpChecked(width, tileW, &alignedWForTiles)) return false;
    if (!alignUpChecked(height, tileH, &alignedHForTiles)) return false;
    const uint64_t blocksX = alignedWForTiles / tileW;
    const uint64_t blocksY = alignedHForTiles / tileH;
    if (!alignUpChecked(blocksX, 64u, &flagPitch)) return false;
    if (!alignUpChecked(blocksY, 16u, &flagRows)) return false;
    if (!mulChecked(flagPitch, flagRows, &rawMeta)) return false;
    if (!alignUpChecked(rawMeta, 4096u, &metaBytes)) return false;

    // 2. Pixel plane: row stride aligned to pitchAlign (256 B RGB / 128 B NV12),
    //    height aligned to heightAlign (16 RGB / 32 NV12), total size aligned to 4096 B.
    uint64_t rawRow = 0;
    uint64_t pixelPitch = 0;
    uint64_t alignedH = 0;
    uint64_t rawPixels = 0;
    uint64_t pixelBytes = 0;
    if (!mulChecked(width, bpp, &rawRow)) return false;
    if (!alignUpChecked(rawRow, pitchAlign, &pixelPitch)) return false;
    if (!alignUpChecked(height, heightAlign, &alignedH)) return false;
    if (!mulChecked(pixelPitch, alignedH, &rawPixels)) return false;
    if (!alignUpChecked(rawPixels, 4096u, &pixelBytes)) return false;

    if (flagPitch > UINT32_MAX || pixelPitch > UINT32_MAX) return false;

    uint64_t pixelOffset = 0;
    uint64_t totalBytes = 0;
    if (!addChecked(baseOffset, metaBytes, &pixelOffset)) return false;
    if (!addChecked(metaBytes, pixelBytes, &totalBytes)) return false;

    out->metaOffset  = baseOffset;
    out->metaBytes   = metaBytes;
    out->flagPitch   = static_cast<uint32_t>(flagPitch);
    out->pixelOffset = pixelOffset;
    out->pixelBytes  = pixelBytes;
    out->pixelPitch  = static_cast<uint32_t>(pixelPitch);
    out->totalBytes  = totalBytes;
    return true;
}

constexpr bool computeLinearPlane(
    uint32_t width,
    uint32_t height,
    uint32_t bpp,
    uint32_t requestedPitch,
    uint32_t minPitchAlign,
    uint64_t baseOffset,
    PlaneLayout *out)
{
    if (!out || width == 0u || height == 0u || bpp == 0u) return false;
    uint64_t minRow = 0;
    uint64_t pitch = 0;
    if (!mulChecked(width, bpp, &minRow)) return false;
    if (requestedPitch != 0u) {
        if (requestedPitch < minRow) return false;
        if ((requestedPitch & (minPitchAlign - 1u)) != 0u) return false;
        pitch = requestedPitch;
    } else {
        if (!alignUpChecked(minRow, minPitchAlign, &pitch)) return false;
    }
    if (pitch > UINT32_MAX) return false;

    uint64_t rawBytes = 0;
    uint64_t totalBytes = 0;
    if (!mulChecked(pitch, height, &rawBytes)) return false;
    if (!alignUpChecked(rawBytes, 4096u, &totalBytes)) return false;

    out->metaOffset  = baseOffset;
    out->metaBytes   = 0u;
    out->flagPitch   = 0u;
    out->pixelOffset = baseOffset;
    out->pixelBytes  = totalBytes;
    out->pixelPitch  = static_cast<uint32_t>(pitch);
    out->totalBytes  = totalBytes;
    return true;
}

constexpr bool capsSupportUbwc6(const A840UbwcCaps &caps) {
    return caps.ubwcVersion == 6u &&
           caps.ubwcSwizzle == 6u &&
           caps.highestBankBit == 16u &&
           caps.macrotileMode == 1u;
}

// Arbitrates UBWC 6.0 vs Linear scanout for Adreno 840 + DPU13 on OPD2513.
// - allowUbwc6Scanout = false (default during TurnipMetal initial bring-up):
//     always selects Linear (zero compression risk, matching 0001-turnipmetal-adreno840-chipid-and-linear-scanout.patch).
// - allowUbwc6Scanout = true (production zero-copy fast path):
//     selects UBWC 6.0 when hardware caps, format, dimensions, and backing size all satisfy DPU13 + A840 invariants;
//     gracefully falls back to Linear when UBWC is ineligible or caps are incomplete (unless backing also fails linear).
constexpr SurfaceLayoutDecision chooseScanoutLayout(
    const A840UbwcCaps &caps,
    const SurfaceDesc &desc,
    bool allowUbwc6Scanout)
{
    SurfaceLayoutDecision d{};

    if (desc.width == 0u || desc.height == 0u ||
        desc.width > caps.maxWidth || desc.height > caps.maxHeight) {
        d.rejectReason = RejectReason::InvalidDimensions;
        return d;
    }

    uint32_t bpp = 0;
    uint32_t tileW = 0, tileH = 0;
    uint32_t ubwcPitchAlign = 256u;
    uint32_t ubwcHeightAlign = 16u;
    bool isNv12 = false;
    uint32_t dpuFmt = 0;

    switch (desc.format) {
        case SurfaceFormat::BGRA8:
            bpp = 4u; tileW = 16u; tileH = 4u; dpuFmt = kDpu13UbwcFmtAb24; break;
        case SurfaceFormat::BGRX8:
            bpp = 4u; tileW = 16u; tileH = 4u; dpuFmt = kDpu13UbwcFmtXb24; break;
        case SurfaceFormat::RGBA8:
            bpp = 4u; tileW = 16u; tileH = 4u; dpuFmt = kDpu13UbwcFmtAb24; break;
        case SurfaceFormat::BGR10A2:
            bpp = 4u; tileW = 16u; tileH = 4u; dpuFmt = kDpu13UbwcFmtXr10; break;
        case SurfaceFormat::RGBA16F:
            bpp = 8u; tileW = 8u; tileH = 4u; dpuFmt = kDpu13UbwcFmtXr10; break;
        case SurfaceFormat::NV12:
            if ((desc.width & 1u) != 0u || (desc.height & 1u) != 0u) {
                d.rejectReason = RejectReason::InvalidDimensions;
                return d;
            }
            isNv12 = true;
            break;
        default:
            d.rejectReason = RejectReason::UnsupportedFormat;
            return d;
    }

    // Attempt UBWC 6.0 when allowed by bring-up gate, client, and hardware caps.
    const bool tryUbwc6 = allowUbwc6Scanout &&
                          desc.clientAllowsUbwc &&
                          capsSupportUbwc6(caps) &&
                          (!desc.forScanout || caps.dpuSupportsUbwc6);

    if (tryUbwc6) {
        bool ok = false;
        PlaneLayout p0{}, p1{};
        uint8_t nPlanes = 0;
        uint64_t total = 0;

        if (isNv12) {
            if (desc.width >= 32u && desc.height >= 8u &&
                computeUbwc6Plane(desc.width, desc.height, 1u, 32u, 8u, 128u, 32u, 0u, &p0) &&
                computeUbwc6Plane(desc.width / 2u, desc.height / 2u, 2u, 16u, 8u, 128u, 32u, p0.totalBytes, &p1) &&
                addChecked(p0.totalBytes, p1.totalBytes, &total)) {
                ok = true;
                nPlanes = 2u;
            }
        } else {
            if (desc.width >= tileW && desc.height >= tileH &&
                computeUbwc6Plane(desc.width, desc.height, bpp, tileW, tileH, ubwcPitchAlign, ubwcHeightAlign, 0u, &p0)) {
                ok = true;
                nPlanes = 1u;
                total = p0.totalBytes;
            }
        }

        if (ok && (desc.backingBytes == 0u || desc.backingBytes >= total)) {
            d.mode         = ScanoutMode::Ubwc6;
            d.rejectReason = RejectReason::None;
            d.planeCount   = nPlanes;
            d.planes[0]    = p0;
            d.planes[1]    = p1;
            d.totalBytes   = total;
            d.totalPages4K = (total + 4095ull) >> 12;
            d.dpu13.ubwcEnabled   = true;
            d.dpu13.formatWord    = dpuFmt;
            d.dpu13.unpackPattern = kDpu13UbwcUnpackAb24;
            d.dpu13.ubwcCtrl      = isNv12 ? 0u : kDpu13UbwcCtrlRgb32;
            return d;
        }
    }

    // Linear scanout path (DPU13 + Adreno 840 cacheline-aligned pitch: 64 B minimum for linear IOSurface).
    constexpr uint32_t kLinearPitchAlign = 64u;
    PlaneLayout lp0{}, lp1{};
    uint8_t nPlanes = 0;
    uint64_t total = 0;

    if (isNv12) {
        if (!computeLinearPlane(desc.width, desc.height, 1u, desc.linearPitch, kLinearPitchAlign, 0u, &lp0) ||
            !computeLinearPlane(desc.width / 2u, desc.height / 2u, 2u, 0u, kLinearPitchAlign, lp0.totalBytes, &lp1) ||
            !addChecked(lp0.totalBytes, lp1.totalBytes, &total)) {
            d.rejectReason = desc.linearPitch ? RejectReason::MisalignedPitch : RejectReason::ArithmeticOverflow;
            return d;
        }
        nPlanes = 2u;
    } else {
        if (!computeLinearPlane(desc.width, desc.height, bpp, desc.linearPitch, kLinearPitchAlign, 0u, &lp0)) {
            d.rejectReason = desc.linearPitch ? RejectReason::MisalignedPitch : RejectReason::ArithmeticOverflow;
            return d;
        }
        nPlanes = 1u;
        total = lp0.totalBytes;
    }

    if (desc.backingBytes != 0u && desc.backingBytes < total) {
        d.rejectReason = RejectReason::BackingTooSmall;
        return d;
    }

    d.mode         = ScanoutMode::Linear;
    d.rejectReason = RejectReason::None;
    d.planeCount   = nPlanes;
    d.planes[0]    = lp0;
    d.planes[1]    = lp1;
    d.totalBytes   = total;
    d.totalPages4K = (total + 4095ull) >> 12;
    d.dpu13.ubwcEnabled = false;
    return d;
}

}  // namespace iceland::gpu
