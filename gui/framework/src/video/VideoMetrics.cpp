#include "video/VideoMetrics.h"

#include <QStringList>
#include <algorithm>

namespace evision {

VideoMetrics::VideoMetrics(QObject* parent)
    : QObject(parent)
{
    m_lastEmitMs = monoMsNow();
}

void VideoMetrics::setWindowMs(int ms)
{
    m_windowMs = qBound(200, ms, 10000);
}

void VideoMetrics::addFrame(const Frame& f)
{
    // Only live-capture frames carry the kernel-capture stamp; frames
    // without it (sequence 0) are deliberately not measured.
    if (f.sequence == 0 || f.captureMs <= 0 || f.shownMs <= 0)
        return;
    if (m_lastSequence != 0 && f.sequence <= m_lastSequence)
        return;                       // duplicate / out-of-order repaint
    m_lastSequence = f.sequence;

    Sample s;
    s.sequence = f.sequence;
    s.capture = f.captureMs;
    s.grab = f.deliveredMs > 0 ? f.deliveredMs - f.captureMs : 0;
    s.convert = f.convertedMs > 0 ? f.convertedMs - f.captureMs : 0;
    s.shown = f.shownMs - f.captureMs;
    s.at = monoMsNow();
    m_samples.push_back(s);

    // Bounded ring: ~40 s at 30 fps, trimmed in blocks (no per-frame shift).
    if (m_samples.size() > 1200)
        m_samples.remove(0, 300);

    emitIfDue();
}

qint64 VideoMetrics::percentile(const QVector<qint64>& sorted, double q)
{
    if (sorted.isEmpty())
        return 0;
    const int n = sorted.size();
    const int index = qBound(0, int(qCeil(q * (n - 1))), n - 1);
    return sorted[index];
}

VideoMetrics::Stats VideoMetrics::stats() const
{
    Stats st;
    const qint64 now = monoMsNow();

    QVector<qint64> totals;
    QVector<qint64> grabs;
    QVector<qint64> converts;
    qint64 firstAt = 0;
    qint64 lastAt = 0;
    qint64 sum = 0;
    for (const Sample& s : m_samples) {
        if (now - s.at > m_windowMs)
            continue;
        totals.push_back(s.shown);
        sum += s.shown;
        if (s.grab > 0)
            grabs.push_back(s.grab);
        if (s.convert > 0)
            converts.push_back(s.convert);
        if (firstAt == 0)
            firstAt = s.at;
        lastAt = s.at;
    }

    st.frames = totals.size();
    if (st.frames >= 2 && lastAt > firstAt)
        st.fps = (st.frames - 1) * 1000.0 / double(lastAt - firstAt);
    if (st.frames > 0)
        st.avg = sum / st.frames;

    std::sort(totals.begin(), totals.end());
    std::sort(grabs.begin(), grabs.end());
    std::sort(converts.begin(), converts.end());
    st.p50 = percentile(totals, 0.50);
    st.p95 = percentile(totals, 0.95);
    st.p99 = percentile(totals, 0.99);
    st.grabP50 = percentile(grabs, 0.50);
    st.convertP50 = percentile(converts, 0.50);
    return st;
}

void VideoMetrics::emitIfDue()
{
    const qint64 now = monoMsNow();
    if (now - m_lastEmitMs < m_windowMs)
        return;
    m_lastEmitMs = now;
    emit updated(stats());
}

QString VideoMetrics::summary() const
{
    const Stats st = stats();
    return QStringLiteral(
               "video: %1 fps | capture->show p50 %2 / p95 %3 / p99 %4 ms "
               "(avg %5) | capture->grab p50 %6 ms | convert p50 %7 ms | n=%8")
        .arg(st.fps, 0, 'f', 1)
        .arg(st.p50)
        .arg(st.p95)
        .arg(st.p99)
        .arg(st.avg)
        .arg(st.grabP50)
        .arg(st.convertP50)
        .arg(st.frames);
}

} // namespace evision
