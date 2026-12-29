#include "evision/inference/OsnetEncoder.h"

#include "evision/inference/RuntimeDiagnostics.h"

#include "QnnRuntime.h"

#include <onnxruntime_cxx_api.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace evision::inference {
namespace {

// One line in stderr + the launch log, the same breadcrumb channel the
// YOLO consumer uses (state transitions only).
void logEvent(const std::string& text)
{
    const std::string tag = diag::logTag();
    std::fprintf(stderr, "[REID] %s%s\n",
                 tag.empty() ? "" : (tag + " ").c_str(), text.c_str());
    diag::appendLaunchLog("[REID] " + text);
}

} // namespace

struct OsnetEncoder::Impl {
    std::unique_ptr<Ort::Session> session;
    std::string inputName;
    std::string outputName;
    OsnetConfig cfg;
    bool ok = false;
    bool npu = false;
    bool registeredNow = false;
    int htpNodes = 0;
    int cpuNodes = 0;
    int embSize = kOsnetEmbeddingSize;
    std::vector<std::uint8_t> input;  // 1 x 3 x H x W
};

OsnetEncoder::OsnetEncoder() : m_impl(std::make_unique<Impl>()) {}

OsnetEncoder::~OsnetEncoder() = default;

bool OsnetEncoder::load(const std::string& modelPath,
                        const OsnetConfig& config, std::string* error)
{
    auto fail = [error](const std::string& text) {
        if (error)
            *error = text;
        logEvent("load failed: " + text);
        return false;
    };

    Impl& impl = *m_impl;
    impl.cfg = config;
    impl.ok = false;
    impl.npu = false;
    impl.htpNodes = 0;
    impl.cpuNodes = 0;

    try {
        if (impl.cfg.qnnRoot.empty())
            return fail("reid backend: qnnRoot is empty");
        const std::string provider =
            impl.cfg.qnnRoot + "/libonnxruntime_providers_qnn.so";
        const std::string htpLib = impl.cfg.qnnRoot + "/libQnnHtp.so";
        if (!detail::fileExists(provider) || !detail::fileExists(htpLib))
            return fail("reid backend: QNN runtime not staged under "
                        + impl.cfg.qnnRoot);
        if (!detail::fileExists(modelPath))
            return fail("reid model not found: " + modelPath);

        // Same environment rules as the detector: exactly one ADSP entry,
        // DSP_LIBRARY_PATH dropped, one process-wide provider registration.
        detail::normalizeQnnEnvironment(impl.cfg.qnnRoot);
        impl.registeredNow = detail::ensureQnnProvider(provider);
        const std::vector<Ort::ConstEpDevice> qnnDevices =
            detail::qnnDevices();
        if (qnnDevices.empty())
            return fail("reid backend: QNN EP has no devices (HTP "
                        "unavailable; CPU fallback refused)");

        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        options.SetGraphOptimizationLevel(
            GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetLogSeverityLevel(ORT_LOGGING_LEVEL_ERROR);
        options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");
        std::unordered_map<std::string, std::string> npuOptions;
        npuOptions["backend_path"] = htpLib;
        npuOptions["htp_performance_mode"] = impl.cfg.htpPerformanceMode;
        options.AppendExecutionProvider_V2(detail::sharedEnv(), qnnDevices,
                                           npuOptions);

        impl.session = std::make_unique<Ort::Session>(
            detail::sharedEnv(), modelPath.c_str(), options);

        Ort::AllocatorWithDefaultOptions allocator;
        impl.inputName =
            impl.session->GetInputNameAllocated(0, allocator).get();
        impl.outputName =
            impl.session->GetOutputNameAllocated(0, allocator).get();

        const auto inShape = impl.session->GetInputTypeInfo(0)
                                 .GetTensorTypeAndShapeInfo()
                                 .GetShape();
        const auto outShape = impl.session->GetOutputTypeInfo(0)
                                  .GetTensorTypeAndShapeInfo()
                                  .GetShape();
        if (inShape.size() != 4 || inShape[1] != 3 || inShape[2] <= 0
            || inShape[3] <= 0)
            return fail("reid model input is not NCHW [1,3,H,W]");
        if (outShape.empty() || outShape.back() <= 0)
            return fail("reid model output shape is unknown");
        impl.cfg.inputHeight = static_cast<int>(inShape[2]);
        impl.cfg.inputWidth = static_cast<int>(inShape[3]);
        impl.embSize = static_cast<int>(outShape.back());
        if (impl.embSize > kOsnetEmbeddingSize)
            return fail("reid model embedding is larger than supported");
        impl.input.assign(std::size_t(3) * impl.cfg.inputWidth
                              * impl.cfg.inputHeight,
                          0);

        const detail::GraphPlacement placement =
            detail::graphPlacement(*impl.session);
        impl.htpNodes = placement.htpNodes;
        impl.cpuNodes = placement.cpuNodes;
        if (impl.htpNodes == 0)
            return fail("reid backend: the model was not placed on the HTP "
                        "(silent CPU fallback refused)");

        // Warm-up: QNN graph preparation must not be charged to the first
        // real person.
        {
            const std::array<int64_t, 4> dims{1, 3, impl.cfg.inputHeight,
                                              impl.cfg.inputWidth};
            auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator,
                                                     OrtMemTypeDefault);
            auto tensor = Ort::Value::CreateTensor<std::uint8_t>(
                memory, impl.input.data(), impl.input.size(), dims.data(),
                dims.size());
            const char* inputNames[] = {impl.inputName.c_str()};
            const char* outputNames[] = {impl.outputName.c_str()};
            impl.session->Run(Ort::RunOptions{nullptr}, inputNames, &tensor,
                              1, outputNames, 1);
        }
        impl.npu = true;
    } catch (const std::exception& e) {
        impl.session.reset();
        impl.npu = false;
        return fail(std::string("reid backend: ") + e.what());
    }

    impl.ok = true;
    logEvent("loaded " + modelPath + " -> " + backendDescription()
             + (impl.registeredNow ? " (provider registered now)"
                                   : " (provider reused)"));
    return true;
}

