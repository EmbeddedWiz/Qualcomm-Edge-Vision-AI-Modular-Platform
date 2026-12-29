#include "evision/core/FrameBus.h"
#include "evision/input/InputManager.h"
#include "backends/image/ImageSource.h"
#include "backends/mock/MockSource.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef EV_TEST_DATA_DIR
#define EV_TEST_DATA_DIR "."
#endif

namespace {

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << "  "         \
                      << #condition << '\n';                                    \
            ++failures;                                                         \
        }                                                                       \
    } while (false)

using namespace std::chrono_literals;

// The bus is queued (D-051): assertions on delivered/dropped counters wait
// for the subscription executor instead of assuming synchronous fan-out.
template <typename Predicate>
bool waitFor(Predicate predicate, std::chrono::milliseconds timeout = 3000ms)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

struct RecordingSink final : evision::core::IFrameSink {
    mutable std::mutex mutex;
    std::vector<std::shared_ptr<const evision::core::Frame>> frames;
    std::vector<std::uint64_t> epochs;
    std::atomic<int> eos{0};
    std::atomic<int> errors{0};

    void onFrame(std::shared_ptr<const evision::core::Frame> frame) override
    {
        std::lock_guard lock(mutex);
        frames.push_back(std::move(frame));
        epochs.push_back(frames.back()->sourceEpoch);
    }

    void onEndOfStream(std::uint64_t /*sourceId*/) override
    {
        eos.fetch_add(1, std::memory_order_relaxed);
    }

    void onSourceError(std::uint64_t /*sourceId*/, const std::string& /*message*/) override
    {
        errors.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] std::size_t count() const
    {
        std::lock_guard lock(mutex);
        return frames.size();
    }

    [[nodiscard]] std::shared_ptr<const evision::core::Frame> first() const
    {
        std::lock_guard lock(mutex);
        return frames.empty() ? nullptr : frames.front();
    }
};

/// Slow independent consumer: blocks its own executor thread only.
struct SlowSink final : evision::core::IFrameSink {
    explicit SlowSink(std::chrono::milliseconds work) : work(work) {}

    void onFrame(std::shared_ptr<const evision::core::Frame> frame) override
    {
        entered.store(true);
        std::this_thread::sleep_for(work);
        lastSequence.store(frame->sequenceNumber);
        count.fetch_add(1, std::memory_order_relaxed);
        entered.store(false);
    }

    std::chrono::milliseconds work;
    std::atomic<int> count{0};
    std::atomic<std::uint64_t> lastSequence{0};
    std::atomic<bool> entered{false};
};

/// Records delivery order of frames and one control event (-1).
struct OrderSink final : evision::core::IFrameSink {
    void onFrame(std::shared_ptr<const evision::core::Frame> frame) override
    {
        std::lock_guard lock(mutex);
        order.push_back(static_cast<long long>(frame->sequenceNumber));
    }

    void onSourceError(std::uint64_t /*sourceId*/,
                       const std::string& /*message*/) override
    {
        std::lock_guard lock(mutex);
        order.push_back(-1);
    }

    std::mutex mutex;
    std::vector<long long> order;
};

std::shared_ptr<evision::core::Frame> makeFrame(std::uint64_t sequence)
{
    auto bytes = std::make_shared<std::vector<std::byte>>(16);
    auto frame = std::make_shared<evision::core::Frame>();
    frame->buffer.cpu.bytes = std::move(bytes);
    frame->width = 2;
    frame->height = 2;
    frame->format = evision::core::PixelFormat::RGB24;
    frame->sequenceNumber = sequence;
    frame->timestampNs = static_cast<std::int64_t>(sequence) * 1'000'000;
    frame->sourceId = 1;
    frame->sourceEpoch = 1;
    return frame;
}

