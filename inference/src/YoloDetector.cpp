#include "evision/inference/YoloDetector.h"

#include "evision/inference/RuntimeDiagnostics.h"

#include "QnnRuntime.h"

#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace evision::inference {
namespace {

constexpr float kPadValue = 114.f / 255.f;

// COCO-80 names, the labels YOLOv8n ships with. Embedded so the detector has
// no runtime file dependency beyond the model itself.
const char* const kCoco80[] = {
    "person",        "bicycle",     "car",           "motorcycle",
    "airplane",      "bus",         "train",         "truck",
    "boat",          "traffic light", "fire hydrant", "stop sign",
    "parking meter", "bench",       "bird",          "cat",
    "dog",           "horse",       "sheep",         "cow",
    "elephant",      "bear",        "zebra",         "giraffe",
    "backpack",      "umbrella",    "handbag",       "tie",
    "suitcase",      "frisbee",     "skis",          "snowboard",
    "sports ball",   "kite",        "baseball bat",  "baseball glove",
    "skateboard",    "surfboard",   "tennis racket", "bottle",
    "wine glass",    "cup",         "fork",          "knife",
    "spoon",         "bowl",        "banana",        "apple",
    "sandwich",      "orange",      "broccoli",      "carrot",
    "hot dog",       "pizza",       "donut",         "cake",
    "chair",         "couch",       "potted plant",  "bed",
    "dining table",  "toilet",      "tv",            "laptop",
    "mouse",         "remote",      "keyboard",      "cell phone",
    "microwave",     "oven",        "toaster",       "sink",
    "refrigerator",  "book",        "clock",         "vase",
    "scissors",      "teddy bear",  "hair drier",    "toothbrush",
};

float boxIou(const Detection& a, const Detection& b)
{
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.x + a.w, b.x + b.w);
    const float y1 = std::min(a.y + a.h, b.y + b.h);
    const float iw = x1 - x0;
    const float ih = y1 - y0;
    if (iw <= 0.f || ih <= 0.f)
        return 0.f;
    const float inter = iw * ih;
    const float uni = a.w * a.h + b.w * b.h - inter;
    return uni > 0.f ? inter / uni : 0.f;
}

} // namespace

struct YoloDetector::Impl {
    std::unique_ptr<Ort::Session> session;
    std::string inputName;
    std::string outputName;
    YoloConfig cfg;
    bool ok = false;
    bool npu = false;
    // Graph placement from GetEpGraphAssignmentInfo(): proof that the model
    // really runs on the HTP, not just that the provider loaded.
    int htpNodes = 0;
    int cpuNodes = 0;
    std::vector<float> input; // 1 x 3 x S x S
};

YoloDetector::YoloDetector() : m_impl(std::make_unique<Impl>()) {}

YoloDetector::~YoloDetector() = default;

