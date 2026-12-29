#pragma once

// Linux-only RTSP backend on a GStreamer pipeline we own.
//
// WHY THIS EXISTS: Qt 6.4.2's QGstreamerIntegration
// constructor unconditionally starts a GstDeviceMonitor with a null
// filter; libcamera's device provider then opens the CSI sensor that our
// V4L2 fourcc mmap stream already holds, producing
//   "Unable to set controls: Device or resource busy"
//   "Failed to setup link 'msm_csiphy3'[1] -> 'msm_csid0'[0]: ... busy"
// and Qt's error path adds ~28 GStreamer-CRITICAL lines per attempt.
// A controlled gst-launch rtspsrc run shows neither, so the noise is the
// eager monitor, not GStreamer. Owning the pipeline (rtspsrc ! decodebin
// ! appsink) removes QMediaPlayer from the RTSP path entirely.
//
// Contract: FrameSource pull semantics. grabFrame() returns a frame only
// once per decoded sample (delivered-seq bookkeeping), so the caller can
// poll at its own rate like the V4L2 source. Everything runs in a worker
// std::thread; Qt signals are emitted queued to the owning thread.

#include "core/FrameSource.h"

#ifdef EVISION_HAS_GSTREAMER

#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>

#include <atomic>
#include <thread>

namespace evision {

class GstRtspFrameSource : public FrameSource {
    Q_OBJECT
public:
    explicit GstRtspFrameSource(QObject* parent = nullptr);
    ~GstRtspFrameSource() override;

    // spec = the rtsp(s):// URL (credentials may also ride userinfo; the
    // explicit setCredentials pair wins). Starts a worker that builds and
    // runs the pipeline; open() itself never blocks on the network.
    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    void setCredentials(const QString& user, const QString& password);
    void setAllowSelfSigned(bool on) { m_allowSelfSigned = on; }
    // rtspsrc jitter buffer; phones answer slowly, 100 ms is plenty on LAN.
    void setLatencyMs(int ms) { m_latencyMs = ms; }

    QSize videoSize() const;
    QString lastError() const;
    bool isOpen() const { return m_open.load(); }

signals:
    void videoSizeChanged(QSize size);
    // Pipeline-level failure (bus ERROR or a build failure). Terminal:
    // the caller decides whether to retry (reconnect ladder lives in
    // NetworkStreamFrameSource).
    void streamError(const QString& text);
    // EOS from the camera side (it stopped sending without an error).
    void endOfStream();

private:
    struct State;
    void workerLoop();
    bool ensureGstInit(QString* error);
    void reportError(const QString& text);
    void publishFrame(const QImage& image, qint64 arrivalMs);

    QString m_spec;
    QString m_user;
    QString m_password;
    bool m_allowSelfSigned = false;
    int m_latencyMs = 100;
    std::atomic<bool> m_open{false};
    std::atomic<bool> m_stop{false};
    std::thread m_thread;

    mutable QMutex m_mutex;
    QImage m_latest;
    qint64 m_latestCaptureMs = 0;
    quint64 m_seq = 0;          // decoded samples since open()
    quint64 m_deliveredSeq = 0; // what grabFrame() already handed out
    QSize m_size;
    QString m_error;
};

} // namespace evision

#endif // EVISION_HAS_GSTREAMER
