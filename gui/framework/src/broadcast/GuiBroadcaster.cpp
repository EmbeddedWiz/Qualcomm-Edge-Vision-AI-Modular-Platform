#include "broadcast/GuiBroadcaster.h"

#include "broadcast/BroadcastConfig.h"
#include "broadcast/DeskCapture.h"
#include "broadcast/RgbToNv12.h"
#include "broadcast/VenusH265Encoder.h"

#include <QImage>
#include <QWidget>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace evision::broadcast {

struct GuiBroadcaster::Impl {
    Config config;
    VenusH265Encoder encoder;

    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    QImage pending;               // newest frame waiting for the worker
    bool hasPending = false;
    bool stopRequested = false;
    bool workerDone = false;
    bool ready = false;
    bool failed = false;
    QString error;

    std::atomic<bool> running{false};
    std::atomic<quint64> captured{0};
    std::atomic<quint64> submitted{0};
    std::atomic<quint64> dropped{0};

    void run()
    {
        QString startError;
        if (!encoder.start(config, config.width, config.height, &startError)) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                failed = true;
                error = startError;
                ready = true;
                workerDone = true;
            }
            wake.notify_all();
            return;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            ready = true;
        }
        wake.notify_all();

        for (;;) {
            QImage frame;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [this] { return hasPending || stopRequested; });
                if (stopRequested)
                    break;
                frame = pending;
                pending = QImage();
                hasPending = false;
            }
            if (!frame.isNull())
                encoder.pushRgb32(frame);
        }
        encoder.stop();

        {
            std::lock_guard<std::mutex> lock(mutex);
            workerDone = true;
        }
        wake.notify_all();
    }
};

GuiBroadcaster::GuiBroadcaster(QObject* parent) : QObject(parent)
{
    m_impl = std::make_shared<Impl>();
    m_capture = new DeskCapture(this);
    connect(m_capture, &DeskCapture::frameReady, this,
            [impl = m_impl](const QImage& image) {
                impl->captured.fetch_add(1, std::memory_order_relaxed);
                {
                    std::lock_guard<std::mutex> lock(impl->mutex);
                    if (impl->hasPending || impl->stopRequested) {
                        // Drop-newest: live frames are worthless once stale.
                        impl->dropped.fetch_add(1, std::memory_order_relaxed);
                        return;
                    }
                    impl->pending = image;
                    impl->hasPending = true;
                }
                impl->submitted.fetch_add(1, std::memory_order_relaxed);
                impl->wake.notify_one();
            });
}

GuiBroadcaster::~GuiBroadcaster()
{
    stop();
}

bool GuiBroadcaster::start(QWidget* desk, const Config& config, QString* error)
{
    if (m_impl->running.load()) {
        if (error)
            *error = QStringLiteral("broadcast: already running");
        return false;
    }
    if (!nv12SupportedSize(config.width, config.height)) {
        if (error)
            *error = QStringLiteral("broadcast: %1x%2 is not an NV12 size")
                         .arg(config.width)
                         .arg(config.height);
        return false;
    }

    m_impl->config = config;
    m_impl->pending = QImage();
    m_impl->hasPending = false;
    m_impl->stopRequested = false;
    m_impl->workerDone = false;
    m_impl->ready = false;
    m_impl->failed = false;
    m_impl->error.clear();
    m_impl->captured.store(0);
    m_impl->submitted.store(0);
    m_impl->dropped.store(0);

    if (!m_capture->start(desk, QSize(config.width, config.height), config.fps,
                          error))
        return false;

    std::shared_ptr<Impl> impl = m_impl;
    impl->worker = std::thread([impl] { impl->run(); });

    // Wait for the encoder to come up (device open). This runs on the GUI
    // thread from a single-shot timer; ~0.5 s worst case on a good path.
    {
        std::unique_lock<std::mutex> lock(impl->mutex);
        impl->wake.wait_for(lock, std::chrono::seconds(5),
                            [&impl] { return impl->ready; });
        if (!impl->ready) {
            if (error)
                *error = QStringLiteral("broadcast: encoder did not start");
            impl->stopRequested = true;
            impl->wake.notify_all();
            if (impl->worker.joinable())
                impl->worker.detach();
            m_capture->stop();
            return false;
        }
        if (impl->failed) {
            if (error)
                *error = impl->error;
            m_capture->stop();
            if (impl->worker.joinable())
                impl->worker.join();
            return false;
        }
    }
    impl->running.store(true);
    return true;
}

void GuiBroadcaster::stop()
{
    if (m_capture != nullptr)
        m_capture->stop();
    Impl& impl = *m_impl;
    {
        std::lock_guard<std::mutex> lock(impl.mutex);
        if (impl.workerDone || !impl.worker.joinable()) {
            impl.stopRequested = true;
            impl.hasPending = false;
        } else {
            impl.stopRequested = true;
        }
    }
    impl.wake.notify_all();

    if (impl.worker.joinable()) {
        // Watchdog (F5): a wedged encoder must not freeze app shutdown. If
        // the worker does not finish, let it keep its own Impl reference
        // (shared_ptr) and leave the process to kill the pipeline.
        std::unique_lock<std::mutex> lock(impl.mutex);
        const bool done = impl.wake.wait_for(
            lock, std::chrono::seconds(3), [&impl] { return impl.workerDone; });
        lock.unlock();
        if (done)
            impl.worker.join();
        else
            impl.worker.detach();
    }
    impl.running.store(false);
}

bool GuiBroadcaster::isRunning() const
{
    return m_impl->running.load();
}

BroadcastStats GuiBroadcaster::stats() const
{
    const Impl& impl = *m_impl;
    const VenusH265Encoder::Stats enc = impl.encoder.stats();
    BroadcastStats s;
    s.captured = impl.captured.load(std::memory_order_relaxed);
    s.submitted = impl.submitted.load(std::memory_order_relaxed);
    s.dropped = impl.dropped.load(std::memory_order_relaxed);
    s.encoded = enc.framesOut;
    s.encodedBytes = enc.bytesOut;
    s.elapsedSec = enc.elapsedSec;
    return s;
}

double GuiBroadcaster::captureRenderMs() const
{
    return m_capture ? m_capture->avgRenderMs() : 0.0;
}

double GuiBroadcaster::capturePeriodMs() const
{
    return m_capture ? m_capture->avgPeriodMs() : 0.0;
}

QString GuiBroadcaster::lastError() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->error;
}

} // namespace evision::broadcast
