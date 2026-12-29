#pragma once

#include <string>

namespace evision::inference::diag {

/// Version tag ("v0.8") prefixed to every log line, so a log excerpt
/// identifies the binary that produced it. Set by the app at start.
void setLogTag(const std::string& tag);
std::string logTag();

/// Appends one timestamped line to the shared launch log
/// ("/tmp/evision-launch.log" on POSIX; no-op where /proc is absent).
void appendLaunchLog(const std::string& line);

/// "NAME=<value>" pairs for the variables that change how the QNN runtime
/// and the windowing stack come up. Unset names print <unset>.
std::string environmentSnapshot();

/// Absolute path of the host libQnnHtp.so this process actually mapped.
/// The host half and the DSP-side skel must come from the same QNN drop.
std::string mappedQnnHostLibrary();

/// Live processes whose cmdline contains `needle`, each with the
/// ADSP_LIBRARY_PATH it inherited. "none" when there are none.
std::string otherInstances(const std::string& needle);

/// Multi-line evidence block for an NPU load failure: the inherited ADSP
/// and DSP values, their normalized values now, the mapped host library,
/// the QNN root, and any concurrent evision_demo. The `raw*Before`
/// arguments are the values seen BEFORE normalization ("" when unset).
/// DSP_LIBRARY_PATH matters because fastrpc gives it precedence over
/// ADSP_LIBRARY_PATH when looking up the HTP skel.
std::string npuFailureContext(const std::string& rawAdspBefore,
                              const std::string& rawDspBefore,
                              const std::string& qnnRoot);

} // namespace evision::inference::diag