void testBusFanoutAndRates()
{
    evision::core::FrameBus bus;

    RecordingSink fast;
    RecordingSink mid;
    RecordingSink slow;
    RecordingSink filtered;

    evision::core::SubscriptionOptions fastOptions;
    fastOptions.minInterval = 0ns;
    fastOptions.priority = 10;

    evision::core::SubscriptionOptions midOptions;
    midOptions.minInterval = 200ms;

    evision::core::SubscriptionOptions slowOptions;
    slowOptions.minInterval = 1s;

    evision::core::SubscriptionOptions filteredOptions;
    filteredOptions.frameFilter = [](const evision::core::Frame& frame) {
        return frame.sequenceNumber % 2 == 0;
    };

    const auto fastId = bus.subscribe(&fast, fastOptions);
    const auto midId = bus.subscribe(&mid, midOptions);
    const auto slowId = bus.subscribe(&slow, slowOptions);
    const auto filteredId = bus.subscribe(&filtered, filteredOptions);

    CHECK(bus.subscriberCount() == 4);

    constexpr int kFrames = 120;
    for (int i = 0; i < kFrames; ++i) {
        bus.publish(makeFrame(static_cast<std::uint64_t>(i)));
        std::this_thread::sleep_for(5ms);
    }

    // Queued delivery (D-051): wait until every subscription executor has
    // drained what it accepted; counts below are post-drain facts.
    const bool drained = waitFor([&] {
        const auto mid = bus.stats(midId);
        const auto slowNow = bus.stats(slowId);
        return fast.count() == static_cast<std::size_t>(kFrames)
            && filtered.count() == static_cast<std::size_t>(kFrames / 2)
            && mid.delivered + mid.droppedRate == static_cast<std::uint64_t>(kFrames)
            && slowNow.delivered + slowNow.droppedRate
                   == static_cast<std::uint64_t>(kFrames);
    });
    CHECK(drained);

    const auto fastStats = bus.stats(fastId);
    const auto midStats = bus.stats(midId);
    const auto slowStats = bus.stats(slowId);
    const auto filteredStats = bus.stats(filteredId);

    // The fast sink takes every publication (drained above).
    CHECK(fast.count() == static_cast<std::size_t>(kFrames));
    CHECK(fastStats.delivered == static_cast<std::uint64_t>(kFrames));

    // Rate-limited sinks receive fewer frames, but at least the first one.
    CHECK(mid.count() >= 1);
    CHECK(mid.count() < fast.count());
    CHECK(slow.count() >= 1);
    CHECK(slow.count() <= mid.count());
    CHECK(midStats.droppedRate > 0);
    CHECK(slowStats.droppedRate > 0);

    // Same envelope instance reaches every subscriber that accepted it.
    CHECK(fast.first() != nullptr);
    CHECK(fast.first() == mid.first());
    CHECK(fast.first() == slow.first());

    // Filter is applied before delivery and counted separately from drops.
    CHECK(filtered.count() == static_cast<std::size_t>(kFrames / 2));
    CHECK(filteredStats.filtered == static_cast<std::uint64_t>(kFrames / 2));

    bus.unsubscribe(fastId);
    CHECK(bus.subscriberCount() == 3);
    CHECK(bus.stats(fastId).delivered == 0);
}

void testSlowConsumerDoesNotBlockPublisher()
{
    evision::core::FrameBus bus;
    SlowSink slow(10ms);

    evision::core::SubscriptionOptions options;
    options.queueDepth = 4;
    options.policy = evision::core::DropPolicy::DropNewest;
    const auto id = bus.subscribe(&slow, options);

    constexpr int kFrames = 100;
    const auto started = std::chrono::steady_clock::now();
    for (int i = 0; i < kFrames; ++i) {
        bus.publish(makeFrame(static_cast<std::uint64_t>(i)));
    }
    const auto publishMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started)
            .count();

    // Synchronous fan-out would spend kFrames * 10 ms inside these calls.
    CHECK(publishMs < 100);

    CHECK((waitFor([&] {
        const auto s = bus.stats(id);
        return s.delivered + s.droppedPolicy
               == static_cast<std::uint64_t>(kFrames);
    })));

    const auto stats = bus.stats(id);
    CHECK(stats.droppedPolicy > 0);      // the bound is enforced
    CHECK(stats.delivered < kFrames);
    CHECK(static_cast<int>(stats.delivered) == slow.count.load());
}

