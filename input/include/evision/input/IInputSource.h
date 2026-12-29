#pragma once

#include "evision/core/IFrameSink.h"
#include "evision/input/InputTypes.h"

#include <string>

namespace evision::input {

/// One concrete producer of frames (camera, file decoder, still image).
///
/// Lifecycle: open -> start -> (pause/resume)* -> stop -> close. A source does
/// not know about epochs or the bus; it only pushes frames into the sink that
/// `start` was given. The owning InputManager stamps the epoch.
class IInputSource {
public:
    virtual ~IInputSource() = default;

    [[nodiscard]] virtual const InputDescriptor& descriptor() const = 0;

    /// Acquires the device/file. Returns false and fills `lastError()` on
    /// failure. Calling open twice is a no-op success.
    virtual bool open() = 0;
    virtual void close() = 0;

    /// Begins producing frames into `sink`. Must not block after spawning the
    /// producer thread. May only be called on an open source.
    virtual bool start(core::IFrameSink& sink) = 0;
    virtual void stop() = 0;

    virtual void pause() = 0;
    virtual void resume() = 0;

    [[nodiscard]] virtual std::string lastError() const = 0;
};

} // namespace evision::input
