// QNN/HTP overlapping sessions regression: the Models toggle intermittently
// failed with "EP library is already registered under
// QNNExecutionProvider". The reload test covers two SEQUENTIAL detectors;
// this one keeps the first detector alive and cold-starts a second one, the
// exact overlap a parked NPU consumer plus a new cold start produces.
//
// Usage: evision_qnn_twosessions_tests <model.onnx> <qnn-root>
// Exit: 0 = the overlapping load also landed on the HTP,
//       1 = the second load failed while the first was alive,
//       77 = skipped (arguments/runtime missing) — no NPU on this host.

#include <evision/inference/YoloDetector.h>

#include <cstdio>
#include <memory>
#include <string>

namespace {

bool tryLoad(evision::inference::YoloDetector& detector,
             const std::string& model, const std::string& qnnRoot,
             const char* label)
{
    evision::inference::YoloConfig cfg;
    cfg.backend = evision::inference::YoloConfig::Backend::Npu;
    cfg.qnnRoot = qnnRoot;
    std::string err;
    const bool ok = detector.load(model, cfg, &err);
    std::printf("%s: %s%s%s\n", label, ok ? "OK" : "FAIL",
                ok ? " — " : " — ",
                ok ? detector.backendDescription().c_str() : err.c_str());
    std::fflush(stdout);
    return ok;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 3) {
        std::printf("skip: usage %s <model.onnx> <qnn-root>\n", argv[0]);
        return 77;
    }
    auto first = std::make_unique<evision::inference::YoloDetector>();
    if (!tryLoad(*first, argv[1], argv[2], "overlap #1 (held)"))
        return 77;   // no working NPU here: nothing to compare

    auto second = std::make_unique<evision::inference::YoloDetector>();
    if (!tryLoad(*second, argv[1], argv[2], "overlap #2 (while #1 alive)"))
        return 1;
    return 0;
}
