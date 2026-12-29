#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>
#include <QElapsedTimer>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include "core/FrameSource.h"
#include "evision/core/FrameBus.h"
#include "evision/core/IFrameSink.h"
#include "metrics/FrameTraceMonitor.h"

namespace evision {

class VideoView;

/// The single capture point between the pull-based FrameSource and the
/// queued core::FrameBus (Multi-Consumer slice).
///
/// The host OWNS the source lifecycle: the bridge never calls open()/close()
/// — a second open would take the capture device away from the working
/// stream. Whoever swaps ctx->cam calls setSource() on the bridge and the
/// views stay untouched (they no longer pull at all).
///
/// One 33 ms GUI-thread timer pulls grabFrame() and publishes one
/// core::Frame ZERO-COPY: the bus frame borrows the source QImage's pixels
/// (no memcpy in the pixel path — DMA wherever the
/// hardware offers it). The same frame instance goes to:
///   - the GUI subscription (QtExecutor + LatestOnly): every registered
///     VideoView is presented on the GUI thread; a slow second consumer can
///     never delay the picture because its queue is separate;
///   - any other subscriber (the demo's FrameProbe) through its own bounded
///     queue and its own worker thread.
///
/// The GUI subscription is the bridge itself (IFrameSink): onFrame wraps the
/// shared bytes back into a QImage with a cleanup holder (no second copy)
/// and restores the source-side metadata (objects, capture/converted stamps)
/// from a side table keyed by the bus sequence number.
class FrameBusBridge : public QObject, public evision::core::IFrameSink {
    Q_OBJECT
public:
    explicit FrameBusBridge(QObject* parent = nullptr);
    ~FrameBusBridge() override;

    /// Attach an ALREADY OPEN source (null detaches). Does not open/close.
    void setSource(std::shared_ptr<FrameSource> src);

    /// Video views fed from the GUI subscription. A view is skipped while it
    /// is paused or its streaming gate is closed, exactly like the old pull
    /// timer did; when every view is idle the source is not polled at all.
    void addView(VideoView* view);
    void removeView(VideoView* view);

    /// The bus every independent consumer subscribes to.
    [[nodiscard]] core::FrameBus& bus() { return m_bus; }

    [[nodiscard]] core::SubscriptionStats guiStats() const;
    [[nodiscard]] double publishFps() const { return m_fps; }
    [[nodiscard]] std::uint64_t published() const { return m_published; }

    /// Optional per-frame trace sink (null detaches). Setup-only —
    /// both calls happen on the GUI thread, inside publishFrame/onFrame.
    void setTraceSink(ITraceSink* sink) { m_traceSink = sink; }

    // GUI sink — invoked on the Qt event loop by the bus subscription.
    void onFrame(std::shared_ptr<const core::Frame> frame) override;

private:
    struct Meta {
        QVector<TrackedObject> objects;
        quint64 sequence = 0;
        qint64 timestampMs = 0;
        qint64 captureMs = 0;
        qint64 dequeuedMs = 0;
        qint64 convertedMs = 0;
        qint64 grabMs = 0;
        qint64 publishedMs = 0;
    };

    void tick();
    void publishFrame(const Frame& frame);

    core::FrameBus m_bus;
    std::shared_ptr<core::IExecutor> m_guiExecutor;
    core::SubscriptionId m_guiSub = 0;

    std::shared_ptr<FrameSource> m_source;
    QList<VideoView*> m_views;   // raw; each pruned on `destroyed`
    QTimer* m_timer = nullptr;

    // Bus sequence -> source-side metadata. Frames carry pixels only; the
    // objects/metric stamps are video-specific and ride this side channel.
    std::mutex m_metaMutex;
    std::map<std::uint64_t, Meta> m_meta;

    std::uint64_t m_nextSequence = 0;
    std::uint64_t m_epoch = 0;
    quint64 m_lastSourceSeq = 0;
    qint64 m_lastCacheKey = 0;
    // Content identity (see publishFrame): bumped only when the source hands
    // out a NEW image, so a still picture keeps one serial across ticks.
    qint64 m_lastContentKey = 0;
    std::uint64_t m_contentSerial = 0;

    std::uint64_t m_published = 0;
    ITraceSink* m_traceSink = nullptr;   // setup-only, never owns
    std::uint64_t m_missingMeta = 0;
    std::uint64_t m_windowFrames = 0;
    double m_fps = 0.0;
    QElapsedTimer m_windowClock;
};

} // namespace evision
