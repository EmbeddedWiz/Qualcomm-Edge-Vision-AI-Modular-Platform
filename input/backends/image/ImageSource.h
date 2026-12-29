#pragma once

#include "backends/image/ImageDecoder.h"
#include "evision/input/IInputSource.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace evision::input {

/// Still-image producer with the two modes required by the input spec:
/// Single Shot (one frame + end of stream) and Frame Hold (same pixels at a
/// configurable rate).
///
/// Pixel memory is decoded once in `open()` and shared by every published
/// frame, so Frame Hold allocates only a small envelope per tick.
class ImageSource final : public IInputSource {
public:
    ImageSource(InputId id, ImageSourceConfig config);
    ~ImageSource() override;

    ImageSource(const ImageSource&) = delete;
    ImageSource& operator=(const ImageSource&) = delete;

    [[nodiscard]] const InputDescriptor& descriptor() const override;

    bool open() override;
    void close() override;
    bool start(core::IFrameSink& sink) override;
    void stop() override;
    void pause() override;
    void resume() override;

    [[nodiscard]] std::string lastError() const override;

private:
    void run();
    void publishOne();

    InputDescriptor descriptor_;
    ImageSourceConfig config_;
    DecodedImage image_;

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    core::IFrameSink* sink_ = nullptr;
    std::thread thread_;
    std::string error_;

    std::atomic<bool> open_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};

    std::uint64_t sequence_ = 0;
};

} // namespace evision::input
