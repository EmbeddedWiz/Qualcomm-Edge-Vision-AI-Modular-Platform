#pragma once

// YUV 4:2:0 -> RGB32 (QImage::Format_RGB32 word layout, 0xFFRRGGBB).
//
// The decoders hand us two layouts:
//   NV12  - Y plane + interleaved UV plane (V4L2 hardware decoders);
//   I420  - Y + U + V planes (software decoders).
//
// Replaces GStreamer videoconvert, whose single-threaded NV12 -> RGB pass
// over Venus-mapped buffers capped the Social live path at 7.3 fps
// (1280x720). The scalar code here is the definition; the
// AArch64 NEON path must reproduce it bit-for-bit, so unit tests compare
// both. Header-only and Qt-free, like video/BayerConvert.h.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define EVISION_YUV_NEON 1
#endif

namespace evision::yuv {

// Measured sweet spot for 720p NV12 from the Venus decoder: 4 bands and
// no gain beyond (videoconvert n-threads=4 = 30.6 fps vs 15.1 at 2).
inline constexpr int kDefaultThreads = 4;

enum class ColorSpace { Bt709, Bt601 };

// Limited-range 8-bit coefficients, scaled by 256:
// R = (298*C + 459*E + 128) >> 8 (BT.709), G = ..., B = ...
struct Coeffs {
    int yr = 298;   // luma contribution
    int rv = 459;   // R chroma V
    int gu = 55;    // G chroma U (subtracted)
    int gv = 137;   // G chroma V (subtracted)
    int bu = 541;   // B chroma U
};

inline Coeffs coeffsFor(ColorSpace space)
{
    if (space == ColorSpace::Bt601)
        return Coeffs{298, 409, 100, 208, 516};
    return Coeffs{};
}

// One decoded frame. `uv` set => NV12 (interleaved); otherwise `u`/`v` are
// the planar I420 chroma planes. `swapUv` handles NV12_Q08C, where the
// Qualcomm decoder writes V first.
struct View {
    const std::uint8_t* y = nullptr;
    int yStride = 0;
    const std::uint8_t* uv = nullptr;
    int uvStride = 0;
    bool swapUv = false;
    const std::uint8_t* u = nullptr;
    int uStride = 0;
    const std::uint8_t* v = nullptr;
    int vStride = 0;
    int width = 0;
    int height = 0;
    std::uint32_t* out = nullptr;   // RGB32 words, kDefaultThreads bands
    int outStridePx = 0;            // pixels per output row (>= width)
};

inline std::uint8_t clampByte(int value)
{
    return std::uint8_t(value < 0 ? 0 : value > 255 ? 255 : value);
}

// One output pixel: the normative definition of the conversion.
inline std::uint32_t convertPixel(const View& view, const Coeffs& k, int row,
                                  int x)
{
    const std::uint8_t* yLine =
        view.y + std::size_t(row) * std::size_t(view.yStride);
    const int cr = row >> 1;
    int u8 = 0;
    int v8 = 0;
    if (view.uv != nullptr) {
        const std::uint8_t* line =
            view.uv + std::size_t(cr) * std::size_t(view.uvStride);
        const std::uint8_t* p = line + (x & ~1);
        u8 = p[view.swapUv ? 1 : 0];
        v8 = p[view.swapUv ? 0 : 1];
    } else {
        u8 = (view.u + std::size_t(cr) * std::size_t(view.uStride))[x >> 1];
        v8 = (view.v + std::size_t(cr) * std::size_t(view.vStride))[x >> 1];
    }
    const int c = int(yLine[x]) - 16;
    const int d = u8 - 128;
    const int e = v8 - 128;
    const int r = (k.yr * c + k.rv * e + 128) >> 8;
    const int g = (k.yr * c - k.gu * d - k.gv * e + 128) >> 8;
    const int b = (k.yr * c + k.bu * d + 128) >> 8;
    return 0xFF000000u | (std::uint32_t(clampByte(r)) << 16)
           | (std::uint32_t(clampByte(g)) << 8) | std::uint32_t(clampByte(b));
}

inline void convertRowScalar(const View& view, const Coeffs& k, int row)
{
    std::uint32_t* out =
        view.out + std::size_t(row) * std::size_t(view.outStridePx);
    for (int x = 0; x < view.width; ++x)
        out[x] = convertPixel(view, k, row, x);
}

#ifdef EVISION_YUV_NEON
namespace detail {

// (kc*c + kd*d + ke*e + 128) in 32-bit lanes; d/e may carry coefficient 0.
inline int32x4_t accum3(int16x4_t c, int16_t kc, int16x4_t d, int16_t kd,
                        int16x4_t e, int16_t ke)
{
    int32x4_t acc = vmull_n_s16(c, kc);
    acc = vmlal_n_s16(acc, d, kd);
    acc = vmlal_n_s16(acc, e, ke);
    return vaddq_s32(acc, vdupq_n_s32(128));
}

// >> 8 with truncation, narrowing signed 32 -> signed 16, then saturating
// to 8-bit unsigned: the same integer result as the scalar clampByte().
inline uint8x8_t pack8(int32x4_t lo, int32x4_t hi)
{
    return vqmovun_s16(vcombine_s16(vshrn_n_s32(lo, 8), vshrn_n_s32(hi, 8)));
}

// 8 chroma samples -> 16 lanes, each value duplicated (one per pixel).
inline uint8x16_t duplicate8(uint8x8_t v)
{
    return vcombine_u8(vzip1_u8(v, v), vzip2_u8(v, v));
}

inline int16x8_t centered(uint8x8_t v, int16_t offset)
{
    return vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v)),
                     vdupq_n_s16(offset));
}

