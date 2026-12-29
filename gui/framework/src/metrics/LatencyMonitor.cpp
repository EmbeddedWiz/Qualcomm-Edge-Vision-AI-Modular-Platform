#include "metrics/LatencyMonitor.h"

#include "core/FrameSource.h"   // monoMsNow()

#include <QDateTime>
#include <QMutexLocker>
#include <QtMath>

#include <algorithm>
#include <limits>

namespace evision {

namespace {
// Same nearest-rank rule as VideoMetrics::percentile, so a chart candle's
// P50/P95 lines up with the metrics line printed in the Log.
double percentileOf(const QVector<double>& sorted, double q)
{
    if (sorted.isEmpty())
        return std::numeric_limits<double>::quiet_NaN();
    const int n = sorted.size();
    const int index = qBound(0, int(qCeil(q * (n - 1))), n - 1);
    return sorted[index];
}
} // namespace

LatencyMonitor::LatencyMonitor(qint64 capPerStage)
    : m_cap(qMax<qint64>(1000, capPerStage))
{
    m_epochWall = QDateTime::currentMSecsSinceEpoch() - monoMsNow();
}

void LatencyMonitor::record(const QString& stage, double ms)
{
    recordAt(stage, monoMsNow(), ms);
}

void LatencyMonitor::recordAt(const QString& stage, qint64 monoMs, double ms)
{
    QMutexLocker lk(&m_mu);
    QVector<Sample>& v = m_data[stage];
    v.push_back(Sample{monoMs, ms});
    // Bounded ring: trim in blocks (no per-sample shift).
    if (v.size() > m_cap)
        v.remove(0, int(m_cap / 8) + 1);
}

qint64 LatencyMonitor::nowMs() const
{
    return monoMsNow();
}

QStringList LatencyMonitor::stages() const
{
    QMutexLocker lk(&m_mu);
    QStringList out = m_data.keys();
    out.sort();
    return out;
}

bool LatencyMonitor::hasData(const QString& stage) const
{
    QMutexLocker lk(&m_mu);
    const auto it = m_data.constFind(stage);
    return it != m_data.constEnd() && !it.value().isEmpty();
}

qint64 LatencyMonitor::sampleCount(const QString& stage) const
{
    QMutexLocker lk(&m_mu);
    return m_data.value(stage).size();
}

qint64 LatencyMonitor::oldestMs(const QString& stage) const
{
    QMutexLocker lk(&m_mu);
    const auto it = m_data.constFind(stage);
    if (it == m_data.constEnd() || it.value().isEmpty())
        return -1;
    return it.value().first().t;
}

qint64 LatencyMonitor::newestMs(const QString& stage) const
{
    QMutexLocker lk(&m_mu);
    const auto it = m_data.constFind(stage);
    if (it == m_data.constEnd() || it.value().isEmpty())
        return -1;
    return it.value().last().t;
}

QVector<LatencyMonitor::Candle> LatencyMonitor::candles(
    const QString& stage, qint64 intervalMs, int bars, qint64 endMs) const
{
    bars = qBound(1, bars, 4096);
    intervalMs = qMax<qint64>(1, intervalMs);

    const qint64 endBucket = endMs / intervalMs;
    const qint64 firstBucket = endBucket - bars + 1;
    const qint64 firstStart = firstBucket * intervalMs;

    QVector<QVector<double>> vals(bars);
    {
        QMutexLocker lk(&m_mu);
        const auto it = m_data.constFind(stage);
        if (it != m_data.constEnd()) {
            const QVector<Sample>& v = it.value();
            // Backwards: freshest first, stop at the visible window's
            // left edge (samples are appended in ascending time order).
            for (int i = v.size() - 1; i >= 0; --i) {
                const Sample& s = v[i];
                if (s.t < firstStart)
                    break;
                const qint64 b = s.t / intervalMs - firstBucket;
                if (b >= 0 && b < bars)
                    vals[int(b)].push_back(s.ms);
            }
        }
    }

    QVector<Candle> out(bars);
    for (int b = 0; b < bars; ++b) {
        Candle& c = out[b];
        c.startMs = (firstBucket + b) * intervalMs;
        QVector<double>& v = vals[b];
        c.count = v.size();
        if (v.isEmpty())
            continue;
        std::sort(v.begin(), v.end());
        c.p5 = percentileOf(v, 0.05);
        c.p25 = percentileOf(v, 0.25);
        c.p50 = percentileOf(v, 0.50);
        c.p75 = percentileOf(v, 0.75);
        c.p95 = percentileOf(v, 0.95);
        // Tukey fences (the reference box-and-whisker): the whiskers end
        // at the outermost samples still inside 1.5*IQR, the true
        // extremes stay available as dots.
        c.minV = v.first();
        c.maxV = v.last();
        const double iqr = c.p75 - c.p25;
        const double loFence = c.p25 - 1.5 * iqr;
        const double hiFence = c.p75 + 1.5 * iqr;
        c.wLo = c.minV;
        c.wHi = c.maxV;
        for (double d : v) {
            if (d >= loFence) {
                c.wLo = d;
                break;
            }
        }
        for (int i = v.size() - 1; i >= 0; --i) {
            if (v[i] <= hiFence) {
                c.wHi = v[i];
                break;
            }
        }
    }
    return out;
}

QString LatencyMonitor::exportCsv(const QString& stage) const
{
    QVector<Sample> copy;
    {
        QMutexLocker lk(&m_mu);
        copy = m_data.value(stage);
    }
    QString out = QStringLiteral("wall_time_iso,latency_ms\n");
    out.reserve(copy.size() * 40 + 64);
    for (const Sample& s : copy) {
        out += QDateTime::fromMSecsSinceEpoch(wallTimeOf(s.t)).toString(
                   Qt::ISODateWithMs);
        out += QLatin1Char(',');
        out += QString::number(s.ms, 'f', 3);
        out += QLatin1Char('\n');
    }
    return out;
}

QString LatencyMonitor::exportTsv(const QString& stage) const
{
    QVector<Sample> copy;
    {
        QMutexLocker lk(&m_mu);
        copy = m_data.value(stage);
    }
    QString out = QStringLiteral("wall_time_iso\tlatency_ms\n");
    out.reserve(copy.size() * 40 + 64);
    for (const Sample& s : copy) {
        out += QDateTime::fromMSecsSinceEpoch(wallTimeOf(s.t)).toString(
                   Qt::ISODateWithMs);
        out += QLatin1Char('\t');
        out += QString::number(s.ms, 'f', 3);
        out += QLatin1Char('\n');
    }
    return out;
}

void LatencyMonitor::clear(const QString& stage)
{
    QMutexLocker lk(&m_mu);
    m_data.remove(stage);
}

void LatencyMonitor::clearAll()
{
    QMutexLocker lk(&m_mu);
    m_data.clear();
}

qint64 LatencyMonitor::wallTimeOf(qint64 monoMs) const
{
    return m_epochWall + monoMs;
}

// ------------------------------------------------------------------ #
LatencyProbe::LatencyProbe(LatencyMonitor* monitor, QString stage)
    : m_monitor(monitor)
    , m_stage(std::move(stage))
    , m_t0(monitor ? monitor->nowMs() : 0)
    , m_armed(monitor)
{
}

LatencyProbe::~LatencyProbe()
{
    stop();
}

void LatencyProbe::stop()
{
    if (m_armed == nullptr)
        return;
    m_armed->record(m_stage, double(m_armed->nowMs() - m_t0));
    m_armed = nullptr;
}

} // namespace evision
