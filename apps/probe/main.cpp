// Headless input probe: no Qt, no GUI. Opens one source through InputManager,
// counts frames and reports the final state. This is the acceptance tool for
// the Qt-free input layer on the Radxa board.
//
//   evision_probe --image frame.png [--single-shot] [--fps 10] [--frames 10]
//   evision_probe --mock [--fps 30] [--frames 10]
//
// --frames 0 waits until end of stream (or the 10 s safety timeout).

#include "backends/image/ImageSource.h"
#include "backends/mock/MockSource.h"
#include "evision/core/FrameBus.h"
#include "evision/input/InputManager.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>

namespace {

using namespace std::chrono_literals;

const char* pixelFormatName(evision::core::PixelFormat format)
{
    using evision::core::PixelFormat;
    switch (format) {
    case PixelFormat::Gray8:  return "Gray8";
    case PixelFormat::RGB24:  return "RGB24";
    case PixelFormat::BGR24:  return "BGR24";
    case PixelFormat::RGBA32: return "RGBA32";
    case PixelFormat::BGRA32: return "BGRA32";
    case PixelFormat::NV12:   return "NV12";
    default:                  return "Unknown";
    }
}

const char* stateName(evision::input::InputState state)
{
    using evision::input::InputState;
    switch (state) {
    case InputState::Closed:  return "Closed";
    case InputState::Open:    return "Open";
    case InputState::Running: return "Running";
    case InputState::Paused:  return "Paused";
    case InputState::Ended:   return "Ended";
    case InputState::Error:   return "Error";
    }
    return "Unknown";
}

class PrintSink final : public evision::core::IFrameSink {
public:
    void onFrame(std::shared_ptr<const evision::core::Frame> frame) override
    {
        {
            std::lock_guard lock(mutex);
            ++count;
            std::cout << "frame " << frame->sequenceNumber
                      << "  " << frame->width << 'x' << frame->height
                      << "  " << pixelFormatName(frame->format)
                      << "  ts=" << frame->timestampNs
                      << "  source=" << frame->sourceId
                      << "  epoch=" << frame->sourceEpoch
                      << "  bytes=" << frame->cpuSize() << '\n';
        }
        cv.notify_all();
    }

    void onEndOfStream(std::uint64_t sourceId) override
    {
        {
            std::lock_guard lock(mutex);
            eos = true;
            std::cout << "end of stream: source=" << sourceId << '\n';
        }
        cv.notify_all();
    }

    void onSourceError(std::uint64_t sourceId, const std::string& message) override
    {
        {
            std::lock_guard lock(mutex);
            error = message;
            std::cout << "source error: source=" << sourceId << "  " << message << '\n';
        }
        cv.notify_all();
    }

    std::mutex mutex;
    std::condition_variable cv;
    std::uint64_t count = 0;
    bool eos = false;
    std::string error;
};

struct Args {
    std::string imagePath;
    bool mock = false;
    bool singleShot = false;
    double fps = 0.0;
    int frames = -1;
};

bool parseArgs(int argc, char** argv, Args& args, std::string& error)
{
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto nextValue = [&](const char* what, std::string& out) {
            if (i + 1 >= argc) {
                error = std::string("missing value after ") + what;
                return false;
            }
            out = argv[++i];
            return true;
        };

        if (a == "--image") {
            if (!nextValue("--image", args.imagePath)) {
                return false;
            }
        } else if (a == "--mock") {
            args.mock = true;
        } else if (a == "--single-shot") {
            args.singleShot = true;
        } else if (a == "--fps") {
            std::string value;
            if (!nextValue("--fps", value)) {
                return false;
            }
            args.fps = std::atof(value.c_str());
            if (args.fps <= 0.0) {
                error = "--fps must be > 0";
                return false;
            }
        } else if (a == "--frames") {
            std::string value;
            if (!nextValue("--frames", value)) {
                return false;
            }
            args.frames = std::atoi(value.c_str());
            if (args.frames < 0) {
                error = "--frames must be >= 0";
                return false;
            }
        } else if (a == "--help" || a == "-h") {
            error = "usage";
            return false;
        } else {
            error = "unknown argument: " + a;
            return false;
        }
    }

    if (args.mock && !args.imagePath.empty()) {
        error = "choose exactly one of --image PATH or --mock";
        return false;
    }
    if (!args.mock && args.imagePath.empty()) {
        error = "choose exactly one of --image PATH or --mock";
        return false;
    }
    if (args.mock && args.singleShot) {
        error = "--single-shot applies to --image only";
        return false;
    }

    if (args.fps <= 0.0) {
        args.fps = args.mock ? 30.0 : 10.0;
    }
    if (args.frames < 0) {
        args.frames = args.singleShot ? 1 : 10;
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    Args args;
    std::string error;
    if (!parseArgs(argc, argv, args, error)) {
        if (error == "usage") {
            std::cout << "usage: evision_probe (--image PATH [--single-shot] | --mock)"
                         " [--fps N] [--frames N]\n";
        } else {
            std::cerr << "error: " << error << '\n';
        }
        return 2;
    }

    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    PrintSink sink;
    bus.subscribe(&sink);

    std::unique_ptr<evision::input::IInputSource> source;
    if (args.mock) {
        evision::input::InputDescriptor descriptor;
        descriptor.id = 1;
        descriptor.kind = evision::input::InputKind::OnlineCamera;
        descriptor.name = "probe mock";
        descriptor.locator = "mock://probe";
        source = std::make_unique<evision::input::MockSource>(descriptor, args.fps);
    } else {
        evision::input::ImageSourceConfig config;
        config.path = args.imagePath;
        config.mode = args.singleShot ? evision::input::ImageMode::SingleShot
                                      : evision::input::ImageMode::FrameHold;
        config.fps = args.fps;
        source = std::make_unique<evision::input::ImageSource>(100, config);
    }

    if (!manager.addSource(std::move(source), error)) {
        std::cerr << "error: " << error << '\n';
        return 1;
    }

    const auto id = manager.inputs().front().id;
    if (!manager.setActive(id, error) || !manager.start(error)) {
        std::cerr << "error: " << error << '\n';
        return 1;
    }

    bool timedOut = false;
    {
        std::unique_lock lock(sink.mutex);
        const bool waitForEos = args.singleShot || args.frames == 0;
        const bool done = sink.cv.wait_for(lock, 10s, [&] {
            return !sink.error.empty() || sink.eos ||
                   (!waitForEos && args.frames > 0 &&
                    sink.count >= static_cast<std::uint64_t>(args.frames));
        });
        timedOut = !done;
    }

    manager.stop();
    const auto status = manager.status();
    manager.shutdown();

    std::uint64_t count = 0;
    std::string sinkError;
    bool eos = false;
    {
        std::lock_guard lock(sink.mutex);
        count = sink.count;
        sinkError = sink.error;
        eos = sink.eos;
    }

    std::cout << "summary: frames=" << count
              << "  eos=" << (eos ? "yes" : "no")
              << "  state=" << stateName(status.state)
              << "  message='" << status.message << "'\n";

    if (timedOut) {
        std::cerr << "error: timeout waiting for frames\n";
        return 1;
    }
    if (!sinkError.empty()) {
        std::cerr << "error: " << sinkError << '\n';
        return 1;
    }
    if (count == 0) {
        std::cerr << "error: no frames received\n";
        return 1;
    }
    return 0;
}
