#pragma once

#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>

#ifdef EVISION_HAS_MULTIMEDIA
#include <QVideoFrame>
#endif

#include "core/FrameSource.h"

class QMediaPlayer;
class QVideoSink;
class QVideoFrame;

namespace evision {

class GstVideoFileSource;

// ------------------------------------------------------------------ #
// VideoFileFrameSource — the Video input (a video-recording source:
// Play/Pause/Stop, timeline seeking, current time and duration,
// frame stepping, playback-rate selection).
//
// Decoder: Qt Multimedia (QMediaPlayer + QVideoSink), deliberately ONE
// backend: on the RADXA the same Qt path runs through GStreamer, so H.265
// support comes from the gst plugins on the board rather than from a
// second software decoder written here. On Windows it runs through the
// platform media framework (WMF) — the debug host. When the Qt Multimedia
// module is missing from the build, open() fails with a clear message and
// the demo keeps running (EVISION_HAS_MULTIMEDIA, set by CMake).
//
// TIME MODEL (distinguish source-video timestamps from frame-processing
// time): Frame::timestampMs is the SOURCE video position of
// the decoded frame (from QVideoFrame::startTime, µs -> ms) — the same
// clock the transport/seek slider uses. The processing side is the usual
// monotonic stamps: captureMs (decoded frame arrived), convertedMs
// (QImage built), deliveredMs (grabFrame return), shownMs (painted). No
// synthetic pacing: Frame::sequence is the decode revision, so each view
// presents a frame once and the FPS counter/metrics show the file's own
// rate even when several views share the source.
//
// Played at the file's native rate; setRate() scales it. Frame step =
// pause + seek by one source-frame duration (metadata frame rate,
// 25 fps fallback) — QMediaPlayer has no native single-step API.
//
// Threading: everything public runs on the GUI thread; the decoder lives
// inside QMediaPlayer. videoFrameChanged arrives queued into the GUI
// thread, the conversion to QImage happens THERE, and grabFrame() only
// takes the latest image under the mutex (bounded, no I/O).
// ------------------------------------------------------------------ #
class VideoFileFrameSource : public FrameSource {
    Q_OBJECT
public:
    enum PlaybackState { Stopped = 0, Playing, Paused };

    explicit VideoFileFrameSource(QObject* parent = nullptr);
    explicit VideoFileFrameSource(const QString& path, QObject* parent = nullptr);
    ~VideoFileFrameSource() override;

    // spec = a local video file. Empty spec = keep the current file (the
    // view binding calls open("")); a non-empty spec replaces it and
    // starts playback. An already-open source with the same path is left
    // alone (several views share one source).
    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    bool isOpen() const { return m_open; }
    QString filePath() const { return m_path; }
    QString lastError() const { return m_error; }
    QSize videoSize() const;

    // Transport (the Input Source list and the video band call these).
    void play();
    void pause();
    void stopPlayback();
    void seek(qint64 positionMs);
    void stepForward();                 // one source frame ahead (paused)
    void setRate(double rate);          // 1.0 = native; 0.25..4.0
    double rate() const { return m_rate; }
    // Loop playback (the seek-row checkbox): on end of
    // media the file restarts from 0. An explicit Stop/Pause is never
    // overridden — only the natural end of the file loops.
    void setLoop(bool on);
    bool loop() const { return m_loop; }
    PlaybackState state() const { return m_state; }
    qint64 position() const { return m_positionMs; }
    qint64 duration() const { return m_durationMs; }
    // One source-frame duration in ms (metadata rate, 40 ms fallback) —
    // the seek row and the step button use it.
    double frameDurationMs() const;

signals:
    // Host-facing transport state for the Input Source list.
    void stateChanged(int state);                       // PlaybackState
    void progressChanged(qint64 positionMs, qint64 durationMs);
    void playbackError(const QString& text);

private:
    void ensurePlayer();
    void applySource();
    void setError(const QString& text);
    void setState(PlaybackState s);
    void onVideoFrame(const QVideoFrame& frame);
    void refreshMetadata();

    QMediaPlayer* m_player = nullptr;
    QVideoSink* m_sink = nullptr;
    // Linux video-file backend we own (playbin ! appsink). Same root cause
    // as the RTSP backend: the first QMediaPlayer in the process starts
    // Qt's GstDeviceMonitor, whose libcamera provider opens the CSI sensor
    // our V4L2 stream holds ("Device or resource busy") and floods the log
    // with GStreamer-CRITICAL. See GstVideoFileSource.h.
    // Always declared (no #ifdef): the class layout must be identical in
    // every translation unit, or a consumer compiled without the macro
    // allocates a smaller object and the ctor overruns the stack (ODR).
    GstVideoFileSource* m_gst = nullptr;
    QString m_path;
    QString m_error;
    bool m_open = false;
    bool m_loop = false;
    // A user Stop/Pause outranks the loop: EndOfMedia must not restart.
    bool m_explicitStop = false;
    double m_rate = 1.0;
    PlaybackState m_state = Stopped;
    qint64 m_positionMs = 0;
    qint64 m_durationMs = 0;
    double m_frameRate = 25.0;       // metadata VideoFrameRate, fallback 25
    QSize m_size;

    mutable QMutex m_mutex;          // guards the latest decoded frame
    QImage m_latest;
    qint64 m_latestSrcMs = 0;        // source video time of that frame
    qint64 m_latestCaptureMs = 0;    // monotonic arrival stamp
    quint64 m_frameSeq = 0;          // decode revision (monotonic, never reset)
#ifdef EVISION_HAS_MULTIMEDIA
    // The newest frame straight from the sink, still in the backend's type.
    // toImage() runs in grabFrame(), NEVER in the sink callback: converting
    // there kills the GStreamer pipeline on Qt 6.4.2 / Ubuntu 24.04 with
    // "Internal data stream error" (one frame, then silence; reproduced
    // with a minimal player).
    QVideoFrame m_pending;
    qint64 m_pendingSrcMs = 0;
    qint64 m_pendingArrivalMs = 0;
    bool m_pendingValid = false;
#endif
};

} // namespace evision
