#include "backends/mock/MockSource.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>
#include <vector>

namespace evision::input {
namespace {

std::string makeError(const char* text)
{
    return text;
}

} // namespace

MockSource::MockSource(InputDescriptor descriptor, double fps)
    : descriptor_(std::move(descriptor)), fps_(fps > 0.0 ? fps : 30.0)
{
    if (descriptor_.width == 0) {
        descriptor_.width = 640;
    }
    if (descriptor_.height == 0) {
        descriptor_.height = 480;
    }
    if (descriptor_.fps <= 0.0) {
        descriptor_.fps = fps_;
    }
    if (descriptor_.name.empty()) {
        descriptor_.name = "Mock " + std::to_string(descriptor_.id);
    }
}

MockSource::~MockSource()
{
    stop();
    close();
}

const InputDescriptor& MockSource::descriptor() const
{
    return descriptor_;
}

bool MockSource::open()
{
    if (open_.load(std::memory_order_acquire)) {
        return true;
    }

    {
        std::lock_guard lock(mutex_);
        error_.clear();
        sequence_ = 0;
    }
    open_.store(true, std::memory_order_release);
    return true;
}

void MockSource::close()
{
    stop();
    open_.store(false, std::memory_order_release);
}

bool MockSource::start(core::IFrameSink& sink)
{
    if (!open_.load(std::memory_order_acquire)) {
        std::lock_guard lock(mutex_);
        error_ = makeError("mock source is not open");
        return false;
    }

    stop();

    {
        std::lock_guard lock(mutex_);
        sink_ = &sink;
        error_.clear();
        sequence_ = 0;
    }

    running_.store(true, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    thread_ = std::thread(&MockSource::run, this);
    return true;
}

void MockSource::stop()
{
    {
        std::lock_guard lock(mutex_);
        running_.store(false, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
    }
    wake_.notify_all();

    if (thread_.joinable()) {
        thread_.join();
    }

    std::lock_guard lock(mutex_);
    sink_ = nullptr;
}

void MockSource::pause()
{
    paused_.store(true, std::memory_order_release);
    wake_.notify_all();
}

void MockSource::resume()
{
    paused_.store(false, std::memory_order_release);
    wake_.notify_all();
}

std::string MockSource::lastError() const
{
    std::lock_guard lock(mutex_);
    return error_;
}

void MockSource::run()
{
    using clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    const auto frameInterval =
        std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / fps_));
    auto next = clock::now();

    const std::uint32_t width = descriptor_.width;
    const std::uint32_t height = descriptor_.height;
    const std::size_t bytesPerFrame =
        static_cast<std::size_t>(width) * height * 3u;

    while (running_.load(std::memory_order_acquire)) {
        {
            std::unique_lock lock(mutex_);
            wake_.wait_until(lock, next, [this] {
                return !running_.load(std::memory_order_acquire) ||
                       paused_.load(std::memory_order_acquire);
            });
            if (!running_.load(std::memory_order_acquire)) {
                break;
            }
            if (paused_.load(std::memory_order_acquire)) {
                // Sleep without a deadline until resume() or stop() arrives.
                wake_.wait(lock, [this] {
                    return !running_.load(std::memory_order_acquire) ||
                           !paused_.load(std::memory_order_acquire);
                });
                if (!running_.load(std::memory_order_acquire)) {
                    break;
                }
                next = clock::now();
            }
        }

        auto bytes = std::make_shared<std::vector<std::byte>>(bytesPerFrame);
        const std::uint8_t phase = static_cast<std::uint8_t>(sequence_ & 0xFFu);
        for (std::uint32_t y = 0; y < height; ++y) {
            const std::uint8_t green = static_cast<std::uint8_t>((y * 255u) / height);
            std::byte* row = bytes->data() + static_cast<std::size_t>(y) * width * 3u;
            for (std::uint32_t x = 0; x < width; ++x) {
                row[x * 3u + 0] = static_cast<std::byte>((x * 255u) / width);
                row[x * 3u + 1] = static_cast<std::byte>(green);
                row[x * 3u + 2] = static_cast<std::byte>(phase);
            }
        }

        auto frame = std::make_shared<core::Frame>();
        frame->buffer.type = core::MemoryType::Cpu;
        frame->buffer.cpu.bytes = std::move(bytes);
        frame->buffer.planes = {core::Plane{0, width * 3u}, core::Plane{}, core::Plane{}};
        frame->buffer.planeCount = 1;
        frame->width = width;
        frame->height = height;
        frame->format = core::PixelFormat::RGB24;
        frame->colorSpace = core::ColorSpace::SRGB;
        frame->colorRange = core::ColorRange::Full;
        frame->sequenceNumber = sequence_++;
        frame->timestampNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 clock::now().time_since_epoch())
                                 .count();
        frame->sourceId = descriptor_.id;

        core::IFrameSink* sink = nullptr;
        {
            std::lock_guard lock(mutex_);
            sink = sink_;
        }
        if (sink != nullptr) {
            sink->onFrame(std::move(frame));
        }

        next += frameInterval;
        const auto now = clock::now();
        if (next < now) {
            next = now;
        }
    }
}

} // namespace evision::input
