#include "evision/input/InputManager.h"

#include <algorithm>
#include <utility>

namespace evision::input {
namespace {

void eraseById(std::vector<InputDescriptor>& order, InputId id)
{
    order.erase(std::remove_if(order.begin(), order.end(),
                               [id](const InputDescriptor& d) { return d.id == id; }),
                order.end());
}

} // namespace

InputManager::InputManager(core::IFrameBus& bus) : bus_(bus) {}

InputManager::~InputManager()
{
    shutdown();

    // Close the remaining (inactive) sources outside both locks: a source's
    // close() may join a producer thread, and that thread must still be able
    // to call onFrame()/onEndOfStream() without deadlocking on mutex_.
    std::map<InputId, std::unique_ptr<IInputSource>> remaining;
    {
        std::lock_guard control(controlMutex_);
        std::lock_guard lock(mutex_);
        remaining.swap(sources_);
        order_.clear();
    }
    for (auto& [id, source] : remaining) {
        (void)id;
        source->stop();
        source->close();
    }
}

bool InputManager::addSource(std::unique_ptr<IInputSource> source, std::string& error)
{
    if (!source) {
        error = "source is null";
        return false;
    }

    const InputDescriptor descriptor = source->descriptor();
    if (descriptor.id == 0) {
        error = "source id must be non-zero";
        return false;
    }

    std::lock_guard control(controlMutex_);
    std::lock_guard lock(mutex_);
    if (sources_.count(descriptor.id) != 0) {
        error = "duplicate input id " + std::to_string(descriptor.id);
        return false;
    }

    if (descriptor.kind == InputKind::OnlineCamera) {
        const auto online = std::count_if(order_.begin(), order_.end(),
                                          [](const InputDescriptor& d) {
                                              return d.kind == InputKind::OnlineCamera;
                                          });
        if (online >= static_cast<std::ptrdiff_t>(kMaxOnlineInputs)) {
            error = "online input limit reached (" +
                    std::to_string(kMaxOnlineInputs) + ")";
            return false;
        }
    }

    order_.push_back(descriptor);
    sources_.emplace(descriptor.id, std::move(source));
    return true;
}

bool InputManager::removeSource(InputId id, std::string& error)
{
    std::unique_ptr<IInputSource> removed;
    bool wasActive = false;

    {
        std::lock_guard control(controlMutex_);
        {
            std::lock_guard lock(mutex_);
            const auto it = sources_.find(id);
            if (it == sources_.end()) {
                error = "unknown input id " + std::to_string(id);
                return false;
            }

            if (activeId_ == id) {
                wasActive = true;
                state_ = InputState::Closed;
                message_.clear();
                activeId_ = 0;
            }

            removed = std::move(it->second);
            sources_.erase(it);
            eraseById(order_, id);
        }

        if (wasActive) {
            removed->stop();
        }
        removed->close();
    }
    return true;
}

std::vector<InputDescriptor> InputManager::inputs() const
{
    std::lock_guard lock(mutex_);
    return order_;
}

bool InputManager::setActive(InputId id, std::string& error)
{
    std::lock_guard control(controlMutex_);

    {
        std::lock_guard lock(mutex_);
        if (sources_.count(id) == 0) {
            error = "unknown input id " + std::to_string(id);
            return false;
        }

        if (activeId_ == id) {
            return true;
        }
    }

    // Update the selection BEFORE stopping the previous source so frames that
    // are already in flight are rejected by sourceId/epoch checks.
    IInputSource* previous = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (activeId_ != 0) {
            const auto it = sources_.find(activeId_);
            if (it != sources_.end()) {
                previous = it->second.get();
            }
        }
        activeId_ = id;
        ++epoch_;
        state_ = InputState::Closed;
        message_.clear();
    }

    if (previous != nullptr) {
        previous->stop();
        // Inactive online sources are closed: no warm standby (ADR-010).
        previous->close();
    }
    return true;
}

bool InputManager::start(std::string& error)
{
    std::lock_guard control(controlMutex_);

    IInputSource* source = nullptr;
    bool wasPaused = false;
    {
        std::lock_guard lock(mutex_);
        if (activeId_ == 0) {
            error = "no active input selected";
            return false;
        }
        const auto it = sources_.find(activeId_);
        if (it == sources_.end()) {
            error = "active input is not registered";
            return false;
        }
        if (state_ == InputState::Running) {
            return true;
        }
        if (state_ == InputState::Paused) {
            wasPaused = true;
        }
        source = it->second.get();
    }

    if (wasPaused) {
        {
            std::lock_guard lock(mutex_);
            state_ = InputState::Running;
        }
        source->resume();
        return true;
    }

    if (!source->open()) {
        error = source->lastError();
        std::lock_guard lock(mutex_);
        state_ = InputState::Error;
        message_ = error;
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        state_ = InputState::Running;
        message_.clear();
    }

    if (!source->start(*this)) {
        error = source->lastError();
        std::lock_guard lock(mutex_);
        state_ = InputState::Error;
        message_ = error;
        return false;
    }
    return true;
}

