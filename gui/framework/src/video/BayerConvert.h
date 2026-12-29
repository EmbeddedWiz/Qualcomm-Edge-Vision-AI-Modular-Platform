#pragma once
// ------------------------------------------------------------------ #
// Bayer RAW -> RGB engine.
//
// The reference arithmetic: black pedestal, per-frame AGC shift, bilinear
// RGGB demosaic, fixed white balance, 2.2 tone curve. The scalar code is
// the definition; the AArch64 NEON path must reproduce it exactly (the
// test suite compares both on synthetic rows). Qt-free on purpose, so the
// conversion can be unit-tested without a camera: gui/tests/
// test_bayer_convert.cpp.
//
// Output is one 0xFFRRGGBB word per pixel (QImage::Format_RGB32 layout).
// The sensor code is kept in 16-bit lanes through unpack, demosaic and
// white balance; only the final tone-curve step is 8 bit, which is all
// the screen and the models consume.
// ------------------------------------------------------------------ #
#include <cstddef>
#include <cstdint>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace evision::bayer {

inline int clampCoord(int value, int limit)
{
    if (value < 0)
        return 0;
    if (value >= limit)
        return limit - 1;
    return value;
}

inline std::uint16_t sampleAt(const std::uint16_t* lanes, int width,
                              int height, int x, int y)
{
    return lanes[static_cast<std::size_t>(clampCoord(y, height)) * width
                 + static_cast<std::size_t>(clampCoord(x, width))];
}

inline std::uint16_t average2(unsigned a, unsigned b)
{
    return static_cast<std::uint16_t>((a + b) >> 1);
}

inline std::uint16_t average4(unsigned a, unsigned b, unsigned c, unsigned d)
{
    return average2(average2(a, b), average2(c, d));
}

// Pedestal in the sensor's own code range (16 in 8-bit = 64 in 10-bit),
// AGC shift in the same range, clamped to the depth's maximum.
inline void storeSample(std::uint16_t* dst, int x, unsigned value,
                        unsigned black, unsigned shift, unsigned maxValue)
{
    unsigned sample = value > black ? value - black : 0U;
    sample <<= shift;
    dst[x] = static_cast<std::uint16_t>(sample > maxValue ? maxValue : sample);
}

// MIPI CSI-2 RAW10: 4 pixels in 5 bytes — the first four bytes carry the
// top 8 bits of pixels 4k..4k+3, the fifth byte the 2 LOW bits of each
// (pixel x bits are at offset 2*(x%4)). Both halves are kept.
inline void unpackRow10Scalar(const std::uint8_t* src, std::uint16_t* dst,
                              int count, unsigned black, unsigned shift,
                              unsigned maxValue)
{
    for (int x = 0; x < count; ++x) {
        const unsigned inGroup = static_cast<unsigned>(x) & 3U;
        const std::size_t base = static_cast<std::size_t>(x / 4) * 5U;
        const unsigned hi = src[base + inGroup];
        const unsigned lo = (src[base + 4U] >> (2U * inGroup)) & 3U;
        storeSample(dst, x, (hi << 2) | lo, black, shift, maxValue);
    }
}

