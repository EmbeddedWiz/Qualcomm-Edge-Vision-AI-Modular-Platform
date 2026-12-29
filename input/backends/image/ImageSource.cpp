#include "backends/image/ImageSource.h"

#include <chrono>
#include <filesystem>
#include <utility>
#include <vector>

namespace evision::input {

ImageSource::ImageSource(InputId id, ImageSourceConfig config)
    : config_(std::move(config))
{
    if (config_.fps <= 0.0) {
        config_.fps = 30.0;
    }

    descriptor_.id = id;
    descriptor_.kind = InputKind::Image;
    descriptor_.locator = config_.path;
    descriptor_.fps = config_.mode == ImageMode::FrameHold ? config_.fps : 0.0;
    if (!config_.path.empty()) {
        descriptor_.name = std::filesystem::path(config_.path).filename().string();
        if (descriptor_.name.empty()) {
            descriptor_.name = config_.path;
        }
    } else {
        descriptor_.name = "Image " + std::to_string(id);
    }
}

ImageSource::~ImageSource()
{
    stop();
    close();
}

const InputDescriptor& ImageSource::descriptor() const
{
    return descriptor_;
}

bool ImageSource::open()
{
    if (open_.load(std::memory_order_acquire)) {
        return true;
    }

    DecodedImage decoded;
    std::string error;
    if (!decodeImageFile(config_.path, decoded, error)) {
        std::lock_guard lock(mutex_);
        error_ = std::move(error);
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        image_ = std::move(decoded);
        descriptor_.width = image_.width;
        descriptor_.height = image_.height;
        sequence_ = 0;
        error_.clear();
    }
    open_.store(true, std::memory_order_release);
    return true;
}

void ImageSource::close()
{
    stop();
    {
        std::lock_guard lock(mutex_);
        image_ = DecodedImage{};
    }
    open_.store(false, std::memory_order_release);
}

bool ImageSource::start(core::IFrameSink& sink)
{
    if (!open_.load(std::memory_order_acquire)) {
        std::lock_guard lock(mutex_);
        error_ = "image source is not open";
        return false;
    }

    stop();

    {
        std::lock_guard lock(mutex_);
        if (!image_.bytes || image_.width == 0 || image_.height == 0) {
            error_ = "image source has no decoded pixels";
            return false;
        }
        sink_ = &sink;
        sequence_ = 0;
        error_.clear();
    }

    running_.store(true, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    thread_ = std::thread(&ImageSource::run, this);
    return true;
}

void ImageSource::stop()
{
    running_.store(false, std::memory_order_release);
    paused_.store(false, std::memory_order_release);
    wake_.notify_all();

    if (thread_.joinable()) {
        thread_.join();
    }

    std::lock_guard lock(mutex_);
    sink_ = nullptr;
}

void ImageSource::pause()
{
    paused_.store(true, std::memory_order_release);
    wake_.notify_all();
}

void ImageSource::resume()
{
    paused_.store(false, std::memory_order_release);
    wake_.notify_all();
}

std::string ImageSource::lastError() const
{
    std::lock_guard lock(mutex_);
    return error_;
}

void ImageSource::publishOne()
{
    core::IFrameSink* sink = nullptr;
    std::uint64_t sequence = 0;
    DecodedImage image;
    {
        std::lock_guard lock(mutex_);
        sink = sink_;
        sequence = sequence_++;
        image = image_;
    }
    if (sink == nullptr || !image.bytes) {
        return;
    }

    auto frame = std::make_shared<core::Frame>();
    frame->buffer.type = core::MemoryType::Cpu;
    frame->buffer.cpu.bytes = std::move(image.bytes);
    frame->buffer.planes = {
        core::Plane{0, image.width * 3u},
        core::Plane{},
        core::Plane{},
    };
    frame->buffer.planeCount = 1;
    frame->width = image.width;
    frame->height = image.height;
    frame->format = image.format;
    frame->colorSpace = core::ColorSpace::SRGB;
    frame->colorRange = core::ColorRange::Full;
    frame->sequenceNumber = sequence;
    frame->timestampNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
    frame->sourceId = descriptor_.id;

    sink->onFrame(std::move(frame));
}

void ImageSource::run()
{
    if (config_.mode == ImageMode::SingleShot) {
        publishOne();
        running_.store(false, std::memory_order_release);

        core::IFrameSink* sink = nullptr;
        {
            std::lock_guard lock(mutex_);
            sink = sink_;
        }
        if (sink != nullptr) {
            sink->onEndOfStream(descriptor_.id);
        }
        return;
    }

    using clock = std::chrono::steady_clock;
    const auto frameInterval = std::chrono::duration_cast<clock::duration>(
        std::chrono::duration<double>(1.0 / config_.fps));
    auto next = clock::now();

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

        publishOne();

        next += frameInterval;
        const auto now = clock::now();
        if (next < now) {
            next = now;
        }
    }
}

} // namespace evision::input
