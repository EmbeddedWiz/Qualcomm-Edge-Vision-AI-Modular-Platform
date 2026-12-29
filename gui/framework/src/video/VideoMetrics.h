#pragma once

#include <QObject>
#include <QString>
#include <QVector>

#include "core/FrameSource.h"

namespace evision {

// ------------------------------------------------------------------ #
// VideoMetrics — the MINIMAL video-path measurement. Not a profiling
// system: a bounded ring of samples and one
// summary line per window.
//
// The three measurement points are already in evision::Frame:
//   captureMs   — V4L2 buffer timestamp (kernel, CLOCK_MONOTONIC)
//   deliveredMs — grabFrame() handed the frame to the GUI
//   shownMs     — VideoView painted it (frameDisplayed)
// From them: FPS, capture->shown latency (P50/P95/P99) and the source-side
// capture->grab segment. Future CPU/DSP/GPU/NPU pipelines stamp the SAME
// points, so their numbers stay comparable.
//
// GUI-thread only (VideoView::frameDisplayed is emitted from paintEvent).
// ------------------------------------------------------------------ #
class VideoMetrics : public QObject {
    Q_OBJECT
public:
    struct Stats {
        int frames = 0;             // new frames in the window
        double fps = 0.0;           // frames / window span
        qint64 p50 = 0;             // capture -> shown, ms
        qint64 p95 = 0;
        qint64 p99 = 0;
        qint64 avg = 0;
        qint64 grabP50 = 0;         // capture -> grabFrame, ms
        qint64 convertP50 = 0;      // capture -> source conversion done, ms
    };

    explicit VideoMetrics(QObject* parent = nullptr);

    // Window for the FPS/percentile summary (default 1000 ms).
    void setWindowMs(int ms);
    int windowMs() const { return m_windowMs; }

    // One newly displayed source frame. Frames without a live-capture
    // stamp (sequence == 0 or captureMs <= 0) are ignored.
    void addFrame(const Frame& f);

    Stats stats() const;
    QString summary() const;

    quint64 samples() const { return static_cast<quint64>(m_samples.size()); }

signals:
    // Once per window (never more often than windowMs / 2).
    void updated(const evision::VideoMetrics::Stats& stats);

private:
    struct Sample {
        quint64 sequence = 0;
        qint64 capture = 0;
        qint64 grab = 0;        // capture -> grabFrame
        qint64 convert = 0;     // capture -> converted
        qint64 shown = 0;       // capture -> painted
        qint64 at = 0;          // monotonic time of display
    };

    static qint64 percentile(const QVector<qint64>& sorted, double q);
    void emitIfDue();

    QVector<Sample> m_samples;      // bounded ring (last ~30 s at 30 fps)
    quint64 m_lastSequence = 0;
    qint64 m_windowMs = 1000;
    qint64 m_lastEmitMs = 0;
};

} // namespace evision
