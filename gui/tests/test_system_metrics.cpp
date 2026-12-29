// ------------------------------------------------------------------ #
// System Status real-data agent: the original indicators were placeholders,
// so the indication was revised to report what actually matters — a single
// temperature value taken as the maximum, labelled with the hottest block.
//
// Two layers:
//   1. the PURE parsers of evision::SystemMetrics (/proc/stat,
//      /proc/meminfo, thermal types, cpu_capacity) against recorded
//      text — no hardware needed;
//   2. a Linux smoke pass reading the REAL /proc and /sys on the host
//      (skipped elsewhere), so a QCS6490 run proves the sources exist
//      and the big-cluster detection still finds A78 cores;
//   3. the view's setRowLabel contract: the Temperature row renames
//      itself ("Temp (NPU)") without touching its identity key.
// ------------------------------------------------------------------ #
#include <QtTest>
#include <QApplication>
#include <QColor>
#include <QFile>

#include <algorithm>
#include <cmath>

#include "monitor/SystemMetrics.h"
#include "monitor/SystemStatusView.h"

using namespace evision;

namespace {

QString readFileOrEmpty(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromLatin1(f.readAll())
                                       : QString();
}

// Two /proc/stat snapshots one second apart. The second second adds
// exactly 500 busy ticks and 500 idle ticks per line -> 50%.
const char* kStatBefore = "cpu  1000 10 200 7000 100 20 30 0 0 0\n"
                          "cpu0 500 5 100 3500 50 10 15 0 0 0\n"
                          "cpu1 500 5 100 3500 50 10 15 0 0 0\n"
                          "intr 12345 0 0\n";
const char* kStatAfter = "cpu  1100 110 300 7500 100 120 130 0 0 0\n"
                         "cpu0 600 105 200 4000 50 110 115 0 0 0\n"
                         "cpu1 600 105 200 4000 50 110 115 0 0 0\n"
                         "intr 23456 0 0\n";

} // namespace

class SystemMetricsTest : public QObject {
    Q_OBJECT

private slots:
    void procStatParsesAggregateThenCores()
    {
        const auto lines = SystemMetrics::parseProcStat(QString::fromLatin1(kStatBefore));
        QCOMPARE(lines.size(), 3);
        // cpu0: busy = user+nice+system+irq+softirq+steal = 500+5+100+10+15 = 630
        QCOMPARE(lines[1].busy, 630.0);
        // ... total adds idle 3500 and iowait 50.
        QCOMPARE(lines[1].total, 630.0 + 3550.0);
    }

    void busyPercentIsDeltaBased()
    {
        const auto pct = SystemMetrics::cpuBusyPct(QString::fromLatin1(kStatBefore),
                                                   QString::fromLatin1(kStatAfter));
        QCOMPARE(pct.size(), 3);
        // The second second is exactly half busy on every line.
        QVERIFY(qAbs(pct[0] - 50.0) < 0.001);
        QVERIFY(qAbs(pct[1] - 50.0) < 0.001);
        QVERIFY(qAbs(pct[2] - 50.0) < 0.001);
    }

    void stalledLineReportsMinusOne()
    {
        // cpu1 does not advance -> its line must read -1, not 0%.
        QString after = QString::fromLatin1(kStatAfter);
        after.replace(QStringLiteral("cpu1 600 105 200 4000 50 110 115"),
                      QStringLiteral("cpu1 500 5 100 3500 50 10 15"));
        const auto pct = SystemMetrics::cpuBusyPct(QString::fromLatin1(kStatBefore),
                                                   after);
        QCOMPARE(pct.size(), 3);
        QCOMPARE(pct[2], -1.0);
    }

    void meminfoParsesKb()
    {
        const auto mi = SystemMetrics::parseMeminfo(
            QStringLiteral("MemTotal:        7770516 kB\n"
                           "MemFree:          900000 kB\n"
                           "MemAvailable:    6120480 kB\n"));
        QCOMPARE(mi.totalKb, 7770516.0);
        QCOMPARE(mi.availableKb, 6120480.0);
        QVERIFY(mi.totalKb > mi.availableKb);
    }

    void bigCoresFollowCapacity()
    {
        // QCS6490: four little (382) + four big (889..1024).
        const auto big = SystemMetrics::bigCoreIndices(
            {382, 382, 382, 382, 889, 1024, 1024, 1024});
        QCOMPARE(big, QVector<int>({4, 5, 6, 7}));
        // A symmetric machine has no big cluster at all — every core is
        // "big" by the 0.7 threshold (the caller only shows the row).
        const auto all = SystemMetrics::bigCoreIndices({100, 100, 100, 100});
        QCOMPARE(all.size(), 4);
        QVERIFY(SystemMetrics::bigCoreIndices({}).isEmpty());
    }

