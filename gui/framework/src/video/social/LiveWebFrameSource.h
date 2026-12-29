#pragma once

#include "core/FrameSource.h"

#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace evision::social {

class LiveDelayProxy;

// A public YouTube LIVE as an Edge_Vision FrameSource.
//
// The public surface mirrors NetworkStreamFrameSource: the state ordinals
// and signal signatures are identical, so the
// head GUI can treat both sources the same way. One source = one worker
// thread = one GStreamer pipeline. grabFrame() only reads a mutex-held
// latest-frame slot; all network/decode work stays in the worker.
class LiveWebFrameSource final : public evision::FrameSource {
    Q_OBJECT
public:
    enum State { Stopped = 0, Connecting, Streaming, Error, Silent };

    explicit LiveWebFrameSource(QObject* parent = nullptr);
    ~LiveWebFrameSource() override;

    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    // Test seam; the field default is 6000 ms.
    void setFirstFrameTimeoutMs(int ms);

    // DVR lag slider: 0 = live edge (the plain signed playlist).
    // Positive values play through the local delayed-live proxy; the
    // change restarts the session (a live HLS pipeline cannot be rewound
    // in GStreamer 1.24 — see LiveDelayProxy.h).
    void setLagMs(qint64 lagMs);
    qint64 lagMs() const;
    // DVR depth of the resolved playlist; 0 until known.
    qint64 playlistWindowMs() const;

    bool isOpen() const;
    State state() const;
    QString lastError() const;
    QString sourceUrl() const;
    QString displayUrl() const;
    QSize videoSize() const;

signals:
    void stateChanged(int state);
    void streamError(const QString& text);
    void streamSilent(const QString& text);
    void videoSizeChanged(QSize size);

private:
    void run();
    void stopWorker(bool emitState);
    void setState(State state);
    void setErrorState(const QString& text);
    void setLastError(const QString& text);
    void setVideoSize(QSize size);
    void acceptFrame(const QImage& image, qint64 captureMs, qint64 convertedMs);
    void maybeWatchdog();
    bool waitFor(int ms);
    static int backoffMs(int attempt);

    mutable QMutex m_mutex;
    Frame m_latest;
    bool m_hasLatest = false;
    State m_state = Stopped;
    QString m_error;
    QString m_sourceUrl;
    QSize m_size;

    std::mutex m_lifecycle;
    std::thread m_worker;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_open{false};
    std::atomic<bool> m_firstFrame{false};
    std::atomic<bool> m_silentReported{false};
    std::atomic<bool> m_destroying{false};
    // Resolve (watch page + player API + master) takes 7-21 s on a slow
    // uplink; 6 s produced a false "Silent" right before the frame.
    std::atomic<int> m_firstFrameTimeoutMs{30000};
    std::atomic<qint64> m_openStartMs{0};
    std::atomic<qint64> m_lagMs{0};   // requested DVR lag
    qint64 m_appliedLagMs = 0;        // worker loop only
    std::unique_ptr<LiveDelayProxy> m_proxy;   // start()ed in open()
    quint64 m_sequence = 0;   // guarded by m_mutex
};

} // namespace evision::social
