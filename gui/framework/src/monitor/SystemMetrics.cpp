#include "monitor/SystemMetrics.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QTimer>

#include <algorithm>
#include <cmath>

namespace evision {
namespace {

QString readFile(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll()) : QString();
}

QString cpuPath(int core)
{
    return QStringLiteral("/sys/devices/system/cpu/cpu%1").arg(core);
}

} // namespace

SystemMetrics::SystemMetrics(QObject* parent) : QObject(parent) {}

void SystemMetrics::start(int intervalMs)
{
    m_intervalMs = std::max(200, intervalMs);
    if (m_timer == nullptr) {
        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::CoarseTimer);
        connect(m_timer, &QTimer::timeout, this, &SystemMetrics::tick);
    }
    prime();   // baselines: /proc/stat, net counters, CPU topology
    tick();    // the static readouts (temp/RAM/disk) land immediately
    m_timer->start(m_intervalMs);
}

void SystemMetrics::stop()
{
    if (m_timer != nullptr)
        m_timer->stop();
}

void SystemMetrics::prime()
{
    // --- CPU topology: capacities tell the big cluster apart ----------
    m_bigCores.clear();
    m_clockCore = -1;
    QDir cpuDir(QStringLiteral("/sys/devices/system/cpu"));
    QStringList cpus = cpuDir.entryList(
        QStringList{QStringLiteral("cpu[0-9]*")},
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    // "cpu10" sorts before "cpu2" as a string — order numerically.
    std::sort(cpus.begin(), cpus.end(), [](const QString& a, const QString& b) {
        return a.mid(3).toInt() < b.mid(3).toInt();
    });
    QVector<int> capacity;
    capacity.reserve(cpus.size());
    for (const QString& name : cpus) {
        bool ok = false;
        const int cap =
            readFile(cpuDir.filePath(name + QStringLiteral("/cpu_capacity")))
                .trimmed()
                .toInt(&ok);
        capacity.append(ok ? cap : 0);
    }
    m_bigCores = bigCoreIndices(capacity);
    int best = 0;
    for (int i = 0; i < capacity.size(); ++i) {
        if (capacity[i] > best) {
            best = capacity[i];
            m_clockCore = i;   // the fastest A78 core, its clock runs
        }
    }

    // --- GPU: the devfreq node that exposes cur_freq -----------------
    m_gpuFreqPath.clear();
    const QDir devfreq(QStringLiteral("/sys/class/devfreq"));
    const QStringList nodes = devfreq.entryList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& node : nodes) {
        const QString candidate =
            devfreq.filePath(node + QStringLiteral("/cur_freq"));
        if (!QFile::exists(candidate))
            continue;
        m_gpuFreqPath = candidate;
        if (node.contains(QLatin1String("3d00000")))
            break;   // the kgsl 3D node, the one that matters
    }

    // --- deltas need a baseline --------------------------------------
    m_prevStat = readFile(QStringLiteral("/proc/stat"));
    qint64 bytes = 0;
    const QDir netDir(QStringLiteral("/sys/class/net"));
    const QStringList ifaces = netDir.entryList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& iface : ifaces) {
        if (iface == QLatin1String("lo"))
            continue;
        for (const char* stat : {"rx_bytes", "tx_bytes"}) {
            bool ok = false;
            const qint64 v = readFile(netDir.filePath(
                iface + QStringLiteral("/statistics/") +
                QLatin1String(stat))).trimmed().toLongLong(&ok);
            if (ok)
                bytes += v;
        }
    }
    m_prevNetBytes = ifaces.isEmpty() ? -1 : bytes;
    m_prevNetMs = QDateTime::currentMSecsSinceEpoch();
}

