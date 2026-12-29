#pragma once

#include "evision/core/FrameBus.h"
#include "evision/input/IInputSource.h"
#include "evision/input/InputTypes.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace evision::input {

/// Owns the registered sources, enforces the single-active rule and stamps the
/// current epoch on every published frame.
///
/// The manager is a sink of the active source, not a frame buffer: it does not
/// queue, resize or convert. Delivery policy belongs to the bus subscription.
///
/// Threading:
/// - control calls (add/remove/setActive/start/stop/pause/resume/shutdown) are
///   serialized by an internal control mutex; they may block on device open or
///   producer join;
/// - `onFrame`/`onEndOfStream`/`onSourceError` run on the producer thread and
///   never take the control mutex, so a producer is not blocked by control;
/// - the manager (and every source) must outlive its IO use and be destroyed
///   before the frame bus it publishes into.
class InputManager final : public core::IFrameSink {
public:
    explicit InputManager(core::IFrameBus& bus);
    ~InputManager() override;

    InputManager(const InputManager&) = delete;
    InputManager& operator=(const InputManager&) = delete;

    /// Takes ownership of the source. Rejects duplicate ids and a fourth online
    /// source (kMaxOnlineInputs). Video files and images do not consume an
    /// online slot.
    bool addSource(std::unique_ptr<IInputSource> source, std::string& error);

    /// Stops and closes the source if it is active, then forgets it.
    bool removeSource(InputId id, std::string& error);

    [[nodiscard]] std::vector<InputDescriptor> inputs() const;

    /// Selects the source that will be started. Switching while running stops
    /// and closes the previous source and bumps the epoch.
    bool setActive(InputId id, std::string& error);

    bool start(std::string& error);
    void stop();

    bool pause(std::string& error);
    bool resume(std::string& error);

    /// Stops and closes the active source; the registry is preserved.
    void shutdown();

    [[nodiscard]] InputStatus status() const;

    // core::IFrameSink
    void onFrame(std::shared_ptr<const core::Frame> frame) override;
    void onSourceDetached(std::uint64_t sourceId) override;
    void onEndOfStream(std::uint64_t sourceId) override;
    void onSourceError(std::uint64_t sourceId, const std::string& message) override;

private:
    core::IFrameBus& bus_;

    /// Serializes the control plane (add/remove/select/start/stop/pause). The
    /// producer thread never takes this lock; `onFrame`/`onEndOfStream` only
    /// take `mutex_`. Control operations are therefore safe to call from one
    /// thread while frames are being published, but they do not try to make
    /// concurrent add/remove calls cheap or lock-free.
    mutable std::mutex controlMutex_;

    mutable std::mutex mutex_;
    std::map<InputId, std::unique_ptr<IInputSource>> sources_;
    std::vector<InputDescriptor> order_;

    InputId activeId_ = 0;
    std::uint64_t epoch_ = 0;
    InputState state_ = InputState::Closed;
    std::string message_;
};

} // namespace evision::input