bool YoloDetector::load(const std::string& modelPath, const YoloConfig& config,
                        std::string* error)
{
    auto fail = [error](const std::string& text) {
        if (error)
            *error = text;
        return false;
    };

    Impl& impl = *m_impl;
    impl.cfg = config;
    impl.ok = false;
    impl.npu = false;
    impl.htpNodes = 0;
    impl.cpuNodes = 0;
    // Launch evidence for the intermittent NPU failure ("sometimes it
    // starts, sometimes QNN_DEVICE_ERROR_INVALID_CONFIG"): every NPU load
    // logs what it inherited and what it normalized, and a
    // failure appends the process facts (mapped host library, peers).
    std::string adspBeforeRaw;
    std::string dspBeforeRaw;
    bool npuAttempted = false;
    auto failNpu = [&](const std::string& text) {
        std::string full = text;
        if (npuAttempted)
            full += diag::npuFailureContext(adspBeforeRaw, dspBeforeRaw,
                                            impl.cfg.qnnRoot);
        diag::appendLaunchLog("[YOLO] load failed: " + full);
        return fail(full);
    };
    try {
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(std::max(1, impl.cfg.threads));
        options.SetGraphOptimizationLevel(
            GraphOptimizationLevel::ORT_ENABLE_ALL);
        options.SetLogSeverityLevel(ORT_LOGGING_LEVEL_ERROR);
        // Required by GetEpGraphAssignmentInfo() — the HTP-placement proof.
        options.AddConfigEntry("session.record_ep_graph_assignment_info", "1");

        // NPU: register the staged QNN plugin EP and pin every node it can
        // take to the Hexagon HTP. Any failure here is fatal — the M3 path
        // is NPU-only and must never degrade to the CPU silently.
        if (impl.cfg.backend == YoloConfig::Backend::Npu) {
            npuAttempted = true;
            if (const char* raw = std::getenv("ADSP_LIBRARY_PATH"))
                adspBeforeRaw = raw;
            if (impl.cfg.qnnRoot.empty())
                return failNpu("npu backend: qnnRoot is empty");
            const std::string provider =
                impl.cfg.qnnRoot + "/libonnxruntime_providers_qnn.so";
            const std::string htpLib = impl.cfg.qnnRoot + "/libQnnHtp.so";
            if (!detail::fileExists(provider) || !detail::fileExists(htpLib))
                return failNpu("npu backend: QNN runtime not staged under "
                               + impl.cfg.qnnRoot);

            dspBeforeRaw =
                detail::normalizeQnnEnvironment(impl.cfg.qnnRoot);
            const char* normalized = std::getenv("ADSP_LIBRARY_PATH");
            const char* dspNow = std::getenv("DSP_LIBRARY_PATH");
            const bool registeredNow = detail::ensureQnnProvider(provider);
            const std::string setupLine =
                "npu setup: qnnRoot=" + impl.cfg.qnnRoot
                + " adsp(before)="
                + (adspBeforeRaw.empty() ? "<unset>" : adspBeforeRaw)
                + " adsp(now)=" + (normalized ? normalized : "<unset>")
                + " dsp(before)="
                + (dspBeforeRaw.empty() ? "<unset>" : dspBeforeRaw)
                + " dsp(now)=" + (dspNow ? dspNow : "<unset>")
                + " provider="
                + (registeredNow ? "registered" : "reused")
                + " libQnnHtp(mapped)=" + diag::mappedQnnHostLibrary();
            const std::string tag = diag::logTag();
            std::fprintf(stderr, "[YOLO]%s%s\n",
                         tag.empty() ? " " : (" " + tag + " ").c_str(),
                         setupLine.c_str());
            diag::appendLaunchLog("[YOLO] " + setupLine);
            // Fail in about a second when the DSP link is wedged instead
            // of stalling 62 s and then blaming HTP placement (a glink
            // "intent request timed out" repeats every 10 s).
            // A wedge used to be a dead end; try the remoteproc restart
            // first and carry its exact outcome into
            // the on-screen error so the next step is unambiguous.
            if (detail::dspLinkProbe() == 0) {
                std::string recovery;
                if (detail::recoverDspLink(&recovery) == 1) {
                    diag::appendLaunchLog("[YOLO] " + recovery);
                } else {
                    return failNpu(
                        "npu backend: Hexagon DSP is not responding "
                        "(fastrpc probe timed out); " + recovery);
                }
            }
            const std::vector<Ort::ConstEpDevice> qnnDevices =
                detail::qnnDevices();
            if (qnnDevices.empty())
                return failNpu("npu backend: QNN EP has no devices (HTP "
                               "unavailable; CPU fallback refused)");
            std::unordered_map<std::string, std::string> npuOptions;
            npuOptions["backend_path"] = htpLib;
            npuOptions["htp_performance_mode"] =
                impl.cfg.htpPerformanceMode;
            options.AppendExecutionProvider_V2(detail::sharedEnv(),
                                               qnnDevices,
                                               npuOptions);
        }

        impl.session = std::make_unique<Ort::Session>(
            detail::sharedEnv(), modelPath.c_str(), options);

        Ort::AllocatorWithDefaultOptions allocator;
        impl.inputName =
            impl.session->GetInputNameAllocated(0, allocator).get();
        impl.outputName =
            impl.session->GetOutputNameAllocated(0, allocator).get();

        // Trust the model's fixed input side over the requested default.
        const auto shape = impl.session
                               ->GetInputTypeInfo(0)
                               .GetTensorTypeAndShapeInfo()
                               .GetShape();
        if (shape.size() == 4 && shape[2] > 0 && shape[3] > 0
            && shape[2] != shape[3])
            return fail("model input is not square");
        if (shape.size() == 4 && shape[2] > 0)
            impl.cfg.inputSize = static_cast<int>(shape[2]);
        if (impl.cfg.inputSize <= 0)
            return fail("model input size is unknown");

        impl.input.assign(static_cast<std::size_t>(3) * impl.cfg.inputSize
                              * impl.cfg.inputSize,
                          kPadValue);

        // NPU: prove the graph sits on the HTP, then run one warm-up
        // inference so QNN graph preparation is not charged to the first
        // live frame.
        if (impl.cfg.backend == YoloConfig::Backend::Npu) {
            try {
                const detail::GraphPlacement placement =
                    detail::graphPlacement(*impl.session);
                impl.htpNodes = placement.htpNodes;
                impl.cpuNodes = placement.cpuNodes;
            } catch (const std::exception& e) {
                return failNpu(std::string("npu backend: graph placement "
                                           "query failed: ")
                               + e.what());
            }
            if (impl.htpNodes == 0)
                return failNpu("npu backend: the model was not placed on the "
                               "HTP (silent CPU fallback refused)");
            impl.npu = true;
            try {
                const std::array<int64_t, 4> dims{1, 3, impl.cfg.inputSize,
                                                  impl.cfg.inputSize};
                auto memory = Ort::MemoryInfo::CreateCpu(
                    OrtArenaAllocator, OrtMemTypeDefault);
                auto tensor = Ort::Value::CreateTensor<float>(
                    memory, impl.input.data(), impl.input.size(), dims.data(),
                    dims.size());
                const char* inputNames[] = {impl.inputName.c_str()};
                const char* outputNames[] = {impl.outputName.c_str()};
                impl.session->Run(Ort::RunOptions{nullptr}, inputNames,
                                  &tensor, 1, outputNames, 1);
            } catch (const std::exception& e) {
                return failNpu(std::string("npu backend: warm-up inference "
                                           "failed: ")
                               + e.what());
            }
        }
    } catch (const Ort::Exception& e) {
        impl.session.reset();
        impl.npu = false;
        return failNpu(e.what());
    } catch (const std::exception& e) {
        impl.session.reset();
        impl.npu = false;
        return failNpu(e.what());
    }

    impl.ok = true;
    return true;
}

