#pragma once

#include "evision/input/IInputSource.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace evision::input {

/// Synthetic producer used to build and test the pipeline without hardware.
/// It generates RGB24 frames with a moving gradient so consumers can verify
/// ordering, timestamps and delivery rates.
class MockSource final : public IInputSource {
public:
    explicit MockSource(InputDescriptor descriptor, double fps = 30.0);
    ~MockSource() override;

    MockSource(const MockSource&) = delete;
    MockSource& operator=(const MockSource&) = delete;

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

    InputDescriptor descriptor_;
    double fps_;

    std::atomic<bool> open_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    core::IFrameSink* sink_ = nullptr;
    std::thread thread_;
    std::string error_;

    std::uint64_t sequence_ = 0;
};

} // namespace evision::input