// 8 pixels: writes B,G,R,0xFF per word (little-endian 0xFFRRGGBB).
inline void store8(std::uint32_t* out, uint8x8_t r, uint8x8_t g, uint8x8_t b)
{
    uint8x8x4_t px;
    px.val[0] = b;
    px.val[1] = g;
    px.val[2] = r;
    px.val[3] = vdup_n_u8(0xFF);
    vst4_u8(reinterpret_cast<std::uint8_t*>(out), px);
}

} // namespace detail
#endif // EVISION_YUV_NEON

// Convert one full row. Full 16-pixel blocks go through NEON on AArch64;
// the tail (and every pixel on other targets) uses convertPixel, so both
// paths agree by construction.
inline void convertRow(const View& view, const Coeffs& k, int row)
{
    std::uint32_t* out =
        view.out + std::size_t(row) * std::size_t(view.outStridePx);
#ifdef EVISION_YUV_NEON
    const std::uint8_t* yLine =
        view.y + std::size_t(row) * std::size_t(view.yStride);
    const int cr = row >> 1;
    const std::uint8_t* uvLine = view.uv != nullptr
        ? view.uv + std::size_t(cr) * std::size_t(view.uvStride)
        : nullptr;
    const std::uint8_t* uLine = view.u != nullptr
        ? view.u + std::size_t(cr) * std::size_t(view.uStride)
        : nullptr;
    const std::uint8_t* vLine = view.v != nullptr
        ? view.v + std::size_t(cr) * std::size_t(view.vStride)
        : nullptr;

    const int wide = view.width & ~15;
    for (int x = 0; x < wide; x += 16) {
        const uint8x16_t yv = vld1q_u8(yLine + x);
        const int16x8_t cLo = detail::centered(vget_low_u8(yv), 16);
        const int16x8_t cHi = detail::centered(vget_high_u8(yv), 16);

        uint8x8_t u8v;
        uint8x8_t v8v;
        if (uvLine != nullptr) {
            // 16 pixels = 16 interleaved UV bytes at the same offset.
            const uint8x16_t uv = vld1q_u8(uvLine + x);
            const uint8x8x2_t z =
                vuzp_u8(vget_low_u8(uv), vget_high_u8(uv));
            u8v = z.val[view.swapUv ? 1 : 0];
            v8v = z.val[view.swapUv ? 0 : 1];
        } else {
            u8v = vld1_u8(uLine + (x >> 1));
            v8v = vld1_u8(vLine + (x >> 1));
        }
        const uint8x16_t uFull = detail::duplicate8(u8v);
        const uint8x16_t vFull = detail::duplicate8(v8v);

        const auto channels = [&](uint8x8_t u, uint8x8_t v, const int16x8_t& c,
                                  std::uint32_t* dst) {
            const int16x8_t d = detail::centered(u, 128);
            const int16x8_t e = detail::centered(v, 128);
            const uint8x8_t r = detail::pack8(
                detail::accum3(vget_low_s16(c), int16_t(k.yr),
                               vget_low_s16(d), 0, vget_low_s16(e),
                               int16_t(k.rv)),
                detail::accum3(vget_high_s16(c), int16_t(k.yr),
                               vget_high_s16(d), 0, vget_high_s16(e),
                               int16_t(k.rv)));
            const uint8x8_t g = detail::pack8(
                detail::accum3(vget_low_s16(c), int16_t(k.yr),
                               vget_low_s16(d), int16_t(-k.gu),
                               vget_low_s16(e), int16_t(-k.gv)),
                detail::accum3(vget_high_s16(c), int16_t(k.yr),
                               vget_high_s16(d), int16_t(-k.gu),
                               vget_high_s16(e), int16_t(-k.gv)));
            const uint8x8_t b = detail::pack8(
                detail::accum3(vget_low_s16(c), int16_t(k.yr),
                               vget_low_s16(d), int16_t(k.bu),
                               vget_low_s16(e), 0),
                detail::accum3(vget_high_s16(c), int16_t(k.yr),
                               vget_high_s16(d), int16_t(k.bu),
                               vget_high_s16(e), 0));
            detail::store8(dst, r, g, b);
        };
        channels(vget_low_u8(uFull), vget_low_u8(vFull), cLo, out + x);
        channels(vget_high_u8(uFull), vget_high_u8(vFull), cHi, out + x + 8);
    }
    for (int x = wide; x < view.width; ++x)
        out[x] = convertPixel(view, k, row, x);
#else
    for (int x = 0; x < view.width; ++x)
        out[x] = convertPixel(view, k, row, x);
#endif
}

inline void convertImage(const View& view, ColorSpace space)
{
    const Coeffs k = coeffsFor(space);
    for (int row = 0; row < view.height; ++row)
        convertRow(view, k, row);
}

// Row bands across `threads` workers (the calling thread runs band 0).
inline void convertImageParallel(const View& view, ColorSpace space,
                                 int threads = kDefaultThreads)
{
    const Coeffs k = coeffsFor(space);
    const int bands = std::max(1, std::min(threads, view.height));
    if (bands <= 1) {
        convertImage(view, space);
        return;
    }
    const int rowsPerBand = (view.height + bands - 1) / bands;
    const auto run = [&](int begin, int end) {
        for (int row = begin; row < end; ++row)
            convertRow(view, k, row);
    };
    std::vector<std::thread> workers;
    workers.reserve(std::size_t(bands - 1));
    for (int i = 1; i < bands; ++i) {
        const int begin = i * rowsPerBand;
        const int end = std::min(view.height, begin + rowsPerBand);
        if (begin >= end)
            break;
        workers.emplace_back(run, begin, end);
    }
    run(0, std::min(view.height, rowsPerBand));
    for (auto& worker : workers)
        worker.join();
}

} // namespace evision::yuv