void testDropPolicies()
{
    // LatestOnly: a burst leaves only its newest frame for the sink.
    {
        evision::core::FrameBus bus;
        SlowSink slow(20ms);
        evision::core::SubscriptionOptions options;
        options.policy = evision::core::DropPolicy::LatestOnly;
        options.queueDepth = 4;   // the policy still coalesces to one frame
        const auto id = bus.subscribe(&slow, options);

        for (int i = 0; i < 40; ++i) {
            bus.publish(makeFrame(static_cast<std::uint64_t>(i)));
        }
        CHECK((waitFor([&] {
            const auto s = bus.stats(id);
            return s.delivered + s.droppedPolicy == 40;
        })));
        const auto stats = bus.stats(id);
        CHECK(stats.delivered >= 1);
        CHECK(stats.delivered < 40);
        CHECK(slow.lastSequence.load() == 39);   // newest wins
    }

    // DropOldest: the backlog keeps the newest frames.
    {
        evision::core::FrameBus bus;
        SlowSink slow(20ms);
        evision::core::SubscriptionOptions options;
        options.policy = evision::core::DropPolicy::DropOldest;
        options.queueDepth = 1;
        const auto id = bus.subscribe(&slow, options);

        for (int i = 0; i < 20; ++i) {
            bus.publish(makeFrame(static_cast<std::uint64_t>(i)));
        }
        CHECK((waitFor([&] {
            const auto s = bus.stats(id);
            return s.delivered + s.droppedPolicy == 20;
        })));
        CHECK(bus.stats(id).droppedPolicy > 0);
        CHECK(slow.lastSequence.load() == 19);
    }

    // DropNewest: the queue keeps what it already had.
    {
        evision::core::FrameBus bus;
        SlowSink slow(25ms);
        evision::core::SubscriptionOptions options;
        options.policy = evision::core::DropPolicy::DropNewest;
        options.queueDepth = 1;
        const auto id = bus.subscribe(&slow, options);

        for (int i = 0; i < 20; ++i) {
            bus.publish(makeFrame(static_cast<std::uint64_t>(i)));
        }
        CHECK((waitFor([&] {
            const auto s = bus.stats(id);
            return s.delivered + s.droppedPolicy == 20;
        })));
        CHECK(bus.stats(id).droppedPolicy > 0);
        CHECK(slow.lastSequence.load() != 19);
    }
}

void testEventOrdering()
{
    evision::core::FrameBus bus;
    OrderSink sink;
    evision::core::SubscriptionOptions options;
    options.queueDepth = 8;
    const auto id = bus.subscribe(&sink, options);

    bus.publish(makeFrame(0));
    evision::core::SourceEvent event;
    event.kind = evision::core::SourceEventKind::Error;
    event.sourceId = 1;
    event.message = "engine stopped";
    bus.publishEvent(event);
    bus.publish(makeFrame(1));

    CHECK((waitFor([&] {
        std::lock_guard lock(sink.mutex);
        return sink.order.size() >= 3;
    })));

    {
        std::lock_guard lock(sink.mutex);
        const std::vector<long long> expected{0, -1, 1};
        CHECK(sink.order == expected);
    }
    bus.unsubscribe(id);
}

void testUnsubscribeDuringDelivery()
{
    evision::core::FrameBus bus;
    SlowSink slow(50ms);
    evision::core::SubscriptionOptions options;
    options.queueDepth = 4;
    const auto id = bus.subscribe(&slow, options);

    bus.publish(makeFrame(0));
    CHECK(waitFor([&] { return slow.entered.load(); }, 1000ms));

    bus.unsubscribe(id);   // waits for a bus-owned executor to go idle
    const int after = slow.count.load();
    bus.publish(makeFrame(1));
    std::this_thread::sleep_for(100ms);
    CHECK(slow.count.load() == after);
}

std::unique_ptr<evision::input::IInputSource> makeMock(evision::input::InputId id,
                                                       double fps = 60.0)
{
    evision::input::InputDescriptor descriptor;
    descriptor.id = id;
    descriptor.kind = evision::input::InputKind::OnlineCamera;
    descriptor.name = "mock-" + std::to_string(id);
    descriptor.locator = "mock://" + std::to_string(id);
    return std::make_unique<evision::input::MockSource>(descriptor, fps);
}

void testOnlineLimit()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);

    std::string error;
    CHECK(manager.addSource(makeMock(1), error));
    CHECK(manager.addSource(makeMock(2), error));
    CHECK(manager.addSource(makeMock(3), error));
    CHECK(manager.inputs().size() == 3);

    error.clear();
    CHECK(!manager.addSource(makeMock(4), error));
    CHECK(!error.empty());
}

