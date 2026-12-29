#pragma once

#include "evision/core/Frame.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace evision::inference {

/// One decoded YOLO detection, in SOURCE pixel coordinates.
struct Detection {
    int classId = 0;
    float confidence = 0.f;
    float x = 0.f;
    float y = 0.f;
    float w = 0.f;
    float h = 0.f;
    /// Stamps of the source frame the box was computed on. They travel with
    /// the result so a tracker (ByteTrack) can associate detections with the
    /// video timeline instead of "now" — visualization stays a separate
    /// consumer.
    std::int64_t timestampMs = 0;
    std::uint64_t frameSequence = 0;
};

struct YoloConfig {
    enum class Backend {
        Cpu,   ///< ONNX Runtime CPU EP (explicit reserve, not a fallback)
        Npu,   ///< QNN EP on the Hexagon HTP (the M3 target)
    };

    /// Network input side (YOLOv8n is trained at 640). Overridden by the
    /// shape baked into the loaded model.
    int inputSize = 640;
    /// Minimum class score to consider an anchor.
    float confidence = 0.25f;
    /// Class-aware NMS IoU threshold.
    float iou = 0.45f;
    int maxDetections = 100;
    /// CPU threads for one inference. The board's A78 cluster handles four;
    /// handing work to the A55 cluster slows this model down.
    int threads = 4;

    Backend backend = Backend::Cpu;
    /// Backend::Npu only: directory holding libonnxruntime_providers_qnn.so
    /// and the QNN runtime (libQnnHtp.so, libQnnHtpV68Skel/Stub.so, ...).
    /// ADSP_LIBRARY_PATH is set to exactly this directory (the variable
    /// must not contain more than one entry) before the EP is registered.
    std::string qnnRoot;
    /// Backend::Npu only: QNN HTP performance mode ("burst", "balanced", ...).
    std::string htpPerformanceMode = "burst";
};

/// Letterbox transform: the image was scaled by `scale` and padded by
/// (padX, padY) on the padded side of the network input.
struct Letterbox {
    float scale = 1.f;
    float padX = 0.f;
    float padY = 0.f;
};

/// Qt-free YOLOv8/YOLO11 detector over ONNX Runtime, either the CPU EP or the
/// QNN EP on the Hexagon HTP.
///
/// One instance is single-threaded by contract: `detect()` is called from the
/// FrameBus subscription worker that owns it, never concurrently — the HTP
/// session must never run two inferences at once.
///
/// The NPU backend fails LOUDLY when the QNN device cannot be created or the
/// graph is not placed on the HTP: the NPU path never silently falls back.
/// CPU is an explicit Backend::Cpu reserve.
class YoloDetector {
public:
    YoloDetector();
    ~YoloDetector();

    YoloDetector(const YoloDetector&) = delete;
    YoloDetector& operator=(const YoloDetector&) = delete;

    bool load(const std::string& modelPath, const YoloConfig& config = {},
              std::string* error = nullptr);
    [[nodiscard]] bool loaded() const noexcept;
    [[nodiscard]] const YoloConfig& config() const noexcept;
    [[nodiscard]] std::string label(int classId) const;

    /// True when the loaded session executes on the HTP (Backend::Npu and the
    /// graph assignment confirmed QNN nodes).
    [[nodiscard]] bool npuActive() const noexcept;
    /// Human-readable backend line for logs: provider, HTP/CPU node counts.
    [[nodiscard]] std::string backendDescription() const;

    /// Runs one inference on a BGRA32 CPU frame (the FrameBusBridge layout).
    /// Empty result on an unsupported frame; never throws.
    std::vector<Detection> detect(const core::Frame& frame);

    static Letterbox letterboxFor(int srcW, int srcH, int inputSize);

    /// Decodes a YOLOv8 head output [rows][cols] (rows = 4 + classes) and
    /// applies class-aware NMS. Public for the model-free unit test.
    static std::vector<Detection> decode(const float* output, int rows, int cols,
                                         const Letterbox& lb, int srcW, int srcH,
                                         float confidence, float iou,
                                         int maxDetections);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace evision::inference