void SystemMetrics::tick()
{
    Sample s;

    // --- CPU (all + big cluster) -------------------------------------
    const QString stat = readFile(QStringLiteral("/proc/stat"));
    s.cores = qMax(0, int(parseProcStat(stat).size()) - 1);
    s.bigCores = int(m_bigCores.size());
    if (!m_prevStat.isEmpty()) {
        const QVector<double> pct = cpuBusyPct(m_prevStat, stat);
        if (!pct.isEmpty()) {
            s.cpuAllPct = pct[0];
            double sum = 0.0;
            int n = 0;
            for (int core : m_bigCores) {
                const int idx = core + 1;   // pct[0] is the aggregate
                if (idx < pct.size() && pct[idx] >= 0.0) {
                    sum += pct[idx];
                    ++n;
                }
            }
            s.cpuBigPct = n > 0 ? sum / n : -1.0;
        }
    }
    m_prevStat = stat;

    if (m_clockCore >= 0) {
        bool ok = false;
        const double khz =
            readFile(cpuPath(m_clockCore) +
                     QStringLiteral("/cpufreq/scaling_cur_freq"))
                .trimmed()
                .toDouble(&ok);
        if (ok && khz > 0.0)
            s.cpuBigMHz = khz / 1000.0;
    }

    // --- RAM ----------------------------------------------------------
    const MemInfo mem = parseMeminfo(readFile(QStringLiteral("/proc/meminfo")));
    if (mem.totalKb > 0.0) {
        s.memTotalGb = mem.totalKb / (1024.0 * 1024.0);
        s.memUsedGb =
            std::max(0.0, mem.totalKb - mem.availableKb) / (1024.0 * 1024.0);
    }

    // --- Thermal: ONE maximum, with its block named -------------------
    const QDir thermal(QStringLiteral("/sys/class/thermal"));
    const QStringList zones = thermal.entryList(
        QStringList{QStringLiteral("thermal_zone*")},
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString& zone : zones) {
        const double c = parseMilliDegC(
            readFile(thermal.filePath(zone + QStringLiteral("/temp"))));
        if (!std::isfinite(c) || c <= -100.0 || c > 150.0)
            continue;   // sensorless/faulty zones report 0 or -273
        if (c > s.tempMaxC) {
            s.tempMaxC = c;
            s.tempMaxBlock = blockLabelForZone(
                readFile(thermal.filePath(zone + QStringLiteral("/type"))));
        }
    }

    // --- GPU clock ----------------------------------------------------
    if (!m_gpuFreqPath.isEmpty()) {
        bool ok = false;
        const double hz = readFile(m_gpuFreqPath).trimmed().toDouble(&ok);
        if (ok && hz > 0.0)
            s.gpuMHz = hz / 1e6;
    }

    // --- Storage ------------------------------------------------------
    const QStorageInfo root = QStorageInfo::root();
    if (root.isValid() && root.bytesTotal() > 0) {
        constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
        s.diskTotalGb = double(root.bytesTotal()) / kGiB;
        s.diskFreeGb = double(root.bytesAvailable()) / kGiB;
        s.diskUsedPct =
            100.0 * (1.0 - double(root.bytesAvailable()) / double(root.bytesTotal()));
    }

    // --- Network: rx+tx deltas over non-loopback interfaces -----------
    const QDir netDir(QStringLiteral("/sys/class/net"));
    const QStringList ifaces = netDir.entryList(
        QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    qint64 bytes = 0;
    for (const QString& iface : ifaces) {
        if (iface == QLatin1String("lo"))
            continue;
        for (const char* stat_name : {"rx_bytes", "tx_bytes"}) {
            bool ok = false;
            const qint64 v = readFile(netDir.filePath(
                iface + QStringLiteral("/statistics/") +
                QLatin1String(stat_name))).trimmed().toLongLong(&ok);
            if (ok)
                bytes += v;
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_prevNetBytes >= 0 && now > m_prevNetMs) {
        const qint64 delta = bytes - m_prevNetBytes;
        if (delta >= 0)   // a counter reset reads as 0, never negative
            s.netKbps =
                double(delta) / 1024.0 * 1000.0 / double(now - m_prevNetMs);
    }
    m_prevNetBytes = bytes;
    m_prevNetMs = now;

    m_last = s;
    emit updated(m_last);
}

// ------------------------------------------------------------------ #
// Pure parsers
// ------------------------------------------------------------------ #
QVector<SystemMetrics::CpuTimes> SystemMetrics::parseProcStat(const QString& text)
{
    // "/proc/stat" appends tools after the 10 time fields — read only
    // the first ten (user nice system idle iowait irq softirq steal
    // guest guest_nice), so the parser stays right on new kernels.
    static const QRegularExpression cpuLine(
        QStringLiteral("^cpu(?:[0-9]+)?\\b"));
    QVector<CpuTimes> out;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const QString line = raw.simplified();
        if (!cpuLine.match(line).hasMatch())
            continue;
        const QStringList f = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (f.size() < 5)
            continue;   // label + at least the four legacy fields
        double v[10] = {};
        for (int i = 0; i < 10 && i + 1 < f.size(); ++i)
            v[i] = f[i + 1].toDouble();
        CpuTimes t;
        t.busy = v[0] + v[1] + v[2] + v[5] + v[6] + v[7];
        t.total = t.busy + v[3] + v[4];
        out.append(t);
    }
    return out;
}

QVector<double> SystemMetrics::cpuBusyPct(const QString& before,
                                          const QString& after)
{
    const QVector<CpuTimes> a = parseProcStat(before);
    const QVector<CpuTimes> b = parseProcStat(after);
    const int n = int(std::min(a.size(), b.size()));
    QVector<double> out;
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        const double total = b[i].total - a[i].total;
        const double busy = b[i].busy - a[i].busy;
        if (total > 0.0 && busy >= 0.0)
            out.append(std::clamp(100.0 * busy / total, 0.0, 100.0));
        else
            out.append(-1.0);   // a stalled line (offline core)
    }
    return out;
}

