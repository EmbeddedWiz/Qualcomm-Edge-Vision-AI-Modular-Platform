#include "broadcast/DeskCapture.h"

#include <QPainter>
#include <QWidget>

#include <algorithm>

namespace evision::broadcast {

DeskCapture::DeskCapture(QObject* parent) : QObject(parent)
{
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &DeskCapture::tick);
}

bool DeskCapture::start(QWidget* desk, const QSize& target, int fps,
                        QString* error)
{
    if (desk == nullptr) {
        if (error)
            *error = QStringLiteral("broadcast: no desk window to capture");
        return false;
    }
    if (!target.isValid() || target.width() < 2 || target.height() < 2
        || (target.width() % 2) != 0 || (target.height() % 2) != 0) {
        if (error)
            *error = QStringLiteral("broadcast: target %1x%2 is not an even "
                                    "NV12 size")
                         .arg(target.width())
                         .arg(target.height());
        return false;
    }
    if (fps < 1 || fps > 240) {
        if (error)
            *error = QStringLiteral("broadcast: fps %1 out of range 1..240")
                         .arg(fps);
        return false;
    }

    m_desk = desk;
    m_target = target;
    m_image = QImage(target, QImage::Format_RGB32);
    if (m_image.isNull()) {
        if (error)
            *error = QStringLiteral("broadcast: cannot allocate %1x%2 image")
                         .arg(target.width())
                         .arg(target.height());
        return false;
    }
    m_image.fill(Qt::black);   // bars stay black; ticks refill only when needed
    m_rendered = 0;
    m_renderSumMs = 0.0;
    m_renderSamples = 0;
    m_periodSumMs = 0.0;
    m_periodSamples = 0;
    m_lastTick = {};
    m_timer.setInterval(std::max(1, 1000 / fps));
    m_timer.start();
    return true;
}

double DeskCapture::avgRenderMs() const
{
    return m_renderSamples > 0 ? m_renderSumMs / double(m_renderSamples) : 0.0;
}

double DeskCapture::avgPeriodMs() const
{
    return m_periodSamples > 0 ? m_periodSumMs / double(m_periodSamples) : 0.0;
}

void DeskCapture::stop()
{
    m_timer.stop();
    m_desk = nullptr;
}

void DeskCapture::tick()
{
    if (m_desk == nullptr || m_image.isNull())
        return;
    const auto tickStart = std::chrono::steady_clock::now();
    if (m_lastTick.time_since_epoch().count() != 0) {
        m_periodSumMs +=
            std::chrono::duration<double, std::milli>(tickStart - m_lastTick)
                .count();
        ++m_periodSamples;
    }
    m_lastTick = tickStart;

    const QSize source = m_desk->size();
    if (!source.isValid() || source.isEmpty())
        return;

    // Aspect-fit into the target canvas: never distort the desk, black
    // bars where the aspect ratios differ (1560x842 -> 1920x1080).
    const qreal scale =
        std::min(qreal(m_target.width()) / source.width(),
                 qreal(m_target.height()) / source.height());
    const QSizeF drawn(source.width() * scale, source.height() * scale);
    const qreal dx = (m_target.width() - drawn.width()) / 2.0;
    const qreal dy = (m_target.height() - drawn.height()) / 2.0;

    // Antialiasing is deliberately OFF: it applies to every text/line of
    // the whole desk and cost ~40% of the render on the board (45 -> 27 ms
    // measured). At H.265 1080p the AA difference is invisible;
    // SmoothPixmapTransform stays on for the video panes.
    if (dx > 0.5 || dy > 0.5)
        m_image.fill(Qt::black);
    QPainter painter(&m_image);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.translate(dx, dy);
    painter.scale(scale, scale);
    m_desk->render(&painter);
    painter.end();

    m_renderSumMs +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now()
                                                  - tickStart)
            .count();
    ++m_renderSamples;
    ++m_rendered;
    emit frameReady(m_image);
}

} // namespace evision::broadcast
