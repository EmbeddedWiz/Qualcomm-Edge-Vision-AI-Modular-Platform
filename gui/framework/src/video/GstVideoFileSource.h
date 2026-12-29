#pragma once

// Linux-only video-file backend on uridecodebin + appsink (GStreamer),
// replacing QMediaPlayer for local files.
//
// WHY (same root cause as GstRtspFrameSource.h): Qt 6.4.2 constructs
// QGstreamerIntegration on the first QMediaPlayer use, which eagerly
// starts a GstDeviceMonitor whose libcamera provider grabs the CSI
// sensor our V4L2 stream holds ("Device or resource busy") and its
// error path floods the log with GStreamer-CRITICAL lines. A playbin
// we own never touches the device monitor.
//
// API mirrors VideoFileFrameSource's transport so the wrapper can
// delegate one-to-one: play/pause/stop/seek/step/rate/loop and the
// source-time clock (Frame::timestampMs = PTS of the decoded frame).

#include "core/FrameSource.h"

#ifdef EVISION_HAS_GSTREAMER

#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>

#include <atomic>
#include <thread>

class QTimer;
struct _GstElement;    // global tag: pipeline snapshot (ref) for lock-free gst calls

namespace evision {

struct GstFileState;   // all GStreamer types live in the .cpp

class GstVideoFileSource : public FrameSource {
    Q_OBJECT
public:
    enum PlaybackState { Stopped = 0, Playing, Paused };

    explicit GstVideoFileSource(QObject* parent = nullptr);
    ~GstVideoFileSource() override;

    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    void play();
    void pause();
    void stopPlayback();
    void seek(qint64 positionMs);     // non-flushing seek on the worker
    void stepForward();
    void setRate(double rate);        // 0.25..4.0; applied via seek/play
    double rate() const { return m_rate; }
    void setLoop(bool on) { m_loop = on; }
    bool loop() const { return m_loop; }

    PlaybackState state() const { return m_state; }
    qint64 position() const { return m_positionMs; }
    qint64 duration() const { return m_durationMs; }
    double frameDurationMs() const;
    QSize videoSize() const;
    QString filePath() const { return m_path; }
    QString lastError() const { return m_error; }
    bool isOpen() const { return m_open; }

signals:
    void stateChanged(int state);                       // PlaybackState
    void progressChanged(qint64 positionMs, qint64 durationMs);
    void playbackError(const QString& text);
    void videoSizeChanged(QSize size);
    void frameRateChanged(double fps);

private:
    void workerLoop();
    bool buildPipeline();             // worker: create + preroll + PLAYING
    void runPipeline();               // worker: pull frames until park/rebuild/stop
    _GstElement* pipelineRef();       // +1 ref, or nullptr
    void handleEndOfStream();
    bool promotePolled();             // GUI: worker's pos/dur atomics -> members
    void pollPosition();              // GUI timer: promote + progressChanged
    void setState(PlaybackState s);
    void setError(const QString& text);
    void publishFrame(const QImage& image, qint64 srcMs);
    void teardown();

    QString m_path;
    QString m_error;
    bool m_open = false;
    bool m_loop = false;
    bool m_explicitStop = false;    // user Stop/Pause outranks the loop
    double m_rate = 1.0;
    bool m_rateDirty = false;       // rate changed since the last seek
    double m_frameRate = 25.0;
    PlaybackState m_state = Stopped;
    qint64 m_positionMs = 0;
    qint64 m_durationMs = 0;

    GstFileState* m_gst = nullptr;
    QTimer* m_pollTimer = nullptr;

    mutable QMutex m_mutex;
    QImage m_latest;
    qint64 m_latestSrcMs = 0;
    qint64 m_latestCaptureMs = 0;
    quint64 m_frameSeq = 0;
};

} // namespace evision

#endif // EVISION_HAS_GSTREAMER