SystemMetrics::MemInfo SystemMetrics::parseMeminfo(const QString& text)
{
    MemInfo m;
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const QStringList f = raw.simplified().split(QLatin1Char(' '));
        if (f.size() < 2)
            continue;
        const double kb = f[1].toDouble();
        if (f[0] == QLatin1String("MemTotal:"))
            m.totalKb = kb;
        else if (f[0] == QLatin1String("MemAvailable:"))
            m.availableKb = kb;
    }
    return m;
}

QVector<int> SystemMetrics::bigCoreIndices(const QVector<int>& capacity)
{
    int maxCap = 0;
    for (int c : capacity)
        maxCap = std::max(maxCap, c);
    QVector<int> out;
    if (maxCap <= 0)
        return out;
    for (int i = 0; i < capacity.size(); ++i) {
        if (capacity[i] >= 0.7 * maxCap)
            out.append(i);
    }
    return out;
}

QString SystemMetrics::blockLabelForZone(const QString& type)
{
    const QString t = type.trimmed().toLower();
    auto has = [&t](const char* s) { return t.contains(QLatin1String(s)); };
    if (has("nspss"))
        return QStringLiteral("NPU");
    if (has("gpuss"))
        return QStringLiteral("GPU");
    if (has("cpuss") || t.startsWith(QLatin1String("cpu")))
        return QStringLiteral("CPU");
    if (has("ddr"))
        return QStringLiteral("DDR");
    if (has("mdmss") || has("modem"))
        return QStringLiteral("MDM");
    if (has("camera"))
        return QStringLiteral("CAM");
    if (has("video"))
        return QStringLiteral("VID");
    if (has("ufs"))
        return QStringLiteral("UFS");
    if (has("skin"))
        return QStringLiteral("SKIN");
    if (has("aoss"))
        return QStringLiteral("AOSS");
    if (has("quiet"))
        return QStringLiteral("SOC");   // the virtual mitigation zone
    if (t.startsWith(QLatin1String("pm")))
        return QStringLiteral("PMIC");
    return t.left(8).toUpper();   // unknown zone: a short raw name
}

double SystemMetrics::parseMilliDegC(const QString& text)
{
    bool ok = false;
    const double v = text.trimmed().toDouble(&ok);
    if (!ok)
        return std::nan("");
    return std::abs(v) > 1000.0 ? v / 1000.0 : v;
}

} // namespace evision