void testEpochOnSwitch()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    RecordingSink sink;
    bus.subscribe(&sink);

    std::string error;
    CHECK(manager.addSource(makeMock(1), error));
    CHECK(manager.addSource(makeMock(2), error));

    CHECK(manager.setActive(1, error));
    CHECK(manager.status().epoch == 1);
    CHECK(manager.start(error));
    CHECK(manager.status().state == evision::input::InputState::Running);
    std::this_thread::sleep_for(150ms);
    const auto afterFirst = sink.count();
    CHECK(afterFirst > 0);

    manager.stop();
    CHECK(manager.setActive(2, error));
    CHECK(manager.status().epoch == 2);
    CHECK(manager.start(error));
    std::this_thread::sleep_for(150ms);
    manager.stop();

    // No frame from the first epoch may arrive after the switch.
    std::lock_guard lock(sink.mutex);
    CHECK(!sink.frames.empty());

    bool seenSecond = false;
    bool ok = true;
    for (const auto& frame : sink.frames) {
        if (frame->sourceEpoch == 2) {
            seenSecond = true;
        } else if (seenSecond && frame->sourceEpoch == 1) {
            ok = false;
        }
        CHECK(frame->sourceEpoch == 1 || frame->sourceEpoch == 2);
        CHECK(frame->sourceId == 1 || frame->sourceId == 2);
    }
    CHECK(ok);
    CHECK(seenSecond);
}

void testPauseResume()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    RecordingSink sink;
    bus.subscribe(&sink);

    std::string error;
    CHECK(manager.addSource(makeMock(1), error));
    CHECK(manager.setActive(1, error));
    CHECK(manager.start(error));
    std::this_thread::sleep_for(100ms);

    CHECK(manager.pause(error));
    CHECK(manager.status().state == evision::input::InputState::Paused);
    const auto atPause = sink.count();
    std::this_thread::sleep_for(100ms);
    // At most one frame may already be in flight.
    CHECK(sink.count() <= atPause + 1);

    CHECK(manager.resume(error));
    CHECK(manager.status().state == evision::input::InputState::Running);
    std::this_thread::sleep_for(100ms);
    CHECK(sink.count() > atPause + 1);

    manager.stop();
}

std::string tinyPngPath()
{
    return std::string(EV_TEST_DATA_DIR) + "/tiny.png";
}

void testImageSingleShot()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    RecordingSink sink;
    bus.subscribe(&sink);

    evision::input::ImageSourceConfig config;
    config.path = tinyPngPath();
    config.mode = evision::input::ImageMode::SingleShot;

    std::string error;
    CHECK(manager.addSource(
        std::make_unique<evision::input::ImageSource>(100, config), error));
    CHECK(manager.setActive(100, error));
    CHECK(manager.start(error));

    for (int i = 0; i < 200 && sink.eos.load() == 0; ++i) {
        std::this_thread::sleep_for(5ms);
    }

    CHECK(sink.count() == 1);
    CHECK(sink.eos.load() == 1);
    CHECK(manager.status().state == evision::input::InputState::Ended);
    CHECK(manager.status().message == "end of stream");

    {
        std::lock_guard lock(sink.mutex);
        CHECK(!sink.frames.empty());
        const auto& frame = sink.frames.front();
        CHECK(frame->width == 2);
        CHECK(frame->height == 2);
        CHECK(frame->format == evision::core::PixelFormat::RGB24);
        CHECK(frame->buffer.cpu.bytes != nullptr);
        CHECK(frame->buffer.cpu.bytes->size() == 12);
        CHECK(frame->sequenceNumber == 0);
        CHECK(frame->sourceId == 100);
        CHECK(frame->sourceEpoch == 1);
        CHECK(frame->cpuData() != nullptr);
    }

    // A finite source can be started again (Single Shot re-publishes).
    CHECK(manager.start(error));
    for (int i = 0; i < 200 && sink.eos.load() < 2; ++i) {
        std::this_thread::sleep_for(5ms);
    }
    CHECK(sink.count() == 2);
    CHECK(sink.eos.load() == 2);

    manager.shutdown();
}