    void thermalZonesMapToBlocks()
    {
        const QVector<QPair<QString, QString>> cases = {
            {QStringLiteral("nspss0-thermal"), QStringLiteral("NPU")},
            {QStringLiteral("nspss1-thermal"), QStringLiteral("NPU")},
            {QStringLiteral("gpuss0-thermal"), QStringLiteral("GPU")},
            {QStringLiteral("cpuss1-thermal"), QStringLiteral("CPU")},
            {QStringLiteral("cpu7-thermal"), QStringLiteral("CPU")},
            {QStringLiteral("ddr-thermal"), QStringLiteral("DDR")},
            {QStringLiteral("camera0-thermal"), QStringLiteral("CAM")},
            {QStringLiteral("video-thermal"), QStringLiteral("VID")},
            {QStringLiteral("ufs-thermal"), QStringLiteral("UFS")},
            {QStringLiteral("msm-skin-thermal"), QStringLiteral("SKIN")},
            {QStringLiteral("aoss0-thermal"), QStringLiteral("AOSS")},
            {QStringLiteral("quiet-thermal"), QStringLiteral("SOC")},
            {QStringLiteral("pm7250b-thermal"), QStringLiteral("PMIC")},
        };
        for (const auto& c : cases) {
            QCOMPARE(SystemMetrics::blockLabelForZone(c.first), c.second);
        }
    }

    void milliDegCConverts()
    {
        QCOMPARE(SystemMetrics::parseMilliDegC(QStringLiteral("52800\n")), 52.8);
        QCOMPARE(SystemMetrics::parseMilliDegC(QStringLiteral("49")), 49.0);
        QVERIFY(std::isnan(SystemMetrics::parseMilliDegC(QStringLiteral("bad"))));
    }

    void rowLabelRenamesWithoutBreakingTheKey()
    {
        SystemStatusView view(QStringLiteral("System Status"));
        view.ensureRow(QStringLiteral("Temp"), SystemStatusView::GThermo,
                       QColor("#FF4D4D"));
        view.setRowLabel(QStringLiteral("Temp"), QStringLiteral("Temp (NPU)"));
        QCOMPARE(view.rowAt(0).name, QStringLiteral("Temp"));   // identity
        QCOMPARE(view.rowAt(0).label, QStringLiteral("Temp (NPU)"));

        // The feed keeps using the SAME key after the rename.
        view.setRowValue(QStringLiteral("Temp"),
                         QStringLiteral("95.0") + QString::fromUtf16(u"°C"),
                         95.0);
        QCOMPARE(view.rowValue(QStringLiteral("Temp")),
                 QStringLiteral("95.0") + QString::fromUtf16(u"°C"));
        QCOMPARE(view.rowHistory(QStringLiteral("Temp")), 1);

        // A different block moves the label again, identity unchanged.
        view.setRowLabel(QStringLiteral("Temp"), QStringLiteral("Temp (GPU)"));
        QCOMPARE(view.rowAt(0).label, QStringLiteral("Temp (GPU)"));
        QCOMPARE(view.rowValue(QStringLiteral("Temp")),
                 QStringLiteral("95.0") + QString::fromUtf16(u"°C"));
    }

    void realProcAndSysSmoke()
    {
        const QString stat = readFileOrEmpty(QStringLiteral("/proc/stat"));
        const QString mem = readFileOrEmpty(QStringLiteral("/proc/meminfo"));
        if (stat.isEmpty() || mem.isEmpty())
            QSKIP("no /proc on this host (Windows)");

        const auto lines = SystemMetrics::parseProcStat(stat);
        QVERIFY(lines.size() >= 2);   // aggregate + at least one core
        const auto mi = SystemMetrics::parseMeminfo(mem);
        QVERIFY(mi.totalKb > 0.0);
        QVERIFY(mi.availableKb > 0.0);
        QVERIFY(mi.availableKb <= mi.totalKb);

        // The live thermal zones must name their blocks.
        QDir thermal(QStringLiteral("/sys/class/thermal"));
        const QStringList zones = thermal.entryList(
            QStringList{QStringLiteral("thermal_zone*")},
            QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        if (!zones.isEmpty()) {
            bool sawKnown = false;
            for (const QString& z : zones) {
                const QString label = SystemMetrics::blockLabelForZone(
                    readFileOrEmpty(thermal.filePath(z + QStringLiteral("/type"))));
                if (label != QLatin1String("NPU") && label != QLatin1String("GPU")
                    && label != QLatin1String("CPU"))
                    continue;
                sawKnown = true;
                const double c = SystemMetrics::parseMilliDegC(
                    readFileOrEmpty(thermal.filePath(z + QStringLiteral("/temp"))));
                QVERIFY(std::isfinite(c));
                QVERIFY(c > -40.0 && c < 150.0);
            }
            QVERIFY2(sawKnown, "no NPU/GPU/CPU thermal zone found");
        }

        // cpu_capacity must expose the big cluster on the QCS6490.
        QDir cpuDir(QStringLiteral("/sys/devices/system/cpu"));
        const QStringList cpus = cpuDir.entryList(
            QStringList{QStringLiteral("cpu[0-9]*")},
            QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        if (!cpus.isEmpty()) {
            QVector<int> capacity;
            for (const QString& c : cpus) {
                capacity.append(
                    readFileOrEmpty(cpuDir.filePath(c + QStringLiteral("/cpu_capacity")))
                        .trimmed()
                        .toInt());
            }
            if (std::any_of(capacity.begin(), capacity.end(),
                            [](int c) { return c > 0; })) {
                const auto big = SystemMetrics::bigCoreIndices(capacity);
                QVERIFY(!big.isEmpty());
                QVERIFY(big.size() <= capacity.size());
            }
        }
    }
};

QTEST_MAIN(SystemMetricsTest)
#include "test_system_metrics.moc"