bool YoloDetector::npuActive() const noexcept
{
    return m_impl->npu;
}

std::string YoloDetector::backendDescription() const
{
    const Impl& impl = *m_impl;
    if (impl.npu) {
        return "QNN/HTP (" + std::to_string(impl.htpNodes) + " nodes on HTP, "
               + std::to_string(impl.cpuNodes) + " on CPU), "
               + impl.cfg.htpPerformanceMode;
    }
    return "CPU (" + std::to_string(impl.cfg.threads) + " threads)";
}

bool YoloDetector::loaded() const noexcept
{
    return m_impl->ok;
}

const YoloConfig& YoloDetector::config() const noexcept
{
    return m_impl->cfg;
}

std::string YoloDetector::label(int classId) const
{
    constexpr int kCount = int(sizeof(kCoco80) / sizeof(kCoco80[0]));
    if (classId >= 0 && classId < kCount)
        return kCoco80[classId];
    return "class " + std::to_string(classId);
}

Letterbox YoloDetector::letterboxFor(int srcW, int srcH, int inputSize)
{
    Letterbox lb;
    if (srcW <= 0 || srcH <= 0 || inputSize <= 0)
        return lb;
    lb.scale = std::min(float(inputSize) / float(srcW),
                        float(inputSize) / float(srcH));
    lb.padX = (float(inputSize) - float(srcW) * lb.scale) * 0.5f;
    lb.padY = (float(inputSize) - float(srcH) * lb.scale) * 0.5f;
    return lb;
}

