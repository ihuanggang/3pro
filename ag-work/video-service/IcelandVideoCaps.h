// SPDX-License-Identifier: BSD-2-Clause-Patent
// Authoritative SM8850P (OPD2513 / Kaanapali) Iris VPU 4.0 VideoToolbox capability table,
// strictly aligned with UniXNU-iceland / UniXNU-sheng/drivers/QcomIris/kernel/VtHost.cpp.
#ifndef ICELAND_VIDEO_CAPS_H
#define ICELAND_VIDEO_CAPS_H

#include <stddef.h>
#include <stdint.h>

namespace iceland::video {

enum class CodecId : uint8_t { Avc = 1, Hevc = 2, Vp9 = 3, Av1 = 4 };

constexpr uint32_t kMinWidth   = 96u;
constexpr uint32_t kMinHeight  = 96u;
constexpr uint32_t kMaxWidth   = 8192u;
constexpr uint32_t kMaxHeight  = 8192u;
constexpr uint32_t kMaxMbpf    = 139264u; // 8192x4352 / 256 (NUM_MBS_8K)
constexpr uint32_t kNumVppPipe = 2u;      // OPD2513 live.dts num_vpp_pipe = 2
constexpr uint32_t kCodecCount = 4u;

struct CodecCaps {
    CodecId id;
    uint32_t fourcc;
    uint32_t aliasFourcc; // optional second FourCC (e.g. 'hev1' -> HEVC)
    uint32_t maxLevel;
    uint32_t maxBitDepth;
    uint8_t profileCount;
    uint32_t profiles[4];
    const char *profileStrs[4];
    const char *fourccStr;
    const char *shortName;
    const char *hostVtId;   // Exact CMClassImplementationID registered by VtHost.cpp
    const char *serviceId;  // CMClassImplementationID of IcelandVideoService.bundle
    const char *displayName;
    uint32_t maxWidth;
    uint32_t maxHeight;
    uint32_t maxMbpf;
};

constexpr CodecCaps kCodecs[kCodecCount] = {
    {
        CodecId::Avc,
        0x61766331u, // 'avc1'
        0u,
        62u,         // H.264 Level 6.2
        8u,
        3u,
        {66u, 77u, 100u, 0u},
        {"66", "77", "100", ""},
        "avc1",
        "avc",
        "com.unixnu.videodecoder.iris.avc",
        "org.unixnu.iceland.videoservice.avc",
        "UniXNU Iris VPU 4.0 AVC Service",
        kMaxWidth, kMaxHeight, kMaxMbpf,
    },
    {
        CodecId::Hevc,
        0x68766331u, // 'hvc1'
        0x68657631u, // 'hev1' (accepted by VtHost.cpp L3078)
        186u,        // HEVC Level 6.2
        10u,
        3u,
        {1u, 2u, 3u, 0u},
        {"1", "2", "3", ""},
        "hvc1",
        "hevc",
        "com.unixnu.videodecoder.iris.hevc",
        "org.unixnu.iceland.videoservice.hevc",
        "UniXNU Iris VPU 4.0 HEVC Service",
        kMaxWidth, kMaxHeight, kMaxMbpf,
    },
    {
        CodecId::Vp9,
        0x76703039u, // 'vp09'
        0u,
        52u,         // VP9 Level 5.2 (4096x2176@120)
        10u,
        2u,
        {0u, 2u, 0u, 0u},
        {"0", "2", "", ""},
        "vp09",
        "vp9",
        "com.unixnu.videodecoder.iris.vp9",
        "org.unixnu.iceland.videoservice.vp9",
        "UniXNU Iris VPU 4.0 VP9 Service",
        4096u, 4096u, 36864u,
    },
    {
        CodecId::Av1,
        0x61763031u, // 'av01'
        0u,
        17u,         // AV1 Level 6.1
        10u,
        1u,
        {0u, 0u, 0u, 0u},
        {"0", "", "", ""},
        "av01",
        "av1",
        "com.unixnu.videodecoder.iris.av1",
        "org.unixnu.iceland.videoservice.av1",
        "UniXNU Iris VPU 4.0 AV1 Service",
        kMaxWidth, kMaxHeight, kMaxMbpf,
    },
};

inline const CodecCaps *findByFourcc(uint32_t fourcc) {
    for (uint32_t i = 0; i < kCodecCount; ++i) {
        if (kCodecs[i].fourcc == fourcc || (kCodecs[i].aliasFourcc && kCodecs[i].aliasFourcc == fourcc)) {
            return &kCodecs[i];
        }
    }
    return nullptr;
}

inline bool dimensionsSupported(const CodecCaps &c, uint32_t w, uint32_t h) {
    if (w < kMinWidth || h < kMinHeight || w > c.maxWidth || h > c.maxHeight || ((w | h) & 1u))
        return false;
    const uint64_t mbw = (uint64_t(w) + 15u) / 16u;
    const uint64_t mbh = (uint64_t(h) + 15u) / 16u;
    return mbw * mbh <= c.maxMbpf;
}

inline bool bitDepthSupported(const CodecCaps &c, uint32_t bits) {
    return bits == 8u || (bits == 10u && c.maxBitDepth >= 10u);
}

// v1.2.0 (2500f514): VideoToolbox encoder GOP size calculation honoring BOTH
// MaxKeyFrameInterval and MaxKeyFrameIntervalDuration (the tighter limit wins).
struct EncGopSettings {
    uint32_t fps                   = 30u;
    uint32_t maxKeyFrameInterval   = 0u;
    uint32_t maxKeyFrameDurationMs = 0u;
    bool     allowTemporal         = true;
    bool     clientControl         = false;

    int32_t computeGopFrames() const {
        if (!allowTemporal) return 0;
        if (clientControl) return INT32_MAX; // Iris HFI Gen2 GOP_SIZE max
        uint32_t interval = maxKeyFrameInterval;
        if (maxKeyFrameDurationMs) {
            const uint32_t effFps = fps ? fps : 30u;
            const uint64_t frames = (uint64_t(maxKeyFrameDurationMs) * uint64_t(effFps) + 500ULL) / 1000ULL;
            const uint32_t durationInterval = (frames > 1ULL) ? uint32_t(frames) : 1u;
            if (!interval || durationInterval < interval) interval = durationInterval;
        }
        if (!interval) interval = (fps ? fps : 30u) * 2u;
        if (interval > 600u) interval = 600u;
        return int32_t(interval - 1u);
    }
};

} // namespace iceland::video

#endif // ICELAND_VIDEO_CAPS_H
