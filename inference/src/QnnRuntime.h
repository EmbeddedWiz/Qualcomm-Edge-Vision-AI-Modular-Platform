#pragma once

// Internal to evision_inference (not exported): the process-wide pieces of
// the QNN/HTP stack shared by every NPU consumer (M3 YOLO, M5 OSNet ReID).
//
// ORT ties the QNN provider-library registration to the Ort::Env: while a
// live env owns it, a second env cannot register it again ("EP library is
// already registered under QNNExecutionProvider"). One shared env, one
// registration, so a second session of the same process stays legal.
// OSNet ReID is a second consumer alongside YOLO.
//
// The environment normalization and the registration live here verbatim
// from YoloDetector.cpp so both consumers behave identically:
//   ADSP_LIBRARY_PATH := qnn root (exactly one directory);
//   DSP_LIBRARY_PATH  unset (fastrpc gives it precedence over ADSP and a
//   stale value breaks SetupBackend with QNN_DEVICE_ERROR_INVALID_CONFIG).

#include <onnxruntime_cxx_api.h>

#include <string>
#include <vector>

namespace evision::inference::detail {

// One ORT environment per process, owned by this translation unit.
Ort::Env& sharedEnv();

// Registers the staged QNN plugin EP exactly once. Returns true when this
// call registered it, false when an identical registration already existed.
// Throws std::runtime_error when a DIFFERENT provider path is requested —
// one QNN root per process.
bool ensureQnnProvider(const std::string& providerPath);

// Assigns ADSP_LIBRARY_PATH to `dir` and unsets DSP_LIBRARY_PATH.
// Returns the inherited DSP_LIBRARY_PATH value (empty when it was unset)
// for the load log.
std::string normalizeQnnEnvironment(const std::string& dir);

// QNN devices exposed by the shared env (empty when the HTP is missing).
std::vector<Ort::ConstEpDevice> qnnDevices();

// Liveness probe for the Hexagon fastrpc link. A wedged remote processor
// makes QNN initialization stall ~60 s and then fail with "the model was
// not placed on the HTP" (a glink "intent request timed out" repeats every
// 10 s). The bundled fastrpc_test performs a real DSP
// round-trip (calculator_sum) and catches that state in about a second.
// Returns 1 = alive, 0 = wedged (probe timed out), -1 = probe unavailable
// (no fastrpc_test, non-Linux).
int dspLinkProbe();

// Best-effort recovery for a wedged cDSP link: bring the NPU back without
// a board reboot. Locates the remoteproc node whose
// `name` is "cdsp" (indices are not stable across kernels), cycles it
// through the sysfs `state` attribute with passwordless sudo, waits for
// the kernel to settle and re-probes fastrpc. Every write is bounded so a
// kernel stuck on a fault cannot black-hole the caller.
// Returns 1 = the link is alive now, 0 = still dead, -1 = nothing was
// attempted (non-Linux, node missing, bootloader-owned or not restarted).
// `note` receives a one-line result for the launch log and on-screen error.
int recoverDspLink(std::string* note);

// Graph placement from GetEpGraphAssignmentInfo(). Throws Ort::Exception
// when the query fails (the caller turns it into a load error).
struct GraphPlacement {
    int htpNodes = 0;
    int cpuNodes = 0;
};
GraphPlacement graphPlacement(Ort::Session& session);

bool fileExists(const std::string& path);

} // namespace evision::inference::detail