#if defined(__aarch64__)
// 8 pixels (two 5-byte groups) per iteration. The 16-byte load reads up
// to 6 bytes past the last group of the row, so the caller passes the
// row stride (>= RAW10 row bytes) and the bulk loop stops before it.
inline void unpackRow10Neon(const std::uint8_t* src, std::uint16_t* dst,
                            int count, std::size_t strideBytes,
                            unsigned black, unsigned shift, unsigned maxValue)
{
    static const std::uint8_t kHi[8] = {0, 1, 2, 3, 5, 6, 7, 8};
    static const std::uint8_t kLo[8] = {4, 4, 4, 4, 9, 9, 9, 9};
    static const std::int16_t kLoShift[8] = {0, -2, -4, -6, 0, -2, -4, -6};

    const uint8x8_t hiIdx = vld1_u8(kHi);
    const uint8x8_t loIdx = vld1_u8(kLo);
    const int16x8_t loShift = vld1q_s16(kLoShift);
    const uint16x8_t blackVec = vdupq_n_u16(static_cast<std::uint16_t>(black));
    const uint16x8_t maxVec = vdupq_n_u16(static_cast<std::uint16_t>(maxValue));
    const uint16x8_t mask3 = vdupq_n_u16(3U);
    const int16x8_t shiftVec = vdupq_n_s16(static_cast<std::int16_t>(shift));

    int x = 0;
    std::size_t off = 0;
    while (x + 8 <= count && off + 16 <= strideBytes) {
        const uint8x16_t raw = vld1q_u8(src + off);
        const uint8x8x2_t tbl = {{vget_low_u8(raw), vget_high_u8(raw)}};
        const uint16x8_t hi = vmovl_u8(vtbl2_u8(tbl, hiIdx));
        uint16x8_t lo = vmovl_u8(vtbl2_u8(tbl, loIdx));
        lo = vandq_u16(vshlq_u16(lo, loShift), mask3);
        uint16x8_t val = vorrq_u16(vshlq_n_u16(hi, 2), lo);
        val = vqsubq_u16(val, blackVec);
        val = vshlq_u16(val, shiftVec);
        val = vminq_u16(val, maxVec);
        vst1q_u16(dst + x, val);
        x += 8;
        off += 10;
    }
    for (; x < count; ++x) {
        const unsigned inGroup = static_cast<unsigned>(x) & 3U;
        const std::size_t base = static_cast<std::size_t>(x / 4) * 5U;
        const unsigned hi = src[base + inGroup];
        const unsigned lo = (src[base + 4U] >> (2U * inGroup)) & 3U;
        storeSample(dst, x, (hi << 2) | lo, black, shift, maxValue);
    }
}
#endif

inline void unpackRow10(const std::uint8_t* src, std::uint16_t* dst, int count,
                        std::size_t strideBytes, unsigned black,
                        unsigned shift, unsigned maxValue)
{
#if defined(__aarch64__)
    unpackRow10Neon(src, dst, count, strideBytes, black, shift, maxValue);
#else
    (void)strideBytes;
    unpackRow10Scalar(src, dst, count, black, shift, maxValue);
#endif
}

// Tone-curve anchors handed to the demosaic: `display` is the 8-bit screen
// value (rounded 16->8 like Qt's RGB64 conversion did), `agc` is the
// floored 8-bit value the auto-gain walk averaged before.
struct DemosaicParams {
    const std::uint8_t* display = nullptr;   // maxValue+1 entries
    const std::uint8_t* agc = nullptr;       // maxValue+1 entries
    unsigned black = 0U;
    unsigned maxValue = 1023U;
    unsigned redGain = 319U;                 // /256 fixed point
    unsigned blueGain = 556U;
};