std::vector<Detection> YoloDetector::decode(const float* output, int rows,
                                            int cols, const Letterbox& lb,
                                            int srcW, int srcH,
                                            float confidence, float iou,
                                            int maxDetections)
{
    std::vector<Detection> candidates;
    if (output == nullptr || rows <= 4 || cols <= 0 || lb.scale <= 0.f
        || srcW <= 0 || srcH <= 0)
        return candidates;
    const int classes = rows - 4;
    candidates.reserve(64);

    for (int i = 0; i < cols; ++i) {
        float best = 0.f;
        int bestId = -1;
        for (int c = 0; c < classes; ++c) {
            const float score = output[(4 + c) * cols + i];
            if (score > best) {
                best = score;
                bestId = c;
            }
        }
        if (bestId < 0 || best < confidence)
            continue;

        const float cx = output[i];
        const float cy = output[cols + i];
        const float w = output[2 * cols + i];
        const float h = output[3 * cols + i];
        if (!(w > 0.f) || !(h > 0.f))
            continue;

        Detection det;
        det.classId = bestId;
        det.confidence = best;
        det.x = (cx - w * 0.5f - lb.padX) / lb.scale;
        det.y = (cy - h * 0.5f - lb.padY) / lb.scale;
        det.w = w / lb.scale;
        det.h = h / lb.scale;
        // Clip to the frame; drop boxes that fall outside it completely.
        const float x0 = std::max(0.f, det.x);
        const float y0 = std::max(0.f, det.y);
        const float x1 = std::min(float(srcW), det.x + det.w);
        const float y1 = std::min(float(srcH), det.y + det.h);
        if (x1 - x0 < 1.f || y1 - y0 < 1.f)
            continue;
        det.x = x0;
        det.y = y0;
        det.w = x1 - x0;
        det.h = y1 - y0;
        candidates.push_back(det);
    }

    // Class-aware greedy NMS: an overlapping bicycle does not suppress the
    // person riding it, but duplicate anchors of one class collapse.
    std::vector<int> order(candidates.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&candidates](int a, int b) {
        return candidates[a].confidence > candidates[b].confidence;
    });
    std::vector<char> removed(candidates.size(), 0);
    std::vector<Detection> kept;
    for (std::size_t oi = 0; oi < order.size(); ++oi) {
        const int i = order[oi];
        if (removed[i])
            continue;
        kept.push_back(candidates[i]);
        if (int(kept.size()) >= maxDetections)
            break;
        for (std::size_t oj = oi + 1; oj < order.size(); ++oj) {
            const int j = order[oj];
            if (removed[j] || candidates[j].classId != candidates[i].classId)
                continue;
            if (boxIou(candidates[i], candidates[j]) > iou)
                removed[j] = 1;
        }
    }
    return kept;
}

