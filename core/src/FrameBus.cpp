#include "evision/core/FrameBus.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace evision::core {
namespace {

/// One worker thread per subscription that did not bring its own executor.
/// Tasks run in submission order on the same thread; the bus submits one pump
/// task at a time, so the sink never sees concurrent callbacks.
class WorkerExecutor final : public IExecutor {
public:
    WorkerExecutor() : thread_(&WorkerExecutor::run, this) {}
    ~WorkerExecutor() override { shutdown(); }

    WorkerExecutor(const WorkerExecutor&) = delete;
    WorkerExecutor& operator=(const WorkerExecutor&) = delete;

    void submit(std::function<void()> task) override
    {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) {
                return;
            }
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

    void shutdown()
    {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            // Drop pending tasks: they hold Entry references, and an Entry
            // holds this executor — the cycle must break before join().
            tasks_.clear();
        }
        cv_.notify_all();
        if (!thread_.joinable()) {
            return;
        }
        if (thread_.get_id() == std::this_thread::get_id()) {
            // The sink unsubscribed from inside its own callback (a contract
            // violation, but teardown must not deadlock): the thread observes
            // `stopping_` after the current task and exits.
            thread_.detach();
        } else {
            thread_.join();
        }
    }

private:
    void run()
    {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
                if (stopping_ && tasks_.empty()) {
                    return;
                }
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> tasks_;
    bool stopping_ = false;
    std::thread thread_;
};

/// One queued unit of work. Frames are bounded by the subscription depth;
/// events are ordered with frames and are never dropped.
struct Delivery {
    bool isFrame = true;
    std::shared_ptr<const Frame> frame;
    SourceEvent event;
};

struct Entry {
    SubscriptionId id = 0;
    IFrameSink* sink = nullptr;
    SubscriptionOptions options;
    std::shared_ptr<IExecutor> executor;
    // Non-null only for the bus-owned worker; shutdown() is not part of
    // IExecutor (a custom executor is shut down by its owner).
    std::shared_ptr<WorkerExecutor> ownedWorker;

    mutable std::mutex mutex;   // queue + draining flags
    std::deque<Delivery> queue;
    std::size_t queuedFrames = 0;
    bool draining = false;
    bool hasAccepted = false;
    std::chrono::steady_clock::time_point lastAccept{};
    std::thread::id pumpThread{};
    std::condition_variable idle;   // notified when the pump goes idle

    std::atomic<bool> active{true};
    std::atomic<std::uint64_t> delivered{0};
    std::atomic<std::uint64_t> droppedRate{0};
    std::atomic<std::uint64_t> droppedPolicy{0};
    std::atomic<std::uint64_t> filtered{0};

