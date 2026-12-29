#pragma once

#include "evision/core/Frame.h"

#include <cstdint>
#include <memory>
#include <string>

namespace evision::core {

/// Receives frames from a bus subscription.
///
/// `onFrame` is invoked on the subscription's executor: a dedicated worker
/// thread by default, or the executor the subscription supplied (the GUI uses
/// its Qt event loop). It is never invoked on the publishing thread, so a slow
/// sink only fills its own bounded queue; heavy work (inference, disk I/O)
/// still belongs to the sink's own pipeline. Callbacks of one subscription are
/// sequential. A sink must not call back into the bus that is delivering to it.
class IFrameSink {
public:
    virtual ~IFrameSink() = default;

    virtual void onFrame(std::shared_ptr<const Frame> frame) = 0;

    /// Called when the observed source is stopped or replaced. Sinks use this to
    /// reset per-source state instead of guessing from sequence numbers.
    virtual void onSourceDetached(std::uint64_t /*sourceId*/) {}

    /// A finite source (still image in Single Shot, end of a video file) has
    /// produced its last frame for this session. No further `onFrame` calls are
    /// expected until the source is started again. Called on the producer
    /// thread, like `onFrame`.
    virtual void onEndOfStream(std::uint64_t /*sourceId*/) {}

    /// The producer hit an unrecoverable error and stopped publishing. The
    /// message is owned by the caller and must not be retained.
    virtual void onSourceError(std::uint64_t /*sourceId*/,
                               const std::string& /*message*/) {}
};

} // namespace evision::core
