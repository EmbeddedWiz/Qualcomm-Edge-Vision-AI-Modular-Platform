#pragma once

#include "evision/core/Frame.h"
#include "evision/core/IExecutor.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace evision::core {

enum class DropPolicy : std::uint8_t {
    /// Keep the newer frame and discard the one that is being published now.
    DropNewest = 0,
    /// Prefer the newest frame; if delivery is late, skip the backlog.
    DropOldest,
    /// Deliver only the most recent frame, coalescing intermediate ones.
    LatestOnly,
};

/// Per-subscriber delivery contract. Defaults deliver every frame.
struct SubscriptionOptions {
    /// Minimum spacing between two deliveries. Zero means "every frame".
    std::chrono::nanoseconds minInterval{0};

    DropPolicy policy = DropPolicy::DropNewest;

    /// Bound of frames waiting for this subscriber's executor. Frames that do
    /// not fit are resolved by `policy`; events are never dropped. Zero and
    /// DropPolicy::LatestOnly both mean "one pending frame".
    std::size_t queueDepth = 8;

    /// Delivery thread for this subscription. Null = the bus owns a dedicated
    /// worker thread (default). The GUI supplies a Qt-event-loop executor so
    /// its widgets are touched only on the GUI thread.
    std::shared_ptr<IExecutor> executor;

    /// Higher value is served first when several subscribers are ready.
    int priority = 0;

    /// Upper bound for holding a frame on behalf of this subscriber. Zero means
    /// "no bound"; reserved for the queued bus implementation.
    std::chrono::milliseconds maxHoldTime{0};

    /// Subscriber accepts a CPU copy when the pool cannot provide another
    /// reference. False means "drop instead of copy".
    bool allowCopy = false;

    /// Cheap pre-delivery filter (for example ROI/event gating). Runs on the
    /// publishing thread, must stay trivial.
    std::function<bool(const Frame&)> frameFilter;
};

} // namespace evision::core
