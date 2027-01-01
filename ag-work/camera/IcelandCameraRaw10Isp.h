// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C MIPI RAW10 BGGR10 -> BGRA8888 / NV12 (420v) 2x2 ISP, grey-world AWB,
// v1.2.0 arm64 NEON 8-block 420v 5x5 spatial-temporal denoiser (b75c6fc6), and
// rear AE even-line alignment (e12c6b4e) for OPD2513 (IcelandCamera ABI 1).
#pragma once
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kIcelandCamRawW = 1632u,
    kIcelandCamRawH = 1224u,
    kIcelandCamOutW = 816u,
    kIcelandCamOutH = 612u,
    kIcelandCamBlackLevel = 64u, // Standard 10-bit SmartSens OB pedestal (~64/1023)
};

struct IcelandCamAwb {
    uint32_t r_gain_q8; // 8.8 fixed point (256 = 1.0x)
    uint32_t g_gain_q8;
    uint32_t b_gain_q8;
};

static inline struct IcelandCamAwb iceland_cam_awb_daylight(void) {
    // Sensible SC820CS daylight fixed gains (G=1.0, R~1.45, B~1.55)
    return (struct IcelandCamAwb){372u, 256u, 396u};
}

static inline uint16_t iceland_raw10_px(const uint8_t *row, uint32_t x) {
    const uint32_t grp = x >> 2;
    const uint32_t sub = x & 3u;
    const uint8_t hi = row[grp * 5u + sub];
    const uint8_t lo = (uint8_t)((row[grp * 5u + 4u] >> (sub * 2u)) & 3u);
    return (uint16_t)(((uint16_t)hi << 2) | lo);
}

static inline uint8_t iceland_cam_srgb_lut(uint32_t v10) {
    // Fast integer gamma ~1/2.2 approximation mapping 0..1023 -> 0..255
    if (v10 >= 1023u) return 255u;
    // sqrt(v10 * 65536 / 1023) approximates gamma 2.0 cleanly without FP
    uint32_t x = (v10 * 65535u) / 1023u;
    uint32_t r = 0u, bit = 1u << 14;
    while (bit > x) bit >>= 2;
    while (bit != 0u) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (r > 255u) ? 255u : (uint8_t)r;
}

static inline uint32_t iceland_sub_bl(uint16_t raw) {
    return (raw > kIcelandCamBlackLevel) ? (uint32_t)(raw - kIcelandCamBlackLevel) : 0u;
}

// Compute grey-world AWB gains clamped to [0.75x, 2.5x] with 1/8 temporal smoothing.
static inline void iceland_cam_update_awb(
    struct IcelandCamAwb *awb,
    uint64_t sum_r,
    uint64_t sum_g,
    uint64_t sum_b)
{
    if (!awb || sum_g < 1024u || sum_r < 256u || sum_b < 256u) return;
    uint32_t rg = (uint32_t)((sum_g * 256ULL) / sum_r);
    uint32_t bg = (uint32_t)((sum_g * 256ULL) / sum_b);
    if (rg < 192u) rg = 192u;
    if (rg > 640u) rg = 640u;
    if (bg < 192u) bg = 192u;
    if (bg > 640u) bg = 640u;
    awb->r_gain_q8 = (awb->r_gain_q8 * 7u + rg) / 8u;
    awb->g_gain_q8 = 256u;
    awb->b_gain_q8 = (awb->b_gain_q8 * 7u + bg) / 8u;
}