bool OsnetEncoder::loaded() const noexcept { return m_impl->ok; }

bool OsnetEncoder::npuActive() const noexcept { return m_impl->npu; }

const OsnetConfig& OsnetEncoder::config() const noexcept
{
    return m_impl->cfg;
}

std::string OsnetEncoder::backendDescription() const
{
    const Impl& impl = *m_impl;
    if (!impl.ok)
        return "not loaded";
    return "OSNet QNN/HTP (" + std::to_string(impl.htpNodes)
           + " nodes on HTP, " + std::to_string(impl.cpuNodes)
           + " on CPU), " + impl.cfg.htpPerformanceMode + ", "
           + std::to_string(impl.cfg.inputWidth) + "x"
           + std::to_string(impl.cfg.inputHeight) + " -> "
           + std::to_string(impl.embSize) + "-d";
}

void OsnetEncoder::prepareInput(const std::uint8_t* imageBits,
                                int imageWidth, int imageHeight,
                                int bytesPerLine, int cropX, int cropY,
                                int cropW, int cropH, int outWidth,
                                int outHeight, std::uint8_t* nchwOut)
{
#if defined(__aarch64__)
    prepareInputNeon(imageBits, imageWidth, imageHeight, bytesPerLine, cropX,
                     cropY, cropW, cropH, outWidth, outHeight, nchwOut);
#else
    prepareInputScalar(imageBits, imageWidth, imageHeight, bytesPerLine,
                       cropX, cropY, cropW, cropH, outWidth, outHeight,
                       nchwOut);
#endif
}

