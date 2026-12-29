#pragma once

#include <QHash>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>

namespace evision {

// ------------------------------------------------------------------ #
// LatencyMonitor — the MEASUREMENT HUB for every hardware/software
// stage of the frame pipeline. It records how much time each HW/SW
// module (or sequence) spent processing a frame, and gives every
// subsequent compute class an interface to agree with this measurement
// hub.
//
// It only STORES and AGGREGATES. Nothing here touches widgets, so a
// compute module may record from any thread at any rate; PercentileChart-
// View queries it from the GUI at ~2 Hz. The measurement path must stay
// light: one mutex + one append per recorded sample, no allocations in
// record(), no sorting until a chart actually asks for candles.
//
// A module agrees with the meter in ONE of two ways:
//   1. explicit — `mon->record("stage name", ms)` (or recordAt for
//      batches already carrying their own monotonic stamps);
//   2. RAII — `LatencyProbe probe(mon, "stage name");` ... scope end
//      records the elapsed monotonic milliseconds.
//
// Samples live in bounded per-stage rings (oldest dropped first). The
// chart's candle aggregation (P5/P25/P50/P75/P95 per interval) is computed
// on demand; the candle INTERVAL is the chart's timeframe (1m/5m/15m/1h),
// exactly like trading candles — one candle per timeframe slot.
//
// Clock: monoMsNow() (steady_clock, the video-path stamp clock), so
// stamps taken anywhere in the pipeline are comparable. Wall time is
// derived for CSV export only.
// ------------------------------------------------------------------ #
class LatencyMonitor {
public:
    // One aggregated timeframe slot (a "candle"). Empty slots keep
    // count == 0 and NaN percentiles.
    struct Candle {
        qint64 startMs = 0;   // monotonic time of the slot start
        int count = 0;        // samples in the slot
        double p5 = 0.0;
        double p25 = 0.0;
        double p50 = 0.0;
        double p75 = 0.0;
        double p95 = 0.0;
        // Whiskers = maximum/minimum WITHOUT outliers (Tukey fences);
        // the TRUE extremes are painted as small dots beyond them — the
        // reference box-and-whisker image.
        double minV = 0.0;    // true sample minimum
        double maxV = 0.0;    // true sample maximum
        double wLo = 0.0;     // min value inside [p25 - 1.5*IQR, p75 + 1.5*IQR]
        double wHi = 0.0;     // max value inside the same fences
    };

    // capPerStage: ring limit per stage label (≈ 8 B/sample; 600k ≈ 1 h
    // of 30 fps measurements at 16 B). Trimming happens in blocks.
    explicit LatencyMonitor(qint64 capPerStage = 600000);

    // Thread-safe ingress. `ms` is one measured duration; the timestamp
    // is the monitor clock taken now.
    void record(const QString& stage, double ms);
    // Explicit stamp (batch import / tests). `monoMs` must come from the
    // same monotonic clock (monoMsNow()); samples must be appended in
    // ascending time order per stage (the aggregation scans backwards).
    void recordAt(const QString& stage, qint64 monoMs, double ms);

    qint64 nowMs() const;

    QStringList stages() const;
    bool hasData(const QString& stage) const;
    qint64 sampleCount(const QString& stage) const;
    // Monotonic time of the OLDEST kept sample; -1 when the stage is
    // empty (the chart's pan clamp).
    qint64 oldestMs(const QString& stage) const;
    // Same for the NEWEST sample (-1 when empty): the Clear export names
    // the file "<stage>_<first>-<last>.tsv" from these two stamps.
    qint64 newestMs(const QString& stage) const;

    // `bars` slots of `intervalMs` ending with the slot that contains
    // `endMs` (inclusive). Empty slots are returned with count == 0.
    QVector<Candle> candles(const QString& stage, qint64 intervalMs,
                            int bars, qint64 endMs) const;

    // CSV of the raw samples ("wall_time_iso,latency_ms"), oldest first —
    // the chart's Clear writes this to a file for off-line analysis.
    QString exportCsv(const QString& stage) const;
    // TSV of the raw samples ("wall_time_iso<TAB>latency_ms"), oldest
    // first — the Clear flow's default format (tab-separated saves every
    // value that arrived, the preferred export shape).
    QString exportTsv(const QString& stage) const;

    void clear(const QString& stage);
    void clearAll();

    // monotonic -> wall-clock epoch mapping (for axis labels/export).
    qint64 wallTimeOf(qint64 monoMs) const;

private:
    struct Sample {
        qint64 t = 0;        // monotonic stamp
        double ms = 0.0;
    };

    mutable QMutex m_mu;
    QHash<QString, QVector<Sample>> m_data;
    qint64 m_cap;
    qint64 m_epochWall = 0;   // wall epoch of monotonic zero
};

// RAII agreement seam for compute modules: construct on scope entry,
// the destructor (or stop()) records the elapsed time once.
class LatencyProbe {
public:
    LatencyProbe(LatencyMonitor* monitor, QString stage);
    ~LatencyProbe();
    void stop();   // idempotent

private:
    LatencyMonitor* m_monitor;
    QString m_stage;
    qint64 m_t0;
    LatencyMonitor* m_armed;
};

} // namespace evision
