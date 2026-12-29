#pragma once

#include <QObject>
#include <QString>
#include <QVector>

class QTimer;

namespace evision {

// ------------------------------------------------------------------ #
// SystemMetrics — the REAL hardware sampler behind the System Status
// console. The view stays data-agnostic; this is the client-side agent
// that reads actual sources on the Radxa Dragon Q6A (QCS6490) and
// degrades to -1 for anything a host cannot provide (Windows/VM).
//
// Sources:
//   CPU busy %   /proc/stat deltas (aggregate + per core)
//   big cluster  /sys/devices/system/cpu/cpuN/cpu_capacity picks the
//                A78 cores (capacity >= 0.7 * max), the clock comes
//                from that core's cpufreq (throttling visible)
//   RAM          /proc/meminfo (MemTotal - MemAvailable)
//   thermal      /sys/class/thermal/thermal_zone* — ONE maximum with
//                the hottest block named (one temperature — the maximum —
//                with the overheated block labeled, e.g. "Temp (NPU)
//                95C"; not every sensor in sequence)
//   GPU clock    /sys/class/devfreq/*/cur_freq (the 3d00000.gpu node)
//   disk         QStorageInfo("/") used % + free GB
//   network      /sys/class/net/*/statistics rx+tx bytes over time
//
// GUI-thread object (a QTimer owned by the GUI loop; the files are a
// few hundred bytes). The parsers are pure and unit-tested.
// ------------------------------------------------------------------ #
class SystemMetrics : public QObject {
    Q_OBJECT
public:
    struct Sample {
        // CPU
        double cpuAllPct = -1.0;    // all cores, busy %
        double cpuBigPct = -1.0;    // big (A78) cores only, busy %
        double cpuBigMHz = -1.0;    // current clock of the big cluster
        int cores = 0;
        int bigCores = 0;
        // RAM (GB, GiB)
        double memUsedGb = -1.0;
        double memTotalGb = -1.0;
        // Thermal: the single hottest zone + its block name ("NPU",
        // "GPU", "CPU", "DDR", "CAM", "SKIN", ...); -1 = unavailable.
        double tempMaxC = -1.0;
        QString tempMaxBlock;
        // GPU
        double gpuMHz = -1.0;
        // Storage
        double diskUsedPct = -1.0;
        double diskTotalGb = -1.0;
        double diskFreeGb = -1.0;
        // Network: rx+tx over all non-loopback interfaces, kB/s
        double netKbps = 0.0;
    };

    explicit SystemMetrics(QObject* parent = nullptr);

    // Samples every intervalMs; the first baseline read is immediate
    // (CPU/network deltas need a previous snapshot).
    void start(int intervalMs = 1000);
    void stop();
    const Sample& last() const { return m_last; }

    // ---- pure parsers (unit-tested off-line) ----
    struct CpuTimes {
        double busy = 0.0;   // user+nice+system+irq+softirq+steal
        double total = 0.0;  // busy + idle + iowait
    };
    // "/proc/stat": index 0 = the aggregate "cpu" line, then cpu0..cpuN.
    static QVector<CpuTimes> parseProcStat(const QString& text);
    // Busy % per line between two snapshots (same vector length, same
    // index convention). -1 where a line is missing/stalled.
    static QVector<double> cpuBusyPct(const QString& before, const QString& after);

    struct MemInfo {
        double totalKb = 0.0;
        double availableKb = 0.0;
    };
    static MemInfo parseMeminfo(const QString& text);

    // Indices of the big cores: capacity >= 0.7 * max capacity.
    static QVector<int> bigCoreIndices(const QVector<int>& capacity);

    // "nspss0-thermal" -> "NPU", "gpuss1-thermal" -> "GPU", ... The
    // short block name the console shows next to the temperature.
    static QString blockLabelForZone(const QString& type);
    // /sys/class/thermal/*/temp: millidegrees ("52800") or degrees.
    // NaN when unparsable; the range check stays with the caller.
    static double parseMilliDegC(const QString& text);

signals:
    void updated(const evision::SystemMetrics::Sample& sample);

private:
    void prime();   // baseline snapshots + static topology
    void tick();

    QTimer* m_timer = nullptr;
    int m_intervalMs = 1000;
    Sample m_last;
    QString m_prevStat;
    qint64 m_prevNetBytes = -1;
    qint64 m_prevNetMs = 0;
    QVector<int> m_bigCores;      // core indices (cpuN)
    int m_clockCore = -1;         // highest-capacity core (cpufreq)
    QString m_gpuFreqPath;        // cached devfreq cur_freq path
};
} // namespace evision