// Convert MIPI BGGR10 (raw_w x raw_h, raw_stride) to 2x2-downsampled BGRA8888 (out_w = raw_w/2, out_h = raw_h/2).
static inline bool iceland_cam_debayer_bgra(
    const uint8_t *raw,
    uint32_t raw_w,
    uint32_t raw_h,
    uint32_t raw_stride,
    uint8_t *bgra,
    uint32_t bgra_stride,
    struct IcelandCamAwb *awb,
    bool update_awb)
{
    if (!raw || !bgra || !awb || (raw_w & 3u) != 0u || (raw_h & 1u) != 0u) return false;
    const uint32_t min_bpl = (raw_w * 10u) / 8u;
    const uint32_t out_w = raw_w / 2u, out_h = raw_h / 2u;
    if (raw_stride < min_bpl || bgra_stride < out_w * 4u) return false;

    const uint32_t rg = awb->r_gain_q8, gg = awb->g_gain_q8, bg = awb->b_gain_q8;
    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;

    for (uint32_t y = 0; y < out_h; ++y) {
        const uint8_t *r0 = raw + (size_t)(2u * y) * raw_stride;
        const uint8_t *r1 = r0 + raw_stride;
        uint8_t *dst = bgra + (size_t)y * bgra_stride;
        for (uint32_t x = 0; x < out_w; ++x) {
            // BGGR: even row = B, G; odd row = G, R
            const uint32_t b0 = iceland_sub_bl(iceland_raw10_px(r0, 2u * x));
            const uint32_t g0 = iceland_sub_bl(iceland_raw10_px(r0, 2u * x + 1u));
            const uint32_t g1 = iceland_sub_bl(iceland_raw10_px(r1, 2u * x));
            const uint32_t r  = iceland_sub_bl(iceland_raw10_px(r1, 2u * x + 1u));
            const uint32_t g  = (g0 + g1) >> 1;

            if ((x & 3u) == 0u && (y & 3u) == 0u) {
                sum_r += r;
                sum_g += g;
                sum_b += b0;
            }
            const uint32_t rs = (r * rg) >> 8;
            const uint32_t gs = (g * gg) >> 8;
            const uint32_t bs = (b0 * bg) >> 8;
            dst[x * 4u + 0u] = iceland_cam_srgb_lut(bs);
            dst[x * 4u + 1u] = iceland_cam_srgb_lut(gs);
            dst[x * 4u + 2u] = iceland_cam_srgb_lut(rs);
            dst[x * 4u + 3u] = 0xffu;
        }
    }
    if (update_awb) iceland_cam_update_awb(awb, sum_r, sum_g, sum_b);
    return true;
}

// Convert MIPI BGGR10 (raw_w x raw_h) to BT.709 video-range NV12 (420v) of size (raw_w/2 x raw_h/2).
static inline bool iceland_cam_debayer_nv12(
    const uint8_t *raw,
    uint32_t raw_w,
    uint32_t raw_h,
    uint32_t raw_stride,
    uint8_t *y_plane,
    uint32_t y_stride,
    uint8_t *uv_plane,
    uint32_t uv_stride,
    struct IcelandCamAwb *awb,
    bool update_awb)
{
    if (!raw || !y_plane || !uv_plane || !awb || (raw_w & 3u) != 0u || (raw_h & 3u) != 0u) return false;
    const uint32_t min_bpl = (raw_w * 10u) / 8u;
    const uint32_t out_w = raw_w / 2u, out_h = raw_h / 2u;
    if (raw_stride < min_bpl || y_stride < out_w || uv_stride < out_w) return false;

    const uint32_t rg = awb->r_gain_q8, gg = awb->g_gain_q8, bg = awb->b_gain_q8;
    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;

    for (uint32_t cy = 0; cy < out_h / 2u; ++cy) {
        uint8_t *uv = uv_plane + (size_t)cy * uv_stride;
        for (uint32_t cx = 0; cx < out_w / 2u; ++cx) {
            uint32_t acc_r = 0, acc_g = 0, acc_b = 0;
            for (uint32_t dy = 0; dy < 2u; ++dy) {
                const uint32_t oy = cy * 2u + dy;
                const uint8_t *r0 = raw + (size_t)(2u * oy) * raw_stride;
                const uint8_t *r1 = r0 + raw_stride;
                uint8_t *yp = y_plane + (size_t)oy * y_stride;
                for (uint32_t dx = 0; dx < 2u; ++dx) {
                    const uint32_t ox = cx * 2u + dx;
                    const uint32_t b0 = iceland_sub_bl(iceland_raw10_px(r0, 2u * ox));
                    const uint32_t g0 = iceland_sub_bl(iceland_raw10_px(r0, 2u * ox + 1u));
                    const uint32_t g1 = iceland_sub_bl(iceland_raw10_px(r1, 2u * ox));
                    const uint32_t r  = iceland_sub_bl(iceland_raw10_px(r1, 2u * ox + 1u));
                    const uint32_t g  = (g0 + g1) >> 1;
                    if (dx == 0u && dy == 0u && (cx & 1u) == 0u && (cy & 1u) == 0u) {
                        sum_r += r; sum_g += g; sum_b += b0;
                    }
                    const uint32_t R = iceland_cam_srgb_lut((r * rg) >> 8);
                    const uint32_t G = iceland_cam_srgb_lut((g * gg) >> 8);
                    const uint32_t B = iceland_cam_srgb_lut((b0 * bg) >> 8);
                    // BT.709 video range Y = 16 + (47*R + 157*G + 16*B) / 256
                    uint32_t Y = 16u + ((47u * R + 157u * G + 16u * B + 128u) >> 8);
                    if (Y > 235u) Y = 235u;
                    yp[ox] = (uint8_t)Y;
                    acc_r += R; acc_g += G; acc_b += B;
                }
            }
            const int32_t R = (int32_t)(acc_r >> 2);
            const int32_t G = (int32_t)(acc_g >> 2);
            const int32_t B = (int32_t)(acc_b >> 2);
            int32_t Cb = 128 + ((-26 * R - 86 * G + 112 * B + 128) >> 8);
            int32_t Cr = 128 + ((112 * R - 102 * G - 10 * B + 128) >> 8);
            if (Cb < 16) Cb = 16; else if (Cb > 240) Cb = 240;
            if (Cr < 16) Cr = 16; else if (Cr > 240) Cr = 240;
            uv[cx * 2u + 0u] = (uint8_t)Cb;
            uv[cx * 2u + 1u] = (uint8_t)Cr;
        }
    }
    if (update_awb) iceland_cam_update_awb(awb, sum_r, sum_g, sum_b);
    return true;
}

