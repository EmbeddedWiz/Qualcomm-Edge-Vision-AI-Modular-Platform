#pragma once

// OSNet person re-identification encoder (Qualcomm AI Hub, w8a8 ONNX, MIT)
// on the Hexagon HTP through the same QNN EP the YOLO detector uses.
// Qt-free on purpose: the FrameBus worker owns it, the GUI never
// touches it.
//
// Artifact I/O (metadata.json):
//   input  `image`      uint8 [1,3,256,128], NCHW, scale 1/255;
//   output `embeddings` uint8 [1,512],       scale 0.0015037597622722387.
// The input is already normalized in the graph (zero-point 0, scale 1/255),
// so the crop is fed as raw 8-bit RGB — no float letterbox.
//
// One instance is single-threaded by contract (same rule as YoloDetector:
// one HTP inference at a time). Embeddings are L2-normalized so the
// registry can compare them with a plain dot product.

#include <array>
#include <cstdint>
#include <memory>
#include <string>

namespace evision::inference {

constexpr int kOsnetEmbeddingSize = 512;

struct OsnetConfig {
    /// Directory holding libonnxruntime_providers_qnn.so and the QNN
    /// runtime (same staged root the YOLO NPU backend uses). Required.
    std::string qnnRoot;
    /// QNN HTP performance mode ("burst", "balanced", ...).
    std::string htpPerformanceMode = "burst";
    /// Dequant scale of the uint8 output (baked into the artifact).
    float embeddingScale = 0.0015037597622722387f;
    /// Input side; the loaded model's shape is authoritative.
    int inputWidth = 128;
    int inputHeight = 256;
};

class OsnetEncoder {
public:
    OsnetEncoder();
    ~OsnetEncoder();

    OsnetEncoder(const OsnetEncoder&) = delete;
    OsnetEncoder& operator=(const OsnetEncoder&) = delete;

    bool load(const std::string& modelPath, const OsnetConfig& config = {},
              std::string* error = nullptr);
    [[nodiscard]] bool loaded() const noexcept;
    [[nodiscard]] bool npuActive() const noexcept;
    [[nodiscard]] std::string backendDescription() const;
    [[nodiscard]] const OsnetConfig& config() const noexcept;

    /// Crop the source-pixel box out of an RGB32 (BGRA byte order) image
    /// buffer, resize to the model input (aspect distorted, as OSNet was
    /// trained), feed the HTP and dequantize/normalize the embedding.
    /// Never throws; false + *error on any failure.
    /// `prepMs` / `inferMs` (optional) receive the wall time of the
    /// bilinear preprocessing and of the HTP session->Run, so the live
    /// meter can separate the CPU resize from the NPU forward pass.
    bool embedCrop(const std::uint8_t* imageBits, int imageWidth,
                   int imageHeight, int bytesPerLine, int cropX, int cropY,
                   int cropW, int cropH,
                   std::array<float, kOsnetEmbeddingSize>* out,
                   std::string* error = nullptr, double* prepMs = nullptr,
                   double* inferMs = nullptr);

    /// Preprocess only (unit-testable without the NPU): bilinear resize of
    /// a BGRA32 crop into planar RGB uint8 NCHW [3,outH,outW].
    /// Dispatches to the accelerated path on AArch64.
    static void prepareInput(const std::uint8_t* imageBits, int imageWidth,
                             int imageHeight, int bytesPerLine, int cropX,
                             int cropY, int cropW, int cropH, int outWidth,
                             int outHeight, std::uint8_t* nchwOut);

    /// Reference scalar implementation (double bilinear, floor rounding).
    /// Same pixel geometry as prepareInput; public so tests can A/B the
    /// accelerated path against it.
    static void prepareInputScalar(const std::uint8_t* imageBits,
                                   int imageWidth, int imageHeight,
                                   int bytesPerLine, int cropX, int cropY,
                                   int cropW, int cropH, int outWidth,
                                   int outHeight, std::uint8_t* nchwOut);

    /// Fixed-point resize with a NEON vertical pass (AArch64). Horizontal
    /// interpolation is hoisted into per-row tables and cached rows; the
    /// vertical blend is vectorized 16 pixels at a time. The pixel
    /// geometry is identical to prepareInputScalar (per-channel deviation
    /// <= 1 LSB). Forwards to prepareInputScalar elsewhere or when the
    /// output row exceeds the internal 512-pixel buffer.
    static void prepareInputNeon(const std::uint8_t* imageBits,
                                 int imageWidth, int imageHeight,
                                 int bytesPerLine, int cropX, int cropY,
                                 int cropW, int cropH, int outWidth,
                                 int outHeight, std::uint8_t* nchwOut);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace evision::inference
