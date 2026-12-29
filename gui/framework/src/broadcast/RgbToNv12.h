#pragma once

#include <cstddef>
#include <cstdint>

// RGB32 -> NV12 for the GUI broadcast encoder (Stage 1).
//
// Source layout is QImage::Format_RGB32 (0xFFRRGGBB in a 32-bit word, i.e.
// bytes B,G,R,A in little-endian order). Destination is one contiguous NV12
// frame: a width*height Y plane followed by width*height/2 interleaved
// U,V bytes (U first). Colour is BT.601 limited range, matching the encoder
// caps `colorimetry=bt601`:
//
//   Y = 16 + (( 66R + 129G +  25B + 128) >> 8)          [16..235]
//   U = 128 + ((-38R -  74G + 112B + 128) >> 8)         [16..240]
//   V = 128 + ((112R -  94G -  18B + 128) >> 8)         [16..240]
//
// Chroma is the average of the 2x2 block, rounded as (sum+2)>>2, so a
// point-sampled chroma shift on thin coloured lines cannot appear. The
// scalar function is the definition; the NEON path must reproduce it
// exactly (the unit suite compares them).
//
// Why not GStreamer videoconvert: measured +20 ms/frame at 720p and one
// thread (broadcast report, section 2.2); this is the mirror of the
// existing NEON NV12->RGB32 decode converter.

namespace evision::broadcast {

// NV12 cannot represent odd dimensions: chroma is one sample per 2x2 block.
inline bool nv12SupportedSize(int width, int height)
{
    return width >= 2 && height >= 2 && (width % 2) == 0 && (height % 2) == 0;
}

inline std::size_t nv12Size(int width, int height)
{
    return std::size_t(width) * std::size_t(height) * 3 / 2;
}

// `srcStride` is bytes per source row (QImage::bytesPerLine may pad).
// Returns false when the size is not NV12-representable.
bool rgb32ToNv12Scalar(const std::uint8_t* src, int srcStride, int width,
                       int height, std::uint8_t* dst);

#ifdef __aarch64__
bool rgb32ToNv12Neon(const std::uint8_t* src, int srcStride, int width,
                     int height, std::uint8_t* dst);
#endif

// NEON on AArch64, scalar everywhere else (and for sizes the vector loop
// cannot cover, via the scalar tail).
bool rgb32ToNv12(const std::uint8_t* src, int srcStride, int width,
                 int height, std::uint8_t* dst);

} // namespace evision::broadcast