// -----------------------------------------------------------------------------
// v1.2.0 (e12c6b4e): Auto-Exposure split applying sensor exposure_step (e.g., rear
// SC1300CS even-line alignment = 2) BEFORE computing gain so bright scenes keep target EV.
// -----------------------------------------------------------------------------
struct IcelandCamAeSensor {
    uint32_t exposure_min;   // minimum exposure lines (>= 1)
    uint32_t exposure_step;  // 2 for rear even-line sensors (SC1300CS), 1 for front (SC820CS)
    uint32_t gain_one;       // 1.0x gain in fixed-point (e.g. 1024)
    uint32_t gain_max;       // maximum gain in fixed-point (e.g. 16384)
};

static inline bool iceland_cam_ae_split(
    const struct IcelandCamAeSensor *s,
    uint32_t e_max,
    uint64_t ev,
    uint32_t *out_e,
    uint32_t *out_g,
    uint32_t band_lines)
{
    if (!s || !out_e || !out_g || !s->exposure_step || !s->gain_one || e_max < s->exposure_min) return false;
    const uint32_t e_min = s->exposure_min ? s->exposure_min : 1u;
    uint64_t x = (ev + (uint64_t)(s->gain_one / 2u)) / (uint64_t)s->gain_one;
    if (x < e_min) x = e_min;
    if (x > e_max) x = e_max;
    if (band_lines > 0u) {
        if (x >= band_lines) {
            uint64_t k = x / band_lines;
            if (k == 0u) k = 1u;
            x = k * band_lines;
        } else if (x * 6u >= (uint64_t)band_lines * 5u) {
            x = band_lines;
        }
    }
    x -= x % s->exposure_step;
    if (x < e_min) {
        x = ((uint64_t)e_min + s->exposure_step - 1u) / s->exposure_step * s->exposure_step;
    }
    if (x == 0u) x = s->exposure_step;
    if (x > e_max) x = e_max - (e_max % s->exposure_step);
    if (x == 0u) return false;
    uint64_t y = ev / x + ((ev % x) >= ((x + 1u) / 2u) ? 1u : 0u);
    if (y < s->gain_one) y = s->gain_one;
    if (y > s->gain_max) y = s->gain_max;
    *out_e = (uint32_t)x;
    *out_g = (uint32_t)y;
    return true;
}

