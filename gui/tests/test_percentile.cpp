#include <QApplication>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>

#include "metrics/LatencyMonitor.h"
#include "metrics/PercentileChartView.h"

using namespace evision;

// ------------------------------------------------------------------ #
// LatencyMonitor aggregation + PercentileChartView interaction
// (timeframes, wheel zoom, drag pan, fold, Clear).
// ------------------------------------------------------------------ #
class PercentileTests : public QObject {
    Q_OBJECT
private slots:
    // --- LatencyMonitor ------------------------------------------- //
    void monitorCandlesPercentiles()
    {
        LatencyMonitor mon;
        const qint64 now = mon.nowMs();
        const qint64 base = now - (now % 60000);   // the current 1m bucket

        for (int i = 0; i <= 99; ++i)
            mon.recordAt(QStringLiteral("stage"), base + i * 10, i);

        const auto cs = mon.candles(QStringLiteral("stage"), 60000, 3, now);
        QCOMPARE(cs.size(), 3);
        QCOMPARE(cs[0].count, 0);
        QCOMPARE(cs[1].count, 0);
        QCOMPARE(cs[2].count, 100);
        // nearest-rank, the VideoMetrics rule
        QCOMPARE(cs[2].p5, 5.0);
        QCOMPARE(cs[2].p25, 25.0);
        QCOMPARE(cs[2].p50, 50.0);
        QCOMPARE(cs[2].p75, 75.0);
        QCOMPARE(cs[2].p95, 95.0);
    }

    void monitorBucketsSplit()
    {
        LatencyMonitor mon;
        const qint64 now = mon.nowMs();
        const qint64 cur = now - (now % 60000);
        // one sample in the previous bucket, two in the current one
        mon.recordAt(QStringLiteral("s"), cur - 30000, 7.0);
        mon.recordAt(QStringLiteral("s"), cur + 1000, 3.0);
        mon.recordAt(QStringLiteral("s"), cur + 2000, 5.0);

        const auto cs = mon.candles(QStringLiteral("s"), 60000, 2, now);
        QCOMPARE(cs[0].count, 1);
        QCOMPARE(cs[0].p50, 7.0);
        QCOMPARE(cs[1].count, 2);
        QCOMPARE(cs[1].p50, 5.0);   // nearest-rank of [3,5]
        QCOMPARE(cs[1].startMs, cur);
    }

    void monitorCsvAndClear()
    {
        LatencyMonitor mon;
        mon.record(QStringLiteral("s"), 1.5);
        mon.record(QStringLiteral("s"), 2.5);
        const QString csv = mon.exportCsv(QStringLiteral("s"));
        const QStringList lines = csv.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 3);   // header + 2 rows
        QCOMPARE(lines[0], QStringLiteral("wall_time_iso,latency_ms"));
        QVERIFY(lines[1].endsWith(QStringLiteral(",1.500")));

