#pragma once

#include <functional>

namespace evision::core {

/// Runs delivery tasks for ONE bus subscription.
///
/// The bus hands over one "pump" task at a time per subscription and only
/// schedules the next one after the previous returned, so an executor never
/// sees concurrent tasks of the same subscription. Implementations must be
/// callable from any thread and must return from submit() immediately:
/// running the task inline on the submitting (publishing) thread would move
/// the sink callback back onto the capture path.
///
/// Default (when SubscriptionOptions::executor is null) is a dedicated worker
/// thread owned by the bus, so every subscriber gets independent execution
/// rather than sharing one sequential worker.
class IExecutor {
public:
    virtual ~IExecutor() = default;

    virtual void submit(std::function<void()> task) = 0;
};

} // namespace evision::core