std::vector<Detection> YoloDetector::detect(const core::Frame& frame)
{
    Impl& impl = *m_impl;
    if (!impl.ok || !impl.session)
        return {};
    if (frame.format != core::PixelFormat::BGRA32 || frame.width == 0
        || frame.height == 0)
        return {};
    const std::byte* raw = frame.cpuData();
    if (raw == nullptr)
        return {};

    const int srcW = static_cast<int>(frame.width);
    const int srcH = static_cast<int>(frame.height);
    const int S = impl.cfg.inputSize;
    const auto stride = frame.buffer.planes[0].stride != 0
                            ? frame.buffer.planes[0].stride
                            : frame.width * 4u;
    if (stride < frame.width * 4u)
        return {};

    const auto* pixels = reinterpret_cast<const std::uint8_t*>(raw);
    auto at = [pixels, stride](int x, int y) {
        return pixels + std::size_t(y) * stride + std::size_t(x) * 4u;
    };

    // Letterbox BGRA -> RGB float NCHW. Pad pixels keep kPadValue.
    const Letterbox lb = letterboxFor(srcW, srcH, S);
    std::fill(impl.input.begin(), impl.input.end(), kPadValue);
    float* planeR = impl.input.data();
    float* planeG = planeR + std::size_t(S) * S;
    float* planeB = planeG + std::size_t(S) * S;
    for (int dy = 0; dy < S; ++dy) {
        const float sy = (dy + 0.5f - lb.padY) / lb.scale - 0.5f;
        if (sy < -0.5f || sy > srcH - 0.5f)
            continue;
        const int y0 = std::clamp(int(std::floor(sy)), 0, srcH - 1);
        const int y1 = std::min(y0 + 1, srcH - 1);
        const float fy = sy - std::floor(sy);
        for (int dx = 0; dx < S; ++dx) {
            const float sx = (dx + 0.5f - lb.padX) / lb.scale - 0.5f;
            if (sx < -0.5f || sx > srcW - 0.5f)
                continue;
            const int x0 = std::clamp(int(std::floor(sx)), 0, srcW - 1);
            const int x1 = std::min(x0 + 1, srcW - 1);
            const float fx = sx - std::floor(sx);
            const std::uint8_t* p00 = at(x0, y0);
            const std::uint8_t* p10 = at(x1, y0);
            const std::uint8_t* p01 = at(x0, y1);
            const std::uint8_t* p11 = at(x1, y1);
            const std::size_t idx = std::size_t(dy) * S + dx;
            auto blend = [&](int channel) {
                const float v00 = p00[2 - channel];
                const float v10 = p10[2 - channel];
                const float v01 = p01[2 - channel];
                const float v11 = p11[2 - channel];
                const float top = v00 + (v10 - v00) * fx;
                const float bottom = v01 + (v11 - v01) * fx;
                return (top + (bottom - top) * fy) / 255.f;
            };
            planeR[idx] = blend(0);
            planeG[idx] = blend(1);
            planeB[idx] = blend(2);
        }
    }

    try {
        const std::array<int64_t, 4> dims{1, 3, S, S};
        auto memory =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        auto tensor = Ort::Value::CreateTensor<float>(
            memory, impl.input.data(), impl.input.size(), dims.data(),
            dims.size());
        const char* inputNames[] = {impl.inputName.c_str()};
        const char* outputNames[] = {impl.outputName.c_str()};
        auto outputs = impl.session->Run(Ort::RunOptions{nullptr}, inputNames,
                                         &tensor, 1, outputNames, 1);
        if (outputs.empty() || !outputs[0].IsTensor())
            return {};
        const auto info = outputs[0].GetTensorTypeAndShapeInfo();
        const auto shape = info.GetShape();
        if (shape.size() != 3)
            return {};
        const float* data = outputs[0].GetTensorData<float>();
        const auto total = static_cast<std::size_t>(info.GetElementCount());
        if (data == nullptr || total == 0)
            return {};

        const int a = static_cast<int>(shape[1]);
        const int b = static_cast<int>(shape[2]);
        if (a <= 4 || b <= 4)
            return {};
        // Two head layouts exist: [1, 4+C, anchors] (Ultralytics default) and
        // [1, anchors, 4+C] (some re-exports). The attribute axis is the
        // smaller one for any real YOLO anchor count; trust that over order.
        std::vector<Detection> dets;
        if (a <= b) {
            dets = decode(data, a, b, lb, srcW, srcH, impl.cfg.confidence,
                          impl.cfg.iou, impl.cfg.maxDetections);
        } else {
            std::vector<float> transposed(static_cast<std::size_t>(a) * b);
            for (int r = 0; r < a; ++r)
                for (int c = 0; c < b; ++c)
                    transposed[std::size_t(c) * a + r] =
                        data[std::size_t(r) * b + c];
            dets = decode(transposed.data(), b, a, lb, srcW, srcH,
                          impl.cfg.confidence, impl.cfg.iou,
                          impl.cfg.maxDetections);
        }
        // Stamps ride every box: the tracker and the latency stage key off
        // the SOURCE frame, never off the consumer's clock.
        const std::int64_t stampMs =
            frame.timestampNs > 0 ? frame.timestampNs / 1'000'000 : 0;
        for (Detection& d : dets) {
            d.timestampMs = stampMs;
            d.frameSequence = frame.sequenceNumber;
        }
        return dets;
    } catch (const Ort::Exception&) {
        return {};
    } catch (const std::exception&) {
        return {};
    }
    return {};
}

} // namespace evision::inference
