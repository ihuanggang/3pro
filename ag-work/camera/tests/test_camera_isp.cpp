// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host ASan+UBSan tests for OPD2513 MIPI RAW10 BGGR10 -> BGRA8888 / NV12 ISP & AWB.
#include "../IcelandCameraRaw10Isp.h"
#include <cassert>
#include <cstdio>
#include <vector>

static void packRaw10Row(uint8_t *dst, const uint16_t *px, uint32_t w) {
    for (uint32_t x = 0; x < w; x += 4) {
        dst[(x / 4) * 5 + 0] = (uint8_t)(px[x + 0] >> 2);
        dst[(x / 4) * 5 + 1] = (uint8_t)(px[x + 1] >> 2);
        dst[(x / 4) * 5 + 2] = (uint8_t)(px[x + 2] >> 2);
        dst[(x / 4) * 5 + 3] = (uint8_t)(px[x + 3] >> 2);
        dst[(x / 4) * 5 + 4] = (uint8_t)(((px[x + 0] & 3u) << 0) | ((px[x + 1] & 3u) << 2) |
                                         ((px[x + 2] & 3u) << 4) | ((px[x + 3] & 3u) << 6));
    }
}

int main() {
    // 1. Round-trip MIPI RAW10 bit packing across full 10-bit range.
    uint16_t src[4] = {0, 341, 682, 1023};
    uint8_t packed[5] = {};
    packRaw10Row(packed, src, 4);
    for (uint32_t i = 0; i < 4; ++i) assert(iceland_raw10_px(packed, i) == src[i]);

    // 2. Full SC820CS 1632x1224 BGGR10 -> 816x612 BGRA & NV12 synthesis test.
    const uint32_t stride = 2048;
    std::vector<uint8_t> raw(stride * kIcelandCamRawH, 0);
    std::vector<uint16_t> rowEven(kIcelandCamRawW), rowOdd(kIcelandCamRawW);
    for (uint32_t x = 0; x < kIcelandCamRawW; x += 2) {
        rowEven[x]     = 400; // B
        rowEven[x + 1] = 600; // G
        rowOdd[x]      = 600; // G
        rowOdd[x + 1]  = 800; // R
    }
    for (uint32_t y = 0; y < kIcelandCamRawH; y += 2) {
        packRaw10Row(raw.data() + (size_t)y * stride, rowEven.data(), kIcelandCamRawW);
        packRaw10Row(raw.data() + (size_t)(y + 1) * stride, rowOdd.data(), kIcelandCamRawW);
    }

    std::vector<uint8_t> bgra(kIcelandCamOutW * 4u * kIcelandCamOutH, 0);
    IcelandCamAwb awb = iceland_cam_awb_daylight();
    assert(iceland_cam_debayer_bgra(raw.data(), kIcelandCamRawW, kIcelandCamRawH, stride,
                                    bgra.data(), kIcelandCamOutW * 4u, &awb, true));
    // Verify alpha=255 and red > blue given R=800 > B=400.
    assert(bgra[3] == 255 && bgra[2] > bgra[0]);

    std::vector<uint8_t> yPlane(kIcelandCamOutW * kIcelandCamOutH, 0);
    std::vector<uint8_t> uvPlane(kIcelandCamOutW * (kIcelandCamOutH / 2u), 0);
    assert(iceland_cam_debayer_nv12(raw.data(), kIcelandCamRawW, kIcelandCamRawH, stride,
                                    yPlane.data(), kIcelandCamOutW, uvPlane.data(), kIcelandCamOutW, &awb, true));
    assert(yPlane[0] >= 16 && yPlane[0] <= 235);
    assert(uvPlane[0] >= 16 && uvPlane[0] <= 240);
    assert(uvPlane[1] >= 16 && uvPlane[1] <= 240);
    // Reject bad stride/geometry.
    assert(!iceland_cam_debayer_nv12(raw.data(), kIcelandCamRawW, kIcelandCamRawH, 100,
                                     yPlane.data(), kIcelandCamOutW, uvPlane.data(), kIcelandCamOutW, &awb, false));

    // 3. v1.2.0 (e12c6b4e): Rear AE even-line alignment applied BEFORE computing gain.
    const IcelandCamAeSensor rearSc1300  = {2u, 2u, 1024u, 16384u};
    const IcelandCamAeSensor frontSc820  = {1u, 1u, 1024u, 16384u};
    uint32_t aeE = 0u, aeG = 0u;
    assert(iceland_cam_ae_split(&rearSc1300, 3194u, 5318ULL, &aeE, &aeG, 960u) && aeE == 4u && aeG == 1330u);
    assert(iceland_cam_ae_split(&frontSc820, 2352u, 5318ULL, &aeE, &aeG, 784u) && aeE == 5u && aeG == 1064u);
    assert(iceland_cam_ae_split(&frontSc820, 2352u, 300ULL * 1024u, &aeE, &aeG, 784u) && aeE == 300u && aeG == 1024u);
    assert(iceland_cam_ae_split(&frontSc820, 2352u, 660ULL * 1024u, &aeE, &aeG, 784u) && aeE == 784u && aeG == 1024u);

    // 4. v1.2.0 (b75c6fc6): 420v 5x5 diamond spatial Sigma + coherent 2x2 temporal 3DNR.
    const uint32_t dw = 64u, dh = 32u;
    std::vector<uint8_t> tmpY(dw * dh, 128u), tmpUV(dw * (dh / 2u), 128u);
    std::vector<uint8_t> prevY(dw * dh, 0u), prevUV(dw * (dh / 2u), 0u);
    std::vector<uint8_t> dstY(dw * dh, 0u), dstUV(dw * (dh / 2u), 0u);
    // Inject mild checkerboard luma noise (+/-4) on left half, crisp step edge to 200 on right half.
    for (uint32_t y = 0; y < dh; ++y) {
        for (uint32_t x = 0; x < dw; ++x) {
            if (x >= dw / 2u) tmpY[y * dw + x] = 200u;
            else tmpY[y * dw + x] = (uint8_t)(((x + y) & 1u) ? 132u : 124u);
        }
    }
    IcelandCamDenoiseJob djob{};
    djob.tmpY = tmpY.data(); djob.tmpUV = tmpUV.data();
    djob.prevY = prevY.data(); djob.prevUV = prevUV.data();
    djob.dstY = dstY.data(); djob.dstUV = dstUV.data();
    djob.strideY = dw; djob.strideUV = dw;
    djob.dstW = dw; djob.dstH = dh;
    djob.prevValid = 0;
    iceland_cam_denoise_fill_params(&djob, 192u);
    iceland_cam_denoise_blocks(&djob, 0u, dh / 2u);
    // Interior noisy region smooths tightly toward 128, crisp edge pixel at x=dw/2 stays near 200.
    assert(dstY[10u * dw + 10u] >= 126u && dstY[10u * dw + 10u] <= 130u);
    assert(dstY[10u * dw + dw / 2u] >= 198u && dstY[10u * dw + dw / 2u] <= 202u);

    // Temporal pass: small static drift (+4) blends smoothly; large motion (+50) rejects ghosting.
    djob.prevValid = 1;
    for (uint32_t y = 0; y < dh; ++y) {
        for (uint32_t x = 0; x < dw; ++x) {
            tmpY[y * dw + x] = (x >= dw / 2u) ? 140u : 132u;
        }
    }
    iceland_cam_denoise_blocks(&djob, 0u, dh / 2u);
    // Left half drifted 128 -> 132 (within motion threshold) -> temporally blended (< 132)
    assert(dstY[10u * dw + 10u] < 132u && dstY[10u * dw + 10u] >= 128u);
    // Right half jumped 200 -> 140 (exceeds blkThresh) -> zero ghosting (stays at 140)
    assert(dstY[10u * dw + dw / 2u + 6u] == 140u);

    std::puts("PASS OPD2513 Camera RAW10 ISP + v1.2.0 rear AE even-line + 420v 5x5/3DNR denoiser");
    return 0;
}