        QCOMPARE(mon.sampleCount(QStringLiteral("s")), qint64(2));
        mon.clear(QStringLiteral("s"));
        QCOMPARE(mon.sampleCount(QStringLiteral("s")), qint64(0));
        QVERIFY(!mon.hasData(QStringLiteral("s")));
    }

    // Whiskers = min/max WITHOUT outliers (Tukey 1.5*IQR), the true
    // extremes stay as wLo/wHi-external dots.
    void monitorTukeyWhiskers()
    {
        LatencyMonitor mon;
        const qint64 now = mon.nowMs();
        const qint64 base = now - (now % 60000);

        // 1 (low outlier), 50..68 (the body), 1000 (high outlier).
        // Sorted: idx0=1, idx1..19=50..68, idx20=1000; n=21.
        // nearest-rank: p25 = idx ceil(.25*20)=5 -> 54,
        //                p75 = idx ceil(.75*20)=15 -> 64, IQR = 10,
        //                fences 39..79 -> whiskers end at 50 and 68.
        mon.recordAt(QStringLiteral("s"), base + 0, 1.0);
        for (int i = 0; i <= 18; ++i)
            mon.recordAt(QStringLiteral("s"), base + 1 + i, 50.0 + i);
        mon.recordAt(QStringLiteral("s"), base + 20, 1000.0);

        const auto cs = mon.candles(QStringLiteral("s"), 60000, 1, now);
        QCOMPARE(cs.size(), 1);
        const auto& c = cs[0];
        QCOMPARE(c.count, 21);
        QCOMPARE(c.p25, 54.0);
        QCOMPARE(c.p75, 64.0);
        QCOMPARE(c.minV, 1.0);
        QCOMPARE(c.maxV, 1000.0);
        QCOMPARE(c.wLo, 50.0);    // first value inside the low fence
        QCOMPARE(c.wHi, 68.0);    // last value inside the high fence
        QVERIFY(c.minV < c.wLo);
        QVERIFY(c.maxV > c.wHi);
    }

    void monitorNewestAndTsv()
    {
        LatencyMonitor mon;
        QCOMPARE(mon.newestMs(QStringLiteral("s")), qint64(-1));
        QCOMPARE(mon.oldestMs(QStringLiteral("s")), qint64(-1));

        mon.record(QStringLiteral("s"), 1.5);
        mon.record(QStringLiteral("s"), 2.25);
        QVERIFY(mon.newestMs(QStringLiteral("s"))
                >= mon.oldestMs(QStringLiteral("s")));

        // The Clear flow's default format: TAB-separated, header + rows,
        // oldest first, three decimals.
        const QString tsv = mon.exportTsv(QStringLiteral("s"));
        const QStringList lines =
            tsv.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines[0], QStringLiteral("wall_time_iso\tlatency_ms"));
        QVERIFY(lines[1].endsWith(QStringLiteral("\t1.500")));
        QVERIFY(lines[2].endsWith(QStringLiteral("\t2.250")));
        // The separator is a TAB, not a comma (TSV, the default).
        QCOMPARE(lines[1].count(QLatin1Char('\t')), 1);
    }

    void probeRecordsOnce()
    {
        LatencyMonitor mon;
        {
            LatencyProbe probe(&mon, QStringLiteral("probe"));
            probe.stop();
            probe.stop();   // idempotent
        }
        QCOMPARE(mon.sampleCount(QStringLiteral("probe")), qint64(1));
    }

    // --- PercentileChartView -------------------------------------- //
    void chartTimeframeChips()
    {
        LatencyMonitor mon;
        PercentileChartView v(QStringLiteral("Percentiles"),
                              QStringLiteral("s"), &mon);
        QCOMPARE(v.timeframeMs(), qint64(60000));

        QPushButton* chip5 = nullptr;
        QPushButton* chip1h = nullptr;
        for (QPushButton* b : v.findChildren<QPushButton*>()) {
            if (b->text() == QLatin1String("5m"))
                chip5 = b;
            if (b->text() == QLatin1String("1h"))
                chip1h = b;
        }
        QVERIFY(chip5 && chip1h);
        QVERIFY(chip5->isCheckable());

        chip5->click();
        QCOMPARE(v.timeframeMs(), qint64(300000));
        QVERIFY(chip5->isChecked());

        chip1h->click();
        QCOMPARE(v.timeframeMs(), qint64(3600000));
        QVERIFY(chip1h->isChecked());
        QVERIFY(!chip5->isChecked());
    }

    void chartZoomAndPan()
    {
        LatencyMonitor mon;
        const qint64 now = mon.nowMs();
        for (int i = 0; i < 12 * 60000 / 1000; i += 8)   // ~12 min of data
            mon.recordAt(QStringLiteral("s"), now - 12 * 60000 + i, i % 40);

        PercentileChartView v(QStringLiteral("T"), QStringLiteral("s"), &mon);
        v.resize(400, 140);
        v.show();
        QCOMPARE(v.visibleBars(), 60);
        QVERIFY(v.isLive());

        v.zoomBy(3);   // wheel up = zoom in
        QVERIFY(v.visibleBars() < 60);
        const int zoomed = v.visibleBars();
        v.zoomBy(-3);
        QVERIFY(v.visibleBars() > zoomed);

        v.resetView();
        QCOMPARE(v.visibleBars(), 60);

        v.panByBars(5.0);
        QVERIFY(!v.isLive());
        const double panned = v.panBars();
        QVERIFY(panned > 4.0);
        v.panByPixels(40);
        QVERIFY(v.panBars() > panned);
        v.resetView();
        QVERIFY(v.isLive());
    }

    void chartDragPansViaMouse()
    {
        LatencyMonitor mon;
        const qint64 now = mon.nowMs();
        for (int i = 0; i < 12 * 60; ++i)
            mon.recordAt(QStringLiteral("s"), now - 12 * 60000 + i * 1000,
                         i % 50);
        PercentileChartView v(QStringLiteral("T"), QStringLiteral("s"), &mon);
        v.resize(400, 140);
        v.show();

        const QPoint plotCenter = v.plotRect().center();
        QTest::mousePress(&v, Qt::LeftButton, Qt::NoModifier, plotCenter);
        QTest::mouseMove(&v, plotCenter + QPoint(60, 0));
        QTest::mouseRelease(&v, Qt::LeftButton, Qt::NoModifier,
                            plotCenter + QPoint(60, 0));
        QVERIFY(v.panBars() > 1.0);
        QVERIFY(!v.isLive());

        QTest::mouseDClick(&v, Qt::LeftButton, Qt::NoModifier, plotCenter);
        QVERIFY(v.isLive());
        QCOMPARE(v.visibleBars(), 60);
    }

    void chartFoldAndClear()
    {
        LatencyMonitor mon;
        PercentileChartView v(QStringLiteral("T"), QStringLiteral("s"), &mon);
        v.resize(320, 140);
        v.show();

        // The unified header lives in the host frame now: the view has no
        // own header row to keep.
        QCOMPARE(v.foldedHeight(), 0);
        v.fold(true);
        for (QPushButton* b : v.findChildren<QPushButton*>()) {
            if (b->text() == QLatin1String("1m")
                || b->text() == QLatin1String("Clear"))
                QVERIFY(!b->isVisible());
        }
        v.fold(false);

        QSignalSpy spy(&v, &PercentileChartView::clearRequested);
        QPushButton* clear = nullptr;
        for (QPushButton* b : v.findChildren<QPushButton*>())
            if (b->text() == QLatin1String("Clear"))
                clear = b;
        QVERIFY(clear);
        clear->click();
        QCOMPARE(spy.count(), 1);
    }

    void chartCandleCountMatchesWindow()
    {
        LatencyMonitor mon;
        PercentileChartView v(QStringLiteral("T"), QStringLiteral("s"), &mon);
        v.resize(300, 120);
        v.setVisibleBars(30);
        QCOMPARE(v.visibleCandles().size(), 30);
        v.setVisibleBars(3);   // clamps to the minimum
        QCOMPARE(v.visibleCandles().size(), 4);
    }

    // The Profiling window — one type, many instances;
    // the dropdown lists what the monitor has actually recorded (preferred
    // order first, unknown producers appended) and the host frame follows
    // the pick through stageChanged.
    void chartDynamicStages()
    {
        LatencyMonitor mon;
        mon.record(QStringLiteral("capture -> show"), 10.0);
        mon.record(QStringLiteral("hw -> paint"), 12.0);
        mon.record(QStringLiteral("future -> block"), 5.0);
        PercentileChartView v(
            QStringLiteral("P"), &mon,
            QStringList{QStringLiteral("hw -> paint"),
                        QStringLiteral("capture -> show")},
            QStringLiteral("capture -> show"));
        // Preferred entries first (in preferred order), then the rest in
        // the monitor's own order.
        QCOMPARE(v.stages(),
                 (QStringList{QStringLiteral("hw -> paint"),
                              QStringLiteral("capture -> show"),
                              QStringLiteral("future -> block")}));
        QCOMPARE(v.stage(), QStringLiteral("capture -> show"));

        QSignalSpy spy(&v, &PercentileChartView::stageChanged);
        v.setStage(QStringLiteral("hw -> paint"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().first().toString(),
                 QStringLiteral("hw -> paint"));
        QCOMPARE(v.stage(), QStringLiteral("hw -> paint"));
    }

    // Before anything is recorded the dropdown still offers the preferred
    // set, so a source can be picked and watched filling live.
    void chartDynamicEmptyMonitor()
    {
        LatencyMonitor mon;
        PercentileChartView v(
            QStringLiteral("P"), &mon,
            QStringList{QStringLiteral("hw -> paint"),
                        QStringLiteral("capture -> show")},
            QStringLiteral("capture -> show"));
        QCOMPARE(v.stages(),
                 (QStringList{QStringLiteral("hw -> paint"),
                              QStringLiteral("capture -> show")}));
    }
};

QTEST_MAIN(PercentileTests)
#include "test_percentile.moc"
