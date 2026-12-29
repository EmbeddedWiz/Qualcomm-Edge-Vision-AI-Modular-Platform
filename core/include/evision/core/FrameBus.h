#pragma once

#include "evision/core/IFrameSink.h"
#include "evision/core/SubscriptionOptions.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace evision::core {

using SubscriptionId = std::uint64_t;

enum class SourceEventKind : std::uint8_t {
    EndOfStream = 0,
    Error,
    Detached,
};

/// Control-plane notification that is not tied to a frame. Delivered to every
/// active subscriber in publish order, bypassing rate limits and frame filters.
struct SourceEvent {
    SourceEventKind kind = SourceEventKind::EndOfStream;
    std::uint64_t sourceId = 0;
    std::uint64_t sourceEpoch = 0;
    std::string message;
};

struct SubscriptionStats {
    std::uint64_t delivered = 0;
    std::uint64_t droppedRate = 0;
    /// Dropped by the queue bound / DropPolicy (queue full or coalesced).
    std::uint64_t droppedPolicy = 0;
    /// Legacy of the synchronous bus (publisher found the sink busy); always
    /// zero in the queued implementation, kept for API compatibility.
    std::uint64_t droppedBusy = 0;
    std::uint64_t filtered = 0;
    /// Frames waiting for this subscriber right now (sample, not cumulative).
    std::size_t queued = 0;
};

/// Broadcast of one immutable frame instance to N subscribers.
///
/// Contract: a published frame is delivered as the same `shared_ptr` to every
/// subscriber that accepts it, so pixels are never copied per subscriber.
class IFrameBus {
public:
    virtual ~IFrameBus() = default;

    virtual SubscriptionId subscribe(IFrameSink* sink,
                                     SubscriptionOptions options = {}) = 0;
    virtual void unsubscribe(SubscriptionId id) = 0;

    /// Non-blocking with respect to capture: a subscriber that is still busy
    /// receives a drop instead of stalling the publisher.
    virtual void publish(std::shared_ptr<const Frame> frame) = 0;

    /// Delivers an end-of-stream/error/detach notification to every active
    /// subscriber. Ordering with the last frame is preserved per subscriber.
    virtual void publishEvent(const SourceEvent& event) = 0;

    [[nodiscard]] virtual SubscriptionStats stats(SubscriptionId id) const = 0;
    [[nodiscard]] virtual std::size_t subscriberCount() const = 0;
};

/// Queued implementation: every
/// subscription owns a bounded frame queue and an independent executor
/// (dedicated worker thread unless the subscriber supplies one). publish() and
/// publishEvent() only enqueue, so a slow subscriber never delays the
/// publisher or another subscriber. Sinks run on their own executor thread.
class FrameBus final : public IFrameBus {
public:
    FrameBus();
    ~FrameBus() override;

    FrameBus(const FrameBus&) = delete;
    FrameBus& operator=(const FrameBus&) = delete;

    SubscriptionId subscribe(IFrameSink* sink,
                             SubscriptionOptions options = {}) override;
    void unsubscribe(SubscriptionId id) override;
    void publish(std::shared_ptr<const Frame> frame) override;
    void publishEvent(const SourceEvent& event) override;

    [[nodiscard]] SubscriptionStats stats(SubscriptionId id) const override;
    [[nodiscard]] std::size_t subscriberCount() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace evision::core
