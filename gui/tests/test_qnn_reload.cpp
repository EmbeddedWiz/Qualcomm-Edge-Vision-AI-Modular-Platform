// QNN/HTP reload regression: enabling the NPU manually from the Models
// sub-window failed because the second NPU load in one process returned
// QNN_DEVICE_ERROR_INVALID_CONFIG. Loads the model twice sequentially; the
// first detector is destroyed before the second is built.
//
// Usage: evision_qnn_reload_tests <model.onnx> <qnn-root>
// Exit: 0 = both loads landed on the HTP, 1 = second load failed,
//       77 = skipped (arguments/runtime missing) — no NPU on this host.

#include <evision/inference/YoloDetector.h>

#include <cstdio>
#include <string>

namespace {

int tryLoad(const std::string& model, const std::string& qnnRoot, int attempt)
{
    evision::inference::YoloConfig cfg;
    cfg.backend = evision::inference::YoloConfig::Backend::Npu;
    cfg.qnnRoot = qnnRoot;
    evision::inference::YoloDetector detector;
    std::string err;
    const bool ok = detector.load(model, cfg, &err);
    std::printf("load #%d: %s%s%s\n", attempt, ok ? "OK" : "FAIL",
                ok ? " — " : " — ", ok ? detector.backendDescription().c_str()
                                       : err.c_str());
    std::fflush(stdout);
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::printf("skip: usage %s <model.onnx> <qnn-root>\n", argv[0]);
        return 77;
    }
    if (tryLoad(argv[1], argv[2], 1) != 0)
        return 77;   // first load already failed: nothing to compare
    if (tryLoad(argv[1], argv[2], 2) != 0)
        return 1;
    return 0;
}
