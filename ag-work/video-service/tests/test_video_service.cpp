// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "../IcelandVideoCaps.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

int main() {
    using namespace iceland::video;

    const CodecCaps *avc = findByFourcc(0x61766331u);
    const CodecCaps *hvc = findByFourcc(0x68766331u);
    const CodecCaps *hev = findByFourcc(0x68657631u);
    const CodecCaps *vp9 = findByFourcc(0x76703039u);
    const CodecCaps *av1 = findByFourcc(0x61763031u);

    assert(avc && std::string(avc->hostVtId) == "com.unixnu.videodecoder.iris.avc");
    assert(hvc && std::string(hvc->hostVtId) == "com.unixnu.videodecoder.iris.hevc");
    assert(hev == hvc); // 'hev1' aliases to HEVC
    assert(vp9 && std::string(vp9->hostVtId) == "com.unixnu.videodecoder.iris.vp9");
    assert(av1 && std::string(av1->hostVtId) == "com.unixnu.videodecoder.iris.av1");
    assert(findByFourcc(0x6d703476u) == nullptr);

    // Dimension & macroblock bounds (8K for AVC/HEVC/AV1, 4K for VP9)
    assert(dimensionsSupported(*avc, 3840, 2160));
    assert(dimensionsSupported(*hvc, 7680, 4320));
    assert(!dimensionsSupported(*hvc, 8192, 8192)); // exceeds 8K mbpf
    assert(dimensionsSupported(*vp9, 4096, 2176));
    assert(!dimensionsSupported(*vp9, 7680, 4320)); // VP9 capped at 4K
    assert(!dimensionsSupported(*av1, 64, 64));     // below min 96x96
    assert(!dimensionsSupported(*av1, 1281, 720));  // odd width rejected

    // Bit depth checks
    assert(bitDepthSupported(*avc, 8) && !bitDepthSupported(*avc, 10));
    assert(bitDepthSupported(*hvc, 8) && bitDepthSupported(*hvc, 10));
    assert(bitDepthSupported(*vp9, 10) && bitDepthSupported(*av1, 10));
    assert(!bitDepthSupported(*av1, 12));

    // v1.2.0 (2500f514): tighter maxKeyFrameDurationMs wins over larger maxKeyFrameInterval.
    EncGopSettings gop{};
    gop.fps = 30;
    gop.maxKeyFrameDurationMs = 1000;
    gop.maxKeyFrameInterval = 120;
    assert(gop.computeGopFrames() == 29);
    gop.maxKeyFrameInterval = 15;
    assert(gop.computeGopFrames() == 14);
    gop.maxKeyFrameDurationMs = 0;
    gop.maxKeyFrameInterval = 0;
    assert(gop.computeGopFrames() == 59); // default 2s @ 30fps -> 60 - 1
    gop.maxKeyFrameInterval = 900;
    assert(gop.computeGopFrames() == 599); // clamped to 600 - 1
    gop.clientControl = true;
    assert(gop.computeGopFrames() == INT32_MAX);
    gop.allowTemporal = false;
    assert(gop.computeGopFrames() == 0);

    std::puts("PASS OPD2513 Iris VPU 4.0 VideoService caps + v1.2.0 GOP tighter-duration rule");
    return 0;
}