void InputManager::stop()
{
    std::lock_guard control(controlMutex_);

    IInputSource* source = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (state_ != InputState::Running && state_ != InputState::Paused) {
            return;
        }
        const auto it = sources_.find(activeId_);
        if (it != sources_.end()) {
            source = it->second.get();
        }
        // Set the state before stopping so frames racing with shutdown are
        // dropped rather than published.
        state_ = InputState::Open;
    }

    if (source != nullptr) {
        source->stop();
    }
}

bool InputManager::pause(std::string& error)
{
    std::lock_guard control(controlMutex_);

    IInputSource* source = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (state_ != InputState::Running) {
            error = "pause requires a running input";
            return false;
        }
        const auto it = sources_.find(activeId_);
        if (it == sources_.end()) {
            error = "active input is not registered";
            return false;
        }
        // Stop accepting frames immediately; the producer may already have one
        // in flight, and onFrame() will drop it.
        state_ = InputState::Paused;
        source = it->second.get();
    }

    source->pause();
    return true;
}

bool InputManager::resume(std::string& error)
{
    std::lock_guard control(controlMutex_);

    IInputSource* source = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (state_ != InputState::Paused) {
            error = "resume requires a paused input";
            return false;
        }
        const auto it = sources_.find(activeId_);
        if (it == sources_.end()) {
            error = "active input is not registered";
            return false;
        }
        state_ = InputState::Running;
        source = it->second.get();
    }

    source->resume();
    return true;
}

void InputManager::shutdown()
{
    std::lock_guard control(controlMutex_);

    IInputSource* source = nullptr;
    {
        std::lock_guard lock(mutex_);
        if (activeId_ != 0) {
            const auto it = sources_.find(activeId_);
            if (it != sources_.end()) {
                source = it->second.get();
            }
        }
        state_ = InputState::Closed;
        message_.clear();
    }

    if (source != nullptr) {
        source->stop();
        source->close();
    }
}

InputStatus InputManager::status() const
{
    std::lock_guard lock(mutex_);
    InputStatus result;
    result.state = state_;
    result.activeId = activeId_;
    result.epoch = epoch_;
    result.message = message_;
    return result;
}

void InputManager::onFrame(std::shared_ptr<const core::Frame> frame)
{
    if (!frame) {
        return;
    }

    std::shared_ptr<const core::Frame> outgoing;
    {
        std::lock_guard lock(mutex_);
        if (state_ != InputState::Running || frame->sourceId != activeId_) {
            return;
        }
        if (frame->sourceEpoch == epoch_) {
            outgoing = std::move(frame);
        } else {
            // Stamp the epoch without touching the pixels: the envelope is
            // copied, the shared buffer is not.
            auto stamped = std::make_shared<core::Frame>(*frame);
            stamped->sourceEpoch = epoch_;
            outgoing = std::move(stamped);
        }
    }

    bus_.publish(std::move(outgoing));
}

void InputManager::onSourceDetached(std::uint64_t sourceId)
{
    core::SourceEvent event;
    {
        std::lock_guard lock(mutex_);
        if (sourceId != activeId_ || state_ == InputState::Closed ||
            state_ == InputState::Error) {
            return;
        }
        // The device disappeared (unplug, permission lost). A camera backend is
        // expected to stop its own producer before reporting this; the manager
        // only records the state and stops publishing.
        state_ = InputState::Error;
        message_ = "source detached";
        event.kind = core::SourceEventKind::Detached;
        event.sourceId = sourceId;
        event.sourceEpoch = epoch_;
        event.message = message_;
    }
    bus_.publishEvent(event);
}

void InputManager::onEndOfStream(std::uint64_t sourceId)
{
    core::SourceEvent event;
    {
        std::lock_guard lock(mutex_);
        if (sourceId != activeId_) {
            return;
        }
        if (state_ != InputState::Running && state_ != InputState::Paused) {
            // stop()/setActive() already moved the state; the late EOS is stale.
            return;
        }
        state_ = InputState::Ended;
        message_ = "end of stream";
        event.kind = core::SourceEventKind::EndOfStream;
        event.sourceId = sourceId;
        event.sourceEpoch = epoch_;
        event.message = message_;
    }
    bus_.publishEvent(event);
}

void InputManager::onSourceError(std::uint64_t sourceId, const std::string& message)
{
    core::SourceEvent event;
    {
        std::lock_guard lock(mutex_);
        if (sourceId != activeId_) {
            return;
        }
        state_ = InputState::Error;
        message_ = message.empty() ? "source error" : message;
        event.kind = core::SourceEventKind::Error;
        event.sourceId = sourceId;
        event.sourceEpoch = epoch_;
        event.message = message_;
    }
    bus_.publishEvent(event);
}

} // namespace evision::input