void OsnetEncoder::prepareInputScalar(const std::uint8_t* imageBits,
                                      int imageWidth, int imageHeight,
                                      int bytesPerLine, int cropX, int cropY,
                                      int cropW, int cropH, int outWidth,
                                      int outHeight, std::uint8_t* nchwOut)
{
    if (nchwOut == nullptr || outWidth <= 0 || outHeight <= 0)
        return;
    const std::size_t plane = std::size_t(outWidth) * outHeight;
    if (imageBits == nullptr || imageWidth <= 0 || imageHeight <= 0
        || bytesPerLine < imageWidth * 4 || cropW <= 0 || cropH <= 0) {
        std::fill(nchwOut, nchwOut + plane * 3, std::uint8_t(0));
        return;
    }
    // Clamp the box to the image; an empty intersection stays black.
    const int x0c = std::clamp(cropX, 0, imageWidth);
    const int y0c = std::clamp(cropY, 0, imageHeight);
    const int x1c = std::clamp(cropX + cropW, 0, imageWidth);
    const int y1c = std::clamp(cropY + cropH, 0, imageHeight);
    if (x1c <= x0c || y1c <= y0c) {
        std::fill(nchwOut, nchwOut + plane * 3, std::uint8_t(0));
        return;
    }
    const double scaleX = double(x1c - x0c) / outWidth;
    const double scaleY = double(y1c - y0c) / outHeight;
    auto sample = [&](double sx, double sy, int channel) {
        const int ix0 = std::clamp(int(std::floor(sx)), x0c, x1c - 1);
        const int iy0 = std::clamp(int(std::floor(sy)), y0c, y1c - 1);
        const int ix1 = std::min(ix0 + 1, x1c - 1);
        const int iy1 = std::min(iy0 + 1, y1c - 1);
        const double fx = std::clamp(sx - ix0, 0.0, 1.0);
        const double fy = std::clamp(sy - iy0, 0.0, 1.0);
        auto px = [&](int x, int y) {
            return double(imageBits[std::size_t(y) * bytesPerLine
                                    + std::size_t(x) * 4u + channel]);
        };
        const double top = px(ix0, iy0) + (px(ix1, iy0) - px(ix0, iy0)) * fx;
        const double bottom =
            px(ix0, iy1) + (px(ix1, iy1) - px(ix0, iy1)) * fx;
        return std::uint8_t(std::clamp(top + (bottom - top) * fy, 0.0,
                                       255.0));
    };
    // RGB32 stores B,G,R,A in memory (little-endian 0xffRRGGBB).
    constexpr int kChannel[3] = {2, 1, 0};
    for (int y = 0; y < outHeight; ++y) {
        const double sy = y0c + (y + 0.5) * scaleY - 0.5;
        for (int x = 0; x < outWidth; ++x) {
            const double sx = x0c + (x + 0.5) * scaleX - 0.5;
            const std::size_t idx = std::size_t(y) * outWidth + x;
            for (int c = 0; c < 3; ++c)
                nchwOut[std::size_t(c) * plane + idx] =
                    sample(sx, sy, kChannel[c]);
        }
    }
}

namespace {
// The accelerated path keeps one horizontally-interpolated row per cached
// source line; 512 output pixels is far above the model input (128).
constexpr int kNeonMaxWidth = 512;
} // namespace

