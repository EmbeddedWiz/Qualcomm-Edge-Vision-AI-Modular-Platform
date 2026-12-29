#pragma once

// Builds the YuvConvert view for a mapped GstBuffer.
//
// The sources ask the decoders for their native 4:2:0 output (NV12 from
// the V4L2 decoders, I420 from the software ones) and convert here,
// instead of letting videoconvert do a slow RGB pass.
// The real GStreamer headers give the exact plane offsets and strides
// (GstVideoMeta); the GstMini ABI shim has no meta declarations, so that
// build trusts tightly packed planes derived from the mapped size.

#include <cstring>

#include "YuvConvert.h"

#if defined(EVISION_GST_HAVE_HEADERS) || defined(EVISION_HAS_GSTREAMER)
#define EVISION_YUV_HAVE_GST_VIDEO 1
#include <gst/video/video.h>
#else
#include "social/GstMini.h"
#endif

namespace evision::video {

struct GstYuvInfo {
    yuv::View view;
    yuv::ColorSpace colorSpace = yuv::ColorSpace::Bt709;
    const char* format = nullptr;   // caps string, valid while the sample lives
    bool supported = false;
};

// `map` must cover the whole buffer (gst_buffer_map); width/height come
// from the sample caps. Returns supported=false for any other format so
// the caller can report it once.
inline GstYuvInfo gstYuvInfo(const GstCaps* caps, GstBuffer* buffer,
                             const GstMapInfo& map, int width, int height)
{
    GstYuvInfo info;
    if (caps == nullptr || buffer == nullptr || width <= 0 || height <= 0
        || gst_caps_get_size(caps) == 0)
        return info;
    const GstStructure* structure = gst_caps_get_structure(caps, 0);
    const char* format = gst_structure_get_string(structure, "format");
    info.format = format;
    if (format == nullptr)
        return info;

    const bool nv12 = std::strcmp(format, "NV12") == 0;
    const bool nv12Swapped = std::strcmp(format, "NV12_Q08C") == 0;
    const bool i420 = std::strcmp(format, "I420") == 0;
    if (!nv12 && !nv12Swapped && !i420)
        return info;

    const char* colorimetry =
        gst_structure_get_string(structure, "colorimetry");
    if (colorimetry != nullptr
        && (std::strstr(colorimetry, "bt601") != nullptr
            || std::strstr(colorimetry, "smpte170m") != nullptr
            || std::strstr(colorimetry, "bt470") != nullptr))
        info.colorSpace = yuv::ColorSpace::Bt601;

    yuv::View& view = info.view;
    view.width = width;
    view.height = height;
    const int chromaRows = (height + 1) / 2;

#ifdef EVISION_YUV_HAVE_GST_VIDEO
    GstVideoMeta* meta = gst_buffer_get_video_meta(buffer);
#endif

    if (nv12 || nv12Swapped) {
#ifdef EVISION_YUV_HAVE_GST_VIDEO
        if (meta != nullptr && meta->n_planes >= 2) {
            view.y = map.data + meta->offset[0];
            view.yStride = meta->stride[0];
            view.uv = map.data + meta->offset[1];
            view.uvStride = meta->stride[1];
        } else
#endif
        {
            // Tight packing: size / rows, rounded down to whole pixels.
            gsize stride = map.size / gsize(height + chromaRows);
            stride &= ~gsize(1);
            view.y = map.data;
            view.yStride = int(stride);
            view.uv = map.data + stride * gsize(height);
            view.uvStride = int(stride);
        }
        view.swapUv = nv12Swapped;
    } else {
#ifdef EVISION_YUV_HAVE_GST_VIDEO
        if (meta != nullptr && meta->n_planes >= 3) {
            view.y = map.data + meta->offset[0];
            view.yStride = meta->stride[0];
            view.u = map.data + meta->offset[1];
            view.uStride = meta->stride[1];
            view.v = map.data + meta->offset[2];
            view.vStride = meta->stride[2];
        } else
#endif
        {
            // Tight I420: Y rows are `stride` wide, chroma rows only
            // stride/2 — so the whole frame is stride*(height+chromaRows),
            // NOT stride*(height+2*chromaRows). The old divisor gave 960 for
            // 720p instead of 1280 and sheared every row of the picture.
            gsize stride = map.size / gsize(height + chromaRows);
            stride &= ~gsize(1);
            const gsize chromaStride = stride / 2;
            view.y = map.data;
            view.yStride = int(stride);
            view.u = map.data + stride * gsize(height);
            view.uStride = int(chromaStride);
            view.v = map.data + stride * gsize(height)
                     + chromaStride * gsize(chromaRows);
            view.vStride = int(chromaStride);
        }
    }
    info.supported = view.yStride > 0 && view.y != nullptr;
    return info;
}

// The Venus (V4L2) decoders hand NV12 in an uncached DMA-BUF
// mapping whose reads are ~4.5x costlier than cached heap — measured 720p
// 5.4 ms in place vs 1.3 ms copy + 2.2 ms convert; 1080p 11.1 vs 2.9 + 2.6
// (big cores; uncached reads on an A55 are 9x slower than on an A78, see
// BigCoreAffinity.h — the copy only wins when the caller is pinned).
// Software decoders emit I420 from ordinary cached memory, where the same
// copy is a net loss (1.7 -> 1.7 + 0.4). In our pipelines only the
// hardware path produces NV12, so the format is the gate (a measured
// matrix).
inline bool gstYuvNeedsCachedCopy(const GstYuvInfo& info)
{
    if (!info.supported || info.format == nullptr)
        return false;
    return std::strcmp(info.format, "NV12") == 0
           || std::strcmp(info.format, "NV12_Q08C") == 0;
}

// Copies the mapped planes into `scratch` (cached heap) with identical
// strides, so the converter walks the same geometry and only the memory
// type differs. Row-by-row because mapped strides may carry padding.
inline yuv::View gstYuvCopyToCached(const yuv::View& src,
                                    std::vector<std::uint8_t>& scratch)
{
    const int chromaRows = (src.height + 1) / 2;
    std::size_t total = std::size_t(src.yStride) * std::size_t(src.height);
    if (src.uv)
        total += std::size_t(src.uvStride) * std::size_t(chromaRows);
    else
        total += (std::size_t(src.uStride) + std::size_t(src.vStride))
                 * std::size_t(chromaRows);
    scratch.resize(total);

    const auto copyRows = [](const std::uint8_t* from, int stride,
                             std::uint8_t* to, int rows) -> std::uint8_t* {
        for (int r = 0; r < rows; ++r)
            std::memcpy(to + std::size_t(r) * std::size_t(stride),
                        from + std::size_t(r) * std::size_t(stride),
                        std::size_t(stride));
        return to + std::size_t(rows) * std::size_t(stride);
    };

    yuv::View view = src;
    std::uint8_t* p = scratch.data();
    view.y = p;
    p = copyRows(src.y, src.yStride, p, src.height);
    if (src.uv) {
        view.uv = p;
        copyRows(src.uv, src.uvStride, p, chromaRows);
    } else {
        view.u = p;
        p = copyRows(src.u, src.uStride, p, chromaRows);
        view.v = p;
        copyRows(src.v, src.vStride, p, chromaRows);
    }
    return view;
}

} // namespace evision::video