// One pixel of the bilinear RGGB demosaic, white balance and tone curve.
// `green` receives the AGC luma of this pixel.
inline std::uint32_t demosaicPixel(const std::uint16_t* lanes, int width,
                                   int height, int x, int y,
                                   const DemosaicParams& p,
                                   std::uint64_t* green)
{
    const bool evenY = (y & 1) == 0;
    const bool evenX = (x & 1) == 0;
    const unsigned centre = sampleAt(lanes, width, height, x, y);
    unsigned r = 0;
    unsigned g = 0;
    unsigned b = 0;

    if (evenY && evenX) {                         // R
        r = centre;
        g = average4(sampleAt(lanes, width, height, x - 1, y),
                     sampleAt(lanes, width, height, x + 1, y),
                     sampleAt(lanes, width, height, x, y - 1),
                     sampleAt(lanes, width, height, x, y + 1));
        b = average4(sampleAt(lanes, width, height, x - 1, y - 1),
                     sampleAt(lanes, width, height, x + 1, y - 1),
                     sampleAt(lanes, width, height, x - 1, y + 1),
                     sampleAt(lanes, width, height, x + 1, y + 1));
    } else if (evenY) {                           // Gr
        r = average2(sampleAt(lanes, width, height, x - 1, y),
                     sampleAt(lanes, width, height, x + 1, y));
        g = centre;
        b = average2(sampleAt(lanes, width, height, x, y - 1),
                     sampleAt(lanes, width, height, x, y + 1));
    } else if (evenX) {                           // Gb
        r = average2(sampleAt(lanes, width, height, x, y - 1),
                     sampleAt(lanes, width, height, x, y + 1));
        g = centre;
        b = average2(sampleAt(lanes, width, height, x - 1, y),
                     sampleAt(lanes, width, height, x + 1, y));
    } else {                                      // B
        b = centre;
        g = average4(sampleAt(lanes, width, height, x - 1, y),
                     sampleAt(lanes, width, height, x + 1, y),
                     sampleAt(lanes, width, height, x, y - 1),
                     sampleAt(lanes, width, height, x, y + 1));
        r = average4(sampleAt(lanes, width, height, x - 1, y - 1),
                     sampleAt(lanes, width, height, x + 1, y - 1),
                     sampleAt(lanes, width, height, x - 1, y + 1),
                     sampleAt(lanes, width, height, x + 1, y + 1));
    }

    r = (r * p.redGain) >> 8;
    b = (b * p.blueGain) >> 8;
    if (r > p.maxValue)
        r = p.maxValue;
    if (b > p.maxValue)
        b = p.maxValue;

    const unsigned idxR = r + p.black > p.maxValue ? p.maxValue : r + p.black;
    const unsigned idxG = g + p.black > p.maxValue ? p.maxValue : g + p.black;
    const unsigned idxB = b + p.black > p.maxValue ? p.maxValue : b + p.black;
    *green = p.agc[idxG];
    return 0xFF000000U | (static_cast<std::uint32_t>(p.display[idxR]) << 16)
        | (static_cast<std::uint32_t>(p.display[idxG]) << 8)
        |  static_cast<std::uint32_t>(p.display[idxB]);
}

inline std::uint64_t demosaicRowScalar(const std::uint16_t* lanes, int width,
                                       int height, int y,
                                       const DemosaicParams& p,
                                       std::uint32_t* out)
{
    std::uint64_t green = 0U;
    for (int x = 0; x < width; ++x) {
        std::uint64_t g = 0U;
        out[x] = demosaicPixel(lanes, width, height, x, y, p, &g);
        green += g;
    }
    return green;
}

#if defined(__aarch64__)
inline uint16x8_t average2v(uint16x8_t a, uint16x8_t b)
{
    return vshrq_n_u16(vaddq_u16(a, b), 1);
}

inline uint16x8_t average4v(uint16x8_t a, uint16x8_t b, uint16x8_t c,
                            uint16x8_t d)
{
    return average2v(average2v(a, b), average2v(c, d));
}