void OsnetEncoder::prepareInputNeon(const std::uint8_t* imageBits,
                                    int imageWidth, int imageHeight,
                                    int bytesPerLine, int cropX, int cropY,
                                    int cropW, int cropH, int outWidth,
                                    int outHeight, std::uint8_t* nchwOut)
{
    if (nchwOut == nullptr || outWidth <= 0 || outHeight <= 0)
        return;
    if (outWidth > kNeonMaxWidth) {
        prepareInputScalar(imageBits, imageWidth, imageHeight, bytesPerLine,
                           cropX, cropY, cropW, cropH, outWidth, outHeight,
                           nchwOut);
        return;
    }
    const std::size_t plane = std::size_t(outWidth) * outHeight;
    if (imageBits == nullptr || imageWidth <= 0 || imageHeight <= 0
        || bytesPerLine < imageWidth * 4 || cropW <= 0 || cropH <= 0) {
        std::fill(nchwOut, nchwOut + plane * 3, std::uint8_t(0));
        return;
    }
    const int x0c = std::clamp(cropX, 0, imageWidth);
    const int y0c = std::clamp(cropY, 0, imageHeight);
    const int x1c = std::clamp(cropX + cropW, 0, imageWidth);
    const int y1c = std::clamp(cropY + cropH, 0, imageHeight);
    if (x1c <= x0c || y1c <= y0c) {
        std::fill(nchwOut, nchwOut + plane * 3, std::uint8_t(0));
        return;
    }
    const double scaleX = double(x1c - x0c) / outWidth;
    const double scaleY = double(y1c - y0c) / outHeight;

    // Horizontal sampling tables: the source column pair and the fraction
    // in 16.16 fixed point, built once per crop instead of per pixel.
    int off0[kNeonMaxWidth];
    int off1[kNeonMaxWidth];
    std::uint32_t fx16[kNeonMaxWidth];
    for (int x = 0; x < outWidth; ++x) {
        const double sx = x0c + (x + 0.5) * scaleX - 0.5;
        const int ix0 = std::clamp(int(std::floor(sx)), x0c, x1c - 1);
        const int ix1 = std::min(ix0 + 1, x1c - 1);
        const double fx = std::clamp(sx - ix0, 0.0, 1.0);
        off0[x] = ix0;
        off1[x] = ix1;
        fx16[x] = std::uint32_t(fx * 65536.0 + 0.5);
    }

    // RGB32 stores B,G,R,A in memory (little-endian 0xffRRGGBB).
    constexpr int kChannel[3] = {2, 1, 0};
    std::uint8_t hrow0[3 * kNeonMaxWidth];
    std::uint8_t hrow1[3 * kNeonMaxWidth];
    int cached0 = -1;
    int cached1 = -1;
    auto hInterp = [&](int iy, std::uint8_t* dst) {
        const std::uint8_t* row = imageBits + std::size_t(iy) * bytesPerLine;
        for (int x = 0; x < outWidth; ++x) {
            const std::uint8_t* p0 = row + std::size_t(off0[x]) * 4u;
            const std::uint8_t* p1 = row + std::size_t(off1[x]) * 4u;
            const std::uint32_t fx = fx16[x];
            const std::uint32_t w = 65536u - fx;
            for (int c = 0; c < 3; ++c) {
                const std::uint32_t v =
                    std::uint32_t(p0[kChannel[c]]) * w
                    + std::uint32_t(p1[kChannel[c]]) * fx;
                dst[c * outWidth + x] = std::uint8_t(v >> 16);
            }
        }
    };

    for (int y = 0; y < outHeight; ++y) {
        const double sy = y0c + (y + 0.5) * scaleY - 0.5;
        const int iy0 = std::clamp(int(std::floor(sy)), y0c, y1c - 1);
        const int iy1 = std::min(iy0 + 1, y1c - 1);
        const double fy = std::clamp(sy - iy0, 0.0, 1.0);
        if (iy0 != cached0) {
            hInterp(iy0, hrow0);
            cached0 = iy0;
        }
        if (iy1 != cached1) {
            hInterp(iy1, hrow1);
            cached1 = iy1;
        }
        // Vertical blend in 8.8 fixed point: the weights sum to 256, so
        // h0*w0 + h1*w1 <= 255*256 and fits u16 with the rounding bias.
        const std::uint32_t w1 = std::uint32_t(fy * 256.0 + 0.5);
        const std::uint32_t w0 = 256u - w1;
        const std::size_t rowOff = std::size_t(y) * outWidth;
#if defined(__aarch64__)
        const uint16x8_t add128 = vdupq_n_u16(128);
        const std::uint16_t w0n = std::uint16_t(w0);
        const std::uint16_t w1n = std::uint16_t(w1);
        int x = 0;
        for (; x + 16 <= outWidth; x += 16) {
            for (int c = 0; c < 3; ++c) {
                const uint8x16_t a = vld1q_u8(hrow0 + c * outWidth + x);
                const uint8x16_t b = vld1q_u8(hrow1 + c * outWidth + x);
                uint16x8_t lo = vaddq_u16(
                    vmulq_n_u16(vmovl_u8(vget_low_u8(a)), w0n),
                    vmulq_n_u16(vmovl_u8(vget_low_u8(b)), w1n));
                uint16x8_t hi = vaddq_u16(
                    vmulq_n_u16(vmovl_u8(vget_high_u8(a)), w0n),
                    vmulq_n_u16(vmovl_u8(vget_high_u8(b)), w1n));
                lo = vaddq_u16(lo, add128);
                hi = vaddq_u16(hi, add128);
                vst1q_u8(nchwOut + std::size_t(c) * plane + rowOff + x,
                         vcombine_u8(vshrn_n_u16(lo, 8),
                                     vshrn_n_u16(hi, 8)));
            }
        }
        for (; x < outWidth; ++x) {
            for (int c = 0; c < 3; ++c) {
                const std::uint32_t v =
                    std::uint32_t(hrow0[c * outWidth + x]) * w0
                    + std::uint32_t(hrow1[c * outWidth + x]) * w1;
                nchwOut[std::size_t(c) * plane + rowOff + x] =
                    std::uint8_t((v + 128u) >> 8);
            }
        }
#else
        for (int x = 0; x < outWidth; ++x) {
            for (int c = 0; c < 3; ++c) {
                const std::uint32_t v =
                    std::uint32_t(hrow0[c * outWidth + x]) * w0
                    + std::uint32_t(hrow1[c * outWidth + x]) * w1;
                nchwOut[std::size_t(c) * plane + rowOff + x] =
                    std::uint8_t((v + 128u) >> 8);
            }
        }
#endif
    }
}

