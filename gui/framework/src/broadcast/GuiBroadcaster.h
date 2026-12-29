#pragma once

#include <memory>

#include <QObject>
#include <QString>

class QWidget;

namespace evision::broadcast {

class DeskCapture;
struct Config;

struct BroadcastStats {
    quint64 captured = 0;    // frames rendered by DeskCapture
    quint64 submitted = 0;   // frames handed to the worker
    quint64 dropped = 0;     // frames dropped because the worker was busy
    quint64 encoded = 0;     // encoded buffers seen at the parser
    quint64 encodedBytes = 0;
    double elapsedSec = 0.0;
};

// Stage 1 minimal broadcast channel: the app's desk -> RGB32 (GUI thread,
// QTimer) -> NV12 (worker, NEON) -> Venus H.265 -> RTP/UDP.
//
// Backpressure: one frame in flight. The GUI thread renders and hands the
// image over without waiting; if the worker still has the previous frame
// the new one is dropped (drop-newest, the live-stream policy). The worker
// blocks only inside appsrc, which is bounded at 16 MB.
class GuiBroadcaster : public QObject {
    Q_OBJECT
public:
    explicit GuiBroadcaster(QObject* parent = nullptr);
    ~GuiBroadcaster() override;

    // Starts capture + encoder. Blocks up to ~5 s for the encoder to come
    // up (device open); call it once from a timer, not in a constructor.
    bool start(QWidget* desk, const Config& config, QString* error);
    void stop();
    bool isRunning() const;

    BroadcastStats stats() const;
    // DeskCapture diagnostics (see DeskCapture::avgRenderMs); 0 = not running.
    double captureRenderMs() const;
    double capturePeriodMs() const;
    QString lastError() const;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
    DeskCapture* m_capture = nullptr;   // a child in the GUI thread
};

} // namespace evision::broadcast