    [[nodiscard]] std::size_t frameLimit() const
    {
        if (options.policy == DropPolicy::LatestOnly) {
            return 1;
        }
        return options.queueDepth == 0 ? 1 : options.queueDepth;
    }
};

void dispatch(const std::shared_ptr<Entry>& entry, const Delivery& item)
{
    if (item.isFrame) {
        entry->sink->onFrame(item.frame);
        entry->delivered.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    switch (item.event.kind) {
    case SourceEventKind::EndOfStream:
        entry->sink->onEndOfStream(item.event.sourceId);
        break;
    case SourceEventKind::Error:
        entry->sink->onSourceError(item.event.sourceId, item.event.message);
        break;
    case SourceEventKind::Detached:
        entry->sink->onSourceDetached(item.event.sourceId);
        break;
    }
}

/// Runs ONE queued item and hands the next one to the executor. `draining`
/// stays true across the hand-off, so a publish enqueuing meanwhile does not
/// schedule a second task.
void pumpOnce(const std::shared_ptr<Entry>& entry)
{
    Delivery item;
    bool have = false;
    {
        std::lock_guard lock(entry->mutex);
        entry->pumpThread = std::this_thread::get_id();
        if (entry->active.load(std::memory_order_acquire)
            && !entry->queue.empty()) {
            item = std::move(entry->queue.front());
            entry->queue.pop_front();
            if (item.isFrame && entry->queuedFrames > 0) {
                --entry->queuedFrames;
            }
            have = true;
        }
    }

    if (have) {
        dispatch(entry, item);
    }

    bool again = false;
    {
        std::lock_guard lock(entry->mutex);
        if (entry->active.load(std::memory_order_acquire)
            && !entry->queue.empty()) {
            again = true;
        } else {
            entry->draining = false;
            entry->pumpThread = {};
            entry->idle.notify_all();
        }
    }
    if (again) {
        entry->executor->submit([entry] { pumpOnce(entry); });
    }
}

/// Enqueues one item; the caller holds entry->mutex. Returns true when the
/// caller must submit a pump task (outside the lock).
bool enqueueLocked(const std::shared_ptr<Entry>& entry, Delivery&& item,
                   std::chrono::steady_clock::time_point now)
{
    if (item.isFrame) {
        const auto interval = entry->options.minInterval;
        if (interval.count() > 0 && entry->hasAccepted
            && now - entry->lastAccept < interval) {
            entry->droppedRate.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        if (entry->queuedFrames >= entry->frameLimit()) {
            switch (entry->options.policy) {
            case DropPolicy::DropNewest:
                entry->droppedPolicy.fetch_add(1, std::memory_order_relaxed);
                return false;
            case DropPolicy::DropOldest: {
                for (auto it = entry->queue.begin(); it != entry->queue.end();
                     ++it) {
                    if (it->isFrame) {
                        entry->queue.erase(it);
                        --entry->queuedFrames;
                        break;
                    }
                }
                entry->droppedPolicy.fetch_add(1, std::memory_order_relaxed);
                break;
            }
            case DropPolicy::LatestOnly: {
                // Coalesce: only the newest frame matters. Events keep their
                // position relative to the surviving frame.
                std::size_t removed = 0;
                for (auto it = entry->queue.begin(); it != entry->queue.end();) {
                    if (it->isFrame) {
                        it = entry->queue.erase(it);
                        ++removed;
                    } else {
                        ++it;
                    }
                }
                entry->queuedFrames = 0;
                entry->droppedPolicy.fetch_add(removed, std::memory_order_relaxed);
                break;
            }
            }
        }

        ++entry->queuedFrames;
        entry->hasAccepted = true;
        entry->lastAccept = now;
    }

    entry->queue.push_back(std::move(item));
    if (entry->draining) {
        return false;
    }
    entry->draining = true;
    return true;
}

/// Stops accepting work and shuts a bus-owned executor down. For a custom
/// executor pending pump tasks observe `active == false` and touch neither
/// the sink nor the entry, so nothing else has to wait (the GUI executor is
/// single-threaded; waiting there from the same thread would deadlock).
void retireEntry(const std::shared_ptr<Entry>& entry)
{
    entry->active.store(false, std::memory_order_release);
    {
        std::lock_guard lock(entry->mutex);
        entry->queue.clear();
        entry->queuedFrames = 0;
    }
    if (!entry->ownedWorker) {
        return;
    }
    {
        std::unique_lock lock(entry->mutex);
        if (entry->pumpThread != std::this_thread::get_id()) {
            entry->idle.wait(lock, [&entry] { return !entry->draining; });
        }
    }
    entry->ownedWorker->shutdown();
}

} // namespace

struct FrameBus::Impl {
    mutable std::mutex mutex;
    std::unordered_map<SubscriptionId, std::shared_ptr<Entry>> entries;
    SubscriptionId nextId = 1;
};

FrameBus::FrameBus() : impl_(std::make_unique<Impl>()) {}

FrameBus::~FrameBus()
{
    std::vector<std::shared_ptr<Entry>> doomed;
    {
        std::lock_guard lock(impl_->mutex);
        doomed.reserve(impl_->entries.size());
        for (const auto& [id, entry] : impl_->entries) {
            (void)id;
            doomed.push_back(entry);
        }
        impl_->entries.clear();
    }
    for (const auto& entry : doomed) {
        retireEntry(entry);
    }
}

SubscriptionId FrameBus::subscribe(IFrameSink* sink, SubscriptionOptions options)
{
    if (sink == nullptr) {
        return 0;
    }

    auto entry = std::make_shared<Entry>();
    entry->sink = sink;
    if (options.executor) {
        entry->executor = std::move(options.executor);
    } else {
        entry->ownedWorker = std::make_shared<WorkerExecutor>();
        entry->executor = entry->ownedWorker;
    }
    entry->options = std::move(options);

    std::lock_guard lock(impl_->mutex);
    entry->id = impl_->nextId++;
    impl_->entries.emplace(entry->id, entry);
    return entry->id;
}

void FrameBus::unsubscribe(SubscriptionId id)
{
    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(impl_->mutex);
        const auto it = impl_->entries.find(id);
        if (it == impl_->entries.end()) {
            return;
        }
        entry = it->second;
        impl_->entries.erase(it);
    }
    retireEntry(entry);
}

void FrameBus::publish(std::shared_ptr<const Frame> frame)
{
    if (!frame) {
        return;
    }

    std::vector<std::shared_ptr<Entry>> snapshot;
    {
        std::lock_guard lock(impl_->mutex);
        snapshot.reserve(impl_->entries.size());
        for (const auto& [id, entry] : impl_->entries) {
            (void)id;
            snapshot.push_back(entry);
        }
    }

    // Priority only orders the enqueue; delivery runs on each executor.
    std::stable_sort(snapshot.begin(), snapshot.end(),
                     [](const auto& lhs, const auto& rhs) {
                         return lhs->options.priority > rhs->options.priority;
                     });

    const auto now = std::chrono::steady_clock::now();
    for (const auto& entry : snapshot) {
        if (!entry->active.load(std::memory_order_acquire)) {
            continue;
        }
        if (entry->options.frameFilter && !entry->options.frameFilter(*frame)) {
            entry->filtered.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        Delivery item;
        item.isFrame = true;
        item.frame = frame;

        bool schedule = false;
        {
            std::lock_guard lock(entry->mutex);
            if (!entry->active.load(std::memory_order_acquire)) {
                continue;
            }
            schedule = enqueueLocked(entry, std::move(item), now);
        }
        if (schedule) {
            entry->executor->submit([entry] { pumpOnce(entry); });
        }
    }
}

void FrameBus::publishEvent(const SourceEvent& event)
{
    std::vector<std::shared_ptr<Entry>> snapshot;
    {
        std::lock_guard lock(impl_->mutex);
        snapshot.reserve(impl_->entries.size());
        for (const auto& [id, entry] : impl_->entries) {
            (void)id;
            snapshot.push_back(entry);
        }
    }

    const auto now = std::chrono::steady_clock::now();
    for (const auto& entry : snapshot) {
        if (!entry->active.load(std::memory_order_acquire)) {
            continue;
        }

        Delivery item;
        item.isFrame = false;
        item.event = event;

        bool schedule = false;
        {
            std::lock_guard lock(entry->mutex);
            if (!entry->active.load(std::memory_order_acquire)) {
                continue;
            }
            // Events bypass rate limits and the queue bound; the unified
            // deque keeps them ordered after every frame enqueued earlier.
            schedule = enqueueLocked(entry, std::move(item), now);
        }
        if (schedule) {
            entry->executor->submit([entry] { pumpOnce(entry); });
        }
    }
}

SubscriptionStats FrameBus::stats(SubscriptionId id) const
{
    std::lock_guard lock(impl_->mutex);
    const auto it = impl_->entries.find(id);
    if (it == impl_->entries.end()) {
        return {};
    }

    const auto& entry = it->second;
    SubscriptionStats result;
    result.delivered = entry->delivered.load(std::memory_order_relaxed);
    result.droppedRate = entry->droppedRate.load(std::memory_order_relaxed);
    result.droppedPolicy = entry->droppedPolicy.load(std::memory_order_relaxed);
    result.droppedBusy = 0;
    result.filtered = entry->filtered.load(std::memory_order_relaxed);
    {
        std::lock_guard entryLock(entry->mutex);
        result.queued = entry->queuedFrames;
    }
    return result;
}

std::size_t FrameBus::subscriberCount() const
{
    std::lock_guard lock(impl_->mutex);
    return impl_->entries.size();
}

} // namespace evision::core