bool OsnetEncoder::embedCrop(const std::uint8_t* imageBits, int imageWidth,
                             int imageHeight, int bytesPerLine, int cropX,
                             int cropY, int cropW, int cropH,
                             std::array<float, kOsnetEmbeddingSize>* out,
                             std::string* error, double* prepMs,
                             double* inferMs)
{
    if (prepMs)
        *prepMs = 0.0;
    if (inferMs)
        *inferMs = 0.0;
    auto fail = [error](const std::string& text) {
        if (error)
            *error = text;
        return false;
    };
    Impl& impl = *m_impl;
    if (!impl.ok || !impl.session)
        return fail("reid encoder is not loaded");
    if (out == nullptr)
        return fail("reid embed: null output");
    try {
        const auto prep0 = std::chrono::steady_clock::now();
        prepareInput(imageBits, imageWidth, imageHeight, bytesPerLine, cropX,
                     cropY, cropW, cropH, impl.cfg.inputWidth,
                     impl.cfg.inputHeight, impl.input.data());
        if (prepMs)
            *prepMs = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - prep0)
                          .count();
        const std::array<int64_t, 4> dims{1, 3, impl.cfg.inputHeight,
                                          impl.cfg.inputWidth};
        auto memory =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = Ort::Value::CreateTensor<std::uint8_t>(
            memory, impl.input.data(), impl.input.size(), dims.data(),
            dims.size());
        const char* inputNames[] = {impl.inputName.c_str()};
        const char* outputNames[] = {impl.outputName.c_str()};
        const auto infer0 = std::chrono::steady_clock::now();
        auto outputs = impl.session->Run(Ort::RunOptions{nullptr},
                                         inputNames, &tensor, 1, outputNames,
                                         1);
        if (inferMs)
            *inferMs = std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - infer0)
                           .count();
        const auto info = outputs[0].GetTensorTypeAndShapeInfo();
        if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8)
            return fail("reid model output is not uint8");
        const std::size_t count = info.GetElementCount();
        if (count < std::size_t(impl.embSize))
            return fail("reid model returned a short embedding");
        const auto* raw = outputs[0].GetTensorData<std::uint8_t>();

        out->fill(0.0f);
        double norm = 0.0;
        for (int i = 0; i < impl.embSize; ++i) {
            const float v = float(raw[i]) * impl.cfg.embeddingScale;
            (*out)[std::size_t(i)] = v;
            norm += double(v) * v;
        }
        norm = std::sqrt(norm);
        if (norm < 1e-9)
            return fail("reid embedding has zero norm");
        const float inv = float(1.0 / norm);
        for (int i = 0; i < impl.embSize; ++i)
            (*out)[std::size_t(i)] *= inv;
        return true;
    } catch (const std::exception& e) {
        return fail(std::string("reid inference failed: ") + e.what());
    }
}

} // namespace evision::inference