void testImageFrameHold()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    RecordingSink sink;
    bus.subscribe(&sink);

    evision::input::ImageSourceConfig config;
    config.path = tinyPngPath();
    config.mode = evision::input::ImageMode::FrameHold;
    config.fps = 20.0;

    std::string error;
    CHECK(manager.addSource(
        std::make_unique<evision::input::ImageSource>(101, config), error));
    CHECK(manager.setActive(101, error));
    CHECK(manager.start(error));
    std::this_thread::sleep_for(180ms);
    manager.stop();

    {
        std::lock_guard lock(sink.mutex);
        CHECK(sink.frames.size() >= 3);
        CHECK(sink.eos.load() == 0);   // Frame Hold is not finite
        if (sink.frames.size() >= 2) {
            const auto& a = sink.frames[0];
            const auto& b = sink.frames[1];
            // Same decoded pixel buffer: Frame Hold copies only the envelope.
            CHECK(a->buffer.cpu.bytes == b->buffer.cpu.bytes);
            CHECK(a->cpuData() == b->cpuData());
            CHECK(a->sequenceNumber < b->sequenceNumber);
            CHECK(a->timestampNs <= b->timestampNs);
            CHECK(a->sourceId == 101);
        }
    }
    CHECK(manager.status().state == evision::input::InputState::Open);
}

void testImageDoesNotConsumeOnlineSlot()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);

    std::string error;
    CHECK(manager.addSource(makeMock(1), error));
    CHECK(manager.addSource(makeMock(2), error));
    CHECK(manager.addSource(makeMock(3), error));

    evision::input::ImageSourceConfig config;
    config.path = tinyPngPath();
    config.mode = evision::input::ImageMode::SingleShot;
    CHECK(manager.addSource(
        std::make_unique<evision::input::ImageSource>(100, config), error));
    CHECK(manager.inputs().size() == 4);   // 3 online + 1 image

    error.clear();
    CHECK(!manager.addSource(makeMock(4), error));   // fourth online still fails
}

void testImageOpenFailure()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);

    evision::input::ImageSourceConfig config;
    config.path = tinyPngPath() + ".no-such-file";
    config.mode = evision::input::ImageMode::SingleShot;

    std::string error;
    CHECK(manager.addSource(
        std::make_unique<evision::input::ImageSource>(102, config), error));
    CHECK(manager.setActive(102, error));
    CHECK(!manager.start(error));
    CHECK(!error.empty());
    CHECK(manager.status().state == evision::input::InputState::Error);
    CHECK(!manager.status().message.empty());
}

void testDetachAndSourceError()
{
    evision::core::FrameBus bus;
    evision::input::InputManager manager(bus);
    RecordingSink sink;
    bus.subscribe(&sink);

    std::string error;
    CHECK(manager.addSource(makeMock(1), error));
    CHECK(manager.setActive(1, error));
    CHECK(manager.start(error));
    std::this_thread::sleep_for(50ms);

    manager.onSourceDetached(1);
    CHECK(manager.status().state == evision::input::InputState::Error);
    CHECK(manager.status().message == "source detached");
    // Let a frame that was already inside the bus drain before sampling.
    std::this_thread::sleep_for(30ms);
    const auto frozen = sink.count();
    std::this_thread::sleep_for(80ms);
    CHECK(sink.count() == frozen);   // state Error drops late frames

    CHECK(manager.removeSource(1, error));

    CHECK(manager.addSource(makeMock(2), error));
    CHECK(manager.setActive(2, error));
    CHECK(manager.start(error));
    manager.onSourceError(2, "simulated failure");
    CHECK(manager.status().state == evision::input::InputState::Error);
    CHECK(manager.status().message == "simulated failure");
    // The error event is queued behind accepted frames (D-051).
    CHECK(waitFor([&] { return sink.errors.load() == 1; }));
    CHECK(sink.errors.load() == 1);   // error reached the bus subscribers
    CHECK(manager.removeSource(2, error));

    // A stale EOS from a source that is no longer active must be ignored.
    CHECK(manager.addSource(makeMock(3), error));
    CHECK(manager.setActive(3, error));
    CHECK(manager.start(error));
    manager.onEndOfStream(999);
    CHECK(manager.status().state == evision::input::InputState::Running);
    manager.stop();
}

} // namespace

int main()
{
    testBusFanoutAndRates();
    testSlowConsumerDoesNotBlockPublisher();
    testDropPolicies();
    testEventOrdering();
    testUnsubscribeDuringDelivery();
    testOnlineLimit();
    testEpochOnSwitch();
    testPauseResume();
    testImageSingleShot();
    testImageFrameHold();
    testImageDoesNotConsumeOnlineSlot();
    testImageOpenFailure();
    testDetachAndSourceError();

    if (failures == 0) {
        std::cout << "all checks passed\n";
        return 0;
    }

    std::cerr << failures << " check(s) failed\n";
    return 1;
}
