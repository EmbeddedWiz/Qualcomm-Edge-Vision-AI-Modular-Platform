#pragma once

#include <QImage>
#include <QObject>
#include <QPointF>
#include <QString>
#include <QRectF>
#include <QVector>
#include <chrono>
#include <memory>

namespace evision {

// Monotonic milliseconds for the video-path metrics: timestamps at V4L2
// capture, hand-off to the GUI and display, so CPU/DSP/
// GPU/NPU pipelines can be compared later). steady_clock is CLOCK_MONOTONIC
// on Linux, the same clock as the V4L2 buffer timestamp, so the deltas are
// meaningful across the capture/GUI boundary.
inline qint64 monoMsNow()
{
    return static_cast<qint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// ------------------------------------------------------------------ //
// Data model shared by the UI shell. The detection/tracking pipeline
// (inference/) populates these from real frames; a view that has no
// source renders NO SIGNAL instead of synthetic content.
// ------------------------------------------------------------------ #

enum class ObjectType : int { Person, Vehicle, Bicycle, Other };

inline QString objectTypeName(ObjectType t)
{
    switch (t) {
    case ObjectType::Person:  return QStringLiteral("Person");
    case ObjectType::Vehicle: return QStringLiteral("Vehicle");
    case ObjectType::Bicycle: return QStringLiteral("Bicycle");
    default:                  return QStringLiteral("Other");
    }
}

// M4: ByteTrack track state carried to the GUI (the tracker itself is
// Qt-free, see evision/tracking/ByteTracker.h).
enum class TrackPhase : int { Tentative = 0, Tracked = 1, Lost = 2 };

inline QString trackPhaseName(TrackPhase p)
{
    switch (p) {
    case TrackPhase::Tentative: return QStringLiteral("tentative");
    case TrackPhase::Tracked:   return QStringLiteral("tracked");
    default:                    return QStringLiteral("lost");
    }
}

// M5: ReID verdict for an observation (OSNet gallery). Matched means the
// embedding similarity passed the threshold — a similarity fact, never
// proof of identity; Uncertain is the deliberate refusal band.
enum class ReIdState : int { None = 0, New = 1, Matched = 2, Uncertain = 3 };

inline QString reIdStateName(ReIdState s)
{
    switch (s) {
    case ReIdState::New:       return QStringLiteral("new");
    case ReIdState::Matched:   return QStringLiteral("matched");
    case ReIdState::Uncertain: return QStringLiteral("uncertain");
    default:                   return QStringLiteral("none");
    }
}

struct TrackedObject {
    int objectId = 0;        // stable per-track id (M4: ByteTrack id)
    ObjectType type = ObjectType::Other;
    QRectF box;              // in source-pixel coordinates
    double confidence = 1.0;
    double speedKmh = 0.0;
    QString label;           // e.g. "Person ID: 12"
    TrackPhase phase = TrackPhase::Tracked;  // M4 track state
    QVector<QPointF> trail;  // box centres, source px, oldest first (M4)

    // M5 ReID: persistent Object ID from the OSNet gallery. Different
    // number from objectId (tracking id): the track dies, the Object ID
    // survives and re-attaches after a re-appearance. 0 = no observation.
    int reIdObjectId = 0;
    float reIdSimilarity = 0.0f;
    ReIdState reIdState = ReIdState::None;
};

struct Frame {
    QImage image;
    qint64 timestampMs = 0;
    QVector<TrackedObject> objects;
    bool valid = false;

    // Video-path measurement points (monotonic ms; 0 = not a live capture).
    // A live backend stamps sequence/captureMs/convertedMs in its worker,
    // grabFrame() sets deliveredMs, VideoView::paintEvent sets shownMs and
    // emits frameDisplayed — VideoMetrics turns the deltas into FPS and
    // P50/P95/P99. Non-capture frames keep sequence 0 and are not measured.
    quint64 sequence = 0;      // source frame counter
    quint64 busSequence = 0;   // core::FrameBus sequence this frame rode on
    qint64 captureMs = 0;      // V4L2 buffer timestamp (kernel clock)
    qint64 dequeuedMs = 0;     // DQBUF returned (source worker)
    qint64 convertedMs = 0;    // source-side conversion finished
    qint64 grabMs = 0;         // grabFrame() handed it to the bridge
    qint64 publishedMs = 0;    // FrameBusBridge enqueued it on the bus
    qint64 deliveredMs = 0;    // bus hand-off to the GUI subscription
    qint64 shownMs = 0;        // stamped by the view at paint
    // Block breakdown: hw->dequeue, dequeue->convert,
    // convert->grab (33 ms pull timer), grab->publish (pixel copy),
    // publish->deliver (bus queue + executor hop), deliver->paint.
};

// ------------------------------------------------------------------ //
// Unified source interface (Concept.md 2.1). Switching source type
// must not change the vision pipeline; the UI only knows FrameSource.
//
// REAL-BACKEND CONTRACT:
//   - Pull design: a V4L2 + on-device-model source implements
//     open/grabFrame and is set on the view via setSource(); the 33 ms
//     GUI-thread timer calls grabFrame(), so keep it BOUNDED (< ~30 ms,
//     no unbounded waits on the camera/ISP) or the pull timer backlogs.
//   - Push design: your inference worker produces Frame (image +
//     objects in SOURCE-pixel coordinates), then hops to the GUI
//     thread (QMetaObject::invokeMethod, or emit frameReady on a
//     queued connection) and calls VideoView::present(frame). NEVER
//     touch the widget or call update() from the worker thread.
//   - Streaming gate: the host closes VideoView::setStreaming()
//     while the desk is CONFIG and reopens it in the WORKING desk;
//     a live capture thread may keep running underneath, but nothing
//     new is presented while the gate is closed (the view shows
//     "STREAM PAUSED").
//   - The full-frame draw (aspect-fit letterbox + mapped overlays) is
//     VideoView's job — see the VIDEO INTEGRATION GUIDE block in
//     video/VideoView.h before adding your own painting.
// ------------------------------------------------------------------ //
class FrameSource : public QObject {
    Q_OBJECT
public:
    explicit FrameSource(QObject* parent = nullptr) : QObject(parent) {}
    ~FrameSource() override = default;

    virtual bool open(const QString& spec) = 0;
    virtual void close() = 0;
    virtual Frame grabFrame() = 0;

signals:
    void frameReady(const Frame& frame);
};

} // namespace evision