// -----------------------------------------------------------------------------
// v1.2.0 (b75c6fc6): 13-tap 5x5 diamond spatial Sigma + coherent 2x2 temporal 3DNR
// for 420v (NV12) frames, with arm64 NEON 8-block vectorization for interior blocks.
// -----------------------------------------------------------------------------
struct IcelandCamDenoiseJob {
    const uint8_t *tmpY;
    const uint8_t *tmpUV;
    uint8_t       *prevY;
    uint8_t       *prevUV;
    uint8_t       *dstY;
    uint8_t       *dstUV;
    size_t         strideY;
    size_t         strideUV;
    uint32_t       dstW;
    uint32_t       dstH;
    int32_t        ySpatialThresh;
    int32_t        uvSpatialThresh;
    int32_t        uvLumaGate;
    int32_t        blkThresh;
    int32_t        blkKnee;
    int32_t        sadThresh;
    int32_t        pixThresh;
    int32_t        uvTempThresh;
    int32_t        yMaxAlpha;
    int32_t        uvMaxAlpha;
    int32_t        yBlkSlope;
    int32_t        uvBlkSlope;
    int            prevValid;
};

static inline int32_t iceland_cam_abs_i32(int32_t v) { return v < 0 ? -v : v; }

static inline uint8_t iceland_cam_clamp_u8(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return (uint8_t)lo;
    if (v > hi) return (uint8_t)hi;
    return (uint8_t)v;
}

static inline void iceland_cam_denoise_fill_params(struct IcelandCamDenoiseJob *job, uint32_t noise_level) {
    if (!job) return;
    if (noise_level > 256u) noise_level = 256u;
    const int32_t nl = (int32_t)noise_level;
    job->ySpatialThresh  = 6 + ((18 * nl) >> 8);
    job->uvSpatialThresh = 10 + ((26 * nl) >> 8);
    job->uvLumaGate      = 16 + ((24 * nl) >> 8);
    job->blkThresh       = 16 + ((20 * nl) >> 8);
    job->blkKnee         = job->blkThresh / 3;
    job->sadThresh       = 20 + ((28 * nl) >> 8);
    job->pixThresh       = 10 + ((8 * nl) >> 8);
    job->uvTempThresh    = 10 + ((10 * nl) >> 8);
    job->yMaxAlpha       = (128 * nl) >> 8;
    job->uvMaxAlpha      = (144 * nl) >> 8;
    const int32_t denom  = (job->blkThresh > job->blkKnee) ? (job->blkThresh - job->blkKnee) : 1;
    job->yBlkSlope       = (job->yMaxAlpha << 8) / denom;
    job->uvBlkSlope      = (job->uvMaxAlpha << 8) / denom;
}

static inline int32_t iceland_cam_sigma_y5(const uint8_t *srcM2, const uint8_t *srcM1, const uint8_t *src,
                                           const uint8_t *srcP1, const uint8_t *srcP2,
                                           uint32_t x, int32_t thresh, const uint16_t recip[21])
{
    const int32_t c = src[x];
    int32_t sum = c * 4;
    int32_t wSum = 4;
    int32_t n, m;
    n = src[x - 1u];   m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
    n = src[x + 1u];   m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
    n = srcM1[x];      m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
    n = srcP1[x];      m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? (n << 1) : 0; wSum += (m << 1);
    n = srcM1[x - 1u]; m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = srcM1[x + 1u]; m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = srcP1[x - 1u]; m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = srcP1[x + 1u]; m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = src[x - 2u];   m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = src[x + 2u];   m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = srcM2[x];      m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    n = srcP2[x];      m = (iceland_cam_abs_i32(n - c) <= thresh); sum += m ? n : 0;        wSum += m;
    return (sum * (int32_t)recip[wSum] + 16384) >> 15;
}

#if defined(__aarch64__)
static inline uint16x8_t iceland_cam_normalize8(uint16x8_t sum, uint16x8_t inv) {
    uint32x4_t lo = vmull_u16(vget_low_u16(sum), vget_low_u16(inv));
    uint32x4_t hi = vmull_high_u16(sum, inv);
    return vcombine_u16(vrshrn_n_u32(lo, 15), vrshrn_n_u32(hi, 15));
}

