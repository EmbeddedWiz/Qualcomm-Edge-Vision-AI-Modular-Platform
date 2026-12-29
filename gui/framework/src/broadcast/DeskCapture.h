#pragma once

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QTimer>

#include <chrono>

class QWidget;

namespace evision::broadcast {

// Captures the app's own desk window into a fixed target-size RGB32 image
// from a QTimer in the GUI thread (Stage 1 broadcast).
//
// Wayland forbids QScreen::grabWindow, so QWidget::render is the only
// in-process path; it measured 5.9-6.7 ms for a desk-like tree. The
// window is aspect-fit into the target canvas (black
// bars) so a 1560x842 desk can stream as 1080p without distortion.
//
// One render per tick. Backlog policy lives in the consumer: a live
// broadcast drops a frame when the encoder is still busy (drop-newest).
class DeskCapture : public QObject {
    Q_OBJECT
public:
    explicit DeskCapture(QObject* parent = nullptr);

    // `target` must be even-sized (NV12); fps in 1..240.
    bool start(QWidget* desk, const QSize& target, int fps, QString* error);
    void stop();
    bool isRunning() const { return m_timer.isActive(); }
    qint64 rendered() const { return m_rendered; }

    // Diagnostics for the --metrics-echo line. avgRenderMs is the wall time
    // inside QWidget::render (paint included, signal excluded); avgPeriodMs
    // is the actual gap between timer ticks. A period well above 1000/fps
    // means the GUI thread is busy elsewhere; the timer cannot preempt it.
    double avgRenderMs() const;
    double avgPeriodMs() const;

signals:
    // Format_RGB32, target size. Emitted synchronously from the GUI thread.
    void frameReady(const QImage& image);

private:
    void tick();

    QTimer m_timer;
    QPointer<QWidget> m_desk;
    QImage m_image;
    QSize m_target;
    qint64 m_rendered = 0;
    double m_renderSumMs = 0.0;
    qint64 m_renderSamples = 0;
    double m_periodSumMs = 0.0;
    qint64 m_periodSamples = 0;
    std::chrono::steady_clock::time_point m_lastTick{};
};

} // namespace evision::broadcast
