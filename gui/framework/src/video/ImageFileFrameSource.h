#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include "core/FrameSource.h"

class QTimer;

namespace evision {

// ------------------------------------------------------------------ #
// ImageFileFrameSource — the Picture input AS A VIDEO SIGNAL (a static
// image delivered on a synthetic video-stream clock).
//
// open(spec) loads a still (JPEG/PNG/BMP/...) through QImage; after that
// the source runs its OWN stream clock: a QTimer bumps the frame counter
// and the capture stamp at frameRate() (30 fps by default), and every
// grabFrame() returns the picture tagged with the CURRENT tick. The
// pipeline therefore sees a steady video signal — sequence advances,
// capture→show latency and FPS are measured — while the pixels stay the
// same, and models re-read the same image without a re-load.
//
// Several views and the model tract may share one source: the frame is
// handed out on EVERY pull (a one-shot hand-out starved every consumer
// but the first); VideoView dedupes by sequence, so each view presents
// the tick once and metrics count it once overall.
//
// timestampMs is the STREAM clock (milliseconds since open), the same
// meaning a video file gives it; captureMs/convertedMs carry the tick's
// monotonic stamp, deliveredMs is set on hand-out.
//
// Replacing the picture is a plain open("<new path>") — the clock keeps
// running, no restart; close() stops it.
// ------------------------------------------------------------------ #
class ImageFileFrameSource : public FrameSource {
    Q_OBJECT
public:
    explicit ImageFileFrameSource(QObject* parent = nullptr);
    explicit ImageFileFrameSource(const QString& path, QObject* parent = nullptr);
    ~ImageFileFrameSource() override;

    // spec = a file path. Empty spec is the view binding's no-op while a
    // picture is loaded (several views share one source); a NON-empty
    // spec (re-)loads that file, replacing the picture in place. Returns
    // false when the file is missing/unreadable — the previous picture
    // (if any) is kept and lastError() explains why.
    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    // Synthetic signal rate (frames per second), clamped to 1..120.
    void setFrameRate(double fps);
    double frameRate() const { return m_fps; }

    // Desk gate for OFFLINE sources (CONFIG: no work besides arranging
    // windows, so offline sources stop): a parked still keeps its pixels
    // but its stream clock is stopped, so sequence and stamps freeze;
    // re-freeze resumes with a fresh frame at once.
    // close() still drops the picture. Default is active.
    void setActive(bool active);
    bool isActive() const { return m_active; }

    bool isOpen() const { return !m_image.isNull(); }
    QString filePath() const { return m_path; }
    QSize imageSize() const { return m_image.size(); }
    quint64 sequence() const { return m_seq; }
    QString lastError() const { return m_error; }

private:
    void ensureClock();
    void onTick();

    QString m_path;
    QString m_error;
    QImage m_image;
    QTimer* m_clock = nullptr;
    double m_fps = 30.0;
    bool m_active = true;     // desk gate: false = clock parked, picture kept
    quint64 m_seq = 0;        // stream frame counter (one per tick)
    qint64 m_streamStartMs = 0;   // monotonic time of open()
    qint64 m_tickMs = 0;      // monotonic stamp of the current tick
};

} // namespace evision
