#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace evision::input {

/// Capacity of the online registry, not a promise that this many devices exist.
inline constexpr std::size_t kMaxOnlineInputs = 3;

using InputId = std::uint64_t;

enum class InputKind : std::uint8_t {
    /// Real-time camera: CSI-2, USB/UVC or an IP network stream. The transport
    /// is a backend detail; the kind is still "online camera".
    OnlineCamera = 0,
    VideoFile,
    Image,
};

enum class InputState : std::uint8_t {
    Closed = 0,
    Open,
    Running,
    Paused,
    /// A finite source produced its last frame in this session (still image in
    /// Single Shot, end of a video file). The source is still open and can be
    /// started again.
    Ended,
    Error,
};

enum class ImageMode : std::uint8_t {
    /// Publish the decoded image once, then report end of stream.
    SingleShot = 0,
    /// Repeat the same image at the configured rate (Frame Hold).
    FrameHold,
};

/// Configuration of a still-image input. The decoder is chosen by the backend,
/// not by the InputManager.
struct ImageSourceConfig {
    std::string path;
    ImageMode mode = ImageMode::FrameHold;
    /// Output rate for Frame Hold; ignored by Single Shot.
    double fps = 30.0;
};

/// What the GUI sees in the source list. Only real, discovered inputs are
/// registered; empty slots are never fabricated.
struct InputDescriptor {
    InputId id = 0;
    InputKind kind = InputKind::OnlineCamera;
    std::string name;
    /// Backend-specific locator: device path, file path or URI.
    std::string locator;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    double fps = 0.0;
};

struct InputStatus {
    InputState state = InputState::Closed;
    InputId activeId = 0;
    std::uint64_t epoch = 0;
    std::string message;
};

} // namespace evision::input
