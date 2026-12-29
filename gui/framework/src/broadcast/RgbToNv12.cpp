#include "broadcast/RgbToNv12.h"

#include <algorithm>
#include <cstring>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define EVISION_BCAST_NEON 1
#endif

namespace evision::broadcast {
namespace {

inline int clampRange(int value, int lo, int hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

inline int luma(int r, int g, int b)
{
    return 16 + ((66 * r + 129 * g + 25 * b + 128) >> 8);
}

inline int chromaU(int r, int g, int b)
{
    return clampRange(128 + ((-38 * r - 74 * g + 112 * b + 128) >> 8), 16, 240);
}

inline int chromaV(int r, int g, int b)
{
    return clampRange(128 + ((112 * r - 94 * g - 18 * b + 128) >> 8), 16, 240);
}

struct Block {
    int r = 0;
    int g = 0;
    int b = 0;
};

// Average of the four pixels of one chroma block, (sum+2)>>2.
inline Block blockAverage(std::uint32_t p00, std::uint32_t p01,
                          std::uint32_t p10, std::uint32_t p11)
{
    const int r = int((p00 >> 16 & 0xFFu) + (p01 >> 16 & 0xFFu)
                      + (p10 >> 16 & 0xFFu) + (p11 >> 16 & 0xFFu));
    const int g = int((p00 >> 8 & 0xFFu) + (p01 >> 8 & 0xFFu)
                      + (p10 >> 8 & 0xFFu) + (p11 >> 8 & 0xFFu));
    const int b = int((p00 & 0xFFu) + (p01 & 0xFFu) + (p10 & 0xFFu)
                      + (p11 & 0xFFu));
    return Block{(r + 2) >> 2, (g + 2) >> 2, (b + 2) >> 2};
}

inline std::uint32_t loadWord(const std::uint8_t* row, int x)
{
    std::uint32_t word = 0;
    std::memcpy(&word, row + std::size_t(x) * 4, sizeof(word));
    return word;
}

} // namespace

bool rgb32ToNv12Scalar(const std::uint8_t* src, int srcStride, int width,
                       int height, std::uint8_t* dst)
{
    if (src == nullptr || dst == nullptr || !nv12SupportedSize(width, height))
        return false;

    const int chromaHeight = height / 2;
    std::uint8_t* yPlane = dst;
    std::uint8_t* uvPlane = dst + std::size_t(width) * std::size_t(height);

    for (int blockRow = 0; blockRow < chromaHeight; ++blockRow) {
        const std::uint8_t* row0 =
            src + std::size_t(blockRow * 2) * std::size_t(srcStride);
        const std::uint8_t* row1 = row0 + std::size_t(srcStride);
        std::uint8_t* y0 = yPlane + std::size_t(blockRow * 2 * width);
        std::uint8_t* y1 = y0 + width;
        std::uint8_t* uv = uvPlane + std::size_t(blockRow) * std::size_t(width);
        for (int x = 0; x < width; x += 2) {
            const std::uint32_t p00 = loadWord(row0, x);
            const std::uint32_t p01 = loadWord(row0, x + 1);
            const std::uint32_t p10 = loadWord(row1, x);
            const std::uint32_t p11 = loadWord(row1, x + 1);
            const int r00 = int(p00 >> 16 & 0xFFu), g00 = int(p00 >> 8 & 0xFFu),
                      b00 = int(p00 & 0xFFu);
            const int r01 = int(p01 >> 16 & 0xFFu), g01 = int(p01 >> 8 & 0xFFu),
                      b01 = int(p01 & 0xFFu);
            const int r10 = int(p10 >> 16 & 0xFFu), g10 = int(p10 >> 8 & 0xFFu),
                      b10 = int(p10 & 0xFFu);
            const int r11 = int(p11 >> 16 & 0xFFu), g11 = int(p11 >> 8 & 0xFFu),
                      b11 = int(p11 & 0xFFu);
            y0[x] = std::uint8_t(luma(r00, g00, b00));
            y0[x + 1] = std::uint8_t(luma(r01, g01, b01));
            y1[x] = std::uint8_t(luma(r10, g10, b10));
            y1[x + 1] = std::uint8_t(luma(r11, g11, b11));
            const Block avg = blockAverage(p00, p01, p10, p11);
            uv[x] = std::uint8_t(chromaU(avg.r, avg.g, avg.b));
            uv[x + 1] = std::uint8_t(chromaV(avg.r, avg.g, avg.b));
        }
    }
    return true;
}

#ifdef EVISION_BCAST_NEON
namespace {

// Per-pixel luma for 8 pixels of one row (BT.601 limited, coefficients
// 66/129/25; the weighted sum fits in 16 bits).
inline uint8x8_t luma8(const std::uint8_t* rgbRow, int x)
{
    const uint8x8x4_t px = vld4_u8(rgbRow + std::size_t(x) * 4);
    uint16x8_t y = vmulq_n_u16(vmovl_u8(px.val[2]), 66);
    y = vmlaq_n_u16(y, vmovl_u8(px.val[1]), 129);
    y = vmlaq_n_u16(y, vmovl_u8(px.val[0]), 25);
    y = vaddq_u16(y, vdupq_n_u16(128));
    y = vshrq_n_u16(y, 8);
    y = vaddq_u16(y, vdupq_n_u16(16));
    return vmovn_u16(y);
}

// One row-pair (8 pixels wide): Y for both rows and one UV sample per 2x2
// block. `uv` points at the interleaved UV byte for the block at `x`.
inline void convertPairNeon(const std::uint8_t* row0, const std::uint8_t* row1,
                            int x, std::uint8_t* y0, std::uint8_t* y1,
                            std::uint8_t* uv)
{
    const uint8x8x4_t p0 = vld4_u8(row0 + std::size_t(x) * 4);
    const uint8x8x4_t p1 = vld4_u8(row1 + std::size_t(x) * 4);

    vst1_u8(y0 + x, luma8(row0, x));
    vst1_u8(y1 + x, luma8(row1, x));

    // Vertical sums per pixel, then horizontal pair sums = full 2x2 sums.
    const uint16x8_t zero = vdupq_n_u16(0);
    const uint16x8_t rs =
        vpaddq_u16(vaddq_u16(vmovl_u8(p0.val[2]), vmovl_u8(p1.val[2])), zero);
    const uint16x8_t gs =
        vpaddq_u16(vaddq_u16(vmovl_u8(p0.val[1]), vmovl_u8(p1.val[1])), zero);
    const uint16x8_t bs =
        vpaddq_u16(vaddq_u16(vmovl_u8(p0.val[0]), vmovl_u8(p1.val[0])), zero);
    const uint16x8_t two = vdupq_n_u16(2);
    const int32x4_t r = vreinterpretq_s32_u32(
        vmovl_u16(vget_low_u16(vshrq_n_u16(vaddq_u16(rs, two), 2))));
    const int32x4_t g = vreinterpretq_s32_u32(
        vmovl_u16(vget_low_u16(vshrq_n_u16(vaddq_u16(gs, two), 2))));
    const int32x4_t b = vreinterpretq_s32_u32(
        vmovl_u16(vget_low_u16(vshrq_n_u16(vaddq_u16(bs, two), 2))));

    const auto channel = [](int32x4_t rv, int32x4_t gv, int32x4_t bv,
                            int32_t kr, int32_t kg, int32_t kb) {
        int32x4_t acc = vmulq_n_s32(rv, kr);
        acc = vmlaq_n_s32(acc, gv, kg);
        acc = vmlaq_n_s32(acc, bv, kb);
        acc = vaddq_s32(acc, vdupq_n_s32(128));
        acc = vshrq_n_s32(acc, 8);   // arithmetic shift, as the scalar >>
        acc = vaddq_s32(acc, vdupq_n_s32(128));
        acc = vmaxq_s32(acc, vdupq_n_s32(16));
        acc = vminq_s32(acc, vdupq_n_s32(240));
        return vmovn_u32(vreinterpretq_u32_s32(acc));
    };
    const uint16x4_t u = channel(r, g, b, -38, -74, 112);
    const uint16x4_t v = channel(r, g, b, 112, -94, -18);

    // Interleave the four U/V pairs into [U0 V0 U1 V1 U2 V2 U3 V3].
    const uint8x8_t un = vmovn_u16(vcombine_u16(u, u));
    const uint8x8_t vn = vmovn_u16(vcombine_u16(v, v));
    const uint8x8x2_t z = vzip_u8(un, vn);
    vst1_u8(uv, z.val[0]);
}

} // namespace

bool rgb32ToNv12Neon(const std::uint8_t* src, int srcStride, int width,
                     int height, std::uint8_t* dst)
{
    if (src == nullptr || dst == nullptr || !nv12SupportedSize(width, height))
        return false;

    const int chromaHeight = height / 2;
    std::uint8_t* yPlane = dst;
    std::uint8_t* uvPlane = dst + std::size_t(width) * std::size_t(height);
    const int wide = width & ~7;

    for (int blockRow = 0; blockRow < chromaHeight; ++blockRow) {
        const std::uint8_t* row0 =
            src + std::size_t(blockRow * 2) * std::size_t(srcStride);
        const std::uint8_t* row1 = row0 + std::size_t(srcStride);
        std::uint8_t* y0 = yPlane + std::size_t(blockRow * 2 * width);
        std::uint8_t* y1 = y0 + width;
        std::uint8_t* uv = uvPlane + std::size_t(blockRow) * std::size_t(width);
        int x = 0;
        for (; x < wide; x += 8)
            convertPairNeon(row0, row1, x, y0, y1, uv + x);
        // Tail blocks (width not a multiple of 8) through the scalar
        // definition, so both paths agree by construction.
        for (; x < width; x += 2) {
            const std::uint32_t p00 = loadWord(row0, x);
            const std::uint32_t p01 = loadWord(row0, x + 1);
            const std::uint32_t p10 = loadWord(row1, x);
            const std::uint32_t p11 = loadWord(row1, x + 1);
            const int r00 = int(p00 >> 16 & 0xFFu), g00 = int(p00 >> 8 & 0xFFu),
                      b00 = int(p00 & 0xFFu);
            const int r01 = int(p01 >> 16 & 0xFFu), g01 = int(p01 >> 8 & 0xFFu),
                      b01 = int(p01 & 0xFFu);
            const int r10 = int(p10 >> 16 & 0xFFu), g10 = int(p10 >> 8 & 0xFFu),
                      b10 = int(p10 & 0xFFu);
            const int r11 = int(p11 >> 16 & 0xFFu), g11 = int(p11 >> 8 & 0xFFu),
                      b11 = int(p11 & 0xFFu);
            y0[x] = std::uint8_t(luma(r00, g00, b00));
            y0[x + 1] = std::uint8_t(luma(r01, g01, b01));
            y1[x] = std::uint8_t(luma(r10, g10, b10));
            y1[x + 1] = std::uint8_t(luma(r11, g11, b11));
            const Block avg = blockAverage(p00, p01, p10, p11);
            uv[x] = std::uint8_t(chromaU(avg.r, avg.g, avg.b));
            uv[x + 1] = std::uint8_t(chromaV(avg.r, avg.g, avg.b));
        }
    }
    return true;
}
#endif // EVISION_BCAST_NEON

bool rgb32ToNv12(const std::uint8_t* src, int srcStride, int width, int height,
                 std::uint8_t* dst)
{
#ifdef EVISION_BCAST_NEON
    return rgb32ToNv12Neon(src, srcStride, width, height, dst);
#else
    return rgb32ToNv12Scalar(src, srcStride, width, height, dst);
#endif
}

} // namespace evision::broadcast