static inline uint8x16_t iceland_cam_sigma16(const uint8_t *src, const uint8_t *luma, ptrdiff_t stride,
                                             int threshold, int gate, const uint16_t *recip)
{
    const ptrdiff_t dx = luma ? 2 : 1;
    const ptrdiff_t x[12] = {-dx, dx, 0, 0, -dx, dx, -dx, dx, -2 * dx, 2 * dx, 0, 0};
    const ptrdiff_t y[12] = {0, 0, -1, 1, -1, -1, 1, 1, 0, 0, -2, 2};
    const uint8x16_t center = vld1q_u8(src), own = luma ? vld1q_u8(luma) : center;
    uint8x16_t weights = vdupq_n_u8(4);
    uint16x8_t lo = vmull_u8(vget_low_u8(center), vget_low_u8(weights));
    uint16x8_t hi = vmull_high_u8(center, weights);
    for (int i = 0; i < 12; ++i) {
        uint8x16_t n = vld1q_u8(src + y[i] * stride + x[i]);
        uint8x16_t accept = vcleq_u8(vabdq_u8(center, n), vdupq_n_u8((uint8_t)threshold));
        if (luma) {
            uint8x16_t yn = vld1q_u8(luma + y[i] * 2 * stride + x[i]);
            uint8x16_t pass = vcleq_u8(vabdq_u8(own, yn), vdupq_n_u8((uint8_t)gate));
            accept = vandq_u8(vandq_u8(accept, vrev16q_u8(accept)), vtrn1q_u8(pass, pass));
        }
        uint8x16_t wt = vandq_u8(accept, vdupq_n_u8((uint8_t)(i < 4 ? 2 : 1)));
        weights = vaddq_u8(weights, wt);
        lo = vmlal_u8(lo, vget_low_u8(n), vget_low_u8(wt));
        hi = vmlal_high_u8(hi, n, wt);
    }
    uint8x16x2_t table = vld2q_u8((const uint8_t *)(recip + 5));
    uint8x16_t index = vsubq_u8(weights, vdupq_n_u8(5));
    uint8x16_t low = vqtbl1q_u8(table.val[0], index);
    uint8x16_t high = vqtbl1q_u8(table.val[1], index);
    lo = iceland_cam_normalize8(lo, vreinterpretq_u16_u8(vzip1q_u8(low, high)));
    hi = iceland_cam_normalize8(hi, vreinterpretq_u16_u8(vzip2q_u8(low, high)));
    return vbslq_u8(vceqq_u8(weights, vdupq_n_u8(4)), center, vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
}

static inline uint8x16_t iceland_cam_block_alpha(const struct IcelandCamDenoiseJob *job, uint16x8_t diff,
                                                 uint16x8_t valid, int maximum, int slope)
{
    uint16x8_t ramp = vqsubq_u16(vdupq_n_u16((uint16_t)job->blkThresh), diff);
    uint16x8_t alpha = vbslq_u16(vcleq_u16(diff, vdupq_n_u16((uint16_t)job->blkKnee)),
                                 vdupq_n_u16((uint16_t)maximum),
                                 vshrq_n_u16(vmulq_n_u16(ramp, (uint16_t)slope), 8));
    uint8x8_t a = vmovn_u16(vandq_u16(valid, alpha));
    return vcombine_u8(vzip1_u8(a, a), vzip2_u8(a, a));
}

static inline uint8x16_t iceland_cam_blend16(uint8x16_t current, uint8x16_t previous, uint8x16_t alpha) {
    uint16x8_t lo = vshll_n_u8(vget_low_u8(current), 8);
    uint16x8_t hi = vshll_high_n_u8(current, 8);
    lo = vmlsl_u8(lo, vget_low_u8(current), vget_low_u8(alpha));
    hi = vmlsl_high_u8(hi, current, alpha);
    lo = vmlal_u8(lo, vget_low_u8(previous), vget_low_u8(alpha));
    hi = vmlal_high_u8(hi, previous, alpha);
    return vcombine_u8(vrshrn_n_u16(lo, 8), vrshrn_n_u16(hi, 8));
}

static inline void iceland_cam_denoise8_neon(const struct IcelandCamDenoiseJob *job,
                                             const uint8_t *y, const uint8_t *uv,
                                             uint8_t *prev, uint8_t *prevUv,
                                             uint8_t *dst, uint8_t *dstUv,
                                             const uint16_t *recip)
{
    const ptrdiff_t w = (ptrdiff_t)job->dstW;
    uint8x16_t a = iceland_cam_sigma16(y, NULL, w, job->ySpatialThresh, 0, recip);
    uint8x16_t b = iceland_cam_sigma16(y + w, NULL, w, job->ySpatialThresh, 0, recip);
    uint8x16_t c = iceland_cam_sigma16(uv, y, w, job->uvSpatialThresh, job->uvLumaGate, recip);
    if (job->prevValid) {
        uint8x16_t pa = vld1q_u8(prev), pb = vld1q_u8(prev + w), pc = vld1q_u8(prevUv);
        uint8x16_t da = vabdq_u8(a, pa), db = vabdq_u8(b, pb), dc = vabdq_u8(c, pc);
        uint16x8_t sad = vpadalq_u8(vpaddlq_u8(da), db);
        uint16x8_t diff = vabdq_u16(vpadalq_u8(vpaddlq_u8(a), b), vpadalq_u8(vpaddlq_u8(pa), pb));
        uint16x8_t valid = vandq_u16(vcltq_u16(diff, vdupq_n_u16((uint16_t)job->blkThresh)),
                                     vcltq_u16(sad, vdupq_n_u16((uint16_t)job->sadThresh)));
        uint8x16_t ay = iceland_cam_block_alpha(job, diff, valid, job->yMaxAlpha, job->yBlkSlope);
        uint8x16_t ac = iceland_cam_block_alpha(job, diff, valid, job->uvMaxAlpha, job->uvBlkSlope);
        uint8x16_t limit = vdupq_n_u8((uint8_t)job->pixThresh);
        a = iceland_cam_blend16(a, pa, vandq_u8(ay, vcltq_u8(da, limit)));
        b = iceland_cam_blend16(b, pb, vandq_u8(ay, vcltq_u8(db, limit)));
        dc = vmaxq_u8(dc, vrev16q_u8(dc));
        c = iceland_cam_blend16(c, pc, vandq_u8(ac, vcltq_u8(dc, vdupq_n_u8((uint8_t)job->uvTempThresh))));
    }
    a = vmaxq_u8(vdupq_n_u8(16), vminq_u8(a, vdupq_n_u8(235)));
    b = vmaxq_u8(vdupq_n_u8(16), vminq_u8(b, vdupq_n_u8(235)));
    c = vmaxq_u8(vdupq_n_u8(16), vminq_u8(c, vdupq_n_u8(240)));
    vst1q_u8(prev, a);
    vst1q_u8(prev + w, b);
    vst1q_u8(prevUv, c);
    vst1q_u8(dst, a);
    vst1q_u8(dst + job->strideY, b);
    vst1q_u8(dstUv, c);
}
#endif

static inline void iceland_cam_denoise_blocks(const struct IcelandCamDenoiseJob *job, uint32_t by0, uint32_t by1) {
    if (!job || !job->tmpY || !job->tmpUV || !job->prevY || !job->prevUV || !job->dstY || !job->dstUV) return;
    if ((job->dstW & 1u) != 0u || (job->dstH & 1u) != 0u || job->dstW < 4u || job->dstH < 4u) return;

    static const uint16_t kRecipQ15[21] = {
        0,    32768, 16384, 10923, 8192, 6554, 5461, 4681, 4096, 3641, 3277,
        2979, 2731,  2521,  2341,  2185, 2048, 1928, 1820, 1725, 1638,
    };
    const uint32_t w = job->dstW;
    const uint32_t h = job->dstH;
    const uint32_t uvW = w / 2u;
    const uint32_t uvH = h / 2u;
    if (by1 > uvH) by1 = uvH;

    for (uint32_t by = by0; by < by1; ++by) {
        const uint32_t oy0 = by * 2u;
        const uint32_t oy1 = oy0 + 1u;
        const uint8_t *s0   = job->tmpY + (size_t)oy0 * w;
        const uint8_t *s1   = s0 + w;
        const uint8_t *s0M1 = (oy0 > 0u) ? (s0 - w) : s0;
        const uint8_t *s0M2 = (oy0 > 1u) ? (s0 - (size_t)2u * w) : s0M1;
        const uint8_t *s1P1 = (oy1 + 1u < h) ? (s1 + w) : s1;
        const uint8_t *s1P2 = (oy1 + 2u < h) ? (s1 + (size_t)2u * w) : s1P1;
        uint8_t *pY0 = job->prevY + (size_t)oy0 * w;
        uint8_t *pY1 = pY0 + w;
        uint8_t *dY0 = job->dstY + (size_t)oy0 * job->strideY;
        uint8_t *dY1 = job->dstY + (size_t)oy1 * job->strideY;

        const uint8_t *uv0  = job->tmpUV + (size_t)by * w;
        const uint8_t *uvM1 = (by > 0u) ? (uv0 - w) : uv0;
        const uint8_t *uvP1 = (by + 1u < uvH) ? (uv0 + w) : uv0;
        const uint8_t *uvM2 = (by > 1u) ? (uv0 - (size_t)2u * w) : uvM1;
        const uint8_t *uvP2 = (by + 2u < uvH) ? (uv0 + (size_t)2u * w) : uvP1;
        const uint8_t *yM1  = (by > 0u) ? (s0 - (size_t)2u * w) : s0;
        const uint8_t *yP1  = (by + 1u < uvH) ? (s0 + (size_t)2u * w) : s0;
        const uint8_t *yM2  = (by > 1u) ? (s0 - (size_t)4u * w) : yM1;
        const uint8_t *yP2  = (by + 2u < uvH) ? (s0 + (size_t)4u * w) : yP1;
        uint8_t *prevUv = job->prevUV + (size_t)by * w;
        uint8_t *dstUv  = job->dstUV + (size_t)by * job->strideUV;

        const int innerY0  = (oy0 >= 2u && oy0 + 2u < h);
        const int innerY1  = (oy1 >= 2u && oy1 + 2u < h);
        const int innerUvY = (by >= 2u && by + 2u < uvH);

        for (uint32_t bx = 0u; bx < uvW; ++bx) {
            const uint32_t ox0 = bx * 2u;
            const uint32_t ox1 = ox0 + 1u;

#if defined(__aarch64__)
            if (innerUvY && bx >= 2u && uvW - bx >= 10u) {
                iceland_cam_denoise8_neon(job, s0 + ox0, uv0 + ox0, pY0 + ox0, prevUv + ox0,
                                          dY0 + ox0, dstUv + ox0, kRecipQ15);
                bx += 7u;
                continue;
            }
#endif
            const int32_t y00 = (innerY0 && ox0 >= 2u && ox0 + 2u < w)
                                    ? iceland_cam_sigma_y5(s0M2, s0M1, s0, s1, s1P1, ox0, job->ySpatialThresh, kRecipQ15)
                                    : s0[ox0];
            const int32_t y01 = (innerY0 && ox1 >= 2u && ox1 + 2u < w)
                                    ? iceland_cam_sigma_y5(s0M2, s0M1, s0, s1, s1P1, ox1, job->ySpatialThresh, kRecipQ15)
                                    : s0[ox1];
            const int32_t y10 = (innerY1 && ox0 >= 2u && ox0 + 2u < w)
                                    ? iceland_cam_sigma_y5(s0M1, s0, s1, s1P1, s1P2, ox0, job->ySpatialThresh, kRecipQ15)
                                    : s1[ox0];
            const int32_t y11 = (innerY1 && ox1 >= 2u && ox1 + 2u < w)
                                    ? iceland_cam_sigma_y5(s0M1, s0, s1, s1P1, s1P2, ox1, job->ySpatialThresh, kRecipQ15)
                                    : s1[ox1];

            const int32_t cCb = uv0[ox0];
            const int32_t cCr = uv0[ox1];
            const int32_t yc  = s0[ox0];
            int32_t cb2d = cCb, cr2d = cCr;
            if (innerUvY && bx >= 2u && bx + 2u < uvW) {
                int32_t sumCb = cCb * 4, sumCr = cCr * 4, wSum = 4;
                const uint8_t *uPtrs[12] = {
                    uv0 + ox0 - 2u,  uv0 + ox0 + 2u,  uvM1 + ox0,      uvP1 + ox0,
                    uvM1 + ox0 - 2u, uvM1 + ox0 + 2u, uvP1 + ox0 - 2u, uvP1 + ox0 + 2u,
                    uv0 + ox0 - 4u,  uv0 + ox0 + 4u,  uvM2 + ox0,      uvP2 + ox0,
                };
                const uint8_t yVals[12] = {
                    s0[ox0 - 2u],  s0[ox0 + 2u],  yM1[ox0],      yP1[ox0],
                    yM1[ox0 - 2u], yM1[ox0 + 2u], yP1[ox0 - 2u], yP1[ox0 + 2u],
                    s0[ox0 - 4u],  s0[ox0 + 4u],  yM2[ox0],      yP2[ox0],
                };
                static const int32_t kDW[12] = {2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1};
                for (int i = 0; i < 12; ++i) {
                    const int32_t nCb = uPtrs[i][0];
                    const int32_t nCr = uPtrs[i][1];
                    const int32_t ok = (int32_t)(iceland_cam_abs_i32(nCb - cCb) <= job->uvSpatialThresh) &
                                       (int32_t)(iceland_cam_abs_i32(nCr - cCr) <= job->uvSpatialThresh) &
                                       (int32_t)(iceland_cam_abs_i32((int32_t)yVals[i] - yc) <= job->uvLumaGate);
                    const int32_t wt = ok ? kDW[i] : 0;
                    sumCb += nCb * wt;
                    sumCr += nCr * wt;
                    wSum  += wt;
                }
                const int32_t inv = (int32_t)kRecipQ15[wSum];
                cb2d = (sumCb * inv + 16384) >> 15;
                cr2d = (sumCr * inv + 16384) >> 15;
            }

            int32_t out00 = y00, out01 = y01, out10 = y10, out11 = y11;
            int32_t cbOut = cb2d, crOut = cr2d;
            if (job->prevValid) {
                const int32_t q00 = pY0[ox0], q01 = pY0[ox1], q10 = pY1[ox0], q11 = pY1[ox1];
                const int32_t d00 = iceland_cam_abs_i32(y00 - q00);
                const int32_t d01 = iceland_cam_abs_i32(y01 - q01);
                const int32_t d10 = iceland_cam_abs_i32(y10 - q10);
                const int32_t d11 = iceland_cam_abs_i32(y11 - q11);
                const int32_t sad = d00 + d01 + d10 + d11;
                const int32_t sumDiff = iceland_cam_abs_i32((y00 + y01 + y10 + y11) - (q00 + q01 + q10 + q11));
                if (sumDiff < job->blkThresh && sad < job->sadThresh) {
                    const int32_t aY = (sumDiff <= job->blkKnee)
                                           ? job->yMaxAlpha
                                           : (((job->blkThresh - sumDiff) * job->yBlkSlope) >> 8);
                    if (d00 < job->pixThresh) out00 = ((256 - aY) * y00 + aY * q00 + 128) >> 8;
                    if (d01 < job->pixThresh) out01 = ((256 - aY) * y01 + aY * q01 + 128) >> 8;
                    if (d10 < job->pixThresh) out10 = ((256 - aY) * y10 + aY * q10 + 128) >> 8;
                    if (d11 < job->pixThresh) out11 = ((256 - aY) * y11 + aY * q11 + 128) >> 8;

                    const int32_t pCb = prevUv[ox0];
                    const int32_t pCr = prevUv[ox1];
                    const int32_t dCb = iceland_cam_abs_i32(cb2d - pCb);
                    const int32_t dCr = iceland_cam_abs_i32(cr2d - pCr);
                    const int32_t dC  = dCb > dCr ? dCb : dCr;
                    if (dC < job->uvTempThresh) {
                        const int32_t aU = (sumDiff <= job->blkKnee)
                                               ? job->uvMaxAlpha
                                               : (((job->blkThresh - sumDiff) * job->uvBlkSlope) >> 8);
                        cbOut = ((256 - aU) * cb2d + aU * pCb + 128) >> 8;
                        crOut = ((256 - aU) * cr2d + aU * pCr + 128) >> 8;
                    }
                }
            }

            const uint8_t c00 = iceland_cam_clamp_u8(out00, 16, 235);
            const uint8_t c01 = iceland_cam_clamp_u8(out01, 16, 235);
            const uint8_t c10 = iceland_cam_clamp_u8(out10, 16, 235);
            const uint8_t c11 = iceland_cam_clamp_u8(out11, 16, 235);
            pY0[ox0] = c00; pY0[ox1] = c01; pY1[ox0] = c10; pY1[ox1] = c11;
            dY0[ox0] = c00; dY0[ox1] = c01; dY1[ox0] = c10; dY1[ox1] = c11;

            const uint8_t cbClamped = iceland_cam_clamp_u8(cbOut, 16, 240);
            const uint8_t crClamped = iceland_cam_clamp_u8(crOut, 16, 240);
            prevUv[ox0] = cbClamped;
            prevUv[ox1] = crClamped;
            dstUv[ox0]  = cbClamped;
            dstUv[ox1]  = crClamped;
        }
    }
}

#ifdef __cplusplus
}
#endif