// Eight pixels per chunk. The bulk loop keeps one pixel of margin on both
// sides of the row, so neighbour loads never need clamping; head, tail and
// the first/last rows fall back to the scalar pixel.
inline std::uint64_t demosaicRowNeon(const std::uint16_t* lanes, int width,
                                    int height, int y,
                                    const DemosaicParams& p,
                                    std::uint32_t* out)
{
    static const std::uint16_t kEvenLane[8] = {0xFFFF, 0, 0xFFFF, 0,
                                               0xFFFF, 0, 0xFFFF, 0};
    const uint16x8_t evenMask = vld1q_u16(kEvenLane);
    const uint16x8_t blackVec = vdupq_n_u16(static_cast<std::uint16_t>(p.black));
    const uint16x8_t maxVec = vdupq_n_u16(static_cast<std::uint16_t>(p.maxValue));
    const bool evenY = (y & 1) == 0;

    const std::uint16_t* cr = lanes + static_cast<std::size_t>(y) * width;
    const std::uint16_t* ur = lanes + static_cast<std::size_t>(y - 1) * width;
    const std::uint16_t* dr = lanes + static_cast<std::size_t>(y + 1) * width;

    std::uint64_t green = 0U;
    int x = 0;

    // Head: pixels 0..7 may look left of the row start.
    for (; x < 8; ++x) {
        std::uint64_t g = 0U;
        out[x] = demosaicPixel(lanes, width, height, x, y, p, &g);
        green += g;
    }

    for (; x + 8 <= width - 1; x += 8) {
        const uint16x8_t c = vld1q_u16(cr + x);
        const uint16x8_t l = vld1q_u16(cr + x - 1);
        const uint16x8_t r = vld1q_u16(cr + x + 1);
        const uint16x8_t u = vld1q_u16(ur + x);
        const uint16x8_t ul = vld1q_u16(ur + x - 1);
        const uint16x8_t urr = vld1q_u16(ur + x + 1);
        const uint16x8_t d = vld1q_u16(dr + x);
        const uint16x8_t dl = vld1q_u16(dr + x - 1);
        const uint16x8_t drr = vld1q_u16(dr + x + 1);

        uint16x8_t rE;
        uint16x8_t rO;
        uint16x8_t gE;
        uint16x8_t gO;
        uint16x8_t bE;
        uint16x8_t bO;
        if (evenY) {
            rE = c;
            rO = average2v(l, r);
            gE = average4v(l, r, u, d);
            gO = c;
            bE = average4v(ul, urr, dl, drr);
            bO = average2v(u, d);
        } else {
            rE = average2v(u, d);
            rO = average4v(ul, urr, dl, drr);
            gE = c;
            gO = average4v(l, r, u, d);
            bE = average2v(l, r);
            bO = c;
        }
        uint16x8_t rv = vbslq_u16(evenMask, rE, rO);
        uint16x8_t gv = vbslq_u16(evenMask, gE, gO);
        uint16x8_t bv = vbslq_u16(evenMask, bE, bO);

        uint32x4_t rl = vmull_n_u16(vget_low_u16(rv), p.redGain);
        uint32x4_t rh = vmull_n_u16(vget_high_u16(rv), p.redGain);
        rv = vminq_u16(vcombine_u16(vshrn_n_u32(rl, 8), vshrn_n_u32(rh, 8)),
                       maxVec);
        uint32x4_t bl = vmull_n_u16(vget_low_u16(bv), p.blueGain);
        uint32x4_t bh = vmull_n_u16(vget_high_u16(bv), p.blueGain);
        bv = vminq_u16(vcombine_u16(vshrn_n_u32(bl, 8), vshrn_n_u32(bh, 8)),
                       maxVec);

        const uint16x8_t ir = vminq_u16(vaddq_u16(rv, blackVec), maxVec);
        const uint16x8_t ig = vminq_u16(vaddq_u16(gv, blackVec), maxVec);
        const uint16x8_t ib = vminq_u16(vaddq_u16(bv, blackVec), maxVec);
        alignas(16) std::uint16_t irv[8];
        alignas(16) std::uint16_t igv[8];
        alignas(16) std::uint16_t ibv[8];
        vst1q_u16(irv, ir);
        vst1q_u16(igv, ig);
        vst1q_u16(ibv, ib);
        for (int i = 0; i < 8; ++i) {
            green += p.agc[igv[i]];
            out[x + i] = 0xFF000000U
                | (static_cast<std::uint32_t>(p.display[irv[i]]) << 16)
                | (static_cast<std::uint32_t>(p.display[igv[i]]) << 8)
                |  static_cast<std::uint32_t>(p.display[ibv[i]]);
        }
    }

    for (; x < width; ++x) {
        std::uint64_t g = 0U;
        out[x] = demosaicPixel(lanes, width, height, x, y, p, &g);
        green += g;
    }
    return green;
}
#endif

// Dispatch: NEON needs an even width, a 16-bit-safe code range and a row
// with both neighbours in range. Everything else is the scalar definition.
inline std::uint64_t demosaicRow(const std::uint16_t* lanes, int width,
                                 int height, int y, const DemosaicParams& p,
                                 std::uint32_t* out)
{
#if defined(__aarch64__)
    if ((width & 1) == 0 && p.maxValue <= 32767U && y > 0 && y < height - 1)
        return demosaicRowNeon(lanes, width, height, y, p, out);
#else
    (void)height;
#endif
    return demosaicRowScalar(lanes, width, height, y, p, out);
}

} // namespace evision::bayer
